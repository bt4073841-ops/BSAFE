#pragma once

#include "bsafe_common.h"

#include <string>

// Build a single JSON line for manifest: {"machine_info":{...}}.
// Captures: CPU cores, arch (x64/x86/ARM), machine names, network adapters (description + MAC),
// and a list of disks/partitions/volumes for disaster recovery.
// Returns empty string on failure (caller can skip writing the line).
std::string BuildMachineInfoJsonLine();
