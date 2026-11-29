// Copyright (C) BSAFE Software
//
// BSAFE LiveGuard minifilter.
//
// Efficiency:
//   * No IRP_MJ_WRITE. Every write on the volume would enter the filter.
//     NTFS already sets FO_FILE_MODIFIED; we read that at cleanup/flush.
//   * PreCreate bails before PostCreate when this volume has no watches.
//   * PostCreate for a normal open only queries FileInternalInformation
//     (cheap) and hashes a 64-bit file id. Name lookup runs only for
//     overwrite/create, where the file id is new.
//   * Rename uses FltGetDestinationFileNameInformation on the IRP buffer,
//     not a global name query.
//   * Named streams :BSAFE.LiveGuard* are copied onto the incoming file
//     before rename/overwrite so keep-N stays on the live file. The
//     default $DATA is not copied.

#include <fltKernel.h>
#include <ntstrsafe.h>

#include "liveguard_filter_abi.h"

#define LG_POOL_TAG 'gLbS'

static __inline PVOID LgPagedAlloc(SIZE_T bytes) {
  return ExAllocatePool2(POOL_FLAG_PAGED, bytes, LG_POOL_TAG);
}

PFLT_FILTER g_filter = NULL;
PFLT_PORT g_server_port = NULL;
PFLT_PORT g_client_port = NULL;
EX_PUSH_LOCK g_lock;
FAST_MUTEX g_port_lock;

LIVEGUARD_FILTER_WATCH g_watches[LIVEGUARD_FILTER_MAX_WATCHES];
ULONG g_watch_count = 0;

typedef struct _LG_INSTANCE {
  ULONG volume_serial;
} LG_INSTANCE, *PLG_INSTANCE;

typedef struct _LG_STREAM {
  ULONG volume_serial;
  ULONGLONG file_id;
  ULONGLONG path_hash;
  USHORT name_chars;
  BOOLEAN dirty;
  WCHAR name[LIVEGUARD_FILTER_NAME_CHARS];
} LG_STREAM, *PLG_STREAM;

typedef struct _LG_RENAME {
  BOOLEAN matched;
  ULONG volume_serial;
  ULONGLONG path_hash;
  ULONGLONG file_id;
  USHORT name_chars;
  WCHAR name[LIVEGUARD_FILTER_NAME_CHARS];
} LG_RENAME, *PLG_RENAME;

typedef struct _LG_ADS_SLOT {
  HANDLE handle;
  PFILE_OBJECT file_object;
} LG_ADS_SLOT, *PLG_ADS_SLOT;

typedef struct _LG_OVERWRITE_HOLD {
  LG_ADS_SLOT slots[LIVEGUARD_ADS_MAX_SLOTS];
} LG_OVERWRITE_HOLD, *PLG_OVERWRITE_HOLD;

volatile LONG g_ads_io = 0;

DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT driver, _In_ PUNICODE_STRING registry);
NTSTATUS LgUnload(_In_ FLT_FILTER_UNLOAD_FLAGS flags);

NTSTATUS LgInstanceSetup(_In_ PCFLT_RELATED_OBJECTS flt, _In_ FLT_INSTANCE_SETUP_FLAGS flags,
                         _In_ DEVICE_TYPE type, _In_ FLT_FILESYSTEM_TYPE fs);
NTSTATUS LgInstanceQueryTeardown(_In_ PCFLT_RELATED_OBJECTS flt,
                                 _In_ FLT_INSTANCE_QUERY_TEARDOWN_FLAGS flags);
VOID LgInstanceTeardownStart(_In_ PCFLT_RELATED_OBJECTS flt,
                             _In_ FLT_INSTANCE_TEARDOWN_FLAGS flags);
VOID LgInstanceTeardownComplete(_In_ PCFLT_RELATED_OBJECTS flt,
                                _In_ FLT_INSTANCE_TEARDOWN_FLAGS flags);

NTSTATUS LgPortConnect(_In_ PFLT_PORT client, _In_opt_ PVOID server_cookie, _In_reads_bytes_opt_(size) PVOID ctx,
                       _In_ ULONG size, _Flt_ConnectionCookie_Outptr_ PVOID* conn);
VOID LgPortDisconnect(_In_opt_ PVOID conn);
NTSTATUS LgPortMessage(_In_opt_ PVOID conn, _In_reads_bytes_opt_(in_size) PVOID in_buf, _In_ ULONG in_size,
                       _Out_writes_bytes_to_opt_(out_size, *ret) PVOID out_buf, _In_ ULONG out_size,
                       _Out_ PULONG ret);

FLT_PREOP_CALLBACK_STATUS LgPreCreate(_Inout_ PFLT_CALLBACK_DATA data,
                                      _In_ PCFLT_RELATED_OBJECTS flt, _Flt_CompletionContext_Outptr_ PVOID* completion);
FLT_POSTOP_CALLBACK_STATUS LgPostCreate(_Inout_ PFLT_CALLBACK_DATA data, _In_ PCFLT_RELATED_OBJECTS flt,
                                        _In_opt_ PVOID completion, _In_ FLT_POST_OPERATION_FLAGS flags);
FLT_PREOP_CALLBACK_STATUS LgPreSetInfo(_Inout_ PFLT_CALLBACK_DATA data, _In_ PCFLT_RELATED_OBJECTS flt,
                                       _Flt_CompletionContext_Outptr_ PVOID* completion);
FLT_POSTOP_CALLBACK_STATUS LgPostSetInfo(_Inout_ PFLT_CALLBACK_DATA data, _In_ PCFLT_RELATED_OBJECTS flt,
                                         _In_opt_ PVOID completion, _In_ FLT_POST_OPERATION_FLAGS flags);
FLT_POSTOP_CALLBACK_STATUS LgPostFlush(_Inout_ PFLT_CALLBACK_DATA data, _In_ PCFLT_RELATED_OBJECTS flt,
                                       _In_opt_ PVOID completion, _In_ FLT_POST_OPERATION_FLAGS flags);
