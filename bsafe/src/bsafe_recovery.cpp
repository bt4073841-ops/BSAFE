#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

#include "bsafe_recovery.h"
#include "bsafe_common.h"
#include "bsafe_crypto.h"
#include "bsafe_format.h"
#include "bsafe_log.h"
#include "bsafe_repo.h"
#include "bsafe_settings.h"
#include "disk_enum.h"

#include <windows.h>
#include <winnetwk.h>
#include <comdef.h>

#pragma comment(lib, "mpr.lib")

#include <fstream>
#include <sstream>
#include <vector>
#include <algorithm>
#include <functional>
#include <mutex>
#include <set>
#include <array>
#include <cstring>
#include <ctime>
#include <cwctype>

#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "ws2_32.lib")

namespace Recovery {

struct RepoDecryptKeyOverrideState {
  std::mutex mtx;
  std::array<uint8_t, 32> buf{};
  bool active = false;

  bool peek_copy(std::array<uint8_t, 32>& out) {
    std::lock_guard<std::mutex> lg(mtx);
    if (!active) return false;
    out = buf;
    return true;
  }

  void push(const uint8_t* key32) {
    std::lock_guard<std::mutex> lg(mtx);
    memcpy(buf.data(), key32, sizeof(buf));
    active = true;
  }

  void clear() {
    std::lock_guard<std::mutex> lg(mtx);
    SecureZeroMemory(buf.data(), buf.size());
    active = false;
  }
};

static RepoDecryptKeyOverrideState g_repoDecryptKeyOv;

namespace {
static std::mutex g_repoDbMtx;
static std::string g_repoPasswordSource;

static fs::path bst_path(const fs::path& repoRoot) {
  return repoRoot / "bsafe.bst";
}

static fs::path encrypted_bse_path(const fs::path& repoRoot) {
  return repoRoot / "bsafe.bse";
}

static fs::path bst_lock_path(const fs::path& repoRoot) {
  return repoRoot / "bsafe.bst.lock";
}

// RAII cross-process lock guarding bsafe.bst / bsafe.bse mutations.
// The in-process g_repoDbMtx coordinates only this process; without this
// lock, another BSAFE entrypoint (or admin tool) could race the mutator.
class BstFileLock {
 public:
  explicit BstFileLock(const fs::path& repoRoot) : lockPath_(bst_lock_path(repoRoot)) {
    ensure_dir(repoRoot);
    // Open or create the lock file; allow shared access for the handle so
    // other processes can also open it and contend on LockFileEx.
    // Do not share delete access: the last releaser removes the marker file,
    // but deletion must fail while another process is holding or waiting on it.
    h_.reset(CreateFileW(lockPath_.c_str(), GENERIC_READ | GENERIC_WRITE,
                          FILE_SHARE_READ | FILE_SHARE_WRITE,
                          nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_ATTRIBUTE_HIDDEN, nullptr));
    if (!h_) return;
    OVERLAPPED ov{};
    // Lock a single byte at offset 0; 60s timeout total via 600 retries x 100ms.
    for (int i = 0; i < 600; ++i) {
      if (LockFileEx(h_.get(), LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &ov)) {
        held_ = true;
        return;
      }
      DWORD err = GetLastError();
      if (err != ERROR_LOCK_VIOLATION) break;
      ::Sleep(100);
    }
  }
  ~BstFileLock() {
    if (held_ && h_) {
      OVERLAPPED ov{};
      UnlockFileEx(h_.get(), 0, 1, 0, &ov);
    }
    h_.reset();
    for (int i = 0; i < 5; ++i) {
      std::error_code ec;
      if (fs::remove(lockPath_, ec) || !fs::exists(lockPath_, ec)) return;
      ::Sleep(50);
    }
  }
  bool ok() const { return held_; }
  BstFileLock(const BstFileLock&) = delete;
  BstFileLock& operator=(const BstFileLock&) = delete;

 private:
  fs::path lockPath_;
  UniqueHandle h_;
  bool held_ = false;
};

static bool read_file_all(const fs::path& p, std::string& out) {
  out.clear();
  std::ifstream f(p, std::ios::binary);
  if (!f) return false;
  out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return true;
}

static bool write_file_all(const fs::path& p, const std::string& data) {
  ensure_dir(p.parent_path());
  fs::path tmp = p;
  tmp += L".tmp";
  std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
  if (!f) return false;
  f.write(data.data(), (std::streamsize)data.size());
  f.flush();
  if (!f.good()) return false;
  f.close();
  std::error_code ec;
  const auto sz = fs::file_size(tmp, ec);
  if (ec || sz != data.size()) return false;
  if (!MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    return false;
  return true;
}

static bool derive_repo_key_for_bse(const fs::path& repoRoot, std::array<uint8_t, 32>& keyOut) {
  std::array<uint8_t, 32> fromEscrow{};
  if (g_repoDecryptKeyOv.peek_copy(fromEscrow)) {
    keyOut = fromEscrow;
    return true;
  }
  std::string passwordSource = g_repoPasswordSource;
  RepoEncryptionParams ep{};
  if (!ReadRepoEncryptionParams(repoRoot, ep)) return false;
  std::string pw = GetPasswordFromSource(passwordSource);
  if (!passwordSource.empty()) SecureZeroMemory(passwordSource.data(), passwordSource.size());
  passwordSource.clear();
  // Fallback: no explicit in-process password source was set. This is the
  // headless metadata-read case - e.g. the service listing plans, reading
  // status or retention for an encrypted repo when the GUI reconnects. Use the
  // password stored for this repo in Windows Credential Manager (the same one
  // scheduled backups use). Without this, every metadata read of an encrypted
  // repo fails and the UI reports "no plans" after the engine/service restarts.
  if (pw.empty()) {
    std::wstring stored;
    if (GetRepoEncryptPassword(repoRoot.wstring(), stored) && !stored.empty()) {
      pw = narrow(stored);
      SecureZeroMemory(&stored[0], stored.size() * sizeof(wchar_t));
    }
  }
  if (pw.empty()) return false;
  keyOut = derive_key_pbkdf2_sha256(pw.c_str(), pw.size(), ep.salt.data(), ep.salt.size(), ep.iterations);
  SecureZeroMemory(&pw[0], pw.size());
  pw.clear();
  return true;
}

static bool encrypt_bse_payload(const fs::path& repoRoot, const std::string& xml, std::string& outBin) {
  std::array<uint8_t, 32> key{};
  if (!derive_repo_key_for_bse(repoRoot, key)) return false;
  std::array<uint8_t, kEncIVBytes> iv{};
  std::array<uint8_t, kEncTagBytes> tag{};
  fill_random(iv.data(), iv.size());
  std::vector<uint8_t> cipher(xml.size());
  bool ok = aes256_gcm_encrypt(key.data(), iv.data(),
                               (const uint8_t*)xml.data(), xml.size(),
                               cipher.data(), tag.data());
  SecureZeroMemory(key.data(), key.size());
  if (!ok) return false;
  outBin.clear();
  outBin.reserve(4 + iv.size() + tag.size() + cipher.size());
  outBin.append("BSE1", 4);
  outBin.append((const char*)iv.data(), iv.size());
  outBin.append((const char*)tag.data(), tag.size());
  outBin.append((const char*)cipher.data(), cipher.size());
  return true;
}

static bool decrypt_bse_payload(const fs::path& repoRoot, const std::string& inBin, std::string& xmlOut) {
  if (inBin.size() < (4 + kEncIVBytes + kEncTagBytes)) return false;
  if (memcmp(inBin.data(), "BSE1", 4) != 0) return false;
  std::array<uint8_t, 32> key{};
  if (!derive_repo_key_for_bse(repoRoot, key)) return false;
  const uint8_t* iv = (const uint8_t*)(inBin.data() + 4);
  const uint8_t* tag = (const uint8_t*)(inBin.data() + 4 + kEncIVBytes);
  const uint8_t* cipher = (const uint8_t*)(inBin.data() + 4 + kEncIVBytes + kEncTagBytes);
  size_t cipherLen = inBin.size() - (4 + kEncIVBytes + kEncTagBytes);
  std::vector<uint8_t> plain(cipherLen);
  bool ok = aes256_gcm_decrypt(key.data(), iv, cipher, cipherLen, tag, plain.data());
  SecureZeroMemory(key.data(), key.size());
  if (!ok) return false;
  xmlOut.assign((const char*)plain.data(), plain.size());
  return true;
}

static std::wstring format_mac(const uint8_t* phys, ULONG len) {
  std::wstring out;
  for (ULONG i = 0; i < len; ++i) {
    if (i) out += L"-";
    wchar_t b[4];
    swprintf_s(b, L"%02X", (unsigned)phys[i]);
    out += b;
  }
  return out;
}

static std::wstring format_ip(const sockaddr* sa) {
  if (!sa) return L"";
  wchar_t buf[64] = {};
  if (sa->sa_family == AF_INET) {
    const sockaddr_in* in4 = reinterpret_cast<const sockaddr_in*>(sa);
    if (InetNtopW(AF_INET, &in4->sin_addr, buf, (DWORD)std::size(buf))) return buf;
  } else if (sa->sa_family == AF_INET6) {
    const sockaddr_in6* in6 = reinterpret_cast<const sockaddr_in6*>(sa);
    if (InetNtopW(AF_INET6, &in6->sin6_addr, buf, (DWORD)std::size(buf))) return buf;
  }
  return L"";
}

static std::wstring capture_network_adapters() {
  std::wostringstream out;
  ULONG size = 0;
  if (GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_PREFIX, nullptr, nullptr, &size) != ERROR_BUFFER_OVERFLOW)
    return L"";
  std::vector<uint8_t> buf(size);
  PIP_ADAPTER_ADDRESSES adapters = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data());
  if (GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_PREFIX, nullptr, adapters, &size) != NO_ERROR)
    return L"";

  bool first = true;
  for (PIP_ADAPTER_ADDRESSES a = adapters; a; a = a->Next) {
    if (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
    if (!first) out << L'\n';
    first = false;

    std::wstring desc = (a->FriendlyName && a->FriendlyName[0])
      ? std::wstring(a->FriendlyName)
      : (a->Description && a->Description[0] ? std::wstring(a->Description) : L"");
    std::wstring mac = format_mac(a->PhysicalAddress, a->PhysicalAddressLength);
    std::wstring ips;
    for (PIP_ADAPTER_UNICAST_ADDRESS ua = a->FirstUnicastAddress; ua; ua = ua->Next) {
      std::wstring ip = format_ip(ua->Address.lpSockaddr);
      if (ip.empty()) continue;
      if (!ips.empty()) ips += L",";
      ips += ip;
    }
    out << desc << L'\t' << mac << L'\t' << ips;
  }
  return out.str();
}

// Display adapter class GUID
static const wchar_t kDisplayAdapterClass[] = L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}";

static std::wstring capture_gpus() {
  std::wostringstream out;
  HKEY hClass = nullptr;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kDisplayAdapterClass, 0, KEY_READ, &hClass) != ERROR_SUCCESS)
    return L"";

  wchar_t buf[512] = {};
  DWORD size = 0;
  for (DWORD i = 0; i < 16; ++i) {
    wchar_t subkey[8];
    swprintf_s(subkey, L"%04u", i);
    HKEY hAdapter = nullptr;
    if (RegOpenKeyExW(hClass, subkey, 0, KEY_READ, &hAdapter) != ERROR_SUCCESS)
      break;

    std::wstring name;
    std::wstring typeStr;
    size = sizeof(buf);
    DWORD type = 0;
    if (RegGetValueW(hAdapter, nullptr, L"DriverDesc", RRF_RT_REG_SZ, &type, buf, &size) == ERROR_SUCCESS)
      name = buf;
    size = sizeof(buf);
    if (RegGetValueW(hAdapter, nullptr, L"ProviderName", RRF_RT_REG_SZ, &type, buf, &size) == ERROR_SUCCESS)
      typeStr = buf;
    if (typeStr.empty()) {
      size = sizeof(buf);
      if (RegGetValueW(hAdapter, nullptr, L"VideoProcessor", RRF_RT_REG_SZ, &type, buf, &size) == ERROR_SUCCESS)
        typeStr = buf;
    }
    RegCloseKey(hAdapter);

    if (name.empty()) continue;
    if (!out.str().empty()) out << L'\n';
    out << name;
    if (!typeStr.empty()) out << L'\t' << typeStr;
  }
  RegCloseKey(hClass);
  return out.str();
}

