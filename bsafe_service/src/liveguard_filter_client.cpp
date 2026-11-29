// Copyright (C) BSAFE Software

#include "liveguard_filter_client.h"

#include <fltuser.h>

#include <cstring>
#include <mutex>
#include <unordered_map>

#pragma comment(lib, "fltLib.lib")

namespace bsafe::service {

namespace {

HANDLE g_port = INVALID_HANDLE_VALUE;
std::mutex g_mu;
std::unordered_map<ULONGLONG, std::wstring> g_hash_to_dos;

void ClosePortLocked() {
  if (g_port != INVALID_HANDLE_VALUE && g_port != nullptr) {
    CloseHandle(g_port);
  }
  g_port = INVALID_HANDLE_VALUE;
}

}  // namespace

bool LiveGuardDosPathToNt(const std::wstring& dosIn, std::wstring& nt) {
  std::wstring dos = dosIn;
  if (dos.size() >= 4 && dos.compare(0, 4, L"\\\\?\\") == 0) dos = dos.substr(4);
  if (dos.size() >= 8 && _wcsnicmp(dos.c_str(), L"\\\\?\\UNC\\", 8) == 0) return false;
  if (dos.size() < 2 || dos[1] != L':') return false;
  wchar_t drive[3] = {dos[0], L':', 0};
  wchar_t device[512] = {};
  if (QueryDosDeviceW(drive, device, 512) == 0 || device[0] == 0) return false;
  nt.assign(device);
  if (dos.size() > 2) {
    if (!nt.empty() && nt.back() != L'\\' && dos[2] != L'\\') nt.push_back(L'\\');
    nt.append(dos.substr(2));
  }
  return true;
}

bool LiveGuardResolveFilterWatch(const std::wstring& dos_path, LIVEGUARD_FILTER_WATCH& out) {
  std::memset(&out, 0, sizeof(out));
  std::wstring nt;
  if (!LiveGuardDosPathToNt(dos_path, nt)) return false;
  out.path_hash = LiveGuardHashNtPath(nt.c_str(), (ULONG)(nt.size() * sizeof(WCHAR)));

  wchar_t root[MAX_PATH] = {};
  DWORD serial = 0;
  if (GetVolumePathNameW(dos_path.c_str(), root, MAX_PATH)) {
    GetVolumeInformationW(root, nullptr, 0, &serial, nullptr, nullptr, nullptr, 0);
  }
  out.volume_serial = serial;

  const auto slash = dos_path.find_last_of(L"\\/");
  const std::wstring name = (slash == std::wstring::npos) ? dos_path : dos_path.substr(slash + 1);
  ULONG nchars = (ULONG)name.size();
  if (nchars >= LIVEGUARD_FILTER_NAME_CHARS) nchars = LIVEGUARD_FILTER_NAME_CHARS - 1;
  for (ULONG i = 0; i < nchars; ++i) out.name[i] = name[i];
  out.name[nchars] = 0;
  out.name_chars = (USHORT)nchars;

  HANDLE h = CreateFileW(dos_path.c_str(), FILE_READ_ATTRIBUTES,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    h = CreateFileW(dos_path.c_str(), FILE_READ_ATTRIBUTES,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                    FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  }
  if (h != INVALID_HANDLE_VALUE) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (GetFileInformationByHandle(h, &info)) {
      ULARGE_INTEGER id;
      id.HighPart = info.nFileIndexHigh;
      id.LowPart = info.nFileIndexLow;
      out.file_id = id.QuadPart;
    }
    CloseHandle(h);
  }
  return out.path_hash != 0;
}

bool LiveGuardFilterConnect() {
  std::lock_guard<std::mutex> lock(g_mu);
  if (g_port != INVALID_HANDLE_VALUE && g_port != nullptr) return true;
  (void)FilterLoad(LIVEGUARD_FILTER_NAME);
  HANDLE port = nullptr;
  const HRESULT hr =
      FilterConnectCommunicationPort(LIVEGUARD_FILTER_PORT_NAME, 0, nullptr, 0, nullptr, &port);
  if (FAILED(hr) || port == nullptr) return false;
  g_port = port;
  return true;
}

void LiveGuardFilterDisconnect() {
  std::lock_guard<std::mutex> lock(g_mu);
  ClosePortLocked();
  g_hash_to_dos.clear();
}

bool LiveGuardFilterConnected() {
  std::lock_guard<std::mutex> lock(g_mu);
  return g_port != INVALID_HANDLE_VALUE && g_port != nullptr;
}

bool LiveGuardFilterPushWatches(const std::vector<std::wstring>& dos_paths) {
  LIVEGUARD_FILTER_SET_WATCHES cmd{};
  cmd.command = LIVEGUARD_FILTER_CMD_SET_WATCHES;
  std::unordered_map<ULONGLONG, std::wstring> map;
  for (const auto& p : dos_paths) {
    if (cmd.count >= LIVEGUARD_FILTER_MAX_WATCHES) break;
    LIVEGUARD_FILTER_WATCH w{};
    if (!LiveGuardResolveFilterWatch(p, w)) continue;
    cmd.watches[cmd.count++] = w;
    if (w.path_hash != 0) map[w.path_hash] = p;
  }
  const DWORD bytes =
      (DWORD)(FIELD_OFFSET(LIVEGUARD_FILTER_SET_WATCHES, watches) +
              cmd.count * sizeof(LIVEGUARD_FILTER_WATCH));

  std::lock_guard<std::mutex> lock(g_mu);
  g_hash_to_dos.swap(map);
  if (g_port == INVALID_HANDLE_VALUE || g_port == nullptr) return false;
  DWORD returned = 0;
  const HRESULT hr = FilterSendMessage(g_port, &cmd, bytes, nullptr, 0, &returned);
  return SUCCEEDED(hr);
}

bool LiveGuardFilterWaitEvent(LIVEGUARD_FILTER_EVENT& evt) {
  struct {
    FILTER_MESSAGE_HEADER hdr;
    LIVEGUARD_FILTER_EVENT body;
  } msg{};
  HANDLE port;
  {
    std::lock_guard<std::mutex> lock(g_mu);
    port = g_port;
  }
  if (port == INVALID_HANDLE_VALUE || port == nullptr) return false;
  const HRESULT hr = FilterGetMessage(port, &msg.hdr, sizeof(msg), nullptr);
  if (FAILED(hr)) return false;
  evt = msg.body;
  return evt.event == LIVEGUARD_FILTER_EVT_SAVED;
}

bool LiveGuardFilterLookupPath(ULONGLONG path_hash, std::wstring& dos_path) {
  std::lock_guard<std::mutex> lock(g_mu);
  auto it = g_hash_to_dos.find(path_hash);
  if (it == g_hash_to_dos.end()) return false;
  dos_path = it->second;
  return true;
}

}  // namespace bsafe::service
