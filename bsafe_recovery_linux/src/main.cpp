#include "cmd_list_local.h"
#include "parse_args.h"
#include "repo_preview_local.h"
#include "telemetry_min.hpp"

#include <cstdio>
#include <iostream>
#include <stdexcept>
#include <string>

#ifndef BSAFE_VERSION_STR
#define BSAFE_VERSION_STR "0.0.0-dev"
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

    if (a.cmd == "list") {
      if (a.repo.empty()) throw std::runtime_error("list requires --repo <path>");
      return CmdListLocal(a);
    }

    if (a.cmd == "repo-preview") {
      if (a.repo.empty()) throw std::runtime_error("repo-preview requires --repo <path>");
      return CmdRepoPreviewLocal(a);
    }

    PrintLinuxRecoveryHelp();
    return 1;

  } catch (const std::exception& ex) {
    std::cerr << "ERROR: " << ex.what() << "\n";
    if (a.telemetry || ArgvHasTelemetryFlag(argc, argv)) bsafe::telemetry::result_fail(true, ex.what());
    return 2;
  }
}