FLT_POSTOP_CALLBACK_STATUS LgPostCleanup(_Inout_ PFLT_CALLBACK_DATA data, _In_ PCFLT_RELATED_OBJECTS flt,
                                         _In_opt_ PVOID completion, _In_ FLT_POST_OPERATION_FLAGS flags);

const FLT_OPERATION_REGISTRATION g_ops[] = {
    {IRP_MJ_CREATE, 0, LgPreCreate, LgPostCreate},
    {IRP_MJ_SET_INFORMATION, FLTFL_OPERATION_REGISTRATION_SKIP_PAGING_IO, LgPreSetInfo, LgPostSetInfo},
    {IRP_MJ_FLUSH_BUFFERS, FLTFL_OPERATION_REGISTRATION_SKIP_PAGING_IO, NULL, LgPostFlush},
    {IRP_MJ_CLEANUP, 0, NULL, LgPostCleanup},
    {IRP_MJ_OPERATION_END}};

const FLT_CONTEXT_REGISTRATION g_contexts[] = {
    {FLT_INSTANCE_CONTEXT, 0, NULL, sizeof(LG_INSTANCE), LG_POOL_TAG, NULL, NULL, NULL},
    {FLT_STREAM_CONTEXT, 0, NULL, sizeof(LG_STREAM), LG_POOL_TAG, NULL, NULL, NULL},
    {FLT_CONTEXT_END}};

const FLT_REGISTRATION g_registration = {sizeof(FLT_REGISTRATION),
                                         FLT_REGISTRATION_VERSION,
                                         0,
                                         g_contexts,
                                         g_ops,
                                         LgUnload,
                                         LgInstanceSetup,
                                         LgInstanceQueryTeardown,
                                         LgInstanceTeardownStart,
                                         LgInstanceTeardownComplete,
                                         NULL,
                                         NULL,
                                         NULL,
                                         NULL,
                                         NULL,
                                         NULL};

static VOID LgCopyName(WCHAR* dest, USHORT* dest_chars, const WCHAR* src, ULONG src_bytes) {
  ULONG n = src_bytes / (ULONG)sizeof(WCHAR);
  ULONG i;
  if (n >= LIVEGUARD_FILTER_NAME_CHARS) n = LIVEGUARD_FILTER_NAME_CHARS - 1;
  for (i = 0; i < n; ++i) {
    WCHAR c = src[i];
    if (c == 0) break;
    dest[i] = c;
  }
  dest[i] = 0;
  *dest_chars = (USHORT)i;
}

static BOOLEAN LgVolumeHasWatches(ULONG serial) {
  ULONG i;
  BOOLEAN found = FALSE;
  FltAcquirePushLockShared(&g_lock);
  for (i = 0; i < g_watch_count; ++i) {
    if (g_watches[i].volume_serial == serial) {
      found = TRUE;
      break;
    }
  }
  FltReleasePushLock(&g_lock);
  return found;
}

static BOOLEAN LgLookupFileId(ULONG serial, ULONGLONG file_id, LIVEGUARD_FILTER_WATCH* out) {
  ULONG i;
  BOOLEAN found = FALSE;
  if (file_id == 0) return FALSE;
  FltAcquirePushLockShared(&g_lock);
  for (i = 0; i < g_watch_count; ++i) {
    if (g_watches[i].volume_serial == serial && g_watches[i].file_id == file_id) {
      *out = g_watches[i];
      found = TRUE;
      break;
    }
  }
  FltReleasePushLock(&g_lock);
  return found;
}

static BOOLEAN LgLookupPathHash(ULONG serial, ULONGLONG path_hash, LIVEGUARD_FILTER_WATCH* out) {
  ULONG i;
  BOOLEAN found = FALSE;
  if (path_hash == 0) return FALSE;
  FltAcquirePushLockShared(&g_lock);
  for (i = 0; i < g_watch_count; ++i) {
    if (g_watches[i].volume_serial == serial && g_watches[i].path_hash == path_hash) {
      *out = g_watches[i];
      found = TRUE;
      break;
    }
  }
  FltReleasePushLock(&g_lock);
  return found;
}

static NTSTATUS LgQueryFileId(_In_ PCFLT_RELATED_OBJECTS flt, _Out_ PULONGLONG file_id) {
  FILE_INTERNAL_INFORMATION info;
  ULONG ret = 0;
  NTSTATUS status;
  *file_id = 0;
  status = FltQueryInformationFile(flt->Instance, flt->FileObject, &info, sizeof(info),
                                   FileInternalInformation, &ret);
  if (!NT_SUCCESS(status)) return status;
  *file_id = (ULONGLONG)info.IndexNumber.QuadPart;
  return STATUS_SUCCESS;
}

static VOID LgFillStreamFromWatch(PLG_STREAM ctx, const LIVEGUARD_FILTER_WATCH* w) {
  ULONG i;
  ctx->volume_serial = w->volume_serial;
  ctx->file_id = w->file_id;
  ctx->path_hash = w->path_hash;
  ctx->dirty = FALSE;
  ctx->name_chars = w->name_chars;
  if (ctx->name_chars >= LIVEGUARD_FILTER_NAME_CHARS) {
    ctx->name_chars = LIVEGUARD_FILTER_NAME_CHARS - 1;
  }
  for (i = 0; i < ctx->name_chars; ++i) ctx->name[i] = w->name[i];
  ctx->name[ctx->name_chars] = 0;
}

