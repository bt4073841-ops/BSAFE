// Copyright (C) BSAFE Software
//
// WsHandleGate: thread-safe registry for the "currently-live" WinHTTP
// WebSocket handle so the service shutdown path can interrupt the agent
// communication thread cleanly.
//
// Background. The agent comm thread sits in WinHttpWebSocketReceive most of
// the time. When the service is asked to stop we need to wake it up so it
// observes g_stopping and returns; the documented way to do that with
// WinHTTP is to call WinHttpWebSocketClose on the same handle from another
// thread. The agent thread itself owns the lifetime of the handle (creates
// it, closes it), so the shutdown path needs read-only access guarded by
// a mutex.
//
// Previously this was a free-standing `HINTERNET g_wsHandle` plus
// `std::mutex g_wsHandleMtx` and four open-coded lock+nullcheck sequences
// scattered across `ws_agent_loop` (publish + clear) and the two service /
// console shutdown paths (graceful close). The class collapses those into
// a publish/clear pair plus a single `request_close` for outside threads,
// and includes an RAII publisher so the agent thread can't accidentally
// leave the handle published past its own lifetime.

#pragma once

#include <winhttp.h>

#include <mutex>

namespace bsafe::service {

class WsHandleGate {
 public:
  WsHandleGate() = default;
  WsHandleGate(const WsHandleGate&) = delete;
  WsHandleGate& operator=(const WsHandleGate&) = delete;

  // Publish a live handle. Called by the agent comm thread immediately
  // after WinHttpWebSocketCompleteUpgrade returns successfully.
  void publish(HINTERNET hWs) {
    std::lock_guard<std::mutex> lock(mtx_);
    handle_ = hWs;
  }

  // Clear the published handle. Called by the agent comm thread immediately
  // before it closes the handle itself.
  void clear() {
    std::lock_guard<std::mutex> lock(mtx_);
    handle_ = nullptr;
  }

  // Ask WinHTTP to close the live WS handle so any in-progress
  // WinHttpWebSocketReceive on it returns. Safe to call from any thread;
  // a no-op if no handle is currently published.
  void request_close(USHORT close_status = WINHTTP_WEB_SOCKET_ABORTED_CLOSE_STATUS) {
    std::lock_guard<std::mutex> lock(mtx_);
    if (handle_) {
      WinHttpWebSocketClose(handle_, close_status, nullptr, 0);
    }
  }

 private:
  std::mutex mtx_;
  HINTERNET handle_ = nullptr;
};

// RAII publisher. Owns nothing about the handle itself (the agent thread
// still creates and closes it), just makes sure the gate is cleared on
// scope exit so an early return from ws_agent_loop cannot leave a stale
// pointer visible to the shutdown path.
class WsHandlePublication {
 public:
  WsHandlePublication(WsHandleGate& gate, HINTERNET hWs) : gate_(&gate) {
    gate_->publish(hWs);
  }
  ~WsHandlePublication() { if (gate_) gate_->clear(); }

  WsHandlePublication(const WsHandlePublication&) = delete;
  WsHandlePublication& operator=(const WsHandlePublication&) = delete;

  // Move so the publication can be transferred (e.g. into a helper struct
  // that owns the connection lifetime).
  WsHandlePublication(WsHandlePublication&& o) noexcept : gate_(o.gate_) {
    o.gate_ = nullptr;
  }
  WsHandlePublication& operator=(WsHandlePublication&& o) noexcept {
    if (this != &o) {
      if (gate_) gate_->clear();
      gate_ = o.gate_;
      o.gate_ = nullptr;
    }
    return *this;
  }

 private:
  WsHandleGate* gate_;
};

}  // namespace bsafe::service
