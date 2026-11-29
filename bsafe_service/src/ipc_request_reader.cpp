// Copyright (C) BSAFE Software
//
// See ipc_request_reader.h for design notes.

#include "ipc_request_reader.h"

namespace bsafe::service {

IpcReadResult ReadIpcRequest(HANDLE pipe,
                             std::size_t max_bytes,
                             ULONGLONG timeout_ms,
                             DWORD slice_ms) {
  IpcReadResult r;
  char buf[4096];
  DWORD readN = 0, avail = 0;
  const ULONGLONG startTick = GetTickCount64();

  for (;;) {
    if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &avail, nullptr)) {
      r.status = IpcReadStatus::kPeekFailed;
      return r;
    }
    if (avail == 0) {
      if (GetTickCount64() - startTick >= timeout_ms) {
        r.status = IpcReadStatus::kTimedOut;
        return r;
      }
      Sleep(slice_ms);
      continue;
    }
    const DWORD chunk = static_cast<DWORD>(avail > sizeof(buf) ? sizeof(buf) : avail);
    if (r.buffer.size() + chunk > max_bytes) {
      r.status = IpcReadStatus::kTooLarge;
      return r;
    }
    if (!ReadFile(pipe, buf, chunk, &readN, nullptr) || readN == 0) {
      r.status = IpcReadStatus::kReadFailed;
      return r;
    }
    r.buffer.append(buf, buf + readN);
    if (r.buffer.size() > max_bytes) {
      r.status = IpcReadStatus::kTooLarge;
      return r;
    }
    if (r.buffer.find("\n\n") != std::string::npos) {
      r.status = IpcReadStatus::kOk;
      return r;
    }
    if (GetTickCount64() - startTick >= timeout_ms) {
      r.status = IpcReadStatus::kTimedOut;
      return r;
    }
  }
}

}  // namespace bsafe::service