static VOID LgAttachStream(_In_ PCFLT_RELATED_OBJECTS flt, const LIVEGUARD_FILTER_WATCH* w,
                           BOOLEAN dirty) {
  PLG_STREAM ctx = NULL;
  NTSTATUS status = FltGetStreamContext(flt->Instance, flt->FileObject, (PFLT_CONTEXT*)&ctx);
  if (NT_SUCCESS(status) && ctx != NULL) {
    LgFillStreamFromWatch(ctx, w);
    if (dirty) ctx->dirty = TRUE;
    FltReleaseContext(ctx);
    return;
  }
  status = FltAllocateContext(g_filter, FLT_STREAM_CONTEXT, sizeof(LG_STREAM), PagedPool,
                              (PFLT_CONTEXT*)&ctx);
  if (!NT_SUCCESS(status)) return;
  RtlZeroMemory(ctx, sizeof(*ctx));
  LgFillStreamFromWatch(ctx, w);
  ctx->dirty = dirty;
  status = FltSetStreamContext(flt->Instance, flt->FileObject, FLT_SET_CONTEXT_KEEP_IF_EXISTS,
                               ctx, NULL);
  if (status == STATUS_FLT_CONTEXT_ALREADY_DEFINED) {
    PLG_STREAM existing = NULL;
    if (NT_SUCCESS(FltGetStreamContext(flt->Instance, flt->FileObject, (PFLT_CONTEXT*)&existing))) {
      LgFillStreamFromWatch(existing, w);
      if (dirty) existing->dirty = TRUE;
      FltReleaseContext(existing);
    }
  }
  FltReleaseContext(ctx);
}

static VOID LgSendEventWorker(_In_ PFLT_GENERIC_WORKITEM work, _In_ PVOID flt_object,
                              _In_opt_ PVOID context) {
  LIVEGUARD_FILTER_EVENT* evt = (LIVEGUARD_FILTER_EVENT*)context;
  LARGE_INTEGER timeout;
  UNREFERENCED_PARAMETER(flt_object);
  timeout.QuadPart = 0;
  ExAcquireFastMutex(&g_port_lock);
  if (g_client_port != NULL && evt != NULL) {
    (void)FltSendMessage(g_filter, &g_client_port, evt, sizeof(*evt), NULL, NULL, &timeout);
  }
  ExReleaseFastMutex(&g_port_lock);
  if (evt != NULL) ExFreePoolWithTag(evt, LG_POOL_TAG);
  FltFreeGenericWorkItem(work);
}

static VOID LgQueueEvent(const LIVEGUARD_FILTER_EVENT* evt) {
  PFLT_GENERIC_WORKITEM work;
  LIVEGUARD_FILTER_EVENT* copy;
  NTSTATUS status;
  if (evt == NULL) return;
  ExAcquireFastMutex(&g_port_lock);
  if (g_client_port == NULL) {
    ExReleaseFastMutex(&g_port_lock);
    return;
  }
  ExReleaseFastMutex(&g_port_lock);
  copy = (LIVEGUARD_FILTER_EVENT*)LgPagedAlloc(sizeof(*copy));
  if (copy == NULL) return;
  RtlCopyMemory(copy, evt, sizeof(*copy));
  work = FltAllocateGenericWorkItem();
  if (work == NULL) {
    ExFreePoolWithTag(copy, LG_POOL_TAG);
    return;
  }
  status = FltQueueGenericWorkItem(work, g_filter, LgSendEventWorker, DelayedWorkQueue, copy);
  if (!NT_SUCCESS(status)) {
    FltFreeGenericWorkItem(work);
    ExFreePoolWithTag(copy, LG_POOL_TAG);
  }
}

static VOID LgQueueFromStream(PLG_STREAM ctx, ULONG reason) {
  LIVEGUARD_FILTER_EVENT evt;
  RtlZeroMemory(&evt, sizeof(evt));
  evt.event = LIVEGUARD_FILTER_EVT_SAVED;
  evt.reason = reason;
  evt.volume_serial = ctx->volume_serial;
  evt.file_id = ctx->file_id;
  evt.path_hash = ctx->path_hash;
  evt.name_chars = ctx->name_chars;
  RtlCopyMemory(evt.name, ctx->name, sizeof(WCHAR) * (ctx->name_chars + 1));
  LgQueueEvent(&evt);
}

static VOID LgQueueFromWatch(const LIVEGUARD_FILTER_WATCH* w, ULONG reason, ULONGLONG file_id) {
  LIVEGUARD_FILTER_EVENT evt;
  RtlZeroMemory(&evt, sizeof(evt));
  evt.event = LIVEGUARD_FILTER_EVT_SAVED;
  evt.reason = reason;
  evt.volume_serial = w->volume_serial;
  evt.file_id = file_id != 0 ? file_id : w->file_id;
  evt.path_hash = w->path_hash;
  evt.name_chars = w->name_chars;
  RtlCopyMemory(evt.name, w->name, sizeof(WCHAR) * (w->name_chars + 1));
  LgQueueEvent(&evt);
}

static BOOLEAN LgMatchNormalizedName(_In_ PFLT_FILE_NAME_INFORMATION ni, ULONG serial,
                                     LIVEGUARD_FILTER_WATCH* out) {
  ULONGLONG hash;
  if (ni == NULL || ni->Name.Buffer == NULL) return FALSE;
  hash = LiveGuardHashNtPath(ni->Name.Buffer, ni->Name.Length);
  return LgLookupPathHash(serial, hash, out);
}

static VOID LgAdsIoEnter(VOID) { InterlockedIncrement(&g_ads_io); }
static VOID LgAdsIoLeave(VOID) { InterlockedDecrement(&g_ads_io); }

static VOID LgStreamSuffix(ULONG slot_1based, WCHAR* buf, SIZE_T buf_bytes) {
  if (slot_1based <= 1) {
    RtlStringCbCopyW(buf, buf_bytes, L":" LIVEGUARD_ADS_STREAM_NAME);
  } else {
    RtlStringCbPrintfW(buf, buf_bytes, L":" LIVEGUARD_ADS_STREAM_NAME L".%lu", slot_1based);
  }
}

static VOID LgCloseSlot(PLG_ADS_SLOT slot) {
  if (slot == NULL) return;
  if (slot->file_object != NULL) {
    ObDereferenceObject(slot->file_object);
    slot->file_object = NULL;
  }
  if (slot->handle != NULL) {
    FltClose(slot->handle);
    slot->handle = NULL;
  }
}

static VOID LgCloseHolds(PLG_OVERWRITE_HOLD hold) {
  ULONG i;
  if (hold == NULL) return;
  for (i = 0; i < LIVEGUARD_ADS_MAX_SLOTS; ++i) LgCloseSlot(&hold->slots[i]);
}

