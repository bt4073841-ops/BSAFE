#include "cmd_show_machine_info.h"

#include "bsafe_common.h"
#include "bsafe_format.h"
#include "bsafe_log.h"
#include "bsafe_machine_output.h"
#include "bsafe_net.h"
#include "bsafe_repo.h"
#include "cmd_escrow_helpers.h"

#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

static std::string read_machine_info_line(const fs::path& manifestPath) {
  std::ifstream f(manifestPath, std::ios::binary);
  if (!f) throw std::runtime_error("Failed to open manifest: " + narrow(manifestPath.wstring()));
  std::string line;
  while (std::getline(f, line)) {
    if (line.find("\"machine_info\"") != std::string::npos)
      return line;
  }
  return "";
}

static void pretty_print_json(const std::string& line, std::ostream& out) {
  int indent = 0;
  const int step = 2;
  bool inString = false;
  char stringChar = 0;
  bool escape = false;
  for (size_t i = 0; i < line.size(); ++i) {
    char c = line[i];
    if (escape) {
      out << c;
      escape = false;
      continue;
    }
    if (inString) {
      out << c;
      if (c == '\\') escape = true;
      else if (c == stringChar) inString = false;
      continue;
    }
    if (c == '"' || c == '\'') {
      inString = true;
      stringChar = c;
      out << c;
      continue;
    }
    if (c == '{' || c == '[') {
      out << c;
      indent += step;
      out << '\n';
      for (int j = 0; j < indent; ++j) out << ' ';
      continue;
    }
    if (c == '}' || c == ']') {
      indent -= step;
      if (indent < 0) indent = 0;
      out << '\n';
      for (int j = 0; j < indent; ++j) out << ' ';
      out << c;
      continue;
    }
    if (c == ',') {
      out << c << '\n';
      for (int j = 0; j < indent; ++j) out << ' ';
      continue;
    }
    if (c == ':') {
      out << c << ' ';
      continue;
    }
    out << c;
  }
  out << '\n';
}

int cmd_show_machine_info(const Args& args) {
  try {
    ConnectIfRequested(args);
    if (args.repo.empty()) throw std::runtime_error(kRepoRequiredMsg);

    fs::path repoRoot(args.repo);
    auto escrowUnlock = CmdEscrow::OpenUnlockIfRequested(args, repoRoot);
    fs::path manifestPath = ResolveManifestPath(repoRoot, args.manifestPath, args.at, args.useLatest);

    std::string machineInfo = read_machine_info_line(manifestPath);
    if (machineInfo.empty()) {
      if (args.telemetryOutput) {
        Machine::result_fail(true, "No machine_info in this manifest");
        return 1;
      }
      std::cerr << "No machine_info in manifest (backup may predate this feature).\n";
      return 1;
    }

    if (args.telemetryOutput) {
      Machine::result_ok(true);
      Machine::key(true, "MANIFEST", narrow(manifestPath.filename().wstring()));
      Machine::key(true, "MACHINE_INFO", machineInfo);
      return 0;
    }

    std::cout << "Manifest: " << narrow(manifestPath.filename().wstring()) << "\n\n";
    pretty_print_json(machineInfo, std::cout);
    return 0;
  } catch (const std::exception& ex) {
    Log::Error("show-machine-info", ex.what());
    if (args.telemetryOutput) Machine::result_fail(true, ex.what());
    std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}