static std::wstring capture_boot_type() {
  std::wstring firmwareStr = L"Unknown";
  FIRMWARE_TYPE ft = FirmwareTypeUnknown;
  if (GetFirmwareType(&ft)) {
    if (ft == FirmwareTypeUefi) firmwareStr = L"UEFI";
    else if (ft == FirmwareTypeBios) firmwareStr = L"BIOS";
  }

  std::wstring diskStyleStr = L"Unknown";
  wchar_t winDir[MAX_PATH] = {};
  if (GetWindowsDirectoryW(winDir, (UINT)std::size(winDir)) > 0 && winDir[0] && winDir[1] == L':') {
    std::wstring volRoot = std::wstring(winDir, 3);
    uint32_t diskIndex = 0;
    if (GetDiskIndexForVolume(volRoot, diskIndex)) {
      try {
        DiskLayout layout = ReadDiskLayout(diskIndex);
        diskStyleStr = layout.isGpt ? L"GPT" : L"MBR";
      } catch (...) {}
    }
  }

  return firmwareStr + L"\t" + diskStyleStr;
}

static const wchar_t kWindowsNtCurrentVersion[] = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";

static bool query_reg_sz(HKEY h, const wchar_t* value, std::wstring& out) {
  wchar_t buf[512] = {};
  DWORD size = (DWORD)sizeof(buf);
  DWORD type = 0;
  if (RegGetValueW(h, nullptr, value, RRF_RT_REG_SZ, &type, buf, &size) != ERROR_SUCCESS)
    return false;
  out.assign(buf);
  return true;
}

static std::wstring edition_id_to_display_name(const std::wstring& id) {
  if (id.empty()) return L"";
  struct Entry {
    const wchar_t* id;
    const wchar_t* name;
  };
  static const Entry k[] = {
      {L"Professional", L"Pro"},
      {L"ProfessionalEducation", L"Pro Education"},
      {L"ProfessionalWorkstation", L"Pro for Workstations"},
      {L"Core", L"Home"},
      {L"CoreN", L"Home N"},
      {L"CoreCountrySpecific", L"Home China"},
      {L"CoreSingleLanguage", L"Home Single Language"},
      {L"Education", L"Education"},
      {L"EducationN", L"Education N"},
      {L"Enterprise", L"Enterprise"},
      {L"EnterpriseN", L"Enterprise N"},
      {L"EnterpriseS", L"Enterprise S"},
      {L"EnterpriseSN", L"Enterprise SN"},
      {L"EnterpriseG", L"Enterprise G"},
      {L"EnterpriseGN", L"Enterprise GN"},
      {L"IoTEnterprise", L"IoT Enterprise"},
      {L"IoTEnterpriseS", L"IoT Enterprise S"},
      {L"ServerStandard", L"Standard"},
      {L"ServerStandardCore", L"Standard Core"},
      {L"ServerDatacenter", L"Datacenter"},
      {L"ServerDatacenterCore", L"Datacenter Core"},
      {L"ServerEssentials", L"Essentials"},
      {L"ServerAzureCor", L"Azure Core"},
      {L"ServerTurbine", L"Turbine"},
      {L"ServerStorageStandard", L"Storage Standard"},
      {L"ServerStorageWorkgroup", L"Storage Workgroup"},
      {L"ServerRdsh", L"Remote Desktop Session Host"},
  };
  for (const auto& e : k) {
    if (_wcsicmp(id.c_str(), e.id) == 0) return e.name;
  }
  return L"";
}

// Accurate marketing + edition for bsafe.bst: RtlGetVersion + EditionID. Supported: Windows 10/11 client and Windows Server 2016+ (NT 10.0). Older OS: registry ProductName or numeric string only.
static std::wstring compose_accurate_os_product_name(const std::wstring& regProductName, const std::wstring& regEditionId) {
  OSVERSIONINFOEXW ovi{};
  ovi.dwOSVersionInfoSize = sizeof(ovi);
  using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOEXW*);
  auto rtl = (RtlGetVersionFn)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
  if (!rtl || rtl(&ovi) != 0) {
    return regProductName.empty() ? L"Windows" : regProductName;
  }

  const bool isServer = (ovi.wProductType != VER_NT_WORKSTATION);
  std::wstring base;

  if (ovi.dwMajorVersion == 10 && ovi.dwMinorVersion == 0) {
    if (isServer) {
      if (ovi.dwBuildNumber >= 26100) base = L"Windows Server 2025";
      else if (ovi.dwBuildNumber >= 20348) base = L"Windows Server 2022";
      else if (ovi.dwBuildNumber >= 17763) base = L"Windows Server 2019";
      else base = L"Windows Server 2016";
    } else {
      if (ovi.dwBuildNumber >= 22000) base = L"Windows 11";
      else base = L"Windows 10";
    }
  }

  if (!base.empty()) {
    std::wstring sku = edition_id_to_display_name(regEditionId);
    if (!sku.empty()) return base + L" " + sku;

    // Server: full ProductName usually matches Rtl generation and includes edition (e.g. Datacenter).
    if (isServer && !regProductName.empty() && regProductName.find(base) != std::wstring::npos) return regProductName;

    // Client: registry already matches Rtl base (e.g. "Windows 11 Pro").
    if (!isServer && !regProductName.empty() && regProductName.size() >= base.size()
        && _wcsnicmp(regProductName.c_str(), base.c_str(), base.size()) == 0
        && (regProductName.size() == base.size() || regProductName[base.size()] == L' ')) {
      return regProductName;
    }

    // Client: strip misleading "Windows 10" / "Windows 11" prefix from ProductName and keep edition suffix (e.g. "Pro").
    if (!isServer && !regProductName.empty()) {
      static const wchar_t* kStrip[] = {
          L"Microsoft ",
          L"Windows 10 ",
          L"Windows 11 ",
      };
      std::wstring tail = regProductName;
      for (;;) {
        bool stripped = false;
        for (const wchar_t* p : kStrip) {
          const size_t n = wcslen(p);
          if (tail.size() >= n && _wcsnicmp(tail.c_str(), p, n) == 0) {
            tail.erase(0, n);
            stripped = true;
          }
        }
        if (!stripped) break;
      }
      while (!tail.empty() && (tail.front() == L' ' || tail.front() == L'\t')) tail.erase(0, 1);
      if (!tail.empty()) return base + L" " + tail;
    }

    return base;
  }

  if (!regProductName.empty()) return regProductName;
  wchar_t num[96] = {};
  swprintf_s(num, L"Windows %lu.%lu (build %lu)", ovi.dwMajorVersion, ovi.dwMinorVersion, (unsigned long)ovi.dwBuildNumber);
  return num;
}

static void capture_os_info(MachineDetails& out) {
  HKEY h = nullptr;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kWindowsNtCurrentVersion, 0, KEY_READ, &h) != ERROR_SUCCESS)
    return;
  std::wstring regProductName;
  std::wstring regEditionId;
  query_reg_sz(h, L"ProductName", regProductName);
  query_reg_sz(h, L"EditionID", regEditionId);
  wchar_t buf[512] = {};
  DWORD size = (DWORD)sizeof(buf);
  DWORD type = 0;
  if (RegGetValueW(h, nullptr, L"DisplayVersion", RRF_RT_REG_SZ, &type, buf, &size) == ERROR_SUCCESS)
    out.osDisplayVersion = buf;
  size = (DWORD)sizeof(buf);
  if (RegGetValueW(h, nullptr, L"CurrentBuild", RRF_RT_REG_SZ, &type, buf, &size) == ERROR_SUCCESS) {
    out.osBuild = buf;
    DWORD ubr = 0;
    size = sizeof(ubr);
    if (RegGetValueW(h, nullptr, L"UBR", RRF_RT_REG_DWORD, &type, &ubr, &size) == ERROR_SUCCESS) {
      wchar_t ubrStr[16];
      swprintf_s(ubrStr, L".%lu", (unsigned long)ubr);
      out.osBuild += ubrStr;
    }
  }
  RegCloseKey(h);
  out.osProductName = compose_accurate_os_product_name(regProductName, regEditionId);
}

// SMBIOS RawSMBIOSData: first 8 bytes header (Used20CallingMethod, Major, Minor, DmiRev, Length), then SMBIOSTableData.
#pragma pack(push, 1)
struct RawSMBIOSDataHeader {
  BYTE used20CallingMethod;
  BYTE smbiosMajorVersion;
  BYTE smbiosMinorVersion;
  BYTE dmiRevision;
  DWORD length;
};
#pragma pack(pop)

static std::string get_smbios_string(const char* stringsBegin, const char* stringsEnd, uint8_t index) {
  if (index == 0 || stringsBegin >= stringsEnd) return "";
  const char* p = stringsBegin;
  int current = 1;
  while (p < stringsEnd && current <= index) {
    const char* start = p;
    while (p < stringsEnd && *p != '\0') ++p;
    if (current == index) return std::string(start, p - start);
    ++current;
    if (p < stringsEnd) ++p;
  }
  return "";
}

static std::wstring narrow_to_wide_trim(const std::string& s) {
  if (s.empty()) return L"";
  int wlen = MultiByteToWideChar(CP_ACP, 0, s.c_str(), (int)s.size(), nullptr, 0);
  if (wlen <= 0) return L"";
  std::vector<wchar_t> buf(wlen + 1, 0);
  MultiByteToWideChar(CP_ACP, 0, s.c_str(), (int)s.size(), buf.data(), wlen);
  std::wstring out(buf.data());
  while (!out.empty() && (out.back() == L' ' || out.back() == L'\t' || out.back() == L'\r' || out.back() == L'\n'))
    out.pop_back();
  return out;
}

static bool contains_ci(const std::wstring& haystack, const wchar_t* needle) {
  if (!needle || !*needle) return true;
  std::wstring h = haystack;
  std::wstring n = needle;
  std::transform(h.begin(), h.end(), h.begin(), [](wchar_t c) { return (wchar_t)towlower(c); });
  std::transform(n.begin(), n.end(), n.begin(), [](wchar_t c) { return (wchar_t)towlower(c); });
  return h.find(n) != std::wstring::npos;
}

static bool is_placeholder_smbios_value(const std::wstring& s) {
  if (s.empty()) return true;
  return _wcsicmp(s.c_str(), L"To be filled by O.E.M.") == 0 ||
         _wcsicmp(s.c_str(), L"To Be Filled By O.E.M.") == 0 ||
         _wcsicmp(s.c_str(), L"System Product Name") == 0 ||
         _wcsicmp(s.c_str(), L"System Manufacturer") == 0 ||
         _wcsicmp(s.c_str(), L"Unknown") == 0 ||
         _wcsicmp(s.c_str(), L"Not Available") == 0 ||
         _wcsicmp(s.c_str(), L"Not Specified") == 0 ||
         _wcsicmp(s.c_str(), L"None") == 0 ||
         _wcsicmp(s.c_str(), L"Default string") == 0;
}

static void normalize_virtual_platform(std::wstring& manufacturer, std::wstring& product) {
  const std::wstring combined = manufacturer + L" " + product;
  if ((contains_ci(combined, L"microsoft") || contains_ci(combined, L"hyper-v")) &&
      contains_ci(combined, L"virtual machine")) {
    manufacturer = L"Microsoft Hyper-V";
    product = L"Virtual Machine";
  } else if (contains_ci(combined, L"vmware")) {
    manufacturer = L"VMware";
    if (is_placeholder_smbios_value(product)) product = L"Virtual Machine";
  } else if (contains_ci(combined, L"virtualbox") || contains_ci(combined, L"oracle")) {
    manufacturer = L"Oracle VirtualBox";
    if (is_placeholder_smbios_value(product)) product = L"Virtual Machine";
  } else if (contains_ci(combined, L"qemu") || contains_ci(combined, L"kvm")) {
    manufacturer = contains_ci(combined, L"kvm") ? L"KVM" : L"QEMU";
    if (is_placeholder_smbios_value(product)) product = L"Virtual Machine";
  } else if (contains_ci(combined, L"xen")) {
    manufacturer = L"Xen";
    if (is_placeholder_smbios_value(product)) product = L"Virtual Machine";
  } else if (contains_ci(combined, L"parallels")) {
    manufacturer = L"Parallels";
    if (is_placeholder_smbios_value(product)) product = L"Virtual Machine";
  }
}

