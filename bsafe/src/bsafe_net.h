#pragma once
#include "args.h"

void ConnectIfRequested(const Args& args);

// If args.repo is empty, set it from stored BackupPath. If repo is UNC and credentials are stored, connect first.
void ResolveRepoAndConnect(Args& args);
