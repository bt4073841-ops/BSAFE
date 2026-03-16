#include "cmd_mount.h"

#include "bsafe_catalog.h"
#include "bsafe_common.h"
#include "bsafe_format.h"
#include "bsafe_log.h"
#include "bsafe_machine_output.h"
#include "bsafe_repo.h"
#include "bsafe_net.h"
#include "bsafe_virtual_volume.h"
#include "ntfs_reader.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <conio.h>
#include <fstream>
#include <iostream>
#include <iomanip>
#include <mutex>
#include <objbase.h>
#include <shellapi.h>
#include <sstream>
#include <unordered_map>

// ---------------------------------------------------------------------------
// ProjFS dynamic loading
// ---------------------------------------------------------------------------

// We define the ProjFS types and function pointers ourselves so the binary
// links and runs even on systems where ProjFS is not enabled. All ProjFS
// entry points are resolved at runtime via LoadLibrary/GetProcAddress.

// Minimal type definitions mirroring projectedfslib.h
typedef void* PRJ_NAMESPACE_VIRTUALIZATION_CONTEXT;
typedef void* PRJ_DIR_ENTRY_BUFFER_HANDLE;

typedef struct PRJ_CALLBACK_DATA {
  UINT32 Size;
  UINT32 Flags;
  PRJ_NAMESPACE_VIRTUALIZATION_CONTEXT NamespaceVirtualizationContext;
  INT32 CommandId;
  GUID FileId;
  GUID DataStreamId;
  PCWSTR FilePathName;
  void* VersionInfo; // PRJ_PLACEHOLDER_VERSION_INFO*
  UINT32 TriggeringProcessId;
  PCWSTR TriggeringProcessImageFileName;
  void* InstanceContext;
} PRJ_CALLBACK_DATA;

enum PRJ_NOTIFICATION : INT32 {
  PRJ_NOTIFICATION_FILE_OPENED = 0x00000002,
  PRJ_NOTIFICATION_NEW_FILE_CREATED = 0x00000004,
};

typedef struct PRJ_FILE_BASIC_INFO {
  BOOLEAN IsDirectory;
  INT64 FileSize;
  LARGE_INTEGER CreationTime;
  LARGE_INTEGER LastAccessTime;
  LARGE_INTEGER LastWriteTime;
  LARGE_INTEGER ChangeTime;
  UINT32 FileAttributes;
} PRJ_FILE_BASIC_INFO;

typedef struct PRJ_PLACEHOLDER_VERSION_INFO {
  UINT8 ProviderID[128];
  UINT8 ContentID[128];
} PRJ_PLACEHOLDER_VERSION_INFO;

typedef struct PRJ_PLACEHOLDER_INFO {
  PRJ_FILE_BASIC_INFO FileBasicInfo;
  struct {
    UINT32 EaBufferSize;
    UINT32 OffsetToFirstEa;
  } EaInformation;
  struct {
    UINT32 SecurityBufferSize;
    UINT32 OffsetToSecurityDescriptor;
  } SecurityInformation;
  struct {
    UINT32 StreamsInfoBufferSize;
    UINT32 OffsetToFirstStreamInfo;
  } StreamsInformation;
  PRJ_PLACEHOLDER_VERSION_INFO VersionInfo;
  UINT8 VariableData[1];
} PRJ_PLACEHOLDER_INFO;

enum PRJ_STARTVIRTUALIZING_FLAGS {
  PRJ_FLAG_NONE = 0,
};

typedef struct PRJ_STARTVIRTUALIZING_OPTIONS {
  PRJ_STARTVIRTUALIZING_FLAGS Flags;
  UINT32 PoolThreadCount;
  UINT32 ConcurrentThreadCount;
  void* NotificationMappings;
  UINT32 NotificationMappingsCount;
} PRJ_STARTVIRTUALIZING_OPTIONS;

// Callback signatures
typedef HRESULT(CALLBACK* PRJ_START_DIRECTORY_ENUMERATION_CB)(
  const PRJ_CALLBACK_DATA* callbackData,
  const GUID* enumerationId);

typedef HRESULT(CALLBACK* PRJ_END_DIRECTORY_ENUMERATION_CB)(
  const PRJ_CALLBACK_DATA* callbackData,
  const GUID* enumerationId);

typedef HRESULT(CALLBACK* PRJ_GET_DIRECTORY_ENUMERATION_CB)(
  const PRJ_CALLBACK_DATA* callbackData,
  const GUID* enumerationId,
  PCWSTR searchExpression,
  PRJ_DIR_ENTRY_BUFFER_HANDLE dirEntryBufferHandle);

typedef HRESULT(CALLBACK* PRJ_GET_PLACEHOLDER_INFORMATION_CB)(
  const PRJ_CALLBACK_DATA* callbackData);

typedef HRESULT(CALLBACK* PRJ_GET_FILE_DATA_CB)(
  const PRJ_CALLBACK_DATA* callbackData,
  UINT64 byteOffset,
  UINT32 length);

typedef HRESULT(CALLBACK* PRJ_QUERY_FILE_NAME_CB)(
  const PRJ_CALLBACK_DATA* callbackData);

typedef struct PRJ_CALLBACKS {
  PRJ_START_DIRECTORY_ENUMERATION_CB StartDirectoryEnumerationCallback;
  PRJ_END_DIRECTORY_ENUMERATION_CB EndDirectoryEnumerationCallback;
  PRJ_GET_DIRECTORY_ENUMERATION_CB GetDirectoryEnumerationCallback;
  PRJ_GET_PLACEHOLDER_INFORMATION_CB GetPlaceholderInfoCallback;
  PRJ_GET_FILE_DATA_CB GetFileDataCallback;
  PRJ_QUERY_FILE_NAME_CB QueryFileNameCallback;
  void* NotificationCallback;
  void* CancelCommandCallback;
} PRJ_CALLBACKS;

// Function pointer types
typedef HRESULT(WINAPI* PFN_PrjStartVirtualizing)(
  PCWSTR virtualizationRootPath,
  const PRJ_CALLBACKS* callbacks,
  const void* instanceContext,
  const PRJ_STARTVIRTUALIZING_OPTIONS* options,
  PRJ_NAMESPACE_VIRTUALIZATION_CONTEXT* namespaceVirtualizationContext);

typedef void(WINAPI* PFN_PrjStopVirtualizing)(
  PRJ_NAMESPACE_VIRTUALIZATION_CONTEXT namespaceVirtualizationContext);

typedef HRESULT(WINAPI* PFN_PrjMarkDirectoryAsPlaceholder)(
  PCWSTR rootPathName,
  PCWSTR targetPathName,
  const PRJ_PLACEHOLDER_VERSION_INFO* versionInfo,
  const GUID* virtualizationInstanceID);

typedef HRESULT(WINAPI* PFN_PrjWritePlaceholderInfo)(
  PRJ_NAMESPACE_VIRTUALIZATION_CONTEXT namespaceVirtualizationContext,
  PCWSTR destinationFileName,
  const PRJ_PLACEHOLDER_INFO* placeholderInfo,
  UINT32 length);