static void capture_motherboard(MachineDetails& out) {
  const DWORD RSMB = 0x424D5352;  // 'RSMB' little-endian
  DWORD bufSize = GetSystemFirmwareTable(RSMB, 0, nullptr, 0);
  if (bufSize == 0 || bufSize < sizeof(RawSMBIOSDataHeader)) return;
  std::vector<char> buf(bufSize);
  DWORD written = GetSystemFirmwareTable(RSMB, 0, buf.data(), bufSize);
  if (written != bufSize || written < sizeof(RawSMBIOSDataHeader)) return;

  const RawSMBIOSDataHeader* hdr = reinterpret_cast<const RawSMBIOSDataHeader*>(buf.data());
  const char* tableEnd = buf.data() + 8 + hdr->length;
  if (tableEnd > buf.data() + bufSize) return;

  const char* p = buf.data() + 8;
  std::wstring systemManufacturer;
  std::wstring systemProduct;
  std::wstring systemSerial;
  while (p + 4 <= tableEnd) {
    uint8_t type = static_cast<uint8_t>(p[0]);
    uint8_t len = static_cast<uint8_t>(p[1]);
    if (len < 4) break;
    if ((type == 1 && len >= 8) || (type == 2 && len >= 8)) {
      uint8_t manufacturerIdx = static_cast<uint8_t>(p[4]);
      uint8_t productIdx = static_cast<uint8_t>(p[5]);
      uint8_t serialIdx = static_cast<uint8_t>(p[7]);
      const char* stringsStart = p + len;
      const char* stringsEnd = stringsStart;
      while (stringsEnd + 1 < tableEnd && (stringsEnd[0] != '\0' || stringsEnd[1] != '\0'))
        ++stringsEnd;
      if (stringsEnd + 1 <= tableEnd && stringsEnd[0] == '\0' && stringsEnd[1] == '\0')
        stringsEnd += 2;
      else
        stringsEnd = tableEnd;
      if (type == 1) {
        systemManufacturer = narrow_to_wide_trim(get_smbios_string(stringsStart, stringsEnd, manufacturerIdx));
        systemProduct = narrow_to_wide_trim(get_smbios_string(stringsStart, stringsEnd, productIdx));
        systemSerial = narrow_to_wide_trim(get_smbios_string(stringsStart, stringsEnd, serialIdx));
      } else {
        out.motherboardManufacturer = narrow_to_wide_trim(get_smbios_string(stringsStart, stringsEnd, manufacturerIdx));
        out.motherboardProduct = narrow_to_wide_trim(get_smbios_string(stringsStart, stringsEnd, productIdx));
        out.motherboardSerial = narrow_to_wide_trim(get_smbios_string(stringsStart, stringsEnd, serialIdx));
      }
    }
    p += len;
    while (p < tableEnd && (p[0] != '\0' || (p + 1 < tableEnd && p[1] != '\0'))) ++p;
    if (p + 1 < tableEnd) p += 2;
  }

  normalize_virtual_platform(out.motherboardManufacturer, out.motherboardProduct);
  normalize_virtual_platform(systemManufacturer, systemProduct);
  const bool baseboardMissingIdentity =
      is_placeholder_smbios_value(out.motherboardManufacturer) &&
      is_placeholder_smbios_value(out.motherboardProduct);
  if (baseboardMissingIdentity &&
      (!is_placeholder_smbios_value(systemManufacturer) || !is_placeholder_smbios_value(systemProduct))) {
    out.motherboardManufacturer = is_placeholder_smbios_value(systemManufacturer) ? L"Virtual Machine" : systemManufacturer;
    out.motherboardProduct = is_placeholder_smbios_value(systemProduct) ? L"Virtual Machine" : systemProduct;
    out.motherboardSerial = is_placeholder_smbios_value(systemSerial) ? L"" : systemSerial;
  } else {
    if (is_placeholder_smbios_value(out.motherboardManufacturer)) out.motherboardManufacturer.clear();
    if (is_placeholder_smbios_value(out.motherboardProduct)) out.motherboardProduct.clear();
    if (is_placeholder_smbios_value(out.motherboardSerial)) out.motherboardSerial.clear();
  }
}

// Get primary mount point for a volume GUID path (e.g. "C:\"). Returns volume path if no mount.
static std::wstring get_volume_mount_point(const std::wstring& volumePath) {
  std::wstring path = volumePath;
  if (path.empty()) return L"";
  if (path.back() != L'\\') path += L'\\';
  DWORD required = 0;
  // First call with a 0-length buffer to get required size.
  (void)GetVolumePathNamesForVolumeNameW(path.c_str(), nullptr, 0, &required);
  if (required == 0)
    return path;
  std::vector<wchar_t> buf((size_t)required + 1, 0);
  if (!GetVolumePathNamesForVolumeNameW(path.c_str(), buf.data(), (DWORD)buf.size(), &required))
    return path;
  if (buf[0]) return std::wstring(buf.data());
  return path;
}

static void format_size_g(uint64_t bytes, std::wostringstream& out) {
  uint64_t g = bytes / (1024 * 1024 * 1024);
  if (g > 0) { out << g << L"G"; return; }
  uint64_t m = bytes / (1024 * 1024);
  if (m > 0) { out << m << L"M"; return; }
  out << bytes;
}

static void capture_physical_disks_and_volumes(MachineDetails& out) {
  std::wostringstream disksOut;
  std::wostringstream volsOut;
  wchar_t winDir[MAX_PATH] = {};
  UINT n = GetWindowsDirectoryW(winDir, (UINT)std::size(winDir));
  if (n == 0 || n >= (UINT)std::size(winDir)) {
    Log::Warn("recovery", "GetWindowsDirectoryW failed; system volume detection may be incomplete");
    winDir[0] = 0;
  }
  std::wstring systemVol = L"";
  if (winDir[0] && winDir[1] == L':') systemVol = std::wstring(winDir, 2);

  uint32_t consecutiveFailures = 0;
  const uint32_t maxDisks = 64;
  const uint32_t maxConsecutiveFailures = 4;
  for (uint32_t i = 0; i < maxDisks && consecutiveFailures < maxConsecutiveFailures; ++i) {
    DiskLayout layout;
    try {
      layout = ReadDiskLayout(i);
    } catch (...) {
      ++consecutiveFailures;
      continue;
    }
    consecutiveFailures = 0;
    uint64_t diskSize = GetDiskSizeBytes(i);
    std::wstring styleStr = layout.isGpt ? L"GPT" : L"MBR";
    std::vector<std::wstring> volPaths = EnumerateVolumesOnDisk(i);
    std::wstring mounts;
    for (size_t v = 0; v < volPaths.size(); ++v) {
      std::wstring mount = get_volume_mount_point(volPaths[v]);
      if (mount.size() >= 2 && mount[1] == L':') mount = mount.substr(0, 2);
      if (!mounts.empty()) mounts += L", ";
      mounts += mount;
      std::wstring fsName;
      uint64_t totalBytes = 0;
      if (GetVolumeInfo(volPaths[v], fsName, totalBytes)) {
        if (!volsOut.str().empty()) volsOut << L'\n';
        std::wostringstream sizeStr;
        format_size_g(totalBytes, sizeStr);
        volsOut << mount << L'\t' << fsName << L'\t' << sizeStr.str() << L'\t' << i;
      }
    }
    if (!disksOut.str().empty()) disksOut << L'\n';
    std::wostringstream sizeStr;
    format_size_g(diskSize, sizeStr);
    disksOut << i << L'\t' << styleStr << L'\t' << sizeStr.str() << L'\t' << mounts;
  }

  out.physicalDisks = disksOut.str();
  out.volumes = volsOut.str();
  out.systemVolume = systemVol;

  FIRMWARE_TYPE ft = FirmwareTypeUnknown;
  if (GetFirmwareType(&ft) && ft == FirmwareTypeUefi) {
    for (uint32_t i = 0; i < 32; ++i) {
      uint64_t espOff = 0, espLen = 0;
      if (!FindEspPartition(i, espOff, espLen)) continue;
      try {
        DiskLayout layout = ReadDiskLayout(i);
        for (const auto& p : layout.parts) {
          if (p.startOffset == espOff) {
            std::wostringstream esp;
            esp << L"Disk" << i << L" Part" << p.number << L" (EFI)";
            out.efiPartition = esp.str();
            break;
          }
        }
      } catch (...) {}
      if (!out.efiPartition.empty()) break;
    }
  }
}

} // namespace

bool CaptureMachineDetails(MachineDetails& out, bool includeDisks) {
  out = MachineDetails{};
  out.captureTimeIso = iso_utc_now();

  wchar_t buf[256] = {};
  DWORD len = (DWORD)std::size(buf);
  if (GetComputerNameExW(ComputerNameNetBIOS, buf, &len)) out.computerName = buf;
  len = (DWORD)std::size(buf);
  if (GetComputerNameExW(ComputerNamePhysicalNetBIOS, buf, &len)) out.computerNamePhysicalNetBIOS = buf;
  len = (DWORD)std::size(buf);
  if (GetComputerNameExW(ComputerNameDnsHostname, buf, &len)) out.dnsHostName = buf;
  len = (DWORD)std::size(buf);
  if (GetComputerNameExW(ComputerNameDnsDomain, buf, &len)) out.domainName = buf;

  capture_os_info(out);
  out.networkAdapters = capture_network_adapters();
  out.gpus = capture_gpus();
  out.bootType = capture_boot_type();
  capture_motherboard(out);
  if (includeDisks) capture_physical_disks_and_volumes(out);
  return true;
}

namespace {

const wchar_t kRecoverySubkey[] = L"SOFTWARE\\bsafe\\RecoveryInfo";
const wchar_t kDestinationsSubkey[] = L"SOFTWARE\\bsafe\\Destinations";

bool OpenRecoveryKey(bool create, HKEY& out) {
  HKEY h = nullptr;
  LONG r = RegOpenKeyExW(HKEY_LOCAL_MACHINE, kRecoverySubkey, 0, KEY_READ | (create ? KEY_WRITE : 0), &h);
  if (r == ERROR_FILE_NOT_FOUND && create)
    r = RegCreateKeyExW(HKEY_LOCAL_MACHINE, kRecoverySubkey, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_READ | KEY_WRITE, nullptr, &h, nullptr);
  out = (r == ERROR_SUCCESS) ? h : nullptr;
  return (r == ERROR_SUCCESS);
}

bool OpenDestinationsKey(bool create, HKEY& out) {
  HKEY h = nullptr;
  LONG r = RegOpenKeyExW(HKEY_LOCAL_MACHINE, kDestinationsSubkey, 0, KEY_READ | (create ? KEY_WRITE : 0), &h);
  if (r == ERROR_FILE_NOT_FOUND && create)
    r = RegCreateKeyExW(HKEY_LOCAL_MACHINE, kDestinationsSubkey, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_READ | KEY_WRITE, nullptr, &h, nullptr);
  out = (r == ERROR_SUCCESS) ? h : nullptr;
  return (r == ERROR_SUCCESS);
}

} // namespace

void EnsureRecoveryRegistryKeys() {
  HKEY h = nullptr;
  OpenRecoveryKey(true, h);
  if (h) RegCloseKey(h);
  OpenDestinationsKey(true, h);
  if (h) RegCloseKey(h);
}

uint64_t GetRepoDirectorySizeBytes(const fs::path& repoRoot) {
  std::error_code ec;
  if (!fs::exists(repoRoot, ec) || !fs::is_directory(repoRoot, ec)) return 0;
  uint64_t total = 0;
  try {
    for (auto it = fs::recursive_directory_iterator(repoRoot, fs::directory_options::skip_permission_denied, ec);
         it != fs::recursive_directory_iterator(); it.increment(ec)) {
      if (ec) break;
      if (it->is_regular_file(ec)) {
        auto sz = fs::file_size(it->path(), ec);
        if (!ec && sz != static_cast<uintmax_t>(-1)) total += static_cast<uint64_t>(sz);
      }
    }
  } catch (...) { return total; }
  return total;
}

bool GetVolumeSpaceForPath(const fs::path& path, uint64_t& freeBytesOut, uint64_t& totalBytesOut) {
  std::wstring p = path.wstring();
  if (p.empty()) return false;
  if (p.back() != L'/' && p.back() != L'\\') p += L'\\';
  ULARGE_INTEGER freeBytes = {}, total = {}, totalFree = {};
  if (!GetDiskFreeSpaceExW(p.c_str(), &freeBytes, &total, &totalFree)) return false;
  freeBytesOut = (uint64_t)freeBytes.QuadPart;
  totalBytesOut = (uint64_t)total.QuadPart;
  return true;
}

