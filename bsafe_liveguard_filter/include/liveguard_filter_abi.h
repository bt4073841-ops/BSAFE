// Copyright (C) BSAFE Software
//
// Shared ABI between bsafe_liveguard.sys and the user-mode service client.
// Keep this header C and free of CRT. Kernel and user compile it as-is.

#pragma once

#ifdef _KERNEL_MODE
// Driver compilation includes fltKernel.h first; those headers supply the types.
#else
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#define LIVEGUARD_FILTER_NAME L"bsafe_liveguard"
#define LIVEGUARD_FILTER_PORT_NAME L"\\BSAFELiveGuardPort"

#define LIVEGUARD_FILTER_MAX_WATCHES 64
#define LIVEGUARD_FILTER_NAME_CHARS 256

#define LIVEGUARD_ADS_STREAM_NAME L"BSAFE.LiveGuard"
#define LIVEGUARD_ADS_MAX_SLOTS 5

#define LIVEGUARD_FILTER_CMD_SET_WATCHES 1

#define LIVEGUARD_FILTER_EVT_SAVED 1

#define LIVEGUARD_FILTER_REASON_CLEANUP 1
#define LIVEGUARD_FILTER_REASON_FLUSH 2
#define LIVEGUARD_FILTER_REASON_RENAME 3
#define LIVEGUARD_FILTER_REASON_OVERWRITE 4

#if defined(_MSC_VER)
#pragma pack(push, 8)
#endif

typedef struct _LIVEGUARD_FILTER_WATCH {
  ULONG volume_serial;
  ULONG reserved0;
  ULONGLONG file_id;
  ULONGLONG path_hash;
  USHORT name_chars;
  USHORT reserved1;
  WCHAR name[LIVEGUARD_FILTER_NAME_CHARS];
} LIVEGUARD_FILTER_WATCH;

typedef struct _LIVEGUARD_FILTER_SET_WATCHES {
  ULONG command;
  ULONG count;
  LIVEGUARD_FILTER_WATCH watches[LIVEGUARD_FILTER_MAX_WATCHES];
} LIVEGUARD_FILTER_SET_WATCHES;

typedef struct _LIVEGUARD_FILTER_EVENT {
  ULONG event;
  ULONG reason;
  ULONG volume_serial;
  ULONG name_chars;
  ULONGLONG file_id;
  ULONGLONG path_hash;
  WCHAR name[LIVEGUARD_FILTER_NAME_CHARS];
} LIVEGUARD_FILTER_EVENT;

#if defined(_MSC_VER)
#pragma pack(pop)
#endif

// FNV-1a of UTF-16 path, folded to lowercase with '/' -> '\'. Kernel
// FltGetFileNameInformation Name and user-mode QueryDosDevice NT paths
// both hash with this so a watched DOS path matches the on-disk name.
static __inline ULONGLONG LiveGuardHashNtPath(const WCHAR* s, ULONG bytes) {
  ULONGLONG h = 14695981039346656037ULL;
  ULONG i;
  ULONG n = bytes / (ULONG)sizeof(WCHAR);
  if (s == 0) return 0;
  for (i = 0; i < n; ++i) {
    WCHAR c = s[i];
    if (c == 0) break;
    if (c >= L'A' && c <= L'Z') c = (WCHAR)(c + 32);
    if (c == L'/') c = L'\\';
    h ^= (ULONGLONG)(USHORT)c;
    h *= 1099511628211ULL;
  }
  return h;
}
