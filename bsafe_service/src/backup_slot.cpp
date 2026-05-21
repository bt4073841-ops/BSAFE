// Copyright (C) BSAFE Software
//
// See backup_slot.h for design notes.

#include "backup_slot.h"

namespace bsafe::service {

bool BackupSlot::try_reserve(const std::string& owner_label) {
  bool expected = false;
  if (!running_.compare_exchange_strong(expected, true)) {
    return false;
  }
  std::lock_guard<std::mutex> lock(owner_mtx_);
  owner_ = owner_label;
  return true;
}

void BackupSlot::release() {
  {
    std::lock_guard<std::mutex> lock(owner_mtx_);
    owner_.clear();
  }
  // Order matters: clear the owner label BEFORE flipping the running flag.
  // Otherwise a racing caller could see `running_ == false` and try to
  // reserve while the previous owner string is still around, producing a
  // misleading "current_owner()" snapshot for a slot that is actually free.
  running_.store(false);
}

std::string BackupSlot::current_owner() const {
  std::lock_guard<std::mutex> lock(owner_mtx_);
  return owner_;
}

}  // namespace bsafe::service