static std::string xml_escape(const std::string& s) {
  std::string out;
  for (char c : s) {
    if (c == '&') out += "&amp;";
    else if (c == '<') out += "&lt;";
    else if (c == '>') out += "&gt;";
    else if (c == '"') out += "&quot;";
    else if (c == '\'') out += "&apos;";
    else out += c;
  }
  return out;
}

static std::string xml_unescape(const std::string& s) {
  std::string out;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '&' && i + 1 < s.size()) {
      if (s.compare(i, 5, "&amp;") == 0) { out += '&'; i += 4; }
      else if (s.compare(i, 4, "&lt;") == 0) { out += '<'; i += 3; }
      else if (s.compare(i, 4, "&gt;") == 0) { out += '>'; i += 3; }
      else if (s.compare(i, 6, "&quot;") == 0) { out += '"'; i += 5; }
      else if (s.compare(i, 6, "&apos;") == 0) { out += '\''; i += 5; }
      else out += s[i];
    } else out += s[i];
  }
  return out;
}

static std::string extract_xml_content(const std::string& xml, const char* tag) {
  std::string open = std::string("<") + tag + ">";
  std::string close = std::string("</") + tag + ">";
  size_t a = xml.find(open);
  if (a == std::string::npos) return "";
  a += open.size();
  size_t b = xml.find(close, a);
  if (b == std::string::npos) return "";
  return xml.substr(a, b - a);
}

static void trim(std::string& s) {
  while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
  size_t i = 0;
  while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
  if (i) s = s.substr(i);
}

static std::string to_lower_ascii(std::string s) {
  for (char& c : s) {
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
  }
  return s;
}

static std::string parse_plan_attr(const std::string& tagOpen, const char* attr) {
  std::string key = std::string(attr) + "=\"";
  size_t p = tagOpen.find(key);
  if (p == std::string::npos) return "";
  p += key.size();
  size_t e = tagOpen.find('"', p);
  if (e == std::string::npos) return "";
  return xml_unescape(tagOpen.substr(p, e - p));
}

static std::wstring trim_w(const std::wstring& s) {
  size_t b = 0;
  while (b < s.size() && (s[b] == L' ' || s[b] == L'\t' || s[b] == L'\r' || s[b] == L'\n')) ++b;
  size_t e = s.size();
  while (e > b && (s[e - 1] == L' ' || s[e - 1] == L'\t' || s[e - 1] == L'\r' || s[e - 1] == L'\n')) --e;
  return s.substr(b, e - b);
}

static bool parse_disk_token(const std::wstring& token, uint32_t& outIndex) {
  const std::wstring t = trim_w(token);
  if (t.size() < 6) return false;
  std::wstring prefix = t.substr(0, 5);
  for (wchar_t& c : prefix) {
    if (c >= L'A' && c <= L'Z') c = (wchar_t)(c - L'A' + L'a');
  }
  if (prefix != L"disk:") return false;
  wchar_t* end = nullptr;
  unsigned long idx = std::wcstoul(t.c_str() + 5, &end, 10);
  if (end == t.c_str() + 5 || idx > 255) return false;
  outIndex = (uint32_t)idx;
  return true;
}

void ApplyVolumeFieldToPlan(BackupPlan& p) {
  std::wstring volField = trim_w(p.volume);
  if (volField.empty()) {
    p.diskIndices.clear();
    if (p.hasDisk) p.diskIndices.push_back(p.diskIndex);
    return;
  }

  p.diskIndices.clear();
  p.hasDisk = false;
  p.diskIndex = 0;

  std::vector<std::wstring> letterVols;
  std::vector<uint32_t> disks;
  size_t start = 0;
  while (start <= volField.size()) {
    size_t comma = volField.find(L',', start);
    std::wstring part = trim_w(volField.substr(start, comma == std::wstring::npos ? std::wstring::npos : comma - start));
    if (!part.empty()) {
      uint32_t diskIdx = 0;
      if (parse_disk_token(part, diskIdx)) {
        if (std::find(disks.begin(), disks.end(), diskIdx) == disks.end()) disks.push_back(diskIdx);
      } else {
        letterVols.push_back(part);
      }
    }
    if (comma == std::wstring::npos) break;
    start = comma + 1;
  }

  if (!disks.empty()) {
    p.hasDisk = true;
    p.diskIndices = disks;
    p.diskIndex = disks.front();
    std::wstring canon;
    for (size_t i = 0; i < disks.size(); ++i) {
      if (i) canon += L",";
      canon += L"disk:" + std::to_wstring(disks[i]);
    }
    p.volume = canon;
    return;
  }

  if (!letterVols.empty()) {
    std::wstring canon;
    for (size_t i = 0; i < letterVols.size(); ++i) {
      if (i) canon += L",";
      canon += letterVols[i];
    }
    p.volume = canon;
  }
}

std::vector<uint32_t> GetPlanDiskIndices(const BackupPlan& p) {
  if (!p.diskIndices.empty()) return p.diskIndices;
  BackupPlan tmp = p;
  ApplyVolumeFieldToPlan(tmp);
  if (!tmp.diskIndices.empty()) return tmp.diskIndices;
  if (p.hasDisk) return {p.diskIndex};
  return {};
}

static std::string plans_to_xml(const std::vector<BackupPlan>& plans) {
  std::ostringstream o;
  o << "<plans>\n";
  for (const auto& p : plans) {
    o << "<plan name=\"" << xml_escape(p.name) << "\" type=\"" << xml_escape(p.type)
      << "\" enabled=\"" << (p.enabled ? "1" : "0") << "\">\n";
    if (!p.repoPath.empty()) o << "<repo>" << xml_escape(narrow(p.repoPath)) << "</repo>\n";
    if (p.hasDisk) o << "<diskIndex>" << p.diskIndex << "</diskIndex>\n";
    if (!p.volume.empty()) o << "<volume>" << xml_escape(narrow(p.volume)) << "</volume>\n";
    if (p.encrypt) o << "<encrypt>1</encrypt>\n";
    if (p.noVss) o << "<noVss>1</noVss>\n";
    if (p.includeTransient) o << "<includeTransient>1</includeTransient>\n";
    o << "<keepDays>" << p.keepDays << "</keepDays>\n";
    o << "<keepLatest>" << (p.keepLatest ? "1" : "0") << "</keepLatest>\n";
    if (!p.scheduleMode.empty()) o << "<scheduleMode>" << xml_escape(p.scheduleMode) << "</scheduleMode>\n";
    if (!p.scheduleTimeUtc.empty()) o << "<scheduleTimeUtc>" << xml_escape(p.scheduleTimeUtc) << "</scheduleTimeUtc>\n";
    o << "</plan>\n";
  }
  o << "</plans>\n";
  return o.str();
}

static bool parse_plans_xml(const std::string& xml, std::vector<BackupPlan>& outPlans) {
  outPlans.clear();
  std::string block = extract_xml_content(xml, "plans");
  if (block.empty()) return true;  // empty <plans></plans> is valid (no plans yet)
  size_t pos = 0;
  while (true) {
    size_t open = block.find("<plan ", pos);
    if (open == std::string::npos) break;
    size_t openEnd = block.find('>', open);
    if (openEnd == std::string::npos) break;
    size_t close = block.find("</plan>", openEnd + 1);
    if (close == std::string::npos) break;

    std::string openTag = block.substr(open, openEnd - open + 1);
    std::string body = block.substr(openEnd + 1, close - (openEnd + 1));
    BackupPlan p;
    p.name = parse_plan_attr(openTag, "name");
    p.type = to_lower_ascii(parse_plan_attr(openTag, "type"));
    std::string enabledAttr = to_lower_ascii(parse_plan_attr(openTag, "enabled"));
    p.enabled = !(enabledAttr == "0" || enabledAttr == "false" || enabledAttr == "no");
    if (p.type.empty()) p.type = "incremental";

    p.repoPath = widen(xml_unescape(extract_xml_content(body, "repo")));
    std::string diskIndexStr = extract_xml_content(body, "diskIndex");
    p.volume = widen(xml_unescape(extract_xml_content(body, "volume")));
    std::string encryptStr = to_lower_ascii(extract_xml_content(body, "encrypt"));
    p.encrypt = (encryptStr == "1" || encryptStr == "true" || encryptStr == "yes");
    std::string noVssStr = to_lower_ascii(extract_xml_content(body, "noVss"));
    p.noVss = (noVssStr == "1" || noVssStr == "true" || noVssStr == "yes");
    std::string includeTransientStr = to_lower_ascii(extract_xml_content(body, "includeTransient"));
    p.includeTransient = (includeTransientStr == "1" || includeTransientStr == "true" || includeTransientStr == "yes");
    std::string keepDaysStr = extract_xml_content(body, "keepDays");
    std::string keepLatestStr = to_lower_ascii(extract_xml_content(body, "keepLatest"));
    p.scheduleMode = to_lower_ascii(extract_xml_content(body, "scheduleMode"));
    p.scheduleTimeUtc = extract_xml_content(body, "scheduleTimeUtc");
    trim(diskIndexStr);
    trim(keepDaysStr);
    trim(keepLatestStr);
    trim(p.scheduleMode);
    trim(p.scheduleTimeUtc);
    try {
      if (!diskIndexStr.empty()) {
        p.diskIndex = (uint32_t)std::stoul(diskIndexStr);
        p.hasDisk = true;
        if (p.diskIndices.empty()) p.diskIndices.push_back(p.diskIndex);
      }
    } catch (...) {}
    try {
      if (!keepDaysStr.empty()) p.keepDays = (uint32_t)std::stoul(keepDaysStr);
    } catch (...) {}
    p.keepLatest = (keepLatestStr == "1" || keepLatestStr == "true" || keepLatestStr == "yes");
    if (p.scheduleMode.empty()) p.scheduleMode = "none";
    if (!p.name.empty()) {
      ApplyVolumeFieldToPlan(p);
      outPlans.push_back(p);
    }
    pos = close + 7;
  }
  return true;
}

void SetRepoPasswordSourceForBst(const std::string& passwordSource) {
  std::lock_guard<std::mutex> lock(g_repoDbMtx);
  g_repoPasswordSource = passwordSource;
}

fs::path RepoDatabasePath(const fs::path& repoRoot) {
  return IsRepoEncrypted(repoRoot) ? encrypted_bse_path(repoRoot) : bst_path(repoRoot);
}

bool ReadRepoDatabaseXml(const fs::path& repoRoot, std::string& xmlOut) {
  std::lock_guard<std::mutex> lock(g_repoDbMtx);
  BstFileLock fl(repoRoot);
  if (!fl.ok()) return false;
  if (IsRepoEncrypted(repoRoot)) {
    const fs::path bse = encrypted_bse_path(repoRoot);
    std::error_code ec;
    if (fs::exists(bse, ec)) {
      std::string bin;
      if (!read_file_all(bse, bin)) return false;
      if (decrypt_bse_payload(repoRoot, bin, xmlOut)) return true;
      // Do not silently downgrade to plain bst when encrypted payload exists but is unreadable.
      return false;
    }
    // No bse yet (e.g. SaveDetails wrote plaintext bst, then repo.encrypted was created). Merge
    // from bst on first encrypted DB write instead of seeding an empty document.
    return read_file_all(bst_path(repoRoot), xmlOut);
  }
  return read_file_all(bst_path(repoRoot), xmlOut);
}

static bool ReadRepoDatabaseXmlUnlocked(const fs::path& repoRoot, std::string& xmlOut) {
  if (IsRepoEncrypted(repoRoot)) {
    const fs::path bse = encrypted_bse_path(repoRoot);
    std::error_code ec;
    if (fs::exists(bse, ec)) {
      std::string bin;
      if (!read_file_all(bse, bin)) return false;
      if (decrypt_bse_payload(repoRoot, bin, xmlOut)) return true;
      // Do not silently downgrade to plain bst when encrypted payload exists but is unreadable.
      return false;
    }
    return read_file_all(bst_path(repoRoot), xmlOut);
  }
  return read_file_all(bst_path(repoRoot), xmlOut);
}

