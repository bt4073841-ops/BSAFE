#pragma once

#include <windows.h>
#include <memory>
#include <string>
#include <vector>

struct VssComInit {
  VssComInit();
  ~VssComInit();
};

enum class VssWriterPolicy { Fail, Warn, Ignore };

struct VssProviderInfo {
  GUID id = GUID_NULL;
  std::string name;
};

// Best-effort provider enumeration. Does not gather writer metadata.
std::vector<VssProviderInfo> VssListProvidersBestEffort();

class VssSnapshot {
public:
  explicit VssSnapshot(const std::wstring& volumeRoot,
                       VssWriterPolicy policy = VssWriterPolicy::Fail,
                       int retries = 1,
                       uint32_t timeoutSec = 900,
                       const GUID& providerId = GUID_NULL,
                       bool noWriters = false);
  ~VssSnapshot();

  VssSnapshot(const VssSnapshot&) = delete;
  VssSnapshot& operator=(const VssSnapshot&) = delete;

  std::wstring SnapshotDevice() const;
  std::wstring SnapshotSetId() const; // GUID string (with braces)
  std::wstring SnapshotId() const;    // GUID string (with braces)

  // If set, destructor will NOT delete the snapshot set. Use for strict resume: keep snapshot on interruption.
  void KeepSnapshotOnDestruct(bool keep);
  // Force deletion now (used on successful completion when KeepSnapshotOnDestruct(true) was set).
  void DeleteNow();

private:
  struct Impl;
  std::unique_ptr<Impl> p_;
};

// Delete a snapshot set by GUID string (with braces).
void VssDeleteSnapshotSet(const std::wstring& snapshotSetId);

// Delete all existing VSS shadow copies on a given volume (e.g. L"C:\\").
// Best-effort: logs warnings on failure but does not throw.
void VssDeleteAllSnapshotsOnVolume(const std::wstring& volumeRoot);

// VSS diagnostic info (for diag vss).
struct VssDiagInfo {
  bool elevated = false;          // running as admin / elevated
  bool scmAccessible = false;     // can open SCManager
  std::string serviceName;        // "VSS" or "VSSVC" (whichever was found)
  std::string serviceState;       // "RUNNING", "STOPPED", "START_PENDING", etc.
  bool serviceFound = false;
  std::string writerReport;       // multi-line writer status (empty = no failures or not checked)
  int writerCount = 0;
  int writerFailCount = 0;
};

// Gather VSS diagnostic info without creating a snapshot.
VssDiagInfo GatherVssDiagInfo();
