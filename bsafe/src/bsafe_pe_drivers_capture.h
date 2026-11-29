#pragma once
#include "bsafe_common.h"

// Export driver packages from the live system into <repo>/repo/pe-drivers/ for WinPE (BSAFE-PE-Drivers).
void CapturePeDriversToRepo(const fs::path& repoRoot);