static NTSTATUS LgRefHandle(HANDLE handle, ACCESS_MASK access, PFILE_OBJECT* fo) {
  *fo = NULL;
  return ObReferenceObjectByHandle(handle, access, *IoFileObjectType, KernelMode, (PVOID*)fo, NULL);
}

static NTSTATUS LgCopyFo(_In_ PFLT_INSTANCE inst, _In_ PFILE_OBJECT src, _In_ PFILE_OBJECT dst) {
  PVOID buf;
  ULONGLONG off = 0;
  const ULONG chunk = 64 * 1024;
  NTSTATUS status = STATUS_SUCCESS;
  FILE_END_OF_FILE_INFORMATION eof;

  buf = LgPagedAlloc(chunk);
  if (buf == NULL) return STATUS_INSUFFICIENT_RESOURCES;
  for (;;) {
    ULONG rd = 0;
    ULONG wr = 0;
    LARGE_INTEGER pos;
    pos.QuadPart = (LONGLONG)off;
    status = FltReadFile(inst, src, &pos, chunk, buf, FLTFL_IO_OPERATION_DO_NOT_UPDATE_BYTE_OFFSET,
                         &rd, NULL, NULL);
    if (!NT_SUCCESS(status) && status != STATUS_END_OF_FILE) break;
    if (rd == 0) {
      status = STATUS_SUCCESS;
      break;
    }
    status = FltWriteFile(inst, dst, &pos, rd, buf, FLTFL_IO_OPERATION_DO_NOT_UPDATE_BYTE_OFFSET,
                          &wr, NULL, NULL);
    if (!NT_SUCCESS(status) || wr != rd) {
      if (NT_SUCCESS(status)) status = STATUS_UNSUCCESSFUL;
      break;
    }
    off += rd;
    if (rd < chunk) {
      status = STATUS_SUCCESS;
      break;
    }
  }
  if (NT_SUCCESS(status)) {
    eof.EndOfFile.QuadPart = (LONGLONG)off;
    (void)FltSetInformationFile(inst, dst, &eof, sizeof(eof), FileEndOfFileInformation);
  }
  ExFreePoolWithTag(buf, LG_POOL_TAG);
  return status;
}

static NTSTATUS LgOpenPathStream(_In_ PFLT_INSTANCE inst, _In_ PUNICODE_STRING parent, ULONG slot,
                                 ACCESS_MASK access, ULONG disposition, PLG_ADS_SLOT slot_out) {
  WCHAR suffix[48];
  UNICODE_STRING full;
  OBJECT_ATTRIBUTES oa;
  IO_STATUS_BLOCK iosb;
  NTSTATUS status;
  USHORT suffix_bytes;
  USHORT need;

  RtlZeroMemory(slot_out, sizeof(*slot_out));
  LgStreamSuffix(slot, suffix, sizeof(suffix));
  {
    size_t suffix_len = 0;
    RtlStringCbLengthW(suffix, sizeof(suffix), &suffix_len);
    suffix_bytes = (USHORT)suffix_len;
  }
  need = parent->Length + suffix_bytes + sizeof(WCHAR);
  full.Buffer = (PWCHAR)LgPagedAlloc(need);
  if (full.Buffer == NULL) return STATUS_INSUFFICIENT_RESOURCES;
  full.MaximumLength = need;
  full.Length = parent->Length;
  RtlCopyMemory(full.Buffer, parent->Buffer, parent->Length);
  RtlCopyMemory((PUCHAR)full.Buffer + parent->Length, suffix, suffix_bytes);
  full.Length = parent->Length + suffix_bytes;
  full.Buffer[full.Length / sizeof(WCHAR)] = 0;

  InitializeObjectAttributes(&oa, &full, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
  LgAdsIoEnter();
  status = FltCreateFile(g_filter, inst, &slot_out->handle, access | SYNCHRONIZE, &oa, &iosb, NULL,
                         FILE_ATTRIBUTE_NORMAL,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, disposition,
                         FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0, 0);
  LgAdsIoLeave();
  ExFreePoolWithTag(full.Buffer, LG_POOL_TAG);
  if (!NT_SUCCESS(status)) {
    slot_out->handle = NULL;
    return status;
  }
  status = LgRefHandle(slot_out->handle, access, &slot_out->file_object);
  if (!NT_SUCCESS(status)) {
    FltClose(slot_out->handle);
    slot_out->handle = NULL;
  }
  return status;
}

static NTSTATUS LgOpenRootStream(_In_ PFLT_INSTANCE inst, HANDLE root, ULONG slot,
                                 ACCESS_MASK access, ULONG disposition, PLG_ADS_SLOT slot_out) {
  WCHAR suffix[48];
  UNICODE_STRING name;
  OBJECT_ATTRIBUTES oa;
  IO_STATUS_BLOCK iosb;
  NTSTATUS status;

  RtlZeroMemory(slot_out, sizeof(*slot_out));
  LgStreamSuffix(slot, suffix, sizeof(suffix));
  RtlInitUnicodeString(&name, suffix);
  InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, root, NULL);
  LgAdsIoEnter();
  status = FltCreateFile(g_filter, inst, &slot_out->handle, access | SYNCHRONIZE, &oa, &iosb, NULL,
                         FILE_ATTRIBUTE_NORMAL,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, disposition,
                         FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0, 0);
  LgAdsIoLeave();
  if (!NT_SUCCESS(status)) {
    slot_out->handle = NULL;
    return status;
  }
  status = LgRefHandle(slot_out->handle, access, &slot_out->file_object);
  if (!NT_SUCCESS(status)) {
    FltClose(slot_out->handle);
    slot_out->handle = NULL;
  }
  return status;
}

static BOOLEAN LgOpenAdsFromPath(_In_ PFLT_INSTANCE inst, _In_ PUNICODE_STRING path,
                                 PLG_OVERWRITE_HOLD hold) {
  ULONG i;
  BOOLEAN any = FALSE;
  if (KeGetCurrentIrql() > PASSIVE_LEVEL) return FALSE;
  RtlZeroMemory(hold, sizeof(*hold));
  for (i = 0; i < LIVEGUARD_ADS_MAX_SLOTS; ++i) {
    if (NT_SUCCESS(LgOpenPathStream(inst, path, i + 1, FILE_READ_DATA | SYNCHRONIZE, FILE_OPEN,
                                    &hold->slots[i]))) {
      any = TRUE;
    }
  }
  return any;
}

