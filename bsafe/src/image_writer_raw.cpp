#include "image_writer.h"

#include <windows.h>
#include <winioctl.h>
#include <string>

static bool is_device_path(const std::wstring& path) {
  return path.size() >= 4 && path[0] == L'\\' && path[1] == L'\\' && path[2] == L'.' && path[3] == L'\\';
}

static bool TryEnablePrivilegeRaw(const wchar_t* privilegeName) {
  HANDLE tok = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) return false;
  TOKEN_PRIVILEGES tp{};
  tp.PrivilegeCount = 1;
  tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
  if (!LookupPrivilegeValueW(nullptr, privilegeName, &tp.Privileges[0].Luid)) {
    CloseHandle(tok);
    return false;
  }
  BOOL ok = AdjustTokenPrivileges(tok, FALSE, &tp, 0, nullptr, nullptr);
  DWORD err = GetLastError();
  CloseHandle(tok);
  return ok && err == ERROR_SUCCESS;
}

static bool TryEnableManageVolumePrivilege_Raw() {
  return TryEnablePrivilegeRaw(SE_MANAGE_VOLUME_NAME);
}

static bool TryOfflinePhysicalDrive(HANDLE hDisk) {
  SET_DISK_ATTRIBUTES sa{};
  sa.Version = sizeof(sa);
  sa.Persist = FALSE;
  sa.Attributes = DISK_ATTRIBUTE_OFFLINE;
  sa.AttributesMask = DISK_ATTRIBUTE_OFFLINE;
  DWORD br = 0;
  if (!DeviceIoControl(hDisk, IOCTL_DISK_SET_DISK_ATTRIBUTES, &sa, sizeof(sa), nullptr, 0, &br, nullptr))
    return false;
  DeviceIoControl(hDisk, IOCTL_DISK_UPDATE_PROPERTIES, nullptr, 0, nullptr, 0, &br, nullptr);
  return true;
}

static bool TryOnlinePhysicalDrive(HANDLE hDisk) {
  SET_DISK_ATTRIBUTES sa{};
  sa.Version = sizeof(sa);
  sa.Persist = FALSE;
  sa.Attributes = 0;
  sa.AttributesMask = DISK_ATTRIBUTE_OFFLINE;
  DWORD br = 0;
  if (!DeviceIoControl(hDisk, IOCTL_DISK_SET_DISK_ATTRIBUTES, &sa, sizeof(sa), nullptr, 0, &br, nullptr))
    return false;
  DeviceIoControl(hDisk, IOCTL_DISK_UPDATE_PROPERTIES, nullptr, 0, nullptr, 0, &br, nullptr);
  return true;
}

class RawWriter final : public IImageWriter {
public:
  ~RawWriter() override {
    if (toDisk_ && diskOfflineApplied_ && h_) {
      TryOnlinePhysicalDrive(h_.get());
      diskOfflineApplied_ = false;
    }
  }

  void Create(const ImageWriterConfig& cfg) override {
    cfg_ = cfg;
    const std::wstring outW = StripDiskImageSuffixIfPhysicalDrive(cfg.outPath.wstring());
    toDisk_ = is_device_path(outW);

    DWORD creation = toDisk_ ? OPEN_EXISTING : CREATE_ALWAYS;
    // Match backup disk opens: share read|write so the stack coexists with volume managers; offline below drops mounts.
    const DWORD share = toDisk_ ? (FILE_SHARE_READ | FILE_SHARE_WRITE) : FILE_SHARE_READ;
    h_.reset(CreateFileW(outW.c_str(), GENERIC_READ | GENERIC_WRITE, share, nullptr, creation, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!h_) {
      DWORD e = GetLastError();
      throw std::runtime_error("Create output failed: " + narrow(outW) + " : " + narrow(winerr(e)));
    }

    if (toDisk_) {
      TryEnablePrivilegeRaw(SE_RESTORE_NAME);
      TryEnablePrivilegeRaw(SE_BACKUP_NAME);
      if (TryOfflinePhysicalDrive(h_.get()))
        diskOfflineApplied_ = true;
    }

    if (!toDisk_) {
      if (cfg.sizeBytes == 0)
        throw std::runtime_error("Output image size is 0; restore requires a positive size");
      LARGE_INTEGER li{};
      li.QuadPart = (LONGLONG)cfg.sizeBytes;
      if (!SetFilePointerEx(h_.get(), li, nullptr, FILE_BEGIN) || !SetEndOfFile(h_.get())) {
        DWORD e = GetLastError();
        throw std::runtime_error("SetEndOfFile failed: " + narrow(winerr(e)));
      }
      if (TryEnableManageVolumePrivilege_Raw())
        SetFileValidData(h_.get(), (LONGLONG)cfg.sizeBytes);
    }
  }

  void WriteAt(uint64_t off, const uint8_t* data, uint32_t len) override {
    LARGE_INTEGER li{};
    li.QuadPart = (LONGLONG)off;
    if (!SetFilePointerEx(h_.get(), li, nullptr, FILE_BEGIN)) {
      DWORD e = GetLastError();
      throw std::runtime_error("SetFilePointerEx(out) failed: " + narrow(winerr(e)));
    }
    DWORD bw = 0;
    if (!WriteFile(h_.get(), data, len, &bw, nullptr) || bw != len) {
      DWORD e = GetLastError();
      std::string msg = "WriteFile(out) failed: " + narrow(winerr(e));
      if (toDisk_ && e == ERROR_ACCESS_DENIED) {
        msg += " Bare-metal writes are blocked while Windows has volumes on that disk mounted. "
               "Run the restore again (BSAFE offlines the disk when possible), or in diskpart: "
               "select disk N, offline disk, then retry.";
      }
      throw std::runtime_error(msg);
    }
  }

  void Read(uint64_t logicalOff, uint8_t* buf, uint32_t len) override {
    LARGE_INTEGER li{};
    li.QuadPart = (LONGLONG)logicalOff;
    if (!SetFilePointerEx(h_.get(), li, nullptr, FILE_BEGIN)) {
      DWORD e = GetLastError();
      throw std::runtime_error("SetFilePointerEx(read) failed: " + narrow(winerr(e)));
    }
    DWORD got = 0;
    if (!ReadFile(h_.get(), buf, len, &got, nullptr) || got != len) {
      DWORD e = GetLastError();
      throw std::runtime_error("ReadFile(out) failed: " + narrow(winerr(e)));
    }
  }

  void Finalize() override {
    if (toDisk_ && diskOfflineApplied_ && h_) {
      TryOnlinePhysicalDrive(h_.get());
      diskOfflineApplied_ = false;
    }
  }

private:
  ImageWriterConfig cfg_{};
  UniqueHandle h_;
  bool toDisk_ = false;
  bool diskOfflineApplied_ = false;
};

std::unique_ptr<IImageWriter> CreateRawWriter() {
  return std::make_unique<RawWriter>();
}
