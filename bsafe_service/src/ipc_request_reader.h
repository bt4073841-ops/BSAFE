// Copyright (C) BSAFE Software
//
// IpcRequestReader: pure helper for reading one BSAFE IPC request from a
// named pipe.
//
// Background. The custom verb=foo\nkey=value\n...\n\n protocol used between
// bsafe_ui and bsafe_service has historically been read in-place inside
// handle_client(), tangled with the trust check and the response write. The
// read logic itself is dependency-free (just Win32 pipe I/O), so it splits
// cleanly into a helper that returns a structured result. Both the original
// caller and a future replacement (e.g. a JSON-RPC reader) can share the
// same timeout / size-limit / framing semantics.

#pragma once

#include <windows.h>

#include <cstddef>
#include <string>

namespace bsafe::service {

enum class IpcReadStatus {
  kOk,                 // \n\n terminator received within budget
  kTooLarge,           // payload exceeded `max_bytes`
  kTimedOut,           // no terminator within `timeout_ms`
  kPeekFailed,         // PeekNamedPipe returned 0 (pipe dropped)
  kReadFailed,         // ReadFile returned 0 mid-stream
};

struct IpcReadResult {
  IpcReadStatus status = IpcReadStatus::kReadFailed;
  std::string buffer;  // bytes received so far (may be partial on error)
};

// Read one request from `pipe`. Blocks up to `timeout_ms` waiting for the
// terminating "\n\n". Rejects payloads larger than `max_bytes` with
// kTooLarge. Polls in `slice_ms` increments so the function can observe
// pipe closures promptly without busy-spinning.
IpcReadResult ReadIpcRequest(HANDLE pipe,
                             std::size_t max_bytes,
                             ULONGLONG timeout_ms,
                             DWORD slice_ms = 25);

}  // namespace bsafe::service