static VOID LgWriteHoldsOntoFile(_In_ PFLT_INSTANCE inst, _In_ PFILE_OBJECT dest_fo,
                                 PLG_OVERWRITE_HOLD hold) {
  HANDLE dest_handle = NULL;
  NTSTATUS status;
  ULONG i;
  status = ObOpenObjectByPointer(dest_fo, OBJ_KERNEL_HANDLE, NULL,
                                 FILE_WRITE_DATA | FILE_READ_DATA | FILE_WRITE_ATTRIBUTES |
                                     SYNCHRONIZE,
                                 *IoFileObjectType, KernelMode, &dest_handle);
  if (!NT_SUCCESS(status)) return;
  for (i = 0; i < LIVEGUARD_ADS_MAX_SLOTS; ++i) {
    LG_ADS_SLOT out_slot;
    if (hold->slots[i].file_object == NULL) continue;
    if (!NT_SUCCESS(LgOpenRootStream(inst, dest_handle, i + 1,
                                    FILE_WRITE_DATA | FILE_READ_DATA | SYNCHRONIZE,
                                    FILE_OVERWRITE_IF, &out_slot))) {
      continue;
    }
    (void)LgCopyFo(inst, hold->slots[i].file_object, out_slot.file_object);
    LgCloseSlot(&out_slot);
  }
  ObCloseHandle(dest_handle, KernelMode);
}

static VOID LgCopyAdsFromPathToFile(_In_ PFLT_INSTANCE inst, _In_ PUNICODE_STRING from_path,
                                    _In_ PFILE_OBJECT onto_fo) {
  HANDLE onto_handle = NULL;
  ULONG i;
  NTSTATUS status;
  if (from_path == NULL || onto_fo == NULL) return;
  if (KeGetCurrentIrql() > PASSIVE_LEVEL) return;
  status = ObOpenObjectByPointer(onto_fo, OBJ_KERNEL_HANDLE, NULL,
                                 FILE_WRITE_DATA | FILE_READ_DATA | FILE_WRITE_ATTRIBUTES |
                                     SYNCHRONIZE,
                                 *IoFileObjectType, KernelMode, &onto_handle);
  if (!NT_SUCCESS(status)) return;
  for (i = 0; i < LIVEGUARD_ADS_MAX_SLOTS; ++i) {
    LG_ADS_SLOT src;
    LG_ADS_SLOT dst;
    if (!NT_SUCCESS(LgOpenPathStream(inst, from_path, i + 1, FILE_READ_DATA | SYNCHRONIZE, FILE_OPEN,
                                    &src))) {
      continue;
    }
    if (NT_SUCCESS(LgOpenRootStream(inst, onto_handle, i + 1,
                                    FILE_WRITE_DATA | FILE_READ_DATA | SYNCHRONIZE, FILE_OVERWRITE_IF,
                                    &dst))) {
      (void)LgCopyFo(inst, src.file_object, dst.file_object);
      LgCloseSlot(&dst);
    }
    LgCloseSlot(&src);
  }
  ObCloseHandle(onto_handle, KernelMode);
}

NTSTATUS LgInstanceSetup(_In_ PCFLT_RELATED_OBJECTS flt, _In_ FLT_INSTANCE_SETUP_FLAGS flags,
                         _In_ DEVICE_TYPE type, _In_ FLT_FILESYSTEM_TYPE fs) {
  PLG_INSTANCE inst = NULL;
  NTSTATUS status;
  FILE_FS_VOLUME_INFORMATION vol;
  IO_STATUS_BLOCK iosb;
  UNREFERENCED_PARAMETER(flags);
  if (type != FILE_DEVICE_DISK_FILE_SYSTEM) return STATUS_FLT_DO_NOT_ATTACH;
  if (fs != FLT_FSTYPE_NTFS) return STATUS_FLT_DO_NOT_ATTACH;

  status = FltAllocateContext(g_filter, FLT_INSTANCE_CONTEXT, sizeof(LG_INSTANCE), PagedPool,
                              (PFLT_CONTEXT*)&inst);
  if (!NT_SUCCESS(status)) return STATUS_FLT_DO_NOT_ATTACH;
  RtlZeroMemory(inst, sizeof(*inst));
  RtlZeroMemory(&vol, sizeof(vol));
  RtlZeroMemory(&iosb, sizeof(iosb));
  status = FltQueryVolumeInformation(flt->Instance, &iosb, &vol, sizeof(vol), FileFsVolumeInformation);
  if (NT_SUCCESS(status) || status == STATUS_BUFFER_OVERFLOW) {
    inst->volume_serial = vol.VolumeSerialNumber;
  }
  status = FltSetInstanceContext(flt->Instance, FLT_SET_CONTEXT_KEEP_IF_EXISTS, inst, NULL);
  FltReleaseContext(inst);
  if (!NT_SUCCESS(status) && status != STATUS_FLT_CONTEXT_ALREADY_DEFINED) {
    return STATUS_FLT_DO_NOT_ATTACH;
  }
  return STATUS_SUCCESS;
}

NTSTATUS LgInstanceQueryTeardown(_In_ PCFLT_RELATED_OBJECTS flt,
                                 _In_ FLT_INSTANCE_QUERY_TEARDOWN_FLAGS flags) {
  UNREFERENCED_PARAMETER(flt);
  UNREFERENCED_PARAMETER(flags);
  return STATUS_SUCCESS;
}

VOID LgInstanceTeardownStart(_In_ PCFLT_RELATED_OBJECTS flt, _In_ FLT_INSTANCE_TEARDOWN_FLAGS flags) {
  UNREFERENCED_PARAMETER(flt);
  UNREFERENCED_PARAMETER(flags);
}

