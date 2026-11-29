// Copyright (C) BSAFE Software
//
// User-mode client for the LiveGuard minifilter. Resolves DOS paths to the
// NT path hash / file id the driver matches, and receives save events.

#pragma once

#include "liveguard_filter_abi.h"

#include <string>
#include <vector>

namespace bsafe::service {

bool LiveGuardDosPathToNt(const std::wstring& dos, std::wstring& nt);
bool LiveGuardResolveFilterWatch(const std::wstring& dos_path, LIVEGUARD_FILTER_WATCH& out);

bool LiveGuardFilterConnect();
void LiveGuardFilterDisconnect();
bool LiveGuardFilterConnected();
bool LiveGuardFilterPushWatches(const std::vector<std::wstring>& dos_paths);
bool LiveGuardFilterWaitEvent(LIVEGUARD_FILTER_EVENT& evt);
bool LiveGuardFilterLookupPath(ULONGLONG path_hash, std::wstring& dos_path);

}  // namespace bsafe::service
