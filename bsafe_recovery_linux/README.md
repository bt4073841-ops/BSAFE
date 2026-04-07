# `bsafe-recovery` (Linux)

CMake target for the Linux recovery CLI described in:

**[docs/developer/bsafe/RECOVERY_LINUX_PORT.md](../docs/developer/bsafe/RECOVERY_LINUX_PORT.md)**

**M1 status:** **`list --repo`** and **`repo-preview --repo`** work against a local repo layout (`repo/manifests/*.bsm`, optional `bsafe.bst` at repo root). Manifest parsing matches the Windows `ReadManifestMeta` logic; **index-backed "in repo" byte counts are 0** until `bsafe_engine` is linked with POSIX I/O. Disk manifest (`.bdm`) listing works; stored-byte totals for disks are also placeholders. **`repo-preview`** emits one JSON line on stdout (same shape as Windows PE recovery) for GUI and scripting.

Build (from this directory):

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/bsafe-recovery list --repo /path/to/repo
ctest --test-dir build
```

The **Linux recovery ISO** (`recovery-linux/`) runs the same CMake build during `build-debian-live.sh` and installs **`bsafe-recovery`** to **`/usr/bin`** on the live image.

Later milestones will link **`bsafe_engine`** / **`bsafe_core`** and add `src/platform_posix/` as in the port doc.
