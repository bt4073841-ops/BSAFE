#pragma once
#include "args.h"
#include "bsafe_catalog.h"
#include "bsafe_virtual_volume.h"
#include <filesystem>
#include <unordered_map>

namespace Ntfs { class Volume; }

// bsafe mount --repo <path> --latest|--manifest <path>|--at <prefix>
//   [--password S] [--best-effort] [--no-console]
//
// Runs the interactive command-line browser (ls, cd, find, get, etc.).
// Use the Repo browser in the GUI or "bsafe browse --list-dir" for GUI-style browsing without a drive mount.
int cmd_mount(const Args& args);
