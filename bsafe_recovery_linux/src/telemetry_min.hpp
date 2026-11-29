#pragma once
// Subset of bsafe_machine_output.h (no Windows includes). Line format must stay in sync.

#include <cstdint>
#include <iostream>
#include <string>

namespace bsafe::telemetry {

inline void line(bool enable, const std::string& prefix, const std::string& rest = "") {
  if (!enable) return;
  std::cout << prefix;
  if (!rest.empty()) std::cout << "\t" << rest;
  std::cout << "\n";
  std::cout.flush();
}

inline void list_entry(bool enable, const std::string& filename, const std::string& ts,
                       const std::string& machine, const std::string& volume, const std::string& mode,
                       const std::string& fs, uint64_t sourceSize, uint64_t backupStored) {
  if (!enable) return;
  std::cout << "ENTRY\t" << filename << "\t" << ts << "\t" << machine << "\t" << volume << "\t" << mode << "\t"
            << fs << "\t" << sourceSize << "\t" << backupStored << "\n";
  std::cout.flush();
}

inline void list_disk(bool enable, const std::string& filename, const std::string& ts,
                      const std::string& machine, int volumeCount, uint64_t sourceSize,
                      const std::string& volumesCsv, uint64_t backupStored) {
  if (!enable) return;
  std::cout << "DISK\t" << filename << "\t" << ts << "\t" << machine << "\t" << volumeCount << "\t" << sourceSize
            << "\t" << volumesCsv << "\t" << backupStored << "\n";
  std::cout.flush();
}

inline void result_ok(bool enable) {
  line(enable, "RESULT", "OK");
}

inline void result_fail(bool enable, const std::string& message) {
  if (enable) {
    std::cout << "RESULT\tFAIL\n";
    if (!message.empty()) std::cout << "ERROR\t" << message << "\n";
    std::cout.flush();
  }
}

} // namespace bsafe::telemetry
