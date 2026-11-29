// Copyright (C) BSAFE Software
//
// IpcServer: named-pipe acceptor loop + per-client worker pool.
//
// Background. The service has two pipe servers: the main duplex IPC pipe
// (\\.\pipe\BSAFE.LocalControl) and the outbound GUI-notify pipe (separate
// SDDL, separate protocol). Historically both were open-coded as free
// functions (`pipe_server_loop`, `notify_pipe_accept_loop`) with their own
// copies of the CreateNamedPipe / ConnectNamedPipe / spawn-worker /
// reap-worker dance plus a global worker vector and mutex.
//
// IpcServer encapsulates the connection lifecycle. The per-client handler
// is supplied by the caller as a callback so the verb dispatch and trust
// checks live where the application state does (service_main.cpp), without
// the server having to know about either.
//
// SEH note. The per-client callback is invoked under a __try/__except
// frame so a buggy verb handler that faults (e.g. AV on a bad pointer
// from a downstream library) does not take the worker thread down silently.
// The __try frame is in a separate function with no C++ destructors, per
// MSVC's C2712 rule.

#pragma once

#include <windows.h>

#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "audit_logger.h"

namespace bsafe::service {

// IpcServer uses the shared audit_logger.h types directly. The historical
// `IpcLogLevel` / `IpcAuditLogger` aliases are kept for one release so old
// call sites compile; they will be removed once the rest of the codebase
// migrates to bsafe::service::log::Logger.
using IpcLogLevel = ::bsafe::service::log::LogLevel;
using IpcAuditLogger = ::bsafe::service::log::Logger;

// Per-client handler. Receives the connected pipe HANDLE and is responsible
// for the read / dispatch / write of the request. Must NOT close the pipe
// (IpcServer disconnects + closes after the handler returns).
using IpcClientHandler = std::function<void(HANDLE pipe)>;

class IpcServer {
 public:
  // `pipe_name`        full \\.\pipe\... path.
  // `sddl`             security descriptor for CreateNamedPipe.
  // `in_buf_size`,
  // `out_buf_size`     pipe buffer hints (Win32 just treats them as
  //                    suggestions on local pipes).
  // `client_handler`   invoked on a worker thread per accepted connection.
  // `audit`            optional; if null, errors are silently dropped.
  // `stop_flag`        non-owning pointer. run() returns when *stop_flag is
  //                    true. Required (must outlive the server).
  IpcServer(std::wstring pipe_name,
            std::wstring sddl,
            std::size_t in_buf_size,
            std::size_t out_buf_size,
            IpcClientHandler client_handler,
            IpcAuditLogger audit,
            std::atomic<bool>* stop_flag);

  ~IpcServer();

  IpcServer(const IpcServer&) = delete;
  IpcServer& operator=(const IpcServer&) = delete;

  // Run the acceptor loop on the calling thread until *stop_flag_ becomes
  // true. Joins outstanding workers before returning.
  void run();

  // Reap finished worker threads. Pass joinAll=true to block until every
  // outstanding worker has exited (used at shutdown).
  void reap_workers(bool joinAll);

  std::size_t active_workers() const {
    std::lock_guard<std::mutex> lock(workers_mtx_);
    return workers_.size();
  }

 private:
  struct Worker {
    std::thread thread;
    std::shared_ptr<std::atomic<bool>> done;
  };

  void log(std::string msg, IpcLogLevel level) const;

  std::wstring pipe_name_;
  std::wstring sddl_;
  std::size_t in_buf_size_;
  std::size_t out_buf_size_;
  IpcClientHandler client_handler_;
  IpcAuditLogger audit_;
  std::atomic<bool>* stop_flag_;

  mutable std::mutex workers_mtx_;
  std::vector<Worker> workers_;
};

}  // namespace bsafe::service
