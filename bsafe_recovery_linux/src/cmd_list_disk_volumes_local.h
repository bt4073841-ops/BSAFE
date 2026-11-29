#pragma once

struct LinuxRecoveryArgs;

// WinPE parity: tab-separated VOL lines for volumes inside a .bdm under repo/disks/.
int CmdListDiskVolumesLocal(const LinuxRecoveryArgs& args);
