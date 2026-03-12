#include "ntfs_usn.h"

#include "bsafe_format.h"
#include "bsafe_recovery.h"
#include "bsafe_repo.h"

#include <windows.h>
#include <winioctl.h>

#include <fstream>
#include <sstream>
#include <unordered_set>

namespace NtfsUsn {

bool LoadRepoState(const fs::path& repoRoot, const std::wstring& safeVolumeName, UsnRepoState& out) {
  out = UsnRepoState{};
  if (Recovery::ReadUsnStateFromBst(repoRoot, safeVolumeName, out.journalId, out.nextUsn))
    return true;
  return false;
}

void SaveRepoStateAtomic(const fs::path& repoRoot, const std::wstring& safeVolumeName, const UsnRepoState& st) {
  // Write to bsafe.bst
  if (!Recovery::UpdateUsnStateInBst(repoRoot, safeVolumeName, st.journalId, st.nextUsn)) {
    throw std::runtime_error("Failed to write USN state to bsafe.bst for volume " + narrow(safeVolumeName));
  }
}

static UniqueHandle open_volume(const std::wstring& volumeDevice) {
  UniqueHandle h(CreateFileW(volumeDevice.c_str(), GENERIC_READ,
    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
    FILE_ATTRIBUTE_NORMAL, nullptr));
  return h;
}

bool QueryJournal(const std::wstring& volumeDevice, uint64_t& outJournalId, uint64_t& outNextUsn) {
  outJournalId = 0;
  outNextUsn = 0;

  UniqueHandle h = open_volume(volumeDevice);
  if (!h) return false;

  USN_JOURNAL_DATA_V0 data{};
  DWORD br = 0;
  if (!DeviceIoControl(h.get(), FSCTL_QUERY_USN_JOURNAL, nullptr, 0, &data, sizeof(data), &br, nullptr)) {
    return false;
  }

  outJournalId = (uint64_t)data.UsnJournalID;
  outNextUsn = (uint64_t)data.NextUsn;
  return (outJournalId != 0);
}

bool ReadChangedFileIds(const std::wstring& volumeDevice,
                        uint64_t expectedJournalId,
                        uint64_t startUsn,
                        uint64_t endUsn,
                        std::vector<uint64_t>& outFileIds)
{
  outFileIds.clear();
  if (expectedJournalId == 0) return false;
  if (endUsn == 0 || endUsn <= startUsn) return true;

  UniqueHandle h = open_volume(volumeDevice);
  if (!h) return false;

  USN_JOURNAL_DATA_V0 q{};
  DWORD br = 0;
  if (!DeviceIoControl(h.get(), FSCTL_QUERY_USN_JOURNAL, nullptr, 0, &q, sizeof(q), &br, nullptr)) {
    return false;
  }
  if ((uint64_t)q.UsnJournalID != expectedJournalId) return false;

  READ_USN_JOURNAL_DATA_V0 in{};
  in.StartUsn = (USN)startUsn;
  in.ReasonMask = 0xFFFFFFFFu;
  in.ReturnOnlyOnClose = FALSE;
  in.Timeout = 0;
  in.BytesToWaitFor = 0;
  in.UsnJournalID = (DWORDLONG)expectedJournalId;

  const DWORD outSize = 4 * 1024 * 1024;
  std::vector<uint8_t> outBuf(outSize);

  std::unordered_set<uint64_t> uniq;
  uniq.reserve(65536);

  while (true) {
    br = 0;
    if (!DeviceIoControl(h.get(), FSCTL_READ_USN_JOURNAL, &in, sizeof(in), outBuf.data(), outSize, &br, nullptr)) {
      DWORD e = GetLastError();
      if (e == ERROR_HANDLE_EOF) break;
      return false;
    }
    if (br < sizeof(USN)) break;

    USN* pNext = reinterpret_cast<USN*>(outBuf.data());
    USN nextStart = *pNext;
    uint32_t off = sizeof(USN);
    while (off + sizeof(USN_RECORD_V2) <= br) {
      USN_RECORD_V2* rec = reinterpret_cast<USN_RECORD_V2*>(outBuf.data() + off);
      if (rec->RecordLength == 0) break;
      if (off + rec->RecordLength > br) break;

      const uint64_t recUsn = (uint64_t)rec->Usn;
      if (recUsn >= endUsn) {
        // Stop once we reach the endUSN boundary.
        off = br;
        break;
      }
      uniq.insert((uint64_t)rec->FileReferenceNumber);
      off += rec->RecordLength;
    }

    if (nextStart <= in.StartUsn) break;
    in.StartUsn = nextStart;
  }

  outFileIds.reserve(uniq.size());
  for (uint64_t id : uniq) outFileIds.push_back(id);
  return true;
}

static bool get_file_extents_by_id(HANDLE hVolume,
                                   uint64_t fileId,
                                   uint32_t bytesPerCluster,
                                   std::vector<std::pair<uint64_t, uint64_t>>& outExtents,
                                   size_t maxExtents,
                                   uint64_t maxBytes,
                                   uint64_t& totalBytes)
{
  if (!hVolume) return false;

  FILE_ID_DESCRIPTOR id{};
  id.dwSize = sizeof(id);
  id.Type = FileIdType;
  id.FileId.QuadPart = (LONGLONG)fileId;

  UniqueHandle hf(OpenFileById(hVolume, &id,
    FILE_READ_ATTRIBUTES,
    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
    nullptr,
    FILE_FLAG_BACKUP_SEMANTICS));
  if (!hf) return false;

  STARTING_VCN_INPUT_BUFFER in{};
  in.StartingVcn.QuadPart = 0;

  const DWORD outSize = 2 * 1024 * 1024;
  std::vector<uint8_t> outBuf(outSize);

  while (true) {
    DWORD br = 0;
    BOOL ok = DeviceIoControl(hf.get(), FSCTL_GET_RETRIEVAL_POINTERS,
      &in, sizeof(in), outBuf.data(), (DWORD)outBuf.size(), &br, nullptr);
    DWORD e = ok ? ERROR_SUCCESS : GetLastError();
    if (!ok && e != ERROR_MORE_DATA) {
      if (e == ERROR_HANDLE_EOF) break;
      return false;
    }
    if (br < sizeof(RETRIEVAL_POINTERS_BUFFER)) break;

    auto* rp = reinterpret_cast<RETRIEVAL_POINTERS_BUFFER*>(outBuf.data());
    const ULONG count = rp->ExtentCount;
    if (count == 0) break;

    LARGE_INTEGER prevVcn = rp->StartingVcn;
    for (ULONG i = 0; i < count; ++i) {
      const LARGE_INTEGER nextVcn = rp->Extents[i].NextVcn;
      const LARGE_INTEGER lcn = rp->Extents[i].Lcn;
      const LONGLONG vcnLen = nextVcn.QuadPart - prevVcn.QuadPart;
      if (vcnLen > 0 && lcn.QuadPart != -1) {
        const uint64_t off = (uint64_t)lcn.QuadPart * (uint64_t)bytesPerCluster;
        const uint64_t len = (uint64_t)vcnLen * (uint64_t)bytesPerCluster;
        if (outExtents.size() >= maxExtents) return false;
        if (len > UINT64_MAX - totalBytes) return false;
        totalBytes += len;
        if (totalBytes > maxBytes) return false;
        outExtents.push_back({off, len});
      }
      prevVcn = nextVcn;
      in.StartingVcn = nextVcn;
    }

    if (!ok && e == ERROR_MORE_DATA) continue;
    break;
  }

  return true;
}

bool CollectFileExtentsOnSnapshot(const std::wstring& snapshotVolumeDevice,
                                  uint32_t bytesPerCluster,
                                  const std::vector<uint64_t>& fileIds,
                                  std::vector<std::pair<uint64_t, uint64_t>>& outExtents)
{
  outExtents.clear();
  if (bytesPerCluster == 0) return false;
  if (fileIds.empty()) return true;

  UniqueHandle hVol = open_volume(snapshotVolumeDevice);
  if (!hVol) return false;

  const size_t kMaxRawExtents = 1000000; // before merge
  const uint64_t kMaxRawExtentBytes = 512ull * 1024ull * 1024ull * 1024ull; // 512 GiB
  uint64_t totalBytes = 0;

  outExtents.reserve(fileIds.size() * 2);
  for (uint64_t id : fileIds) {
    if (!get_file_extents_by_id(hVol.get(), id, bytesPerCluster, outExtents, kMaxRawExtents, kMaxRawExtentBytes, totalBytes)) {
      return false;
    }
  }
  return true;
}

} // namespace NtfsUsn

