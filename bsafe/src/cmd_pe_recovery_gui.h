#pragma once

struct Args;

// Recovery (PE) build only: JSON repo summary and disk volume listing for bsafe_recovery_ui (no agent IPC).
int cmd_repo_preview(const Args& args);
int cmd_list_disk_volumes(const Args& args);
