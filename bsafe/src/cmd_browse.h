#pragma once
#include "args.h"

// bsafe browse --repo <path> --latest|--manifest <path>|--at <prefix>
//   [--search <pattern>]  : find files matching pattern
//   [--ls <path>]         : list directory contents
// Loads the .bscat file catalog and displays file/folder listings.
int cmd_browse(const Args& args);