bool WriteRepoDatabaseXml(const fs::path& repoRoot, const std::string& xml) {
  std::lock_guard<std::mutex> lock(g_repoDbMtx);
  BstFileLock fl(repoRoot);
  if (!fl.ok()) return false;
  if (IsRepoEncrypted(repoRoot)) {
    std::string bin;
    if (!encrypt_bse_payload(repoRoot, xml, bin)) return false;
    const fs::path bse = encrypted_bse_path(repoRoot);
    if (!write_file_all(bse, bin)) return false;
    std::error_code ec;
    fs::remove(bst_path(repoRoot), ec);
    return true;
  }
  return write_file_all(bst_path(repoRoot), xml);
}

static bool WriteRepoDatabaseXmlUnlocked(const fs::path& repoRoot, const std::string& xml) {
  if (IsRepoEncrypted(repoRoot)) {
    std::string bin;
    if (!encrypt_bse_payload(repoRoot, xml, bin)) return false;
    const fs::path bse = encrypted_bse_path(repoRoot);
    if (!write_file_all(bse, bin)) return false;
    std::error_code ec;
    fs::remove(bst_path(repoRoot), ec);
    return true;
  }
  return write_file_all(bst_path(repoRoot), xml);
}

static std::string repo_database_seed_xml() {
  return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<bsafe>\n<latest></latest>\n</bsafe>\n";
}

static bool MutateRepoDatabaseXmlLocked(
    const fs::path& repoRoot,
    bool seedIfMissing,
    const std::function<bool(std::string&)>& mutator) {
  std::lock_guard<std::mutex> lock(g_repoDbMtx);
  BstFileLock fl(repoRoot);
  if (!fl.ok()) return false;
  std::string xml;
  if (!ReadRepoDatabaseXmlUnlocked(repoRoot, xml)) {
    if (!seedIfMissing) return false;
    xml = repo_database_seed_xml();
  }
  if (!mutator(xml)) return false;
  return WriteRepoDatabaseXmlUnlocked(repoRoot, xml);
}

bool ReadBitLockerKeysFromRepo(const fs::path& repoRoot, std::vector<std::string>& outEntries) {
  outEntries.clear();
  std::string xml;
  if (!ReadRepoDatabaseXml(repoRoot, xml)) return false;
  std::string block = extract_xml_content(xml, "bitlocker");
  if (block.empty()) return false;
  size_t pos = 0;
  while (true) {
    size_t a = block.find("<entry>", pos);
    if (a == std::string::npos) break;
    a += 7;
    size_t b = block.find("</entry>", a);
    if (b == std::string::npos) break;
    std::string s = xml_unescape(block.substr(a, b - a));
    trim(s);
    if (!s.empty()) outEntries.push_back(s);
    pos = b + 8;
  }
  return !outEntries.empty();
}

bool UpdateBitLockerKeysInRepo(const fs::path& repoRoot, const std::vector<std::string>& entries) {
  return MutateRepoDatabaseXmlLocked(repoRoot, true, [&](std::string& xml) {
    std::ostringstream sec;
    if (!entries.empty()) {
      sec << "<bitlocker>\n";
      for (const auto& e : entries) sec << "<entry>" << xml_escape(e) << "</entry>\n";
      sec << "</bitlocker>\n";
    }
    const std::string newSection = sec.str();

    const std::string openTag = "<bitlocker>";
    const std::string closeTag = "</bitlocker>";
    size_t before = xml.find(openTag);
    size_t after = xml.find(closeTag, before == std::string::npos ? 0 : before);
    if (before != std::string::npos && after != std::string::npos) {
      after += closeTag.size();
      if (after < xml.size() && xml[after] == '\n') ++after;
      xml = xml.substr(0, before) + newSection + xml.substr(after);
      return true;
    }
    size_t bsafeEnd = xml.rfind("</bsafe>");
    if (bsafeEnd == std::string::npos) return false;
    xml = xml.substr(0, bsafeEnd) + newSection + xml.substr(bsafeEnd);
    return true;
  });
}

std::wstring ReadLatestFromBst(const fs::path& repoRoot) {
  std::string xml;
  if (!ReadRepoDatabaseXml(repoRoot, xml)) return L"";
  std::string raw = extract_xml_content(xml, "latest");
  trim(raw);
  if (raw.empty()) return L"";
  return widen(xml_unescape(raw));
}

std::string ReadBackupStateFromBst(const fs::path& repoRoot) {
  std::string xml;
  if (!ReadRepoDatabaseXml(repoRoot, xml)) return "";
  std::string raw = extract_xml_content(xml, "backup_state");
  trim(raw);
  return raw;
}

bool UpdateBackupStateInBst(const fs::path& repoRoot, const std::string& state) {
  const std::string newContent = xml_escape(state);
  return MutateRepoDatabaseXmlLocked(repoRoot, false, [&](std::string& xml) {
    const std::string openTag = "<backup_state>";
    const std::string closeTag = "</backup_state>";
    size_t before = xml.find(openTag);
    size_t after = xml.find(closeTag, before == std::string::npos ? 0 : before);
    if (before != std::string::npos && after != std::string::npos) {
      after += closeTag.size();
      xml = xml.substr(0, before) + openTag + newContent + closeTag + "\n" + xml.substr(after);
      return true;
    }
    size_t bsafeEnd = xml.rfind("</bsafe>");
    if (bsafeEnd == std::string::npos) return false;
    xml = xml.substr(0, bsafeEnd) + openTag + newContent + closeTag + "\n" + xml.substr(bsafeEnd);
    return true;
  });
}

bool UpdateLatestInBst(const fs::path& repoRoot, const fs::path& manifestFileName) {
  const std::string newContent = xml_escape(narrow(manifestFileName.filename().wstring()));
  return MutateRepoDatabaseXmlLocked(repoRoot, true, [&](std::string& xml) {
    const std::string openTag = "<latest>";
    const std::string closeTag = "</latest>";
    size_t before = xml.find(openTag);
    size_t after = xml.find(closeTag, before == std::string::npos ? 0 : before);
    if (before == std::string::npos || after == std::string::npos) {
      size_t bsafeEnd = xml.rfind("</bsafe>");
      if (bsafeEnd == std::string::npos) return false;
      xml = xml.substr(0, bsafeEnd) + "<latest>" + newContent + "</latest>\n" + xml.substr(bsafeEnd);
      return true;
    }
    after += closeTag.size();
    xml = xml.substr(0, before) + openTag + newContent + closeTag + "\n" + xml.substr(after);
    return true;
  });
}

bool ReadRetentionFromBst(const fs::path& repoRoot, uint32_t& keepDaysOut, bool& keepLatestOut) {
  std::string xml;
  if (!ReadRepoDatabaseXml(repoRoot, xml)) return false;
  const std::string block = extract_xml_content(xml, "retention");
  if (block.empty()) return false;
  std::string keepDaysStr = extract_xml_content(block, "keepDays");
  std::string keepLatestStr = extract_xml_content(block, "keepLatest");
  trim(keepDaysStr);
  trim(keepLatestStr);
  if (keepDaysStr.empty()) return false;
  unsigned long val = 0;
  try { val = std::stoul(keepDaysStr); } catch (...) { return false; }
  if (val > 0xFFFFFFFFu) return false;
  keepDaysOut = static_cast<uint32_t>(val);
  keepLatestOut = (keepLatestStr == "1" || keepLatestStr == "true" || keepLatestStr == "yes");
  return true;
}

bool UpdateRetentionInBst(const fs::path& repoRoot, uint32_t keepDays, bool keepLatest) {
  // SAFETY (B2): never persist a 0-day retention. A 0 here would silently prune
  // every snapshot the next time GC runs.
  if (keepDays == 0) keepDays = 1;
  const std::string newRetention = "<retention>\n<keepDays>" + std::to_string(keepDays) + "</keepDays>\n<keepLatest>" + (keepLatest ? "1" : "0") + "</keepLatest>\n</retention>\n";
  return MutateRepoDatabaseXmlLocked(repoRoot, true, [&](std::string& xml) {
    const std::string openTag = "<retention>";
    const std::string closeTag = "</retention>";
    size_t before = xml.find(openTag);
    size_t after = xml.find(closeTag, before == std::string::npos ? 0 : before);
    if (before == std::string::npos || after == std::string::npos) {
      size_t bsafeEnd = xml.rfind("</bsafe>");
      if (bsafeEnd == std::string::npos) return false;
      xml = xml.substr(0, bsafeEnd) + newRetention + xml.substr(bsafeEnd);
      return true;
    }
    after += closeTag.size();
    xml = xml.substr(0, before) + newRetention + xml.substr(after);
    return true;
  });
}

bool ReadBackupExcludeFromBst(const fs::path& repoRoot, BackupExcludePolicy& out) {
  out = BackupExcludePolicy{};
  std::string xml;
  if (!ReadRepoDatabaseXml(repoRoot, xml)) return false;

  std::string block = extract_xml_content(xml, "backup_exclude");
  if (block.empty()) return false;

  std::string noTransientStr = to_lower_ascii(extract_xml_content(block, "no_transient"));
  trim(noTransientStr);
  out.noTransient = (noTransientStr == "1" || noTransientStr == "true" || noTransientStr == "yes");

  std::string idsCsv = extract_xml_content(block, "ids");
  trim(idsCsv);
  if (!idsCsv.empty()) {
    std::string tok;
    for (char c : idsCsv) {
      if (c == ',' || c == ';') {
        trim(tok);
        if (!tok.empty()) {
          try { out.excludeIds.push_back((int)std::stoi(tok)); } catch (...) {}
        }
        tok.clear();
      } else {
        tok.push_back(c);
      }
    }
    trim(tok);
    if (!tok.empty()) {
      try { out.excludeIds.push_back((int)std::stoi(tok)); } catch (...) {}
    }
  }

  std::string pathsBlock = extract_xml_content(block, "paths");
  if (!pathsBlock.empty()) {
    size_t pos = 0;
    while (true) {
      size_t a = pathsBlock.find("<path>", pos);
      if (a == std::string::npos) break;
      a += 6;
      size_t b = pathsBlock.find("</path>", a);
      if (b == std::string::npos) break;
      std::string s = xml_unescape(pathsBlock.substr(a, b - a));
      trim(s);
      if (!s.empty()) out.excludePaths.push_back(s);
      pos = b + 7;
    }
  }

  return true;
}

bool UpdateBackupExcludeInBst(const fs::path& repoRoot, const BackupExcludePolicy& policy) {
  std::ostringstream sec;
  sec << "<backup_exclude>\n";
  sec << "<no_transient>" << (policy.noTransient ? "1" : "0") << "</no_transient>\n";
  if (!policy.excludeIds.empty()) {
    sec << "<ids>";
    for (size_t i = 0; i < policy.excludeIds.size(); ++i) {
      if (i) sec << ",";
      sec << policy.excludeIds[i];
    }
    sec << "</ids>\n";
  } else {
    sec << "<ids></ids>\n";
  }
  sec << "<paths>\n";
  for (const auto& s : policy.excludePaths) {
    sec << "<path>" << xml_escape(s) << "</path>\n";
  }
  sec << "</paths>\n";
  sec << "</backup_exclude>\n";
  const std::string newSection = sec.str();

  return MutateRepoDatabaseXmlLocked(repoRoot, true, [&](std::string& xml) {
    const std::string openTag = "<backup_exclude>";
    const std::string closeTag = "</backup_exclude>";
    size_t before = xml.find(openTag);
    size_t after = xml.find(closeTag, before == std::string::npos ? 0 : before);
    if (before != std::string::npos && after != std::string::npos) {
      after += closeTag.size();
      if (after < xml.size() && xml[after] == '\n') ++after;
      xml = xml.substr(0, before) + newSection + xml.substr(after);
      return true;
    }
    size_t bsafeEnd = xml.rfind("</bsafe>");
    if (bsafeEnd == std::string::npos) return false;
    xml = xml.substr(0, bsafeEnd) + newSection + xml.substr(bsafeEnd);
    return true;
  });
}

bool ReadUsnStateFromBst(const fs::path& repoRoot, const std::wstring& safeVolumeName,
                         uint64_t& journalIdOut, uint64_t& nextUsnOut) {
  journalIdOut = 0;
  nextUsnOut = 0;
  std::string xml;
  if (!ReadRepoDatabaseXml(repoRoot, xml)) return false;

  // Find <usn> section, then find <vol name="safeVolumeName"> within it
  std::string usnBlock = extract_xml_content(xml, "usn");
  if (usnBlock.empty()) return false;

  std::string nameAttr = "name=\"" + xml_escape(narrow(safeVolumeName)) + "\"";
  std::string volOpen = "<vol " + nameAttr + ">";
  size_t pos = usnBlock.find(volOpen);
  if (pos == std::string::npos) return false;
  size_t start = pos + volOpen.size();
  size_t end = usnBlock.find("</vol>", start);
  if (end == std::string::npos) return false;
  std::string volBlock = usnBlock.substr(start, end - start);

  std::string jidStr = extract_xml_content(volBlock, "journal_id");
  std::string nusnStr = extract_xml_content(volBlock, "next_usn");
  trim(jidStr);
  trim(nusnStr);
  if (jidStr.empty() || nusnStr.empty()) return false;
  try {
    journalIdOut = std::stoull(jidStr);
    nextUsnOut = std::stoull(nusnStr);
  } catch (...) { return false; }
  return (journalIdOut != 0 && nextUsnOut != 0);
}

