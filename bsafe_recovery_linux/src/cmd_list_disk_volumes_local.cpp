#include "cmd_list_disk_volumes_local.h"

#include "bdm_manifest_parse_linux.hpp"
#include "manifest_meta.h"
#include "parse_args.h"
#include "repo_paths.hpp"
#include "telemetry_min.hpp"

#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;

int CmdListDiskVolumesLocal(const LinuxRecoveryArgs& args) {
  try {
    if (args.repo.empty()) throw std::runtime_error("list-disk-volumes requires --repo <path>");
    if (args.diskManifestArg.empty()) throw std::runtime_error("list-disk-volumes requires --disk-manifest <file.bdm>");

    fs::path repoRoot(args.repo);
    bsafe::repo::ValidateExistingRepoDirectory(repoRoot);

    fs::path safeBdm = fs::path(args.diskManifestArg).filename();
    if (safeBdm.empty() || safeBdm.string() == "." || safeBdm.string() == "..")
      throw std::runtime_error("invalid --disk-manifest");
    if (!bsafe::repo::PathExtensionEqualsIcase(safeBdm, ".bdm"))
      throw std::runtime_error("--disk-manifest must be a .bdm filename");

    fs::path bdmPath = bsafe::repo::RepoDisksDir(repoRoot) / safeBdm;
    std::error_code ec;
    if (!fs::exists(bdmPath, ec)) throw std::runtime_error("disk manifest not found: " + safeBdm.string());

    const std::string txt = bsafe::bdm_parse::SlurpBdmText(bdmPath);
    const auto extents = bsafe::bdm_parse::ParseBdmVolumeExtents(txt);

    for (const auto& e : extents) {
      uint64_t sizeBytes = 0;
      fs::path manPath = bsafe::repo::RepoManifestsDir(repoRoot) / e.manifestBasename;
      try {
        sizeBytes = bsafe::manifest::ReadManifestMeta(manPath).size;
      } catch (...) {
        sizeBytes = e.length;
      }
      // Index-backed deduplicated "in repo" bytes are still 0 on Linux recovery
      // (same placeholder as `list` ENTRY telemetry); keep VOL shape stable.
      constexpr uint64_t backupStored = 0;
      std::cout << "VOL\t" << e.manifestBasename << "\t" << e.volume << "\t" << e.fs << "\t" << e.role << "\t" << e.start
                << "\t" << sizeBytes << "\t" << backupStored << "\n";
    }

    if (args.telemetry) bsafe::telemetry::result_ok(true);
    return 0;
  } catch (const std::exception& ex) {
    std::cerr << "ERROR: " << ex.what() << "\n";
    if (args.telemetry) bsafe::telemetry::result_fail(true, ex.what());
    return 2;
  }
}
