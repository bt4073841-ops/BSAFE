#pragma once
// Line-based telemetry output for GUI/service automation. No JSON.
// With --telemetry, stdout uses only these lines so a host can parse by prefix.
// Tab separates fields. Flush after each line for incremental reading.
//
// Line format (one prefix per line):
//   PROTO     <version>                           (first line when --telemetry is enabled)
//   PROGRESS  <current_bytes>  <total_bytes>     (total 0 if unknown)
//   STATS2    <avg_bps> <win_bps> <eta_sec> <elapsed_sec> [<eta_human> <elapsed_human>]  (e.g. 5h2m, 10m42s)
//   PHASE     <name>           <current>         <total>            (current/total 0 if unknown)
//   RESULT    OK | PARTIAL | FAIL
//   ERROR     <message>                           (only after RESULT FAIL)
//   PARTIAL_REASON <code> [<detail>]              (only after RESULT PARTIAL)
//
//   RESULT semantics:
//     OK      - operation finished and the produced artifact is byte-for-byte
//               complete. Schedulers may mark the run "succeeded".
//     PARTIAL - operation finished but the artifact is not whole (e.g. a
//               restore filled missing chunks with zeros under
//               --allow-partial / --best-effort). The process exit code is
//               non-zero so callers see the failure on the wire; the
//               telemetry line lets GUI consumers distinguish "user opted
//               into a hole-filled image" from a hard failure.
//     FAIL    - operation could not produce a usable artifact.
//   MANIFEST  <filename>                          (backup)
//   BYTES     <number>
//   NEW_CHUNKS <number>
//   OUT       <output_path>                       (restore)
//   OK        <count>                              (verify)
//   BAD       <count>
//   ENTRY     <file> <ts> <machine> <volume> <mode> <fs> <source_size> <backup_stored>   (list)
//   DISK      <filename> <ts> <machine> <vol_count> <source_size> <volumes_csv> <backup_stored>  (list --list-disks)
//   INCOMPLETE <manifest> <state_file> <tmp_file> <extentIndex> <extentOffset>   (status)
//   CLEANUP_DELETE <name> <reason> <file|dir>       (cleanup)
//   deletedManifests, deletedPacks, keptManifests, uniqueChunks, bytesCopied, etc.

#include "bsafe_common.h"

#include <iostream>
#include <sstream>
#include <string>

namespace Machine {

// Format seconds as compact human string (e.g. 5h2m, 10m42s, 45s)
inline std::string format_duration(uint64_t sec) {
  if (sec == 0) return "0s";
  std::ostringstream o;
  uint64_t h = sec / 3600;
  uint64_t m = (sec % 3600) / 60;
  uint64_t s = sec % 60;
  if (h) o << h << "h";
  if (m) o << m << "m";
  if (s || (h == 0 && m == 0)) o << s << "s";
  return o.str();
}

inline void line(bool enable, const std::string& prefix, const std::string& rest = "") {
  if (!enable) return;
  std::cout << prefix;
  if (!rest.empty()) std::cout << "\t" << rest;
  std::cout << "\n";
  std::cout.flush();
}

inline void progress(bool enable, uint64_t current, uint64_t total) {
  if (!enable) return;
  std::cout << "PROGRESS\t" << current << "\t" << total << "\n";
  std::cout.flush();
}

inline void stats2(bool enable, uint64_t avgBytesPerSec, uint64_t winBytesPerSec, uint64_t etaSeconds, uint64_t elapsedSeconds) {
  if (!enable) return;
  std::cout << "STATS2\t" << avgBytesPerSec << "\t" << winBytesPerSec << "\t" << etaSeconds << "\t" << elapsedSeconds
            << "\t" << format_duration(etaSeconds) << "\t" << format_duration(elapsedSeconds) << "\n";
  std::cout.flush();
}

inline void phase(bool enable, const std::string& name, uint64_t current = 0, uint64_t total = 0) {
  if (!enable) return;
  std::cout << "PHASE\t" << name << "\t" << current << "\t" << total << "\n";
  std::cout.flush();
}

inline void result_ok(bool enable) {
  line(enable, "RESULT", "OK");
}

// Audit C3: operations that finished but produced an incomplete artifact
// (e.g. a restore that zero-filled missing chunks under --allow-partial
// or --best-effort) must NOT emit RESULT\tOK. They emit
// RESULT\tPARTIAL plus a PARTIAL_REASON line so schedulers/UI can tell
// "user accepted holes" apart from a clean success. The process exit
// code is still non-zero so command-line callers see the failure too.
inline void result_partial(bool enable, const std::string& reasonCode,
                           const std::string& detail = "") {
  if (!enable) return;
  std::cout << "RESULT\tPARTIAL\n";
  std::cout << "PARTIAL_REASON\t" << reasonCode;
  if (!detail.empty()) std::cout << "\t" << detail;
  std::cout << "\n";
  std::cout.flush();
}

inline void result_fail(bool enable, const std::string& message) {
  if (enable) {
    std::cout << "RESULT\tFAIL\n";
    if (!message.empty()) std::cout << "ERROR\t" << message << "\n";
    std::cout.flush();
  }
}

inline void key(bool enable, const char* key, const std::string& value) {
  if (!enable) return;
  std::cout << key << "\t" << value << "\n";
  std::cout.flush();
}

inline void key(bool enable, const char* key, uint64_t value) {
  if (!enable) return;
  std::cout << key << "\t" << value << "\n";
  std::cout.flush();
}

// List: one ENTRY per manifest (filename, ts, machine, volume, mode, fs, source_size, backup_stored tab-separated)
inline void list_entry(bool enable, const std::string& filename,
  const std::string& ts, const std::string& machine, const std::string& volume,
  const std::string& mode, const std::string& fs, uint64_t sourceSize, uint64_t backupStored) {
  if (!enable) return;
  std::cout << "ENTRY\t" << filename << "\t" << ts << "\t" << machine << "\t"
    << volume << "\t" << mode << "\t" << fs << "\t" << sourceSize << "\t" << backupStored << "\n";
  std::cout.flush();
}

// List: one DISK line per disk manifest.
inline void list_disk(bool enable, const std::string& filename,
  const std::string& ts, const std::string& machine, int volumeCount,
  uint64_t sourceSize, const std::string& volumesCsv, uint64_t backupStored) {
  if (!enable) return;
  std::cout << "DISK\t" << filename << "\t" << ts << "\t" << machine << "\t"
    << volumeCount << "\t" << sourceSize << "\t" << volumesCsv << "\t" << backupStored << "\n";
  std::cout.flush();
}

inline void list_disk(bool enable, const std::string& filename) {
  list_disk(enable, filename, "", "", 0, 0, "", 0);
}

} // namespace Machine
