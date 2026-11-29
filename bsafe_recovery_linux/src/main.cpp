#include "cmd_browse_local.h"
#include "cmd_get_local.h"
#include "cmd_list_disk_volumes_local.h"
#include "cmd_list_local.h"
#include "cmd_restore_local.h"
#include "cmd_verify_local.h"
#include "parse_args.h"
#include "repo_preview_local.h"
#include "telemetry_min.hpp"

#include <cstdio>
#include <iostream>
#include <stdexcept>
#include <string>

#ifndef BSAFE_VERSION_STR
#define BSAFE_VERSION_STR "0.1.0.0"
#endif

static int cmd_version(const LinuxRecoveryArgs& args) {
  if (args.telemetry) {
    // PROTO already emitted in main when --telemetry is set.
    bsafe::telemetry::line(true, "VERSION", BSAFE_VERSION_STR);
    bsafe::telemetry::result_ok(true);
  } else {
    std::cout << "BSAFE recovery (Linux) " << BSAFE_VERSION_STR << "\n";
  }
  return 0;
}

int main(int argc, char** argv) {
  std::cout.setf(std::ios::unitbuf);
  std::cerr.setf(std::ios::unitbuf);

  LinuxRecoveryArgs a;
  try {
    a = ParseLinuxArgs(argc, argv);

    if (a.telemetry) {
      bsafe::telemetry::line(true, "PROTO", "2");
      std::setvbuf(stdout, nullptr, _IONBF, 0);
    }

    if (a.help || a.cmd == "help") {
      PrintLinuxRecoveryHelp();
      return 0;
    }

    if (a.cmd == "version") return cmd_version(a);

    if (a.cmd == "list") return CmdListLocal(a);

    if (a.cmd == "list-disk-volumes") return CmdListDiskVolumesLocal(a);

    if (a.cmd == "repo-preview") return CmdRepoPreviewLocal(a);

    if (a.cmd == "browse") return CmdBrowseLocal(a);

    if (a.cmd == "get") return CmdGetLocal(a);

    if (a.cmd == "restore") return CmdRestoreLocal(a);

    if (a.cmd == "verify") return CmdVerifyLocal(a);

    PrintLinuxRecoveryHelp();
    return 1;

  } catch (const std::exception& ex) {
    std::cerr << "ERROR: " << ex.what() << "\n";
    if (a.telemetry || ArgvHasTelemetryFlag(argc, argv)) bsafe::telemetry::result_fail(true, ex.what());
    return 2;
  }
}
