#pragma once

// Canonical specification: BSAFE_LocalGuiNotify.md (same directory).
// Wire format uses BsafeIpc::serialize / escape rules from ipc_protocol.h.

#include <cstdint>
#include <string>

#include "ipc_protocol.h"

namespace BsafeLocalGuiNotify {

inline constexpr int kProtocolVersion = 1;

// Win32 full pipe path for CreateNamedPipeW / CreateFileW (client read).
inline constexpr wchar_t kPipePathW[] = L"\\\\.\\pipe\\BSAFE.LocalNotify";

// .NET NamedPipeClientStream uses this logical name (no \\.\pipe\ prefix).
inline constexpr const char* kPipeLogicalNameUtf8 = "BSAFE.LocalNotify";

inline constexpr const char* kVerbLicenseState = "license_state";
inline constexpr const char* kVerbManagerEvent = "manager_event";

inline constexpr const char* kFieldVerb = "verb";
inline constexpr const char* kFieldEpoch = "epoch";
inline constexpr const char* kFieldSource = "source";
inline constexpr const char* kFieldDetail = "detail";
inline constexpr const char* kFieldStatus = "status";

inline constexpr const char* kSourceIpcQuery = "ipc_query";
inline constexpr const char* kSourceRemoteCli = "remote_cli";

inline constexpr const char* kStatusCompleted = "completed";
inline constexpr const char* kStatusFailed = "failed";
inline constexpr const char* kStatusCancelled = "cancelled";
inline constexpr const char* kStatusDenied = "denied";

// Detail when remote CLI was blocked before dispatch (no first token).
inline constexpr const char* kDetailPolicyBlocked = "policy_blocked";
inline constexpr const char* kDetailUnknown = "unknown";
inline constexpr const char* kDetailInvalidVerb = "invalid_verb";

inline BsafeIpc::Message make_license_state_message(uint64_t epoch) {
  BsafeIpc::Message m;
  m.verb = kVerbLicenseState;
  m.fields[kFieldEpoch] = std::to_string(epoch);
  return m;
}

inline std::string serialize_license_state_frame(uint64_t epoch) {
  return BsafeIpc::serialize(make_license_state_message(epoch));
}

inline BsafeIpc::Message make_manager_event_message(const std::string& source, const std::string& detail,
                                                    const std::string& status) {
  BsafeIpc::Message m;
  m.verb = kVerbManagerEvent;
  m.fields[kFieldSource] = source;
  m.fields[kFieldDetail] = detail;
  m.fields[kFieldStatus] = status;
  return m;
}

inline std::string serialize_manager_event_frame(const std::string& source, const std::string& detail,
                                                 const std::string& status) {
  return BsafeIpc::serialize(make_manager_event_message(source, detail, status));
}

}  // namespace BsafeLocalGuiNotify
