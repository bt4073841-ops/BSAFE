// Copyright (C) BSAFE Software
//
// See updater_state.h for design notes.

#include "updater_state.h"

#include <windows.h>

#include <fstream>
#include <system_error>

namespace bsafe::service {

namespace fs = std::filesystem;

namespace {

std::string trim_copy_str(std::string s) {
  auto notWs = [](unsigned char c) {
    return c != ' ' && c != '\t' && c != '\r' && c != '\n';
  };
  while (!s.empty() && !notWs(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
  while (!s.empty() && !notWs(static_cast<unsigned char>(s.back()))) s.pop_back();
  return s;
}

}  // namespace

UpdaterStateStore::UpdaterStateStore(fs::path path) : path_(std::move(path)) {}

bool UpdaterStateStore::load(UpdateState& out) const {
  std::lock_guard<std::mutex> lock(mtx_);
  out = UpdateState{};
  std::ifstream f(path_, std::ios::binary);
  if (!f.good()) return false;
  std::string line;
  while (std::getline(f, line)) {
    auto eq = line.find('=');
    if (eq == std::string::npos) continue;
    std::string k = trim_copy_str(line.substr(0, eq));
    std::string v = trim_copy_str(line.substr(eq + 1));
    if (k == "pendingVersion") out.pendingVersion = v;
    else if (k == "pendingChannel") out.pendingChannel = v;
    else if (k == "pendingUrl") out.pendingUrl = v;
    else if (k == "pendingSha256") out.pendingSha256 = v;
    else if (k == "pendingNotes") out.pendingNotes = v;
    else if (k == "rollbackPackage") out.rollbackPackage = v;
    else if (k == "lastGoodPackage") out.lastGoodPackage = v;
    else if (k == "lastFromVersion") out.lastFromVersion = v;
    else if (k == "lastError") out.lastError = v;
    else if (k == "lastPolicyMode") out.lastPolicyMode = v;
    else if (k == "lastScheduleUtc") out.lastScheduleUtc = v;
  }
  return true;
}

bool UpdaterStateStore::save(const UpdateState& s, std::string* err_out) {
  auto set_err = [err_out](std::string e) {
    if (err_out) *err_out = std::move(e);
  };

  std::lock_guard<std::mutex> lock(mtx_);
  std::error_code ec;
  fs::create_directories(path_.parent_path(), ec);
  fs::path tmp = path_;
  tmp += L".tmp." +
         std::to_wstring(static_cast<unsigned long long>(GetCurrentProcessId()));
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f.good()) {
      set_err("failed to open updater_state tmp file '" + tmp.string() + "'");
      return false;
    }
    f << "pendingVersion=" << s.pendingVersion << "\n";
    f << "pendingChannel=" << s.pendingChannel << "\n";
    f << "pendingUrl=" << s.pendingUrl << "\n";
    f << "pendingSha256=" << s.pendingSha256 << "\n";
    f << "pendingNotes=" << s.pendingNotes << "\n";
    f << "rollbackPackage=" << s.rollbackPackage << "\n";
    f << "lastGoodPackage=" << s.lastGoodPackage << "\n";
    f << "lastFromVersion=" << s.lastFromVersion << "\n";
    f << "lastError=" << s.lastError << "\n";
    f << "lastPolicyMode=" << s.lastPolicyMode << "\n";
    f << "lastScheduleUtc=" << s.lastScheduleUtc << "\n";
    f.flush();
    if (!f.good()) {
      set_err("failed to write updater_state tmp file (disk full / I/O error)");
      fs::remove(tmp, ec);
      return false;
    }
  }
  // MoveFileExW gives us an atomic in-directory rename on NTFS with
  // MOVEFILE_REPLACE_EXISTING. MOVEFILE_WRITE_THROUGH waits for the metadata
  // flush so the new contents survive a sudden power loss.
  if (!MoveFileExW(tmp.c_str(), path_.c_str(),
                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    DWORD err = GetLastError();
    set_err("failed to rename updater_state tmp into place (err=" +
            std::to_string(err) + ")");
    fs::remove(tmp, ec);
    return false;
  }
  return true;
}

}  // namespace bsafe::service
