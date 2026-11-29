# `bsafe-recovery` (Linux)

CMake target for the Linux recovery CLI described in:

**[docs/developer/bsafe/RECOVERY_LINUX_PORT.md](../docs/developer/bsafe/RECOVERY_LINUX_PORT.md)**

**Status:** **`list`**, **`repo-preview`**, **`browse --list-dir`**, and **`get`** work against a local repo (`repo/manifests/*.bsm`, `index.bsi`, `repo/packs/*.bspack`, `repo/manifests/catalogs/<stem>.bscat`, optional `bsafe.bst`). **`get`** resolves **`--path`** to a file via the catalog, then reads volume extents through the manifest chain, index, and packs (XPRESS chunk decompress; AES-GCM when encrypted). Encrypted repos need **`--password`** (`env:`, `file:`, `stdin`, or literal) and a build linked with **OpenSSL** (`libssl-dev` on Debian/Ubuntu, CMake **`BSAFE_LINUX_OPENSSL`**). **`--best-effort`** zero-fills missing chunks (same idea as Windows). Resident-only files without catalog extents are not supported yet. Manifest parsing matches Windows `ReadManifestMeta`; **`list`** still reports **0** for index-backed “in repo” sizes until `bsafe_engine` links on POSIX.

Build (from this directory):

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/bsafe-recovery list --repo /path/to/repo
ctest --test-dir build
```

The **Linux recovery ISO** (`recovery-linux/`) runs the same CMake build during `build-debian-live.sh` and installs **`bsafe-recovery`** to **`/usr/bin`** on the live image.

Later milestones will link **`bsafe_engine`** / **`bsafe_core`** and add `src/platform_posix/` as in the port doc.
