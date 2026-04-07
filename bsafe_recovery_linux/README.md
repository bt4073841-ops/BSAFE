# `bsafe-recovery` (Linux)

Placeholder CMake target for the **full Linux recovery CLI** described in:

**[docs/developer/bsafe/RECOVERY_LINUX_PORT.md](../docs/developer/bsafe/RECOVERY_LINUX_PORT.md)**

Build (dev):

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/bsafe-recovery
```

When the port is real, this tree will link **`bsafe_core`** (or a split static lib) and grow `src/platform_posix/`.