typedef HRESULT(WINAPI* PFN_PrjWriteFileData)(
  PRJ_NAMESPACE_VIRTUALIZATION_CONTEXT namespaceVirtualizationContext,
  const GUID* dataStreamId,
  void* buffer,
  UINT64 byteOffset,
  UINT32 length);

typedef void* (WINAPI* PFN_PrjAllocateAlignedBuffer)(
  PRJ_NAMESPACE_VIRTUALIZATION_CONTEXT namespaceVirtualizationContext,
  size_t size);

typedef void(WINAPI* PFN_PrjFreeAlignedBuffer)(void* buffer);

typedef HRESULT(WINAPI* PFN_PrjFillDirEntryBuffer)(
  PCWSTR fileName,
  PRJ_FILE_BASIC_INFO* fileBasicInfo,
  PRJ_DIR_ENTRY_BUFFER_HANDLE dirEntryBufferHandle);

typedef int(WINAPI* PFN_PrjFileNameCompare)(PCWSTR fileName1, PCWSTR fileName2);

typedef BOOLEAN(WINAPI* PFN_PrjFileNameMatch)(PCWSTR fileNameToCheck, PCWSTR pattern);

// Global ProjFS function table
struct ProjFSApi {
  HMODULE lib = nullptr;
  PFN_PrjStartVirtualizing StartVirtualizing = nullptr;
  PFN_PrjStopVirtualizing StopVirtualizing = nullptr;
  PFN_PrjMarkDirectoryAsPlaceholder MarkDirPlaceholder = nullptr;
  PFN_PrjWritePlaceholderInfo WritePlaceholderInfo = nullptr;
  PFN_PrjWriteFileData WriteFileData = nullptr;
  PFN_PrjAllocateAlignedBuffer AllocateAlignedBuffer = nullptr;
  PFN_PrjFreeAlignedBuffer FreeAlignedBuffer = nullptr;
  PFN_PrjFillDirEntryBuffer FillDirEntryBuffer = nullptr;
  PFN_PrjFileNameCompare FileNameCompare = nullptr;
  PFN_PrjFileNameMatch FileNameMatch = nullptr;

  bool loaded() const { return lib != nullptr; }
};

static ProjFSApi g_prj{};

static bool LoadProjFS() {
  if (g_prj.loaded()) return true;
  HMODULE h = LoadLibraryW(L"ProjectedFSLib.dll");
  if (!h) return false;

  auto gpa = [&](const char* name) -> void* {
    return (void*)GetProcAddress(h, name);
  };

  g_prj.lib = h;
  g_prj.StartVirtualizing = (PFN_PrjStartVirtualizing)gpa("PrjStartVirtualizing");
  g_prj.StopVirtualizing = (PFN_PrjStopVirtualizing)gpa("PrjStopVirtualizing");
  g_prj.MarkDirPlaceholder = (PFN_PrjMarkDirectoryAsPlaceholder)gpa("PrjMarkDirectoryAsPlaceholder");
  g_prj.WritePlaceholderInfo = (PFN_PrjWritePlaceholderInfo)gpa("PrjWritePlaceholderInfo");
  g_prj.WriteFileData = (PFN_PrjWriteFileData)gpa("PrjWriteFileData");
  g_prj.AllocateAlignedBuffer = (PFN_PrjAllocateAlignedBuffer)gpa("PrjAllocateAlignedBuffer");
  g_prj.FreeAlignedBuffer = (PFN_PrjFreeAlignedBuffer)gpa("PrjFreeAlignedBuffer");
  g_prj.FillDirEntryBuffer = (PFN_PrjFillDirEntryBuffer)gpa("PrjFillDirEntryBuffer");
  g_prj.FileNameCompare = (PFN_PrjFileNameCompare)gpa("PrjFileNameCompare");
  g_prj.FileNameMatch = (PFN_PrjFileNameMatch)gpa("PrjFileNameMatch");

  if (!g_prj.StartVirtualizing || !g_prj.StopVirtualizing ||
      !g_prj.MarkDirPlaceholder || !g_prj.WritePlaceholderInfo ||
      !g_prj.WriteFileData || !g_prj.AllocateAlignedBuffer ||
      !g_prj.FreeAlignedBuffer || !g_prj.FillDirEntryBuffer ||
      !g_prj.FileNameCompare || !g_prj.FileNameMatch) {
    FreeLibrary(h);
    g_prj = {};
    return false;
  }
  return true;
}

// ---------------------------------------------------------------------------
// Mount context: shared state for ProjFS callbacks
// ---------------------------------------------------------------------------

struct MountContext {
  FileCatalog* cat;
  std::unordered_map<uint64_t, std::wstring>* paths;
  std::unordered_map<uint64_t, std::vector<size_t>>* childrenOf;
  std::unordered_map<uint64_t, size_t>* byMft;
  VirtualVolume* vv;
  Ntfs::Volume* ntfs;

  // Reverse lookup: lowercase path -> index in cat->entries
  std::unordered_map<std::wstring, size_t> pathToEntryIndex;

  // ProjFS virtualization context
  PRJ_NAMESPACE_VIRTUALIZATION_CONTEXT virtCtx = nullptr;

  // Mutex for NTFS reader (not thread-safe internally)
  std::mutex ntfsMtx;
};

// Thread-local state is not needed; ProjFS callbacks get a context pointer.
static MountContext* g_mountCtx = nullptr;

// ---------------------------------------------------------------------------
// Utility helpers
// ---------------------------------------------------------------------------

static std::wstring tolower_w(std::wstring s) {
  for (auto& c : s) c = (wchar_t)towlower(c);
  return s;
}

