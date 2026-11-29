#pragma once

struct LinuxRecoveryArgs;

// One-line JSON to stdout (same intent as Windows cmd_repo_preview). Exit 2 if repo unreachable.
int CmdRepoPreviewLocal(const LinuxRecoveryArgs& args);