bool UpdateUsnStateInBst(const fs::path& repoRoot, const std::wstring& safeVolumeName,
                         uint64_t journalId, uint64_t nextUsn) {
  std::string safeName = xml_escape(narrow(safeVolumeName));
  std::string volEntry = "<vol name=\"" + safeName + "\">"
    "<journal_id>" + std::to_string(journalId) + "</journal_id>"
    "<next_usn>" + std::to_string(nextUsn) + "</next_usn>"
    "</vol>\n";
  return MutateRepoDatabaseXmlLocked(repoRoot, true, [&](std::string& xml) {
    // Remove existing vol entry for this volume name if present.
    std::string volOpen = "<vol name=\"" + safeName + "\">";
    size_t usnStart = xml.find("<usn>");
    size_t usnEnd = xml.find("</usn>");

    if (usnStart != std::string::npos && usnEnd != std::string::npos) {
      // usn section exists; replace or append the vol entry.
      size_t searchStart = usnStart + 5; // after "<usn>"
      size_t volPos = xml.find(volOpen, searchStart);
      if (volPos != std::string::npos && volPos < usnEnd) {
        // Replace existing vol entry.
        size_t volClose = xml.find("</vol>", volPos);
        if (volClose != std::string::npos && volClose < usnEnd) {
          size_t replaceEnd = volClose + 6; // after "</vol>"
          if (replaceEnd < xml.size() && xml[replaceEnd] == '\n') replaceEnd++;
          xml = xml.substr(0, volPos) + volEntry + xml.substr(replaceEnd);
          return true;
        }
      }
      xml = xml.substr(0, usnEnd) + volEntry + xml.substr(usnEnd);
      return true;
    }

    size_t bsafeEnd = xml.rfind("</bsafe>");
    if (bsafeEnd == std::string::npos) return false;
    std::string usnSection = "<usn>\n" + volEntry + "</usn>\n";
    xml = xml.substr(0, bsafeEnd) + usnSection + xml.substr(bsafeEnd);
    return true;
  });
}

bool ListPlansFromRepo(const fs::path& repoRoot, std::vector<BackupPlan>& outPlans) {
  outPlans.clear();
  // No database file yet (no plan save and no backup): same as zero plans, not a read error.
  std::error_code ec;
  const fs::path bst = bst_path(repoRoot);
  const bool bstExists = fs::is_regular_file(bst, ec);
  ec.clear();
  if (IsRepoEncrypted(repoRoot)) {
    const fs::path bse = encrypted_bse_path(repoRoot);
    const bool bseExists = fs::is_regular_file(bse, ec);
    ec.clear();
    if (!bstExists && !bseExists) return true;
  } else if (!bstExists) {
    return true;
  }
  std::string xml;
  if (!ReadRepoDatabaseXml(repoRoot, xml)) return false;
  // Missing <plans> section means "no plans yet", not parse failure.
  if (xml.find("<plans>") == std::string::npos) return true;
  return parse_plans_xml(xml, outPlans);
}

bool GetPlanFromRepo(const fs::path& repoRoot, const std::string& planName, BackupPlan& outPlan) {
  std::vector<BackupPlan> plans;
  if (!ListPlansFromRepo(repoRoot, plans)) return false;
  for (const auto& p : plans) {
    if (p.name == planName) {
      outPlan = p;
      return true;
    }
  }
  return false;
}

// Repo retention from plans: single plan = that plan's keepDays/keepLatest;
// multiple = longest keepDays among enabled plans (fallback: all plans) so a
// short plan cannot starve a longer one. Multi-plan always keepLatest=true.
static bool pick_plan_values_for_repo_retention(const std::vector<BackupPlan>& plans, uint32_t& keepDaysOut,
                                                bool& keepLatestOut) {
  if (plans.empty()) return false;

  std::vector<const BackupPlan*> candidates;
  candidates.reserve(plans.size());
  for (const auto& p : plans) {
    if (p.enabled) candidates.push_back(&p);
  }
  if (candidates.empty()) {
    for (const auto& p : plans) candidates.push_back(&p);
  }

  uint32_t maxDays = 0;
  for (const BackupPlan* p : candidates) {
    uint32_t d = p->keepDays == 0 ? 1u : p->keepDays;
    if (d > maxDays) maxDays = d;
  }
  if (maxDays == 0) maxDays = 90;
  keepDaysOut = maxDays;
  if (candidates.size() == 1) {
    keepLatestOut = candidates[0]->keepLatest;
  } else {
    keepLatestOut = true;
  }
  return true;
}

bool ReadEffectiveRepoRetention(const fs::path& repoRoot, uint32_t& keepDaysOut, bool& keepLatestOut) {
  uint32_t kdBst = 90;
  bool klBst = true;
  const bool haveBst = ReadRetentionFromBst(repoRoot, kdBst, klBst);

  uint32_t kdPlan = 90;
  bool klPlan = true;
  bool havePlan = false;
  std::vector<BackupPlan> plans;
  if (ListPlansFromRepo(repoRoot, plans)) {
    havePlan = pick_plan_values_for_repo_retention(plans, kdPlan, klPlan);
  }

  if (!haveBst && !havePlan) {
    keepDaysOut = 90;
    keepLatestOut = true;
    return false;
  }
  // Take the longer window so a short plan or a stale <retention> cannot
  // undercut a longer plan (or an explicit set-retention with more days).
  if (haveBst && havePlan) {
    keepDaysOut = kdBst > kdPlan ? kdBst : kdPlan;
    keepLatestOut = klBst || klPlan;
  } else if (haveBst) {
    keepDaysOut = kdBst;
    keepLatestOut = klBst;
  } else {
    keepDaysOut = kdPlan;
    keepLatestOut = klPlan;
  }
  if (keepDaysOut == 0) keepDaysOut = 1;
  return true;
}

static bool pick_primary_plan_name(const std::vector<BackupPlan>& plans, std::string& nameOut) {
  if (plans.empty()) return false;
  if (plans.size() == 1) {
    nameOut = plans[0].name;
    return true;
  }
  for (const auto& p : plans) {
    if (p.name == "default") {
      nameOut = "default";
      return true;
    }
  }
  for (const auto& p : plans) {
    if (p.enabled) {
      nameOut = p.name;
      return true;
    }
  }
  nameOut = plans[0].name;
  return true;
}

std::string ResolvePrimaryPlanName(const fs::path& repoRoot, const std::string& explicitPlan) {
  if (!explicitPlan.empty()) return explicitPlan;
  std::vector<BackupPlan> plans;
  if (!ListPlansFromRepo(repoRoot, plans)) return "default";
  std::string name = "default";
  (void)pick_primary_plan_name(plans, name);
  return name;
}

// Keeps <retention> aligned with the longest enabled plan keepDays (see pick_plan_values...).
static void sync_repo_retention_with_plans_best_effort(const fs::path& repoRoot) {
  std::vector<BackupPlan> plans;
  if (!ListPlansFromRepo(repoRoot, plans)) return;
  uint32_t kd = 90;
  bool kl = true;
  if (!pick_plan_values_for_repo_retention(plans, kd, kl)) return;
  (void)UpdateRetentionInBst(repoRoot, kd, kl);
}

bool UpsertPlanInRepo(const fs::path& repoRoot, const BackupPlan& plan) {
  if (plan.name.empty()) return false;
  if (!MutateRepoDatabaseXmlLocked(repoRoot, true, [&](std::string& xml) {
    if (xml.find("<bsafe>") == std::string::npos) {
      ensure_dir(repoRoot);
      xml = repo_database_seed_xml();
    }

    std::vector<BackupPlan> plans;
    bool hadPlansSection = xml.find("<plans>") != std::string::npos;
    bool parsed = parse_plans_xml(xml, plans);
    if (!parsed && hadPlansSection) return false;  // refuse to overwrite plans we can't read
    bool replaced = false;
    for (auto& p0 : plans) {
      if (p0.name == plan.name) {
        p0 = plan;
        replaced = true;
        break;
      }
    }
    if (!replaced) plans.push_back(plan);
    std::string plansXml = plans_to_xml(plans);

    const std::string openTag = "<plans>";
    const std::string closeTag = "</plans>";
    size_t before = xml.find(openTag);
    size_t after = xml.find(closeTag, before == std::string::npos ? 0 : before);
    if (before != std::string::npos && after != std::string::npos) {
      after += closeTag.size();
      if (after < xml.size() && xml[after] == '\n') ++after;
      xml = xml.substr(0, before) + plansXml + xml.substr(after);
      return true;
    }
    size_t end = xml.rfind("</bsafe>");
    if (end == std::string::npos) return false;
    xml = xml.substr(0, end) + plansXml + xml.substr(end);
    return true;
  })) return false;
  sync_repo_retention_with_plans_best_effort(repoRoot);
  return true;
}

bool PlanExistsInRepo(const fs::path& repoRoot, const std::string& planName) {
  std::vector<BackupPlan> plans;
  if (!ListPlansFromRepo(repoRoot, plans)) return false;
  for (const auto& p : plans) {
    if (p.name == planName) return true;
  }
  return false;
}

std::string GenerateUniquePlanName(const fs::path& repoRoot, const std::string& baseName) {
  std::string base = baseName.empty() ? "default" : baseName;
  std::vector<BackupPlan> plans;
  if (!ListPlansFromRepo(repoRoot, plans) || plans.empty()) return base;
  std::set<std::string> names;
  for (const auto& p : plans) names.insert(p.name);
  if (names.find(base) == names.end()) return base;
  for (int i = 1; i < 1000; ++i) {
    std::string candidate = base + std::to_string(i);
    if (names.find(candidate) == names.end()) return candidate;
  }
  return base + "_" + std::to_string(std::time(nullptr));
}

bool DeletePlanFromRepo(const fs::path& repoRoot, const std::string& planName) {
  if (planName.empty()) return false;
  if (!MutateRepoDatabaseXmlLocked(repoRoot, false, [&](std::string& xml) {
    std::vector<BackupPlan> plans;
    parse_plans_xml(xml, plans);
    size_t oldSize = plans.size();
    plans.erase(std::remove_if(plans.begin(), plans.end(), [&](const BackupPlan& bp) {
      return bp.name == planName;
    }), plans.end());
    if (plans.size() == oldSize) return false;
    std::string plansXml = plans.empty() ? "" : plans_to_xml(plans);
    const std::string openTag = "<plans>";
    const std::string closeTag = "</plans>";
    size_t before = xml.find(openTag);
    size_t after = xml.find(closeTag, before == std::string::npos ? 0 : before);
    if (before != std::string::npos && after != std::string::npos) {
      after += closeTag.size();
      if (after < xml.size() && xml[after] == '\n') ++after;
      xml = xml.substr(0, before) + plansXml + xml.substr(after);
      return true;
    }
    if (!plansXml.empty()) {
      size_t end = xml.rfind("</bsafe>");
      if (end == std::string::npos) return false;
      xml = xml.substr(0, end) + plansXml + xml.substr(end);
      return true;
    }
    return false;
  })) return false;
  sync_repo_retention_with_plans_best_effort(repoRoot);
  return true;
}

bool EnsureDefaultPlanInRepo(const fs::path& repoRoot, BackupPlan* outDefaultPlan) {
  std::vector<BackupPlan> plans;
  if (ListPlansFromRepo(repoRoot, plans) && !plans.empty()) {
    for (const auto& p : plans) {
      if (p.name == "default") {
        if (outDefaultPlan) *outDefaultPlan = p;
        return true;
      }
    }
    if (outDefaultPlan) *outDefaultPlan = plans.front();
    return true;
  }

  uint32_t keepDays = 90;
  bool keepLatest = true;
  (void)ReadRetentionFromBst(repoRoot, keepDays, keepLatest);

  BackupPlan def;
  def.name = "default";
  def.type = "incremental";
  def.repoPath = repoRoot.wstring();
  def.keepDays = keepDays;
  def.keepLatest = keepLatest;
  def.enabled = true;
  if (!UpsertPlanInRepo(repoRoot, def)) return false;
  if (outDefaultPlan) *outDefaultPlan = def;
  return true;
}