static std::string format_filetime(uint64_t ft) {
  if (ft == 0) return "-";
  FILETIME f;
  f.dwLowDateTime = (DWORD)(ft & 0xFFFFFFFF);
  f.dwHighDateTime = (DWORD)(ft >> 32);
  SYSTEMTIME st;
  if (!FileTimeToSystemTime(&f, &st)) return "-";
  char buf[32];
  sprintf_s(buf, "%04d-%02d-%02d %02d:%02d:%02d",
            st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
  return buf;
}

static std::string format_size(uint64_t bytes) {
  if (bytes < 1024) return std::to_string(bytes) + " B";
  if (bytes < 1024 * 1024) return std::to_string(bytes / 1024) + " KB";
  if (bytes < 1024ull * 1024 * 1024) {
    char buf[32];
    sprintf_s(buf, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    return buf;
  }
  char buf[32];
  sprintf_s(buf, "%.2f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
  return buf;
}

static std::wstring manifest_stem(const fs::path& manifestPath) {
  return manifestPath.stem().wstring();
}

static LARGE_INTEGER ftToLI(uint64_t ft) {
  LARGE_INTEGER li;
  li.QuadPart = (LONGLONG)ft;
  return li;
}

// Find a catalog entry by its relative path (case-insensitive).
// relPath is relative to the volume root, no leading backslash (ProjFS convention).
static const CatalogEntry* find_entry_by_relpath(MountContext* ctx, const std::wstring& relPath) {
  if (!ctx || !ctx->cat) return nullptr;
  std::wstring key = tolower_w(relPath);
  // Normalize slashes
  for (auto& c : key) if (c == L'/') c = L'\\';
  auto it = ctx->pathToEntryIndex.find(key);
  if (it != ctx->pathToEntryIndex.end()) return &ctx->cat->entries[it->second];
  return nullptr;
}

// Find the MFT record for a directory by relative path.
static uint64_t find_dir_mft_by_relpath(MountContext* ctx, const std::wstring& relPath) {
  if (!relPath.empty()) {
    const CatalogEntry* e = find_entry_by_relpath(ctx, relPath);
    if (e && e->isDirectory) return e->mftRecord;
    return 0;
  }
  return 5; // root
}

// Get sorted children of a directory (sorted by PrjFileNameCompare for ProjFS).
static std::vector<size_t> get_sorted_children(MountContext* ctx, uint64_t dirMft) {
  std::vector<size_t> result;
  auto it = ctx->childrenOf->find(dirMft);
  if (it == ctx->childrenOf->end()) return result;
  result = it->second;
  std::sort(result.begin(), result.end(), [&](size_t a, size_t b) {
    const auto& ea = ctx->cat->entries[a];
    const auto& eb = ctx->cat->entries[b];
    return g_prj.FileNameCompare(ea.name.c_str(), eb.name.c_str()) < 0;
  });
  return result;
}

// ---------------------------------------------------------------------------
// ProjFS enumeration session
// ---------------------------------------------------------------------------

struct EnumSession {
  uint64_t dirMft = 0;
  std::vector<size_t> sortedChildren;
  size_t nextIndex = 0;
};

static std::mutex g_enumMtx;

// Key enumeration sessions by a hash of the GUID.
static uint64_t guid_to_key(const GUID& g) {
  const uint64_t* p = reinterpret_cast<const uint64_t*>(&g);
  return p[0] ^ (p[1] * 0x9e3779b97f4a7c15ULL);
}

static std::unordered_map<uint64_t, EnumSession*> g_enumById;

// ---------------------------------------------------------------------------
// ProjFS callbacks
// ---------------------------------------------------------------------------

static HRESULT CALLBACK cb_start_enum(
    const PRJ_CALLBACK_DATA* cbd,
    const GUID* enumId) {
  MountContext* ctx = (MountContext*)cbd->InstanceContext;
  if (!ctx) return E_FAIL;

  uint64_t dirMft = find_dir_mft_by_relpath(ctx, cbd->FilePathName ? cbd->FilePathName : L"");
  if (dirMft == 0) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);

  auto* session = new EnumSession();
  session->dirMft = dirMft;
  session->sortedChildren = get_sorted_children(ctx, dirMft);
  session->nextIndex = 0;

  uint64_t key = guid_to_key(*enumId);
  {
    std::lock_guard<std::mutex> lk(g_enumMtx);
    // If there's a stale session with the same key, delete it
    auto it = g_enumById.find(key);
    if (it != g_enumById.end()) { delete it->second; it->second = session; }
    else g_enumById[key] = session;
  }
  return S_OK;
}

static HRESULT CALLBACK cb_end_enum(
    const PRJ_CALLBACK_DATA* /*cbd*/,
    const GUID* enumId) {
  uint64_t key = guid_to_key(*enumId);
  std::lock_guard<std::mutex> lk(g_enumMtx);
  auto it = g_enumById.find(key);
  if (it != g_enumById.end()) {
    delete it->second;
    g_enumById.erase(it);
  }
  return S_OK;
}

static HRESULT CALLBACK cb_get_enum(
    const PRJ_CALLBACK_DATA* cbd,
    const GUID* enumId,
    PCWSTR searchExpression,
    PRJ_DIR_ENTRY_BUFFER_HANDLE dirEntryBuffer) {
  MountContext* ctx = (MountContext*)cbd->InstanceContext;
  if (!ctx) return E_FAIL;

  uint64_t key = guid_to_key(*enumId);
  EnumSession* session = nullptr;
  {
    std::lock_guard<std::mutex> lk(g_enumMtx);
    auto it = g_enumById.find(key);
    if (it != g_enumById.end()) session = it->second;
  }
  if (!session) return E_FAIL;

  // If ProjFS is restarting the enumeration (Flags & 1 == PRJ_CB_DATA_FLAG_ENUM_RESTART_SCAN)
  if (cbd->Flags & 1) {
    session->nextIndex = 0;
  }

  bool addedAny = false;
  while (session->nextIndex < session->sortedChildren.size()) {
    size_t idx = session->sortedChildren[session->nextIndex];
    const CatalogEntry& e = ctx->cat->entries[idx];

    // Filter by search expression if provided
    if (searchExpression && searchExpression[0] != L'\0' &&
        !g_prj.FileNameMatch(e.name.c_str(), searchExpression)) {
      session->nextIndex++;
      continue;
    }

    PRJ_FILE_BASIC_INFO info{};
    info.IsDirectory = e.isDirectory ? TRUE : FALSE;
    info.FileSize = (INT64)e.fileSize;
    LARGE_INTEGER modTime = ftToLI(e.modifiedTime);
    info.CreationTime = modTime;
    info.LastAccessTime = modTime;
    info.LastWriteTime = modTime;
    info.ChangeTime = modTime;
    info.FileAttributes = e.isDirectory ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE;

    HRESULT hr = g_prj.FillDirEntryBuffer(e.name.c_str(), &info, dirEntryBuffer);
    if (hr == HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER)) {
      // Buffer full; ProjFS will call us again
      if (addedAny) return S_OK;
      return hr; // single entry too large (shouldn't happen)
    }
    if (FAILED(hr)) return hr;

    addedAny = true;
    session->nextIndex++;
  }

  return S_OK;
}

static HRESULT CALLBACK cb_get_placeholder(
    const PRJ_CALLBACK_DATA* cbd) {
  MountContext* ctx = (MountContext*)cbd->InstanceContext;
  if (!ctx || !cbd->FilePathName) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);

  const CatalogEntry* e = find_entry_by_relpath(ctx, cbd->FilePathName);
  if (!e) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);

  PRJ_PLACEHOLDER_INFO phInfo{};
  memset(&phInfo, 0, sizeof(phInfo));
  phInfo.FileBasicInfo.IsDirectory = e->isDirectory ? TRUE : FALSE;
  phInfo.FileBasicInfo.FileSize = (INT64)e->fileSize;
  LARGE_INTEGER modTime = ftToLI(e->modifiedTime);
  phInfo.FileBasicInfo.CreationTime = modTime;
  phInfo.FileBasicInfo.LastAccessTime = modTime;
  phInfo.FileBasicInfo.LastWriteTime = modTime;
  phInfo.FileBasicInfo.ChangeTime = modTime;
  phInfo.FileBasicInfo.FileAttributes = e->isDirectory ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE;

  return g_prj.WritePlaceholderInfo(ctx->virtCtx, cbd->FilePathName, &phInfo,
    (UINT32)sizeof(PRJ_PLACEHOLDER_INFO));
}

