#include "image_writer.h"

#include <string>

static bool is_device_path(const std::wstring& path) {
  return path.size() >= 4 && path[0] == L'\\' && path[1] == L'\\' && path[2] == L'.' && path[3] == L'\\';
}

class RawWriter final : public IImageWriter {
public:
  void Create(const ImageWriterConfig& cfg) override {
    cfg_ = cfg;
    toDisk_ = is_device_path(cfg.outPath.wstring());

    DWORD creation = toDisk_ ? OPEN_EXISTING : CREATE_ALWAYS;
    h_.reset(CreateFileW(cfg.outPath.c_str(), GENERIC_WRITE,
      FILE_SHARE_READ, nullptr, creation, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!h_) {
      DWORD e = GetLastError();
      throw std::runtime_error("Create output failed: " + narrow(cfg.outPath.wstring()) + " : " + narrow(winerr(e)));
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
      throw std::runtime_error("WriteFile(out) failed: " + narrow(winerr(e)));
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

  void Finalize() override {}

private:
  ImageWriterConfig cfg_{};
  UniqueHandle h_;
  bool toDisk_ = false;
};

std::unique_ptr<IImageWriter> CreateRawWriter() {
  return std::make_unique<RawWriter>();
}