bool SaveDetailsToRepo(const fs::path& repoRoot, const MachineDetails& d, const std::string& backupState) {
  fs::path manifestsDir = RepoManifestsDir(repoRoot);
  ensure_dir(manifestsDir);
  return MutateRepoDatabaseXmlLocked(repoRoot, true, [&](std::string& xml) {
    std::string latestLine = xml_unescape(extract_xml_content(xml, "latest"));
    trim(latestLine);

    uint32_t keepDays = 90;
    bool keepLatest = true;
    {
      const std::string retBlock = extract_xml_content(xml, "retention");
      if (!retBlock.empty()) {
        std::string keepDaysStr = extract_xml_content(retBlock, "keepDays");
        std::string keepLatestStr = extract_xml_content(retBlock, "keepLatest");
        trim(keepDaysStr);
        trim(keepLatestStr);
        if (!keepDaysStr.empty()) {
          try {
            unsigned long val = std::stoul(keepDaysStr);
            if (val <= 0xFFFFFFFFu) keepDays = static_cast<uint32_t>(val);
          } catch (...) {}
        }
        keepLatest = (keepLatestStr == "1" || keepLatestStr == "true" || keepLatestStr == "yes");
      } else {
        // Plans often store keepDays only under <plans>; mirror that into <retention> on details save.
        std::vector<BackupPlan> plans;
        if (parse_plans_xml(xml, plans)) {
          (void)pick_plan_values_for_repo_retention(plans, keepDays, keepLatest);
        }
      }
    }

    auto extractSection = [&](const char* open, const char* close) -> std::string {
      size_t s = xml.find(open);
      size_t e = xml.find(close);
      if (s != std::string::npos && e != std::string::npos) {
        return xml.substr(s, e + strlen(close) - s) + "\n";
      }
      return "";
    };

    const std::string existingUsn = extractSection("<usn>", "</usn>");
    const std::string existingLastRun = extractSection("<last_run>", "</last_run>");
    const std::string existingServer = extractSection("<server>", "</server>");
    const std::string existingPlans = extractSection("<plans>", "</plans>");
    const std::string existingBackupExclude = extractSection("<backup_exclude>", "</backup_exclude>");
    const std::string existingBitLocker = extractSection("<bitlocker>", "</bitlocker>");

    auto el = [&d](const char* tag, const std::wstring& val) -> std::string {
      std::string v = xml_escape(narrow(val));
      return std::string("<") + tag + ">" + v + "</" + tag + ">\n";
    };

    std::string newXml = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<bsafe>\n";
    newXml += "<latest>" + xml_escape(latestLine) + "</latest>\n";
    newXml += "<identity>\n";
    newXml += el("computerName", d.computerName);
    newXml += el("computerNamePhysicalNetBIOS", d.computerNamePhysicalNetBIOS);
    newXml += el("domainName", d.domainName);
    newXml += el("dnsHostName", d.dnsHostName);
    newXml += el("captureTimeIso", d.captureTimeIso);
    newXml += "</identity>\n";
    newXml += "<os>\n";
    newXml += el("productName", d.osProductName);
    newXml += el("displayVersion", d.osDisplayVersion);
    newXml += el("build", d.osBuild);
    newXml += "</os>\n";
    newXml += "<motherboard>\n";
    newXml += el("manufacturer", d.motherboardManufacturer);
    newXml += el("product", d.motherboardProduct);
    newXml += el("serial", d.motherboardSerial);
    newXml += "</motherboard>\n";
    newXml += "<boot>\n";
    newXml += el("firmware", d.bootType);
    newXml += el("systemVolume", d.systemVolume);
    newXml += el("efiPartition", d.efiPartition);
    newXml += "</boot>\n";
    newXml += el("networkAdapters", d.networkAdapters);
    newXml += el("gpus", d.gpus);
    newXml += el("physicalDisks", d.physicalDisks);
    newXml += el("volumes", d.volumes);
    newXml += "<retention>\n<keepDays>" + std::to_string(keepDays) + "</keepDays>\n<keepLatest>" + (keepLatest ? "1" : "0") + "</keepLatest>\n</retention>\n";
    if (!backupState.empty()) newXml += "<backup_state>" + xml_escape(backupState) + "</backup_state>\n";
    if (!existingUsn.empty()) newXml += existingUsn;
    if (!existingLastRun.empty()) newXml += existingLastRun;
    if (!existingServer.empty()) newXml += existingServer;
    if (!existingPlans.empty()) newXml += existingPlans;
    if (!existingBackupExclude.empty()) newXml += existingBackupExclude;
    if (!existingBitLocker.empty()) newXml += existingBitLocker;
    newXml += "</bsafe>\n";
    xml = std::move(newXml);
    return true;
  });
}

static bool LoadDetailsFromBstXml(const std::string& xml, MachineDetails& out) {
  if (xml.find("<bsafe>") == std::string::npos) return false;
  auto get = [&xml](const char* tag) -> std::wstring {
    std::string raw = extract_xml_content(xml, tag);
    return widen(xml_unescape(raw));
  };
  out.latestManifest = get("latest");
  out.computerName = get("computerName");
  out.computerNamePhysicalNetBIOS = get("computerNamePhysicalNetBIOS");
  out.domainName = get("domainName");
  out.dnsHostName = get("dnsHostName");
  out.captureTimeIso = get("captureTimeIso");
  out.osProductName = get("productName");
  out.osDisplayVersion = get("displayVersion");
  out.osBuild = get("build");
  out.motherboardManufacturer = get("manufacturer");
  out.motherboardProduct = get("product");
  out.motherboardSerial = get("serial");
  out.bootType = get("firmware");
  out.systemVolume = get("systemVolume");
  out.efiPartition = get("efiPartition");
  out.networkAdapters = get("networkAdapters");
  out.gpus = get("gpus");
  out.physicalDisks = get("physicalDisks");
  out.volumes = get("volumes");
  return true;
}

bool LoadDetailsFromRepo(const fs::path& repoRoot, MachineDetails& out) {
  out = MachineDetails{};
  std::string xml;
  if (!ReadRepoDatabaseXml(repoRoot, xml)) return false;
  return LoadDetailsFromBstXml(xml, out);
}

int VerifyDetails(const MachineDetails& saved) {
  MachineDetails current;
  if (!CaptureMachineDetails(current, false)) return 1;
  int diffs = 0;
  auto cmp = [&diffs](const char* label, const std::wstring& a, const std::wstring& b) {
    if (a != b) {
      std::cout << "  " << label << ": saved=\"" << narrow(a) << "\" current=\"" << narrow(b) << "\"\n";
      ++diffs;
    }
  };
  cmp("ComputerName", saved.computerName, current.computerName);
  cmp("DomainName", saved.domainName, current.domainName);
  cmp("DnsHostName", saved.dnsHostName, current.dnsHostName);
  cmp("OS", saved.osProductName, current.osProductName);
  cmp("OSVersion", saved.osDisplayVersion, current.osDisplayVersion);
  cmp("OSBuild", saved.osBuild, current.osBuild);
  cmp("NetworkAdapters", saved.networkAdapters, current.networkAdapters);
  cmp("GPUs", saved.gpus, current.gpus);
  cmp("BootType", saved.bootType, current.bootType);
  if (diffs == 0) std::cout << "All details match saved values.\n";
  return diffs > 0 ? 1 : 0;
}

bool GetBackupPath(std::wstring& out) {
  out.clear();
  HKEY h = nullptr;
  if (!OpenRecoveryKey(false, h)) return false;
  DWORD size = 0, type = 0;
  LONG r = RegGetValueW(h, nullptr, L"BackupPath", RRF_RT_REG_SZ, &type, nullptr, &size);
  bool ok = false;
  std::vector<wchar_t> buf;
  if (r == ERROR_SUCCESS && size >= sizeof(wchar_t)) {
    buf.assign((size_t)size / sizeof(wchar_t) + 1, 0);
    r = RegGetValueW(h, nullptr, L"BackupPath", RRF_RT_REG_SZ, &type, buf.data(), &size);
    ok = (r == ERROR_SUCCESS);
  }
  RegCloseKey(h);
  if (ok) out = buf.data();
  return ok;
}

bool SetBackupPath(const std::wstring& path) {
  HKEY h = nullptr;
  if (!OpenRecoveryKey(true, h)) return false;
  DWORD bytes = static_cast<DWORD>((path.size() + 1) * sizeof(wchar_t));
  LONG r = RegSetValueExW(h, L"BackupPath", 0, REG_SZ, reinterpret_cast<const BYTE*>(path.c_str()), bytes);
  RegCloseKey(h);
  return (r == ERROR_SUCCESS);
}

// Normalize UNC share root to lowercase so credential store key matches regardless of path casing.
static std::wstring NormalizeUncShareRootForCredential(const std::wstring& shareRoot) {
  std::wstring out = shareRoot;
  for (auto& c : out) {
    if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c + (L'a' - L'A'));
  }
  return out;
}

// Credential key per destination (UNC, FTP, cloud). One key per name.
// Use canonical (lowercase) name so "NAS" and "nas" resolve to the same credential (GUI vs registry casing).
static const wchar_t kDestCredPrefix[] = L"Dest:";

static std::wstring DestCredKey(const std::wstring& destinationName) {
  std::wstring canonical;
  canonical.reserve(destinationName.size());
  for (wchar_t c : destinationName) {
    if (c >= L'A' && c <= L'Z') canonical += static_cast<wchar_t>(c + (L'a' - L'A'));
    else canonical += c;
  }
  return std::wstring(kDestCredPrefix) + canonical;
}

// True if repoPath is served by the destination (same share for UNC; same or under path for local).
static bool PathMatchesDestination(const std::wstring& repoPath, const std::wstring& destPath) {
  if (repoPath.empty() || destPath.empty()) return false;
  if (IsUncPath(repoPath) && IsUncPath(destPath))
    return NormalizeUncShareRootForCredential(UncShareRoot(repoPath)) ==
           NormalizeUncShareRootForCredential(UncShareRoot(destPath));
  fs::path r(repoPath), d(destPath);
  std::wstring rn = r.lexically_normal().wstring();
  std::wstring dn = d.lexically_normal().wstring();
  if (rn.size() < dn.size()) return dn.compare(0, rn.size(), rn) == 0 && (dn.size() == rn.size() || dn[rn.size()] == L'/' || dn[rn.size()] == L'\\');
  return rn.compare(0, dn.size(), dn) == 0 && (rn.size() == dn.size() || rn[dn.size()] == L'/' || rn[dn.size()] == L'\\');
}
bool SetBackupCredentials(const std::wstring& credentialTarget, const std::wstring& user, const std::wstring& password) {
  std::wstring key = NormalizeUncShareRootForCredential(credentialTarget);
  if (key.empty()) return false;
  HKEY h = nullptr;
  if (!OpenRecoveryKey(true, h)) return false;
  DWORD bytes = static_cast<DWORD>((key.size() + 1) * sizeof(wchar_t));
  LONG r = RegSetValueExW(h, L"CredentialTarget", 0, REG_SZ, reinterpret_cast<const BYTE*>(key.c_str()), bytes);
  RegCloseKey(h);
  if (r != ERROR_SUCCESS) return false;
  return Settings::StoreCredentials(key, user, password);
}

bool GetBackupCredentials(std::wstring& outUser, std::wstring& outPassword) {
  outUser.clear();
  outPassword.clear();
  HKEY h = nullptr;
  if (!OpenRecoveryKey(false, h)) return false;
  wchar_t buf[2048];
  DWORD size = sizeof(buf), type = 0;
  bool ok = (RegGetValueW(h, nullptr, L"CredentialTarget", RRF_RT_REG_SZ, &type, buf, &size) == ERROR_SUCCESS);
  RegCloseKey(h);
  if (!ok) return false;
  return Settings::GetCredentials(buf, outUser, outPassword);
}

bool GetCredentialsForShareRoot(const std::wstring& shareRoot, std::wstring& outUser, std::wstring& outPassword) {
  outUser.clear();
  outPassword.clear();
  std::wstring key = NormalizeUncShareRootForCredential(shareRoot);
  return Settings::GetCredentials(key, outUser, outPassword);
}