static HRESULT CALLBACK cb_get_file_data(
    const PRJ_CALLBACK_DATA* cbd,
    UINT64 byteOffset,
    UINT32 length) {
  MountContext* ctx = (MountContext*)cbd->InstanceContext;
  if (!ctx || !cbd->FilePathName) return E_FAIL;

  // Allocate aligned buffer for ProjFS
  void* buf = g_prj.AllocateAlignedBuffer(ctx->virtCtx, length);
  if (!buf) return E_OUTOFMEMORY;
  memset(buf, 0, length);

  HRESULT result = S_OK;
  try {
    // Build NTFS path from ProjFS relative path (add leading backslash)
    std::wstring ntfsPath = L"\\" + std::wstring(cbd->FilePathName);

    uint64_t totalSize = 0;
    uint64_t bytesRead = 0;

    {
      std::lock_guard<std::mutex> lk(ctx->ntfsMtx);
      if (ctx->ntfs) {
        bytesRead = ctx->ntfs->ReadFileRange(ntfsPath, byteOffset, (uint8_t*)buf, length, totalSize);
      }
    }

    // Clamp length to not exceed file size
    uint32_t writeLen = length;
    if (byteOffset + writeLen > totalSize && totalSize > 0) {
      writeLen = (uint32_t)(totalSize - byteOffset);
    }
    if (writeLen == 0) writeLen = length; // fallback

    result = g_prj.WriteFileData(ctx->virtCtx, &cbd->DataStreamId, buf, byteOffset, writeLen);
  } catch (const std::exception& ex) {
    Log::Warn("mount", std::string("ProjFS file read failed: ") + ex.what());
    // Return zeros (buffer already zeroed)
    result = g_prj.WriteFileData(ctx->virtCtx, &cbd->DataStreamId, buf, byteOffset, length);
  }

  g_prj.FreeAlignedBuffer(buf);
  return result;
}

static HRESULT CALLBACK cb_query_filename(
    const PRJ_CALLBACK_DATA* cbd) {
  MountContext* ctx = (MountContext*)cbd->InstanceContext;
  if (!ctx || !cbd->FilePathName) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);

  // Check if this path exists in our catalog
  const CatalogEntry* e = find_entry_by_relpath(ctx, cbd->FilePathName);
  if (!e) {
    // Also check if it's the root
    std::wstring rp = cbd->FilePathName;
    if (rp.empty()) return S_OK;
    return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
  }
  return S_OK;
}

// ERROR_REPARSE_POINT_ENCOUNTERED - PrjMarkDirectoryAsPlaceholder fails when the
// target directory (or a parent) has a reparse point (e.g. OneDrive, cloud sync).
#ifndef ERROR_REPARSE_POINT_ENCOUNTERED
#define ERROR_REPARSE_POINT_ENCOUNTERED 0x112b
#endif

// Returns a path suitable for ProjFS virtualization root. Avoids %TEMP% when it
// may be under a reparse point (OneDrive, cloud sync). Uses ProgramData as
// primary since it is rarely a reparse target.
static fs::path get_projfs_safe_mount_base() {
  wchar_t programData[MAX_PATH] = {};
  if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_COMMON_APPDATA, nullptr, 0, programData))) {
    return fs::path(programData) / L"BSAFE" / L"mount";
  }
  wchar_t tmpBuf[MAX_PATH + 1] = {};
  GetTempPathW(MAX_PATH, tmpBuf);
  return fs::path(tmpBuf) / L"bsafe_mount";
}

static fs::path get_mounts_info_dir() {
  wchar_t programData[MAX_PATH] = {};
  if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_COMMON_APPDATA, nullptr, 0, programData))) {
    return fs::path(programData) / L"BSAFE" / L"mounts";
  }
  return fs::path();
}

static std::wstring get_unmount_event_name(DWORD pid) {
  wchar_t buf[64] = {};
  swprintf_s(buf, L"BSAFE_Mount_%u", pid);
  return buf;
}

// ---------------------------------------------------------------------------
// ProjFS mount: set up virtualization root, map drive letter, wait
// ---------------------------------------------------------------------------

// True if we expect a desktop (Explorer); false on Server Core or headless.
static bool desktop_available() {
  wchar_t buf[64] = {};
  DWORD size = (DWORD)sizeof(buf);
  if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",
                   L"InstallationType", RRF_RT_REG_SZ, nullptr, buf, &size) != ERROR_SUCCESS)
    return true;  // assume desktop if we can't read (e.g. client SKU)
  std::wstring val(buf);
  for (auto& c : val) if (c >= L'A' && c <= L'Z') c += (L'a' - L'A');
  if (val.find(L"server core") != std::wstring::npos) return false;
  return true;
}

static char find_free_drive() {
  DWORD mask = GetLogicalDrives();
  for (char c = 'Z'; c >= 'D'; --c) {
    int bit = c - 'A';
    if (!(mask & (1u << bit))) return c;
  }
  return 0;
}

static bool map_drive_letter(char letter, const std::wstring& targetDir) {
  wchar_t drive[3] = { (wchar_t)letter, L':', 0 };
  std::wstring target = L"\\??\\" + targetDir;
  return DefineDosDeviceW(DDD_RAW_TARGET_PATH | DDD_NO_BROADCAST_SYSTEM, drive, target.c_str()) != 0;
}

static void unmap_drive_letter(char letter, const std::wstring& targetDir) {
  wchar_t drive[3] = { (wchar_t)letter, L':', 0 };
  std::wstring target = L"\\??\\" + targetDir;
  DefineDosDeviceW(DDD_REMOVE_DEFINITION | DDD_RAW_TARGET_PATH | DDD_EXACT_MATCH_ON_REMOVE, drive, target.c_str());
}

// subst does not require elevation; use as fallback when DefineDosDeviceW fails
static bool map_drive_letter_subst(char letter, const std::wstring& targetDir) {
  wchar_t sysDir[MAX_PATH] = {};
  if (GetSystemDirectoryW(sysDir, MAX_PATH) == 0) return false;
  std::wstring substExe = std::wstring(sysDir) + L"\\subst.exe";
  std::wstring cmd = substExe + L" " + (wchar_t)letter + L": \"" + targetDir + L"\"";
  std::vector<wchar_t> buf(cmd.begin(), cmd.end());
  buf.push_back(L'\0');
  STARTUPINFOW si = { sizeof(si) };
  PROCESS_INFORMATION pi = {};
  if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
    return false;
  CloseHandle(pi.hThread);
  DWORD exitCode = 0;
  WaitForSingleObject(pi.hProcess, 5000);
  GetExitCodeProcess(pi.hProcess, &exitCode);
  CloseHandle(pi.hProcess);
  return (exitCode == 0);
}

