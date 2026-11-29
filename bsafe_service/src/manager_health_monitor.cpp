// Copyright (C) BSAFE Software
//
// See manager_health_monitor.h for design notes.

#include "manager_health_monitor.h"

#include <windows.h>

#include <utility>

namespace bsafe::service {

void ManagerHealthMonitor::record_comm_error(std::string msg) {
  if (msg.size() > 480) msg.resize(480);
  std::lock_guard<std::mutex> lock(err_mtx_);
  last_comm_error_ = std::move(msg);
}

std::string ManagerHealthMonitor::last_comm_error() const {
  std::lock_guard<std::mutex> lock(err_mtx_);
  return last_comm_error_;
}

void ManagerHealthMonitor::touch_heartbeat_ok() {
  {
    std::lock_guard<std::mutex> lock(err_mtx_);
    last_comm_error_.clear();
  }
  last_heartbeat_ok_tick_.store(GetTickCount64(), std::memory_order_relaxed);
}

}  // namespace bsafe::service
