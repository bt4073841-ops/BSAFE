#pragma once
#include "args.h"

// bsafe mount --repo <path> --latest|--manifest <path>|--at <prefix>
//   [--drive Z] [--mount-path C:\bsafe_mount] [--browse]
//   [--password S] [--best-effort]
//
// Default: mounts backup as a drive letter via ProjFS (browse in File Explorer).
// --browse: interactive command-line shell (no ProjFS required).
// Falls back to --browse automatically if ProjFS is not enabled.
int cmd_mount(const Args& args);