static void unmap_drive_letter_subst(char letter) {
  wchar_t sysDir[MAX_PATH] = {};
  if (GetSystemDirectoryW(sysDir, MAX_PATH) == 0) return;
  std::wstring cmd = std::wstring(sysDir) + L"\\subst.exe " + (wchar_t)letter + L": /d";
  std::vector<wchar_t> buf(cmd.begin(), cmd.end());
  buf.push_back(L'\0');
  STARTUPINFOW si = { sizeof(si) };
  PROCESS_INFORMATION pi = {};
  if (CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
    WaitForSingleObject(pi.hProcess, 3000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
  }
}

static int run_projfs_mount(const Args& args,
                            const fs::path& repoRoot,
                            const fs::path& manifestPath,
                            FileCatalog& cat,
                            std::unordered_map<uint64_t, std::wstring>& paths,
                            std::unordered_map<uint64_t, std::vector<size_t>>& childrenOf,
                            std::unordered_map<uint64_t, size_t>& byMft,
                            VirtualVolume& vv,
                            Ntfs::Volume* ntfs) {
  (void)repoRoot;
  // Determine mount path. ProjFS requires a path without reparse points (0x8007112b).
  // %TEMP% is often under OneDrive/sync; prefer ProgramData which is rarely a reparse target.
  fs::path mountDir;
  if (!args.mountPath.empty()) {
    mountDir = fs::path(args.mountPath);
  } else {
    mountDir = get_projfs_safe_mount_base();
  }

  // Ensure mount directory exists and is empty
  if (fs::exists(mountDir)) {
    std::error_code ec;
    for (auto& entry : fs::directory_iterator(mountDir, ec)) {
      fs::remove_all(entry.path(), ec);
    }
  }
  ensure_dir(mountDir);

  std::wstring mountDirStr = mountDir.wstring();

  // Build reverse lookup: lowercase relative path -> entry index
  MountContext ctx{};
  ctx.cat = &cat;
  ctx.paths = &paths;
  ctx.childrenOf = &childrenOf;
  ctx.byMft = &byMft;
  ctx.vv = &vv;
  ctx.ntfs = ntfs;

  for (auto& [mft, fullPath] : paths) {
    auto it = byMft.find(mft);
    if (it == byMft.end()) continue;
    // fullPath is like "\Users\Admin\file.txt" - strip leading backslash for ProjFS relative path
    std::wstring relPath = fullPath;
    if (!relPath.empty() && relPath[0] == L'\\') relPath = relPath.substr(1);
    ctx.pathToEntryIndex[tolower_w(relPath)] = it->second;
  }

  g_mountCtx = &ctx;

  // Generate a GUID for this virtualization instance
  GUID instanceId{};
  HRESULT hrGuid = CoCreateGuid(&instanceId);
  if (FAILED(hrGuid)) {
    std::cerr << "ERROR: CoCreateGuid failed: 0x" << std::hex << hrGuid << std::dec << "\n";
    return 2;
  }

  // Mark directory as virtualization root. If the path has a reparse point (e.g. OneDrive),
  // try the alternate location when user did not specify --mount-path.
  HRESULT hr = g_prj.MarkDirPlaceholder(mountDirStr.c_str(), nullptr, nullptr, &instanceId);
  if (FAILED(hr) && args.mountPath.empty() &&
      (hr & 0xFFFF) == ERROR_REPARSE_POINT_ENCOUNTERED) {
    fs::path altMount = (mountDir == get_projfs_safe_mount_base())
      ? ([]() { wchar_t tmp[MAX_PATH] = {}; GetTempPathW(MAX_PATH, tmp); return fs::path(tmp) / L"bsafe_mount"; }())
      : get_projfs_safe_mount_base();
    if (altMount != mountDir) {
      if (fs::exists(altMount)) {
        std::error_code ec;
        for (auto& entry : fs::directory_iterator(altMount, ec))
          fs::remove_all(entry.path(), ec);
      }
      ensure_dir(altMount);
      mountDirStr = altMount.wstring();
      mountDir = altMount;
      hr = g_prj.MarkDirPlaceholder(mountDirStr.c_str(), nullptr, nullptr, &instanceId);
    }
  }
  if (FAILED(hr)) {
    std::cerr << "ERROR: PrjMarkDirectoryAsPlaceholder failed: 0x" << std::hex << hr << std::dec << "\n";
    if ((hr & 0xFFFF) == ERROR_REPARSE_POINT_ENCOUNTERED) {
      std::cerr << "  The mount path has a reparse point (e.g. OneDrive, cloud sync).\n"
                << "  Use --mount-path to specify a different directory, e.g. C:\\BSAFE_mount\n";
    }
    return 2;
  }

  // Set up callbacks
  PRJ_CALLBACKS callbacks{};
  callbacks.StartDirectoryEnumerationCallback = cb_start_enum;
  callbacks.EndDirectoryEnumerationCallback = cb_end_enum;
  callbacks.GetDirectoryEnumerationCallback = cb_get_enum;
  callbacks.GetPlaceholderInfoCallback = cb_get_placeholder;
  callbacks.GetFileDataCallback = cb_get_file_data;
  callbacks.QueryFileNameCallback = cb_query_filename;

  PRJ_STARTVIRTUALIZING_OPTIONS options{};
  options.Flags = PRJ_FLAG_NONE;
  options.PoolThreadCount = 4;
  options.ConcurrentThreadCount = 4;

  hr = g_prj.StartVirtualizing(mountDirStr.c_str(), &callbacks, &ctx, &options, &ctx.virtCtx);
  if (FAILED(hr)) {
    std::cerr << "ERROR: PrjStartVirtualizing failed: 0x" << std::hex << hr << std::dec << "\n";
    return 2;
  }

  // Map drive letter
  char driveLetter = 0;
  bool driveMapped = false;
  if (!args.driveLetter.empty()) {
    driveLetter = (char)toupper(args.driveLetter[0]);
    if (driveLetter < 'A' || driveLetter > 'Z') {
      std::cerr << "ERROR: Invalid drive letter: " << args.driveLetter << "\n";
      g_prj.StopVirtualizing(ctx.virtCtx);
      return 2;
    }
  } else {
    driveLetter = find_free_drive();
  }

  bool usedSubst = false;
  if (driveLetter != 0) {
    driveMapped = map_drive_letter_subst(driveLetter, mountDirStr);
    if (driveMapped) {
      usedSubst = true;
    } else {
      char fallback = find_free_drive();
      if (fallback != 0) {
        driveMapped = map_drive_letter_subst(fallback, mountDirStr);
        if (driveMapped) {
          usedSubst = true;
          driveLetter = fallback;
        }
      }
    }
    if (!driveMapped) {
      driveMapped = map_drive_letter(driveLetter, mountDirStr);
      if (!driveMapped) {
        char fallback = find_free_drive();
        if (fallback != 0) {
          driveMapped = map_drive_letter(fallback, mountDirStr);
          if (driveMapped) {
            Log::Warn("mount", "Drive " + std::string(1, driveLetter) + ": in use; using " + std::string(1, fallback) + ": instead");
            driveLetter = fallback;
          }
        }
      }
      if (!driveMapped) {
        std::string msg = "Could not map drive letter. Mount continues at path only.";
        Log::Warn("mount", msg);
        if (args.noConsole) std::cerr << "WARN: " << msg << "\n" << std::flush;
        driveLetter = 0;
      }
    }
  }

  // Print mount info (skip when --no-console for GUI/background use)
  if (!args.noConsole) {
    ManifestMeta meta = ReadManifestMeta(manifestPath);
    std::cout << "\n  BSAFE Backup Mount (ProjFS)\n"
              << "  Manifest: " << narrow(manifestPath.filename().wstring()) << "\n"
              << "  Volume:   " << meta.volume << "\n"
              << "  Date:     " << meta.ts << "\n"
              << "  Catalog:  " << cat.entries.size() << " files/directories\n\n";

    if (driveMapped) {
      std::cout << "  Drive:    " << driveLetter << ":\\\n";
      std::cout << "  Path:     " << narrow(mountDirStr) << "\n\n";
    } else {
      std::cout << "  Path:     " << narrow(mountDirStr) << "\n\n";
    }
  }

  HANDLE hUnmountEvent = nullptr;
  fs::path mountInfoPath;
  if (args.noConsole && driveLetter != 0) {
    DWORD pid = GetCurrentProcessId();
    std::wstring eventName = get_unmount_event_name(pid);
    hUnmountEvent = CreateEventW(nullptr, TRUE, FALSE, eventName.c_str());
    if (hUnmountEvent && hUnmountEvent != INVALID_HANDLE_VALUE) {
      fs::path mountsDir = get_mounts_info_dir();
      if (!mountsDir.empty()) {
        ensure_dir(mountsDir);
        mountInfoPath = mountsDir / (std::to_string(pid) + ".txt");
        std::ofstream of(mountInfoPath);
        if (of) {
          of << pid << "," << driveLetter << "," << narrow(eventName) << "\n";
        }
      }
    }
  }

  if (!args.noConsole) {
    if (desktop_available()) {
      std::wstring openPath = driveMapped ? (std::wstring(1, (wchar_t)driveLetter) + L":\\") : mountDirStr;
      HINSTANCE hi = ShellExecuteW(nullptr, L"explore", openPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
      if (hi > (HINSTANCE)32)
        std::cout << "  File Explorer opened. Press Ctrl+C or type 'quit' to unmount.\n\n" << std::flush;
      else
        std::cout << "  cd to the drive or path above to browse. Press Ctrl+C or type 'quit' to unmount.\n\n" << std::flush;
    } else {
      if (driveMapped)
        std::cout << "  cd " << driveLetter << ":\\ to browse. Press Ctrl+C or type 'quit' to unmount.\n\n" << std::flush;
      else
        std::cout << "  cd \"" << narrow(mountDirStr) << "\" to browse. Press Ctrl+C or type 'quit' to unmount.\n\n" << std::flush;
    }
  }

  // Wait for unmount: either keyboard (console) or named event (--no-console)
  if (args.noConsole && hUnmountEvent && hUnmountEvent != INVALID_HANDLE_VALUE) {
    while (!g_cancel.load()) {
      DWORD r = WaitForSingleObject(hUnmountEvent, 500);
      if (r == WAIT_OBJECT_0) break;
    }
  } else {
    while (!g_cancel.load()) {
      if (_kbhit()) {
        std::string line;
        if (std::getline(std::cin, line)) {
          for (auto& c : line) c = (char)tolower((unsigned char)c);
          if (line == "quit" || line == "exit" || line == "q" || line == "unmount") break;
        }
      }
      Sleep(200);
    }
  }

  // Cleanup
  if (!args.noConsole) std::cout << "\n  Unmounting..." << std::flush;

  if (hUnmountEvent && hUnmountEvent != INVALID_HANDLE_VALUE) {
    CloseHandle(hUnmountEvent);
    hUnmountEvent = nullptr;
  }
  if (!mountInfoPath.empty() && fs::exists(mountInfoPath)) {
    std::error_code ec;
    fs::remove(mountInfoPath, ec);
  }

  if (driveMapped && driveLetter != 0) {
    if (usedSubst)
      unmap_drive_letter_subst(driveLetter);
    else
      unmap_drive_letter(driveLetter, mountDirStr);
  }

  g_prj.StopVirtualizing(ctx.virtCtx);
  ctx.virtCtx = nullptr;

  // Clean up enumeration sessions
  {
    std::lock_guard<std::mutex> lk(g_enumMtx);
    for (auto& [k, v] : g_enumById) delete v;
    g_enumById.clear();
  }

  // Try to remove mount directory contents
  std::error_code ec;
  fs::remove_all(mountDir, ec);

  g_mountCtx = nullptr;
  if (!args.noConsole) std::cout << " done.\n";
  return 0;
}

// ---------------------------------------------------------------------------
// Interactive shell (fallback / --browse mode)
// ---------------------------------------------------------------------------

static void print_entry_line(const CatalogEntry& e) {
  std::cout << std::left
            << std::setw(12) << (e.isDirectory ? "<DIR>" : format_size(e.fileSize))
            << std::setw(22) << format_filetime(e.modifiedTime)
            << narrow(e.name) << "\n";
}

static void print_help() {
  std::cout << "\nCommands:\n"
            << "  ls                 List current directory\n"
            << "  cd <dir>           Change directory (cd .. to go up)\n"
            << "  find <pattern>     Search for files by name (case-insensitive)\n"
            << "  get <file> <out>   Extract file to local path\n"
            << "  info <file>        Show file details (size, extents, MFT record)\n"
            << "  pwd                Print current path\n"
            << "  tree               Show directory tree (first 2 levels)\n"
            << "  help               Show this help\n"
            << "  quit               Exit\n\n";
}

static int run_interactive_shell(const Args& args,
                                 const fs::path& repoRoot,
                                 const fs::path& manifestPath,
                                 FileCatalog& cat,
                                 bool haveCatalog,
                                 std::unordered_map<uint64_t, std::wstring>& paths,
                                 std::unordered_map<uint64_t, std::vector<size_t>>& childrenOf,
                                 std::unordered_map<uint64_t, size_t>& byMft,
                                 VirtualVolume& vv,
                                 Ntfs::Volume* ntfs) {
  (void)repoRoot;
  (void)vv;
  if (!args.telemetryOutput) {
    ManifestMeta meta = ReadManifestMeta(manifestPath);
    std::cout << "\n  BSAFE Backup Browser\n"
              << "  Manifest: " << narrow(manifestPath.filename().wstring()) << "\n"
              << "  Volume:   " << meta.volume << "\n"
              << "  Date:     " << meta.ts << "\n";
    if (haveCatalog) {
      std::cout << "  Catalog:  " << cat.entries.size() << " files/directories\n";
    } else {
      std::cout << "  Catalog:  not available (file extraction still works via 'get')\n";
    }
    print_help();
  }

  uint64_t cwd = 5;
  std::string prompt_path = "\\";

  while (true) {
    if (g_cancel.load()) break;
    std::cout << narrow(L"BSAFE:" + widen(prompt_path)) << "> " << std::flush;

    std::string line;
    if (!std::getline(std::cin, line)) break;
    if (line.empty()) continue;

    std::istringstream iss(line);
    std::string cmd;
    iss >> cmd;
    for (auto& c : cmd) c = (char)tolower((unsigned char)c);

    if (cmd == "quit" || cmd == "exit" || cmd == "q") break;

    if (cmd == "help" || cmd == "?") { print_help(); continue; }

    if (cmd == "pwd") {
      auto pit = paths.find(cwd);
      std::cout << "  " << (pit != paths.end() ? narrow(pit->second) : "\\") << "\n";
      continue;
    }

    if (cmd == "ls" || cmd == "dir") {
      if (!haveCatalog) {
        std::cout << "  No catalog available. Use 'get <ntfs_path> <output>' for direct extraction.\n";
        continue;
      }
      auto it = childrenOf.find(cwd);
      if (it == childrenOf.end() || it->second.empty()) {
        std::cout << "  (empty directory)\n";
        continue;
      }

      std::vector<size_t> sorted = it->second;
      std::sort(sorted.begin(), sorted.end(), [&](size_t a, size_t b) {
        const auto& ea = cat.entries[a];
        const auto& eb = cat.entries[b];
        if (ea.isDirectory != eb.isDirectory) return ea.isDirectory > eb.isDirectory;
        return tolower_w(ea.name) < tolower_w(eb.name);
      });

      std::cout << "\n"
                << std::left << std::setw(12) << "Size"
                << std::setw(22) << "Modified"
                << "Name\n"
                << std::string(11, '-') << " " << std::string(21, '-') << " " << std::string(40, '-') << "\n";

      uint64_t totalSize = 0;
      uint32_t fileCount = 0, dirCount = 0;
      for (size_t idx : sorted) {
        const auto& e = cat.entries[idx];
        print_entry_line(e);
        if (e.isDirectory) ++dirCount;
        else { ++fileCount; totalSize += e.fileSize; }
      }
      std::cout << "\n  " << dirCount << " dir(s), " << fileCount << " file(s), "
                << format_size(totalSize) << " total\n";
      continue;
    }

    if (cmd == "cd") {
      if (!haveCatalog) { std::cout << "  No catalog available.\n"; continue; }
      std::string rest;
      std::getline(iss >> std::ws, rest);
      if (rest.empty()) { cwd = 5; prompt_path = "\\"; continue; }
      if (rest == "..") {
        auto mit = byMft.find(cwd);
        if (mit != byMft.end()) {
          cwd = cat.entries[mit->second].parentRecord;
          auto pit = paths.find(cwd);
          prompt_path = (pit != paths.end()) ? narrow(pit->second) : "\\";
        }
        continue;
      }
      if (rest == "\\" || rest == "/") { cwd = 5; prompt_path = "\\"; continue; }

      std::wstring wName = widen(rest);
      bool found = false;
      auto cit = childrenOf.find(cwd);
      if (cit != childrenOf.end()) {
        for (size_t idx : cit->second) {
          if (tolower_w(cat.entries[idx].name) == tolower_w(wName) && cat.entries[idx].isDirectory) {
            cwd = cat.entries[idx].mftRecord;
            auto pit = paths.find(cwd);
            prompt_path = (pit != paths.end()) ? narrow(pit->second) : "\\";
            found = true;
            break;
          }
        }
      }
      if (!found) std::cout << "  Not found or not a directory: " << rest << "\n";
      continue;
    }

    if (cmd == "find" || cmd == "search") {
      if (!haveCatalog) { std::cout << "  No catalog available.\n"; continue; }
      std::string pattern;
      std::getline(iss >> std::ws, pattern);
      if (pattern.empty()) { std::cout << "  Usage: find <pattern>\n"; continue; }
      std::wstring wp = tolower_w(widen(pattern));
      uint32_t count = 0;
      const uint32_t maxResults = 200;

      std::cout << "\n"
                << std::left << std::setw(12) << "Size"
                << std::setw(22) << "Modified"
                << "Path\n"
                << std::string(11, '-') << " " << std::string(21, '-') << " " << std::string(60, '-') << "\n";

      for (size_t i = 0; i < cat.entries.size() && count < maxResults; ++i) {
        const auto& e = cat.entries[i];
        std::wstring ln = tolower_w(e.name);
        if (ln.find(wp) != std::wstring::npos) {
          auto pit = paths.find(e.mftRecord);
          std::wstring fp = (pit != paths.end()) ? pit->second : e.name;
          std::cout << std::left
                    << std::setw(12) << (e.isDirectory ? "<DIR>" : format_size(e.fileSize))
                    << std::setw(22) << format_filetime(e.modifiedTime)
                    << narrow(fp) << "\n";
          ++count;
        }
      }
      if (count == 0) std::cout << "  No matches.\n";
      else if (count >= maxResults) std::cout << "  ... (showing first " << maxResults << " results)\n";
      std::cout << "\n  " << count << " result(s)\n";
      continue;
    }

    if (cmd == "get" || cmd == "extract") {
      std::string ntfsPath, outPath;
      iss >> std::ws;
      if (iss.peek() == '"') {
        iss.get();
        std::getline(iss, ntfsPath, '"');
        iss >> std::ws;
      } else {
        iss >> ntfsPath;
      }
      if (iss.peek() == '"') {
        iss.get();
        std::getline(iss, outPath, '"');
      } else {
        iss >> outPath;
      }

      if (ntfsPath.empty() || outPath.empty()) {
        std::cout << "  Usage: get <ntfs_path> <local_output_path>\n"
                  << "  Example: get \\Users\\Admin\\report.pdf C:\\Recovery\\report.pdf\n";
        continue;
      }

      if (ntfsPath[0] != '\\' && ntfsPath[0] != '/') {
        if (prompt_path == "\\")
          ntfsPath = "\\" + ntfsPath;
        else
          ntfsPath = prompt_path + "\\" + ntfsPath;
      }

      if (!ntfs) {
        std::cout << "  NTFS reader not available. Cannot extract files.\n";
        continue;
      }

      try {
        std::wcout << L"  Extracting: " << widen(ntfsPath) << L"\n";
        ntfs->ExtractFileByPath(widen(ntfsPath), fs::path(outPath));
        std::cout << "  Saved to: " << outPath << "\n";
      } catch (const std::exception& ex) {
        std::cout << "  Extract failed: " << ex.what() << "\n";
      }
      continue;
    }

    if (cmd == "info") {
      if (!haveCatalog) { std::cout << "  No catalog available.\n"; continue; }
      std::string name;
      std::getline(iss >> std::ws, name);
      if (name.empty()) { std::cout << "  Usage: info <filename>\n"; continue; }
      std::wstring wName = widen(name);
      const CatalogEntry* found = nullptr;
      auto cit = childrenOf.find(cwd);
      if (cit != childrenOf.end()) {
        for (size_t idx : cit->second) {
          if (tolower_w(cat.entries[idx].name) == tolower_w(wName)) {
            found = &cat.entries[idx];
            break;
          }
        }
      }
      if (!found) {
        for (const auto& e : cat.entries) {
          if (tolower_w(e.name) == tolower_w(wName)) { found = &e; break; }
        }
      }
      if (!found) { std::cout << "  Not found: " << name << "\n"; continue; }
      auto pit = paths.find(found->mftRecord);
      std::cout << "  Name:     " << narrow(found->name) << "\n"
                << "  Path:     " << (pit != paths.end() ? narrow(pit->second) : "?") << "\n"
                << "  Size:     " << format_size(found->fileSize) << " (" << found->fileSize << " bytes)\n"
                << "  Type:     " << (found->isDirectory ? "Directory" : "File") << "\n"
                << "  Modified: " << format_filetime(found->modifiedTime) << "\n"
                << "  MFT#:     " << found->mftRecord << "\n"
                << "  Parent#:  " << found->parentRecord << "\n"
                << "  Extents:  " << found->extents.size() << "\n";
      for (size_t i = 0; i < found->extents.size(); ++i) {
        std::cout << "    [" << i << "] offset=" << found->extents[i].first
                  << " length=" << found->extents[i].second
                  << " (" << format_size(found->extents[i].second) << ")\n";
      }
      continue;
    }

    if (cmd == "tree") {
      if (!haveCatalog) { std::cout << "  No catalog available.\n"; continue; }
      auto cit = childrenOf.find(cwd);
      if (cit == childrenOf.end()) { std::cout << "  (empty)\n"; continue; }
      std::vector<size_t> dirs;
      for (size_t idx : cit->second) {
        if (cat.entries[idx].isDirectory) dirs.push_back(idx);
      }
      std::sort(dirs.begin(), dirs.end(), [&](size_t a, size_t b) {
        return tolower_w(cat.entries[a].name) < tolower_w(cat.entries[b].name);
      });
      for (size_t idx : dirs) {
        const auto& e = cat.entries[idx];
        std::cout << "  " << narrow(e.name) << "/\n";
        auto sub = childrenOf.find(e.mftRecord);
        if (sub != childrenOf.end()) {
          uint32_t shown = 0;
          for (size_t si : sub->second) {
            if (shown >= 10) {
              std::cout << "    ... and " << (sub->second.size() - shown) << " more\n";
              break;
            }
            const auto& se = cat.entries[si];
            std::cout << "    " << (se.isDirectory ? "[DIR] " : "      ") << narrow(se.name) << "\n";
            ++shown;
          }
        }
      }
      continue;
    }

    std::cout << "  Unknown command: " << cmd << ". Type 'help' for commands.\n";
  }

  if (!args.telemetryOutput) std::cout << "Bye.\n";
  return 0;
}

// ---------------------------------------------------------------------------
// cmd_mount: entry point
// ---------------------------------------------------------------------------

static int do_unmount(const std::string& driveSpec) {
  std::string drive = driveSpec;
  while (!drive.empty() && (drive.back() == '\\' || drive.back() == ':' || drive.back() == '/'))
    drive.pop_back();
  if (drive.empty()) {
    std::cerr << "ERROR: --unmount requires a drive letter (e.g. Z or Z:)\n";
    return 2;
  }
  char letter = (char)toupper((unsigned char)drive[0]);
  if (drive.size() > 1 || letter < 'A' || letter > 'Z') {
    std::cerr << "ERROR: --unmount requires a single drive letter (e.g. Z)\n";
    return 2;
  }
  fs::path mountsDir = get_mounts_info_dir();
  if (mountsDir.empty() || !fs::exists(mountsDir)) {
    std::cerr << "No BSAFE mounts found.\n";
    return 0;
  }
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator(mountsDir, ec)) {
    if (ec || !entry.is_regular_file() || entry.path().extension() != ".txt") continue;
    std::ifstream f(entry.path());
    if (!f) continue;
    std::string line;
    if (!std::getline(f, line)) continue;
    size_t c1 = line.find(',');
    size_t c2 = line.find(',', c1 + 1);
    if (c1 == std::string::npos || c2 == std::string::npos) continue;
    std::string pidStr = line.substr(0, c1);
    std::string driveStr = line.substr(c1 + 1, c2 - c1 - 1);
    if (driveStr.size() != 1 || (char)toupper((unsigned char)driveStr[0]) != letter) continue;
    DWORD pid = (DWORD)std::strtoul(pidStr.c_str(), nullptr, 10);
    if (pid == 0) continue;
    std::wstring eventName = get_unmount_event_name(pid);
    HANDLE h = OpenEventW(EVENT_MODIFY_STATE, FALSE, eventName.c_str());
    if (h && h != INVALID_HANDLE_VALUE) {
      SetEvent(h);
      CloseHandle(h);
      fs::remove(entry.path(), ec);
      std::cout << "Unmount signal sent for " << driveStr << ":\\\n";
      return 0;
    }
  }
  std::cerr << "No BSAFE mount found for drive " << letter << ":\\\n";
  return 1;
}

int cmd_mount(const Args& args) {
  try {
    if (!args.unmountDrive.empty()) {
      return do_unmount(args.unmountDrive);
    }
    ConnectIfRequested(args);
    InstallConsoleCancelHandler();

    if (args.repo.empty()) throw std::runtime_error(kRepoRequiredMsg);

    fs::path repoRoot(args.repo);
    fs::path manifestPath = ResolveManifestPath(repoRoot, args.manifestPath, args.at, args.useLatest);
    std::wstring stem = manifest_stem(manifestPath);

    // Decrypt if needed.
    DecryptionKeyGuard keyGuard;
    const uint8_t* decKey = LoadDecryptionKeyIfNeeded(repoRoot, args.passwordSource, keyGuard)
                              ? keyGuard.key.data() : nullptr;

    // Load catalog for fast browsing.
    FileCatalog cat;
    bool haveCatalog = LoadCatalogFromRepo(repoRoot, stem, cat);

    // Resolve paths.
    std::unordered_map<uint64_t, std::wstring> paths;
    if (haveCatalog) ResolveCatalogPaths(cat, paths);

    // Build parent -> children index for fast directory listing.
    std::unordered_map<uint64_t, std::vector<size_t>> childrenOf;
    if (haveCatalog) {
      for (size_t i = 0; i < cat.entries.size(); ++i)
        childrenOf[cat.entries[i].parentRecord].push_back(i);
    }

    // Build mft -> entry index.
    std::unordered_map<uint64_t, size_t> byMft;
    if (haveCatalog) {
      for (size_t i = 0; i < cat.entries.size(); ++i)
        byMft[cat.entries[i].mftRecord] = i;
    }

    // Open VirtualVolume for file extraction (reads directly from packs).
    VirtualVolume::Options vvOpt{};
    vvOpt.bestEffort = args.bestEffort;
    vvOpt.cacheChunks = 128;
    vvOpt.decryptionKey = decKey;
    VirtualVolume vv(repoRoot, manifestPath, vvOpt);

    // NTFS reader on top of virtual volume for file extraction.
    std::unique_ptr<Ntfs::Volume> ntfs;
    try {
      ntfs = std::make_unique<Ntfs::Volume>(vv);
    } catch (const std::exception& ex) {
      Log::Warn("mount", std::string("NTFS reader init failed (file extraction may not work): ") + ex.what());
    }

    // Decide mode: ProjFS mount or interactive shell
    bool useProjFS = false;
    if (!args.browseInteractive && haveCatalog && ntfs) {
      if (LoadProjFS()) {
        useProjFS = true;
      } else {
        std::cout << "  NOTE: ProjFS not available. Falling back to interactive command shell.\n"
                  << "  TIP:  Enable ProjFS for Explorer drive mounting:\n"
                  << "        Enable-WindowsOptionalFeature -Online -FeatureName Client-ProjFS -NoRestart\n\n";
      }
    }

    if (useProjFS) {
      return run_projfs_mount(args, repoRoot, manifestPath, cat, paths, childrenOf, byMft, vv, ntfs.get());
    } else {
      return run_interactive_shell(args, repoRoot, manifestPath, cat, haveCatalog, paths, childrenOf, byMft, vv, ntfs.get());
    }

  } catch (const std::exception& ex) {
    Log::Error("mount", ex.what());
    if (args.telemetryOutput) Machine::result_fail(true, ex.what());
    else std::cerr << "ERROR: " << ex.what() << "\n" << std::flush;
    return 2;
  }
}