bool GetCredentialsForDestination(const std::wstring& destinationName, std::wstring& outUser, std::wstring& outPassword) {
  outUser.clear();
  outPassword.clear();
  if (destinationName.empty() || destinationName.find(L'\\') != std::wstring::npos) return false;
  if (Settings::GetCredentials(DestCredKey(destinationName), outUser, outPassword)) return true;
  // Backward compatibility: credentials may have been stored with original casing (e.g. Dest:NAS).
  std::wstring legacyKey = std::wstring(kDestCredPrefix) + destinationName;
  return Settings::GetCredentials(legacyKey, outUser, outPassword);
}

bool GetCredentialsForRepoPath(const std::wstring& repoPath, std::wstring& outUser, std::wstring& outPassword) {
  outUser.clear();
  outPassword.clear();
  if (repoPath.empty()) return false;
  auto list = ListDestinations();
  // Prefer exact path match, then any destination that covers this path (e.g. same UNC share).
  for (const auto& d : list) {
    if (!PathMatchesDestination(repoPath, d.path)) continue;
    if (GetCredentialsForDestination(d.name, outUser, outPassword)) return true;
  }
  return false;
}

bool ConnectUncRepoIfNeeded(const fs::path& repoRoot) {
  std::wstring p = repoRoot.wstring();
  if (!IsRemoteRepoPath(p)) return true;
  std::wstring shareRoot = RepoShareRoot(p);
  if (shareRoot.empty()) return true;
  // If we are already connected (e.g. ResolveRepoAndConnect connected earlier in this process), skip credential lookup.
  WIN32_FILE_ATTRIBUTE_DATA fa{};
  if (GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fa))
    return true;
  std::wstring user, pass;
  if (!GetCredentialsForShareRoot(shareRoot, user, pass) &&
      !GetCredentialsForRepoPath(p, user, pass) &&
      !GetBackupCredentials(user, pass))
    return false;
  std::wstring connectUser = UncUserNameForWNet(shareRoot, user);
  WNetCancelConnection2W(shareRoot.c_str(), 0, TRUE);
  NETRESOURCEW nr{};
  nr.dwType = RESOURCETYPE_DISK;
  nr.lpRemoteName = const_cast<LPWSTR>(shareRoot.c_str());
  const wchar_t* pu = connectUser.empty() ? nullptr : connectUser.c_str();
  const wchar_t* pp = pass.empty() ? nullptr : pass.c_str();
  DWORD rc = WNetAddConnection2W(&nr, pp, pu, 0);
  if (rc == NO_ERROR || rc == ERROR_ALREADY_ASSIGNED || rc == ERROR_DEVICE_ALREADY_REMEMBERED) return true;
  if (rc == ERROR_SESSION_CREDENTIAL_CONFLICT) {
    WNetCancelConnection2W(shareRoot.c_str(), 0, TRUE);
    auto pos = shareRoot.find(L'\\', 2);
    if (pos != std::wstring::npos) {
      auto serverOnly = shareRoot.substr(0, pos);
      WNetCancelConnection2W(serverOnly.c_str(), 0, TRUE);
    }
    Sleep(50);
    rc = WNetAddConnection2W(&nr, pp, pu, 0);
  }
  return (rc == NO_ERROR || rc == ERROR_ALREADY_ASSIGNED || rc == ERROR_DEVICE_ALREADY_REMEMBERED);
}

static std::wstring NormalizeRepoPathForCredential(const std::wstring& repoPath) {
  if (repoPath.empty()) return L"";
  fs::path p(repoPath);
  std::wstring s = p.make_preferred().wstring();
  while (s.size() > 1 && (s.back() == L'\\' || s.back() == L'/')) s.pop_back();
  for (auto& c : s) {
    if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c + (L'a' - L'A'));
  }
  return s;
}

std::wstring NormalizeRepoRootCredKeyUtf16(const std::wstring& repoPath) {
  return NormalizeRepoPathForCredential(repoPath);
}

bool PeekRepoDecryptKeyOverride(std::array<uint8_t, 32>& out) {
  return g_repoDecryptKeyOv.peek_copy(out);
}

void PushRepoDecryptKeyOverride(const uint8_t* key32) {
  if (!key32) return;
  g_repoDecryptKeyOv.push(key32);
}

void ClearRepoDecryptKeyOverride() {
  g_repoDecryptKeyOv.clear();
}

static const wchar_t kRepoEncryptCredPrefix[] = L"RepoEncrypt:";

bool SetRepoEncryptPassword(const std::wstring& repoPath, const std::wstring& password) {
  if (password.empty()) return false;
  std::wstring key = NormalizeRepoPathForCredential(repoPath);
  if (key.empty()) return false;
  return Settings::StoreCredentials(kRepoEncryptCredPrefix + key, L"", password);
}

bool GetRepoEncryptPassword(const std::wstring& repoPath, std::wstring& outPassword) {
  outPassword.clear();
  std::wstring key = NormalizeRepoPathForCredential(repoPath);
  if (key.empty()) return false;
  std::wstring user;
  return Settings::GetCredentials(kRepoEncryptCredPrefix + key, user, outPassword);
}

bool HasRepoEncryptPassword(const std::wstring& repoPath) {
  std::wstring pass;
  return GetRepoEncryptPassword(repoPath, pass);
}

bool DeleteRepoEncryptPassword(const std::wstring& repoPath) {
  std::wstring key = NormalizeRepoPathForCredential(repoPath);
  if (key.empty()) return false;
  return Settings::DeleteCredentials(kRepoEncryptCredPrefix + key);
}

std::vector<StoredDestination> ListDestinations() {
  std::vector<StoredDestination> out;
  HKEY hDest = nullptr;
  if (!OpenDestinationsKey(false, hDest)) return out;
  wchar_t nameBuf[256];
  for (DWORD i = 0; ; ++i) {
    DWORD nameLen = (DWORD)std::size(nameBuf);
    if (RegEnumKeyExW(hDest, i, nameBuf, &nameLen, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
    HKEY hSub = nullptr;
    if (RegOpenKeyExW(hDest, nameBuf, 0, KEY_READ, &hSub) != ERROR_SUCCESS) continue;
    DWORD pathSize = 0, type = 0;
    LONG r = RegGetValueW(hSub, nullptr, L"Path", RRF_RT_REG_SZ, &type, nullptr, &pathSize);
    if (r == ERROR_SUCCESS && pathSize >= sizeof(wchar_t)) {
      std::vector<wchar_t> pathBuf((size_t)pathSize / sizeof(wchar_t) + 1, 0);
      r = RegGetValueW(hSub, nullptr, L"Path", RRF_RT_REG_SZ, &type, pathBuf.data(), &pathSize);
      if (r == ERROR_SUCCESS) out.push_back({nameBuf, pathBuf.data()});
    }
    RegCloseKey(hSub);
  }
  RegCloseKey(hDest);
  return out;
}

bool GetDestinationPath(const std::wstring& name, std::wstring& outPath) {
  outPath.clear();
  if (name.empty() || name.find(L'\\') != std::wstring::npos) return false;
  HKEY hDest = nullptr;
  if (!OpenDestinationsKey(false, hDest)) return false;
  HKEY hSub = nullptr;
  if (RegOpenKeyExW(hDest, name.c_str(), 0, KEY_READ, &hSub) != ERROR_SUCCESS) {
    RegCloseKey(hDest);
    return false;
  }
  RegCloseKey(hDest);
  DWORD pathSize = 0, type = 0;
  LONG r = RegGetValueW(hSub, nullptr, L"Path", RRF_RT_REG_SZ, &type, nullptr, &pathSize);
  bool ok = false;
  std::vector<wchar_t> pathBuf;
  if (r == ERROR_SUCCESS && pathSize >= sizeof(wchar_t)) {
    pathBuf.assign((size_t)pathSize / sizeof(wchar_t) + 1, 0);
    r = RegGetValueW(hSub, nullptr, L"Path", RRF_RT_REG_SZ, &type, pathBuf.data(), &pathSize);
    ok = (r == ERROR_SUCCESS);
  }
  RegCloseKey(hSub);
  if (ok) outPath = pathBuf.data();
  return ok;
}

bool AddDestination(const std::wstring& name, const std::wstring& path) {
  if (name.empty() || name.find(L'\\') != std::wstring::npos) return false;
  HKEY hDest = nullptr;
  if (!OpenDestinationsKey(true, hDest)) return false;
  HKEY hSub = nullptr;
  LONG r = RegCreateKeyExW(hDest, name.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_READ | KEY_WRITE, nullptr, &hSub, nullptr);
  RegCloseKey(hDest);
  if (r != ERROR_SUCCESS) return false;
  DWORD bytes = static_cast<DWORD>((path.size() + 1) * sizeof(wchar_t));
  r = RegSetValueExW(hSub, L"Path", 0, REG_SZ, reinterpret_cast<const BYTE*>(path.c_str()), bytes);
  RegCloseKey(hSub);
  return (r == ERROR_SUCCESS);
}

bool DeleteDestination(const std::wstring& name) {
  if (name.empty() || name.find(L'\\') != std::wstring::npos) return false;
  HKEY hDest = nullptr;
  if (!OpenDestinationsKey(true, hDest)) return false;
  LONG r = RegDeleteKeyW(hDest, name.c_str());
  RegCloseKey(hDest);
  Settings::DeleteCredentials(DestCredKey(name));
  return (r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND);
}

bool SetDestinationCredentials(const std::wstring& destinationName, const std::wstring& user, const std::wstring& password) {
  if (destinationName.empty() || destinationName.find(L'\\') != std::wstring::npos) return false;
  std::wstring path;
  if (!GetDestinationPath(destinationName, path)) return false;  // destination must exist
  (void)path;
  // Store by destination name only (works for UNC, FTP, cloud).
  return Settings::StoreCredentials(DestCredKey(destinationName), user, password);
}

static void append_scheduler_repo_candidates(std::vector<std::wstring>& out) {
  const wchar_t* reposPath = L"SOFTWARE\\bsafe\\Scheduler\\Repos";
  HKEY h = nullptr;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, reposPath, 0, KEY_READ, &h) != ERROR_SUCCESS) return;
  wchar_t buf[32768] = {};
  DWORD type = 0, cb = sizeof(buf);
  if (RegQueryValueExW(h, L"Repos", nullptr, &type, reinterpret_cast<BYTE*>(buf), &cb) == ERROR_SUCCESS &&
      (type == REG_SZ || type == REG_EXPAND_SZ)) {
    std::wistringstream in(buf);
    std::wstring line;
    while (std::getline(in, line)) {
      while (!line.empty() && (line.back() == L'\r' || line.back() == L'\n' || line.back() == L' ' || line.back() == L'\t'))
        line.pop_back();
      while (!line.empty() && (line.front() == L' ' || line.front() == L'\t')) line.erase(0, 1);
      if (!line.empty()) out.push_back(line);
    }
  }
  RegCloseKey(h);
}

std::vector<StoredDestination> ListRememberedRepoPaths() {
  std::set<std::wstring> registeredPaths;
  std::set<std::wstring> usedNames;
  for (const auto& d : ListDestinations()) {
    registeredPaths.insert(NormalizeRepoPathForCredential(d.path));
    usedNames.insert(d.name);
  }

  std::vector<std::wstring> candidates;
  std::wstring backupPath;
  if (GetBackupPath(backupPath) && !backupPath.empty()) candidates.push_back(backupPath);
  append_scheduler_repo_candidates(candidates);
  Settings::Config cfg;
  if (Settings::LoadConfig(cfg) && !cfg.defaultRepo.empty())
    candidates.push_back(cfg.defaultRepo);

  std::set<std::wstring> seen;
  std::vector<StoredDestination> out;
  for (const auto& raw : candidates) {
    const std::wstring norm = NormalizeRepoPathForCredential(raw);
    if (norm.empty() || seen.count(norm) || registeredPaths.count(norm)) continue;
    seen.insert(norm);

    std::wstring leaf = fs::path(norm).filename().wstring();
    if (leaf.empty()) leaf = norm;
    std::wstring baseName = L"Recovered: " + leaf;
    std::wstring name = baseName;
    for (int n = 2; usedNames.count(name); ++n)
      name = baseName + L" (" + std::to_wstring(n) + L")";
    usedNames.insert(name);
    out.push_back({name, norm});
  }
  return out;
}

} // namespace Recovery