VOID LgInstanceTeardownComplete(_In_ PCFLT_RELATED_OBJECTS flt,
                                _In_ FLT_INSTANCE_TEARDOWN_FLAGS flags) {
  UNREFERENCED_PARAMETER(flt);
  UNREFERENCED_PARAMETER(flags);
}

FLT_PREOP_CALLBACK_STATUS LgPreCreate(_Inout_ PFLT_CALLBACK_DATA data,
                                      _In_ PCFLT_RELATED_OBJECTS flt, _Flt_CompletionContext_Outptr_ PVOID* completion) {
  PLG_INSTANCE inst = NULL;
  ULONG options;
  ULONG disposition;
  PFLT_FILE_NAME_INFORMATION ni = NULL;
  LIVEGUARD_FILTER_WATCH watch;
  PLG_OVERWRITE_HOLD hold = NULL;
  *completion = NULL;
  if (InterlockedCompareExchange(&g_ads_io, 0, 0) != 0) {
    return FLT_PREOP_SUCCESS_NO_CALLBACK;
  }
  if (data->Iopb->MajorFunction != IRP_MJ_CREATE) return FLT_PREOP_SUCCESS_NO_CALLBACK;
  options = data->Iopb->Parameters.Create.Options;
  if ((options & FILE_DIRECTORY_FILE) != 0) return FLT_PREOP_SUCCESS_NO_CALLBACK;
  if (!NT_SUCCESS(FltGetInstanceContext(flt->Instance, (PFLT_CONTEXT*)&inst))) {
    return FLT_PREOP_SUCCESS_NO_CALLBACK;
  }
  if (!LgVolumeHasWatches(inst->volume_serial)) {
    FltReleaseContext(inst);
    return FLT_PREOP_SUCCESS_NO_CALLBACK;
  }

  disposition = (options >> 24) & 0xFFu;
  if (disposition != FILE_OVERWRITE && disposition != FILE_OVERWRITE_IF &&
      disposition != FILE_SUPERSEDE) {
    FltReleaseContext(inst);
    return FLT_PREOP_SUCCESS_WITH_CALLBACK;
  }
  if (NT_SUCCESS(FltGetFileNameInformation(data, FLT_FILE_NAME_NORMALIZED | FLT_FILE_NAME_QUERY_DEFAULT,
                                           &ni)) &&
      NT_SUCCESS(FltParseFileNameInformation(ni)) &&
      LgMatchNormalizedName(ni, inst->volume_serial, &watch)) {
    hold = (PLG_OVERWRITE_HOLD)LgPagedAlloc(sizeof(*hold));
    if (hold != NULL) {
      if (!LgOpenAdsFromPath(flt->Instance, &ni->Name, hold)) {
        ExFreePoolWithTag(hold, LG_POOL_TAG);
        hold = NULL;
      }
    }
  }
  if (ni != NULL) FltReleaseFileNameInformation(ni);
  FltReleaseContext(inst);
  *completion = hold;
  return FLT_PREOP_SUCCESS_WITH_CALLBACK;
}

FLT_POSTOP_CALLBACK_STATUS LgPostCreate(_Inout_ PFLT_CALLBACK_DATA data, _In_ PCFLT_RELATED_OBJECTS flt,
                                        _In_opt_ PVOID completion, _In_ FLT_POST_OPERATION_FLAGS flags) {
  PLG_INSTANCE inst = NULL;
  ULONGLONG file_id = 0;
  LIVEGUARD_FILTER_WATCH watch;
  UCHAR disposition;
  BOOLEAN created_or_overwrite;
  PLG_OVERWRITE_HOLD hold = (PLG_OVERWRITE_HOLD)completion;

  if (hold != NULL) {
    if (!FlagOn(flags, FLTFL_POST_OPERATION_DRAINING) && NT_SUCCESS(data->IoStatus.Status)) {
      LgWriteHoldsOntoFile(flt->Instance, flt->FileObject, hold);
    }
    LgCloseHolds(hold);
    ExFreePoolWithTag(hold, LG_POOL_TAG);
  }

  if (FlagOn(flags, FLTFL_POST_OPERATION_DRAINING)) return FLT_POSTOP_FINISHED_PROCESSING;
  if (!NT_SUCCESS(data->IoStatus.Status)) return FLT_POSTOP_FINISHED_PROCESSING;
  if (!NT_SUCCESS(FltGetInstanceContext(flt->Instance, (PFLT_CONTEXT*)&inst))) {
    return FLT_POSTOP_FINISHED_PROCESSING;
  }

  if (NT_SUCCESS(LgQueryFileId(flt, &file_id)) &&
      LgLookupFileId(inst->volume_serial, file_id, &watch)) {
    LgAttachStream(flt, &watch, FALSE);
    FltReleaseContext(inst);
    return FLT_POSTOP_FINISHED_PROCESSING;
  }

  disposition = (UCHAR)(data->Iopb->Parameters.Create.Options >> 24);
  created_or_overwrite =
      (data->IoStatus.Information == FILE_CREATED) || (data->IoStatus.Information == FILE_OVERWRITTEN) ||
      (data->IoStatus.Information == FILE_SUPERSEDED) || disposition == FILE_OVERWRITE ||
      disposition == FILE_OVERWRITE_IF || disposition == FILE_SUPERSEDE;
  if (created_or_overwrite) {
    PFLT_FILE_NAME_INFORMATION ni = NULL;
    NTSTATUS ns = FltGetFileNameInformation(
        data, FLT_FILE_NAME_NORMALIZED | FLT_FILE_NAME_QUERY_DEFAULT, &ni);
    if (NT_SUCCESS(ns) && NT_SUCCESS(FltParseFileNameInformation(ni))) {
      if (LgMatchNormalizedName(ni, inst->volume_serial, &watch)) {
        BOOLEAN overwrite = (data->IoStatus.Information == FILE_OVERWRITTEN) ||
                            (data->IoStatus.Information == FILE_SUPERSEDED) ||
                            disposition == FILE_OVERWRITE || disposition == FILE_OVERWRITE_IF ||
                            disposition == FILE_SUPERSEDE;
        LgAttachStream(flt, &watch, overwrite);
        if (overwrite) LgQueueFromWatch(&watch, LIVEGUARD_FILTER_REASON_OVERWRITE, file_id);
      }
    }
    if (ni != NULL) FltReleaseFileNameInformation(ni);
  }

  FltReleaseContext(inst);
  return FLT_POSTOP_FINISHED_PROCESSING;
}

