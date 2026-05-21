// Copyright (C) BSAFE Software
//
// See ipc_server.h for design notes.

#include "ipc_server.h"

#include <sddl.h>

#include <utility>

namespace bsafe::service {

namespace {

// SEH wrapper. Must live in a function that does not own any C++ objects
// with destructors so __try/__except is allowed (MSVC C2712). The callback
// pointer is passed by raw pointer (not std::function&) so this function
// can be SEH-safe; it is dereferenced before __try.
DWORD invoke_handler_seh(const IpcClientHandler* handler, HANDLE pipe) {
  DWORD code = 0;
  __try {
    (*handler)(pipe);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    code = GetExceptionCode();
  }
  return code;
}

}  // namespace

IpcServer::IpcServer(std::wstring pipe_name,
                     std::wstring sddl,
                     std::size_t in_buf_size,
                     std::size_t out_buf_size,
                     IpcClientHandler client_handler,
                     IpcAuditLogger audit,
                     std::atomic<bool>* stop_flag)
    : pipe_name_(std::move(pipe_name)),
      sddl_(std::move(sddl)),
      in_buf_size_(in_buf_size),
      out_buf_size_(out_buf_size),
      client_handler_(std::move(client_handler)),
      audit_(std::move(audit)),
      stop_flag_(stop_flag) {}

IpcServer::~IpcServer() {
  // Caller is expected to flip *stop_flag_ before destroying; reap_workers
  // here is the safety net for "destroyed while a worker was finishing."
  reap_workers(/*joinAll=*/true);
}

void IpcServer::log(std::string msg, IpcLogLevel level) const {
  if (audit_) audit_(std::move(msg), level);
}

void IpcServer::reap_workers(bool joinAll) {
  // Move joinable threads out from under the lock so we never hold workers_mtx_
  // while blocking on join(). Otherwise a worker that grabs the mutex during
  // its own completion path (none today, but a future change might) would
  // deadlock with this reap path.
  std::vector<std::thread> toJoin;
  {
    std::lock_guard<std::mutex> lock(workers_mtx_);
    auto it = workers_.begin();
    while (it != workers_.end()) {
      const bool finished = it->done && it->done->load();
      if (joinAll || finished) {
        if (it->thread.joinable()) toJoin.push_back(std::move(it->thread));
        it = workers_.erase(it);
      } else {
        ++it;
      }
    }
  }
  for (auto& t : toJoin) {
    if (t.joinable()) t.join();
  }
}

void IpcServer::run() {
  while (!stop_flag_->load()) {
    reap_workers(false);

    PSECURITY_DESCRIPTOR sd = nullptr;
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = FALSE;
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
            sddl_.c_str(), SDDL_REVISION_1, &sd, nullptr)) {
      sa.lpSecurityDescriptor = sd;
    }

    HANDLE pipe = CreateNamedPipeW(
        pipe_name_.c_str(),
        PIPE_ACCESS_DUPLEX,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
        PIPE_UNLIMITED_INSTANCES,
        static_cast<DWORD>(in_buf_size_),
        static_cast<DWORD>(out_buf_size_),
        0,
        sa.lpSecurityDescriptor ? &sa : nullptr);
    if (sd) LocalFree(sd);

    if (pipe == INVALID_HANDLE_VALUE) {
      log("ipc: CreateNamedPipe failed err=" + std::to_string(GetLastError()),
          log::kWarn);
      Sleep(250);
      continue;
    }

    BOOL connected = ConnectNamedPipe(pipe, nullptr)
                         ? TRUE
                         : (GetLastError() == ERROR_PIPE_CONNECTED);
    if (!connected || stop_flag_->load()) {
      DisconnectNamedPipe(pipe);
      CloseHandle(pipe);
      if (stop_flag_->load()) break;
      continue;
    }

    auto done = std::make_shared<std::atomic<bool>>(false);
    // Capture handler by pointer so the SEH wrapper inside the worker can
    // dispatch through &client_handler_ without holding a std::function on
    // its stack frame.
    const IpcClientHandler* handler_ptr = &client_handler_;
    auto auditLambda = audit_;  // copy for cross-thread use
    std::thread worker([pipe, done, handler_ptr, auditLambda]() {
      DWORD sehCode = invoke_handler_seh(handler_ptr, pipe);
      if (sehCode != 0 && auditLambda) {
        auditLambda(std::string("ipc: client handler SEH exception: 0x") +
                        std::to_string(sehCode),
                    log::kError);
      }
      DisconnectNamedPipe(pipe);
      CloseHandle(pipe);
      done->store(true);
    });

    {
      std::lock_guard<std::mutex> lock(workers_mtx_);
      workers_.push_back(Worker{std::move(worker), done});
    }
  }
  reap_workers(/*joinAll=*/true);
}

}  // namespace bsafe::service
