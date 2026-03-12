#include "backup_state.h"
#include <fstream>
#include <sstream>

bool LoadBackupState(const fs::path& statePath, BackupState& st) {
  if (!fs::exists(statePath)) return false;
  std::ifstream f(statePath, std::ios::binary);
  if (!f) return false;
  std::string line;
  BackupState tmp{};
  while (std::getline(f, line)) {
    if (line.rfind("extentIndex=", 0) == 0) tmp.extentIndex = (uint32_t)std::stoul(line.substr(12));
    else if (line.rfind("extentOffset=", 0) == 0) tmp.extentOffset = (uint64_t)std::stoull(line.substr(13));
    else if (line.rfind("snapshotDevice=", 0) == 0) tmp.snapshotDevice = widen(line.substr(15));
    else if (line.rfind("snapshotSetId=", 0) == 0) tmp.snapshotSetId = widen(line.substr(14));
    else if (line.rfind("snapshotId=", 0) == 0) tmp.snapshotId = widen(line.substr(11));
  }
  st = tmp;
  return true;
}

void SaveBackupStateAtomic(const fs::path& statePath, const BackupState& st) {
  fs::path tmp = statePath; tmp += L".tmp";
  {
    // Use Win32 handles so we get a real FlushFileBuffers (not just C++ buffer flush).
    UniqueHandle h(CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!h) {
      DWORD e = GetLastError();
      throw std::runtime_error("Failed to create backup state tmp " + narrow(tmp.wstring()) + ": " + narrow(winerr(e)) + ". Ensure the repo manifests\\incomplete directory exists and is writable.");
    }
    std::ostringstream oss;
    oss << "extentIndex=" << st.extentIndex << "\n";
    oss << "extentOffset=" << (unsigned long long)st.extentOffset << "\n";
    if (!st.snapshotDevice.empty()) oss << "snapshotDevice=" << narrow(st.snapshotDevice) << "\n";
    if (!st.snapshotSetId.empty()) oss << "snapshotSetId=" << narrow(st.snapshotSetId) << "\n";
    if (!st.snapshotId.empty()) oss << "snapshotId=" << narrow(st.snapshotId) << "\n";
    std::string data = oss.str();
    write_all(h.get(), data.data(), (uint32_t)data.size());
    flush_handle(h.get());
  }
  if (!MoveFileExW(tmp.c_str(), statePath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    DWORD e = GetLastError();
    throw std::runtime_error("Swap backup state failed: " + narrow(winerr(e)));
  }
}