FLT_PREOP_CALLBACK_STATUS LgPreSetInfo(_Inout_ PFLT_CALLBACK_DATA data, _In_ PCFLT_RELATED_OBJECTS flt,
                                       _Flt_CompletionContext_Outptr_ PVOID* completion) {
  FILE_INFORMATION_CLASS cls;
  PLG_INSTANCE inst = NULL;
  PFLT_FILE_NAME_INFORMATION dest = NULL;
  PLG_RENAME rename_ctx = NULL;
  LIVEGUARD_FILTER_WATCH watch;
  NTSTATUS status;
  PVOID info;
  *completion = NULL;
  cls = data->Iopb->Parameters.SetFileInformation.FileInformationClass;
  // 10 = FileRenameInformation, 65 = FileRenameInformationEx
  if (cls != FileRenameInformation && (ULONG)cls != 65) {
    return FLT_PREOP_SUCCESS_NO_CALLBACK;
  }
  if (!NT_SUCCESS(FltGetInstanceContext(flt->Instance, (PFLT_CONTEXT*)&inst))) {
    return FLT_PREOP_SUCCESS_NO_CALLBACK;
  }
  if (!LgVolumeHasWatches(inst->volume_serial)) {
    FltReleaseContext(inst);
    return FLT_PREOP_SUCCESS_NO_CALLBACK;
  }

  info = data->Iopb->Parameters.SetFileInformation.InfoBuffer;
  {
    PFILE_RENAME_INFORMATION r = (PFILE_RENAME_INFORMATION)info;
    status = FltGetDestinationFileNameInformation(
        flt->Instance, flt->FileObject, r->RootDirectory, r->FileName, r->FileNameLength,
        FLT_FILE_NAME_NORMALIZED | FLT_FILE_NAME_QUERY_DEFAULT, &dest);
  }
  if (!NT_SUCCESS(status) || !NT_SUCCESS(FltParseFileNameInformation(dest)) ||
      !LgMatchNormalizedName(dest, inst->volume_serial, &watch)) {
    if (dest != NULL) FltReleaseFileNameInformation(dest);
    FltReleaseContext(inst);
    return FLT_PREOP_SUCCESS_NO_CALLBACK;
  }

  LgCopyAdsFromPathToFile(flt->Instance, &dest->Name, flt->FileObject);

  rename_ctx = (PLG_RENAME)LgPagedAlloc(sizeof(*rename_ctx));
  if (rename_ctx == NULL) {
    FltReleaseFileNameInformation(dest);
    FltReleaseContext(inst);
    return FLT_PREOP_SUCCESS_NO_CALLBACK;
  }
  RtlZeroMemory(rename_ctx, sizeof(*rename_ctx));
  rename_ctx->matched = TRUE;
  rename_ctx->volume_serial = inst->volume_serial;
  rename_ctx->path_hash = watch.path_hash;
  rename_ctx->file_id = watch.file_id;
  LgCopyName(rename_ctx->name, &rename_ctx->name_chars, dest->FinalComponent.Buffer,
             dest->FinalComponent.Length);
  FltReleaseFileNameInformation(dest);
  FltReleaseContext(inst);
  *completion = rename_ctx;
  return FLT_PREOP_SUCCESS_WITH_CALLBACK;
}

FLT_POSTOP_CALLBACK_STATUS LgPostSetInfo(_Inout_ PFLT_CALLBACK_DATA data, _In_ PCFLT_RELATED_OBJECTS flt,
                                         _In_opt_ PVOID completion, _In_ FLT_POST_OPERATION_FLAGS flags) {
  PLG_RENAME rename_ctx = (PLG_RENAME)completion;
  LIVEGUARD_FILTER_WATCH watch;
  ULONGLONG file_id = 0;
  if (rename_ctx == NULL) return FLT_POSTOP_FINISHED_PROCESSING;
  if (!FlagOn(flags, FLTFL_POST_OPERATION_DRAINING) && NT_SUCCESS(data->IoStatus.Status) &&
      rename_ctx->matched) {
    RtlZeroMemory(&watch, sizeof(watch));
    watch.volume_serial = rename_ctx->volume_serial;
    watch.path_hash = rename_ctx->path_hash;
    watch.file_id = rename_ctx->file_id;
    watch.name_chars = rename_ctx->name_chars;
    RtlCopyMemory(watch.name, rename_ctx->name, sizeof(WCHAR) * (rename_ctx->name_chars + 1));
    (void)LgQueryFileId(flt, &file_id);
    LgAttachStream(flt, &watch, TRUE);
    LgQueueFromWatch(&watch, LIVEGUARD_FILTER_REASON_RENAME, file_id);
  }
  ExFreePoolWithTag(rename_ctx, LG_POOL_TAG);
  return FLT_POSTOP_FINISHED_PROCESSING;
}

static FLT_POSTOP_CALLBACK_STATUS LgNotifyIfDirty(_In_ PCFLT_RELATED_OBJECTS flt, ULONG reason) {
  PLG_STREAM ctx = NULL;
  if (!NT_SUCCESS(FltGetStreamContext(flt->Instance, flt->FileObject, (PFLT_CONTEXT*)&ctx))) {
    return FLT_POSTOP_FINISHED_PROCESSING;
  }
  if (ctx->dirty || FlagOn(flt->FileObject->Flags, FO_FILE_MODIFIED)) {
    ctx->dirty = FALSE;
    LgQueueFromStream(ctx, reason);
  }
  FltReleaseContext(ctx);
  return FLT_POSTOP_FINISHED_PROCESSING;
}

