#pragma once

// Audit W6.4: single source of truth for the IPC verb allowlist that both
// the BSAFE agent (`bsafe_service`) and the BSAFE manager (`bsafe_manager`)
// must agree on. Previously each side maintained its own array, which had
// already drifted (`create_directory` was allowed on the manager but
// rejected by the agent's WebSocket query handler), causing operator
// requests to silently 4xx without an obvious cause.
//
// Both sides now include this header and share the same `kBsafeIpcAllowedVerbs`
// list. Adding or removing a verb is therefore a single-line change. A
// build-time guard in each side's translation unit references
// `BSAFE_IPC_VERBS_HEADER_VERSION` to make accidental local copies stick out
// in code review.

#include <cstddef>
#include <string_view>

namespace BsafeIpcVerbs {

// Bump when adding/removing verbs so callers that pin a version notice.
inline constexpr int kHeaderVersion = 2;

// Allowlisted IPC verbs the manager will forward to agents AND that the
// agent will accept on its WebSocket query channel and (where applicable)
// on its local named pipe. Keep alphabetised within each group so diff
// reviews can spot accidental removals.
inline constexpr std::string_view kAllowedVerbs[] = {
    // Status / read-only health.
    "activity_status",
    "health",
    "manager_status",
    "metrics",
    "scheduler_status",
    "status",

    // Destinations.
    "add_destination",
    "delete_destination",
    "get_destination_credentials_user",
    "list_destinations",
    "set_destination_credentials",

    // Backup path / credentials.
    "get_backup_credentials_user",
    "get_backup_path",
    "set_backup_credentials",
    "set_backup_path",

    // Backup plans.
    "plan_add",
    "plan_delete",
    "plan_list",
    "plan_run",
    "plan_update",

    // Snapshots / browsing.
    "browse_manifest",
    "browse_repo",
    "list_disk_volumes",
    "list_snapshots",
    "recover_repo_preview",
    "repo_has_encryption_marker",
    "repo_status",
    "test_destination",

    // Licensing.
    "license_activate",
    "license_clear",
    "license_refresh",
    "license_status",

    // Email reporting.
    "report_email_clear",
    "report_email_get",
    "report_email_set",
    "report_email_test",

    // Scheduler tuning.
    "scheduler_catchup_get",
    "scheduler_catchup_set",

    // Repo encryption secrets.
    "delete_repo_encrypt_password",
    "has_repo_encrypt_password",
    "set_repo_encrypt_password",

    // Backup runtime control.
    "backup_cancel",
    "backup_pause",
    "backup_resume",
    "cli_cancel",

    // Update flow.
    "update_plan",
    "update_status",

    // Local filesystem helpers (operator-driven).
    "browse_filesystem",
    "create_directory",
    "find_bsafe_bst",
};

inline constexpr std::size_t kAllowedVerbCount =
    sizeof(kAllowedVerbs) / sizeof(kAllowedVerbs[0]);

inline bool IsAllowed(std::string_view verb) {
  for (std::size_t i = 0; i < kAllowedVerbCount; ++i) {
    if (kAllowedVerbs[i] == verb) return true;
  }
  return false;
}

}  // namespace BsafeIpcVerbs