FLT_POSTOP_CALLBACK_STATUS LgPostFlush(_Inout_ PFLT_CALLBACK_DATA data, _In_ PCFLT_RELATED_OBJECTS flt,
                                       _In_opt_ PVOID completion, _In_ FLT_POST_OPERATION_FLAGS flags) {
  UNREFERENCED_PARAMETER(data);
  UNREFERENCED_PARAMETER(completion);
  if (FlagOn(flags, FLTFL_POST_OPERATION_DRAINING)) return FLT_POSTOP_FINISHED_PROCESSING;
  return LgNotifyIfDirty(flt, LIVEGUARD_FILTER_REASON_FLUSH);
}

FLT_POSTOP_CALLBACK_STATUS LgPostCleanup(_Inout_ PFLT_CALLBACK_DATA data, _In_ PCFLT_RELATED_OBJECTS flt,
                                         _In_opt_ PVOID completion, _In_ FLT_POST_OPERATION_FLAGS flags) {
  UNREFERENCED_PARAMETER(data);
  UNREFERENCED_PARAMETER(completion);
  if (FlagOn(flags, FLTFL_POST_OPERATION_DRAINING)) return FLT_POSTOP_FINISHED_PROCESSING;
  return LgNotifyIfDirty(flt, LIVEGUARD_FILTER_REASON_CLEANUP);
}

NTSTATUS LgPortConnect(_In_ PFLT_PORT client, _In_opt_ PVOID server_cookie,
                       _In_reads_bytes_opt_(size) PVOID ctx, _In_ ULONG size,
                       _Flt_ConnectionCookie_Outptr_ PVOID* conn) {
  UNREFERENCED_PARAMETER(server_cookie);
  UNREFERENCED_PARAMETER(ctx);
  UNREFERENCED_PARAMETER(size);
  *conn = NULL;
  ExAcquireFastMutex(&g_port_lock);
  if (g_client_port != NULL) {
    ExReleaseFastMutex(&g_port_lock);
    return STATUS_CONNECTION_COUNT_LIMIT;
  }
  g_client_port = client;
  ExReleaseFastMutex(&g_port_lock);
  return STATUS_SUCCESS;
}

VOID LgPortDisconnect(_In_opt_ PVOID conn) {
  UNREFERENCED_PARAMETER(conn);
  ExAcquireFastMutex(&g_port_lock);
  g_client_port = NULL;
  ExReleaseFastMutex(&g_port_lock);
}

NTSTATUS LgPortMessage(_In_opt_ PVOID conn, _In_reads_bytes_opt_(in_size) PVOID in_buf, _In_ ULONG in_size,
                       _Out_writes_bytes_to_opt_(out_size, *ret) PVOID out_buf, _In_ ULONG out_size,
                       _Out_ PULONG ret) {
  const LIVEGUARD_FILTER_SET_WATCHES* cmd;
  ULONG n;
  UNREFERENCED_PARAMETER(conn);
  UNREFERENCED_PARAMETER(out_buf);
  UNREFERENCED_PARAMETER(out_size);
  *ret = 0;
  if (in_buf == NULL || in_size < sizeof(ULONG) * 2) return STATUS_INVALID_PARAMETER;
  cmd = (const LIVEGUARD_FILTER_SET_WATCHES*)in_buf;
  if (cmd->command != LIVEGUARD_FILTER_CMD_SET_WATCHES) return STATUS_INVALID_PARAMETER;
  n = cmd->count;
  if (n > LIVEGUARD_FILTER_MAX_WATCHES) n = LIVEGUARD_FILTER_MAX_WATCHES;
  if (in_size < (ULONG)(FIELD_OFFSET(LIVEGUARD_FILTER_SET_WATCHES, watches) + n * sizeof(LIVEGUARD_FILTER_WATCH))) {
    return STATUS_INVALID_PARAMETER;
  }
  FltAcquirePushLockExclusive(&g_lock);
  RtlCopyMemory(g_watches, cmd->watches, n * sizeof(LIVEGUARD_FILTER_WATCH));
  g_watch_count = n;
  FltReleasePushLock(&g_lock);
  return STATUS_SUCCESS;
}

NTSTATUS LgUnload(_In_ FLT_FILTER_UNLOAD_FLAGS flags) {
  UNREFERENCED_PARAMETER(flags);
  if (g_server_port != NULL) {
    FltCloseCommunicationPort(g_server_port);
    g_server_port = NULL;
  }
  if (g_filter != NULL) {
    FltUnregisterFilter(g_filter);
    g_filter = NULL;
  }
  FltDeletePushLock(&g_lock);
  return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT driver, _In_ PUNICODE_STRING registry) {
  NTSTATUS status;
  PSECURITY_DESCRIPTOR sd = NULL;
  OBJECT_ATTRIBUTES oa;
  UNICODE_STRING port_name;
  UNREFERENCED_PARAMETER(registry);

  FltInitializePushLock(&g_lock);
  ExInitializeFastMutex(&g_port_lock);

  status = FltRegisterFilter(driver, &g_registration, &g_filter);
  if (!NT_SUCCESS(status)) {
    FltDeletePushLock(&g_lock);
    return status;
  }

  status = FltBuildDefaultSecurityDescriptor(&sd, FLT_PORT_ALL_ACCESS);
  if (!NT_SUCCESS(status)) {
    FltUnregisterFilter(g_filter);
    g_filter = NULL;
    FltDeletePushLock(&g_lock);
    return status;
  }

  RtlInitUnicodeString(&port_name, LIVEGUARD_FILTER_PORT_NAME);
  InitializeObjectAttributes(&oa, &port_name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, sd);
  status = FltCreateCommunicationPort(g_filter, &g_server_port, &oa, NULL, LgPortConnect, LgPortDisconnect,
                                      LgPortMessage, 1);
  FltFreeSecurityDescriptor(sd);
  if (!NT_SUCCESS(status)) {
    FltUnregisterFilter(g_filter);
    g_filter = NULL;
    FltDeletePushLock(&g_lock);
    return status;
  }

  status = FltStartFiltering(g_filter);
  if (!NT_SUCCESS(status)) {
    FltCloseCommunicationPort(g_server_port);
    g_server_port = NULL;
    FltUnregisterFilter(g_filter);
    g_filter = NULL;
    FltDeletePushLock(&g_lock);
  }
  return status;
}
