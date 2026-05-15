# BSAFE recovery on Linux: full port (boot disk and professional CLI/UI)

This note tracks a **complete** effort to make BSAFE recovery **first-class on Linux live media** (the `recovery-linux/` ISO path and similar), not a one-off script. It complements **WinPE + `bsafe_recovery.exe` + `bsafe_recovery_ui`**, which remain the Windows story.

## Goals

- **Parity** for recovery operators: open the same backup **repos** (paths and SMB), **list** restore points, **browse** / **get** files, **restore** to usable images or devices, with the same safety and telemetry concepts where applicable.
- **Professional** product: documented commands, tests, error messages, and a **GUI** suitable for field use (not only `ssh` + `iwctl`).
- **Shippable** on the **Linux rescue ISO** built from `recovery-linux/`, side by side with `iwd` and disk tools.

## Non-goals (initial phases)

- **Windows backup from Linux** (VSS, USN, full Windows agent): out of scope unless explicitly added later.
- **100% feature equality** with every `bsafe.exe` management command: focus on **recovery allowlist** behavior first.
- **Native VHDX as first-class write path on Linux**: prefer **raw** and **QCOW2** (via `qemu-img` or libs) for VMs; document Windows re-import paths.

## Current state (reference)

| Component | Location | Linux today |
|-----------|----------|-------------|
| **CLI** | `bsafe/bsafe.vcxproj` → `bsafe_recovery.exe`; `bsafe_recovery.cpp`, `cmd_recovery.cpp`, … | **No.** Heavy **Win32** (disks, pipes, UNC, Winsock, `MoveFileExW`, …). |
| **UI** | `bsafe_ui/` with `BSAFE_RECOVERY_MEDIA` → `bsafe_recovery_ui.exe`, **WPF + WinForms**, `net8.0-windows`, WMI | **Partial.** **`recovery-linux/recovery-webui/`**: localhost **Python** server + static web app calling **`bsafe-recovery`** (see `recovery-linux/README.md`). Not the WPF binary. |
| **Core** | `bsafe_core/` (crypto, packs, manifests, repo logic much is portable C++) | **Candidate** for shared static/shared library if boundaries are cleaned up. |

## Recommended direction

### CLI: **C++ on Linux** (not a second .NET rewrite of crypto/repo)

- **Why:** Repo format, chunk crypto, manifest parsing, and pack I/O already live in **C++** (`bsafe_core`, `bsafe_recovery`). A Linux CLI should **reuse** that logic, not reimplement it in C#.
- **How:** Introduce explicit **platform ports**:
  - `disk_enum_win32.cpp` (existing) vs **`disk_enum_linux.cpp`** (`/dev/sdX`, `blkid`, `ioctl`, NVMe, loop for image targets).
  - **`process_posix.cpp`** instead of `CreateProcessW`.
  - **`path_io_posix.cpp`** for atomic rename, `fs::path` as UTF-8 on Linux.
  - **`share_mount_linux.cpp`**: map `\\server\share` workflows to **mount.cifs** / **gvfs** / explicit `smbclient` with documented constraints; env vars for credentials (PE-safe patterns mirrored for Linux).
- **Binary name:** ship as **`bsafe-recovery`** (or `bsafe_recovery` with same argv shape) on PATH in the live image.

### GUI: **new cross-platform shell** (do not port WPF line-by-line)

Pick **one** primary stack (second can follow):

1. **Avalonia UI** (C#, **Linux + Windows**): one codebase for a **recovery-focused** window (browse tree, restore wizard, progress). Shell out or FFI to **`bsafe-recovery`** for heavy work, or link C++ via **C API** exported from the shared core (harder but cleaner than parsing stdout).
2. **Web UI + local backend:** implemented first pass as **`recovery-linux/recovery-webui/`** (**stdlib Python** on `127.0.0.1`, static HTML/CSS/JS). Alternatives: **ASP.NET Core** or **C++ HTTP** if you want a single binary server later. The live image opens **`/boot-splash`** first (ring progress, lines from **`/api/boot-status`**, **`bsafe-boot-milestones.service`**); see **`recovery-linux/README.md`**.

**Professional** bar: installer/package on ISO, **single click** or autostart after live login, **branding** (`banner-main.png`), consistent with BSAFE typography where possible.

## Command parity (phased)

Order is **dependency order**: ship early phases on the ISO before later ones.

| Phase | Command / capability | Notes |
|-------|----------------------|--------|
| **P0** | **`list`** | Repo open (local + SMB), `--no-reg`, `--list-disks`, machine-readable output for UI. |
| **P0** | **`repo-preview`** (if exposed in recovery build) | Repo health / identity for support. |
| **P1** | **`browse`** / **`get`** | Catalog walk; **BitLocker** sources may need **dislocker** / **FUSE** on Linux for encrypted NTFS reads from *images*; document limits. |
| **P1** | **`list-disk-volumes`** | `.bdm` handling; parity with Windows for disk manifests. |
| **P2** | **`restore`** | **Raw** to file or block device; **QCOW2** optional; **best-effort**, workers, pack order. **VHD/VHDX** optional via tools or deferred. |
| **P2** | **`verify`** (quick / pack-hash as applicable) | Same trust story as Windows. |
| **P3** | **`export-wim`** | Only if there is a supported pipeline on Linux (e.g. **wimlib**); otherwise document “restore raw → capture on Windows”. |
| **P3** | **Driver injection / DISM** | Windows-specific; **omit** on Linux or replace with “restore then attach in Hyper-V” docs. |

**Telemetry:** mirror **`--telemetry`** line protocol where the UI expects it, so a future Avalonia app can reuse parsing logic (possibly shared C# snippets from recovery UI today).

## Architecture sketch

```
┌─────────────────────────────────────────────────────────────┐
│  bsafe-recovery-ui  (Avalonia or Web)                        │
└──────────────────────────┬──────────────────────────────────┘
                           │ spawn / IPC / REST
┌──────────────────────────▼──────────────────────────────────┐
│  bsafe-recovery  (Linux CLI)                                 │
│  args.cpp (shared or fork)  →  cmd_recovery_*               │
└──────────────────────────┬──────────────────────────────────┘
                           │
┌──────────────────────────▼──────────────────────────────────┐
│  bsafe_core + recovery logic (portable C++)                 │
└──────────────────────────┬──────────────────────────────────┘
         ┌─────────────────┴─────────────────┐
         ▼                                   ▼
  platform_win32.*                    platform_posix.*
  (existing)                          disk_enum_linux.cpp, …
```

## Repo and network on Linux

- **Paths:** `B:\` style args must be rejected or mapped; document **`/mnt/backup/repo`** and **`//server/share/repo`**.
- **SMB:** Prefer **CIFS mount** for long-running UI sessions; one-shot ops may use **`smbclient`** with clear password handling (no world-readable `/tmp` files by default).
- **SMB (operator recipe):** Create a mount point (for example **`sudo mkdir -p /mnt/bsafe-repo`**), then mount with explicit credentials and POSIX-friendly options, for example  
  **`sudo mount -t cifs //SERVER/ShareName /mnt/bsafe-repo -o username=USER,password=PASS,uid=$(id -u),gid=$(id -g),file_mode=0600,dir_mode=0700`**  
  Prefer a **credentials file** (`credentials=/root/.smbcred`, mode **0600**) instead of a password on the command line when possible. After mount, pass **`--repo /mnt/bsafe-repo`** to **`bsafe-recovery`**. The Linux recovery ISO includes **`cifs-utils`** for **`mount.cifs`**.
- **Encryption:** Same **`.bse` / password** model; use **getpass** / **libsecret** (optional) later for interactive GUI.

## Disk restore safety

- **Explicit target:** require **`--out`** to be a regular file **or** a block device path with **`--i-know-this-will-erase-the-disk`** (exact flag TBD) to match professional tools.
- **Sizes:** enforce **minimum output size** vs manifest metadata; same rules as Windows where possible.

## Build and CI

- **CMake** for `bsafe_recovery_linux/` (`.github/workflows/linux-recovery-cli.yml` on **`ubuntu-latest`**); eventually **`debian-12`** and **unit tests** on linked **`bsafe_engine`**, plus fixture repos under `tests/data/` as needed.
- **ISO integration:** `recovery-linux/build/build-debian-live.sh` builds **`bsafe-recovery`** from **`bsafe_recovery_linux/`** and merges it into the live chroot as **`/usr/bin/bsafe-recovery`**. The text menu (`bsafe-recovery-menu`) exposes **list** / **repo-preview** / **browse --list-dir**. **`recovery-linux/build-live-iso.sh`** rsyncs **`bsafe_recovery_linux`** next to **`recovery-linux`** under `/tmp` when building from drvfs so **`REPO_ROOT`** resolves correctly. **`cifs-utils`** is on the ISO for SMB mounts. A future GUI can autostart separately.

## Milestones (suggested)

1. **M1:** Repo layout + **P0 `list`** and **`repo-preview`** against local path (standalone Linux sources in `bsafe_recovery_linux/` until `bsafe_engine` links); CMake CI green.
2. **M2:** SMB mount path (documented above) + **`browse --list-dir`** + **`get`** single file (implemented in `bsafe_recovery_linux`: catalog, manifest chain, **`index.bsi`**, packs, **XPRESS**; **OpenSSL** optional for encrypted repos). Further work: resident/small-file paths without extents, stricter repo consistency checks, performance (chunk cache).
3. **M3:** **`restore`** raw to file; golden test vs known manifest.
4. **M4:** Avalonia **skeleton** wired to CLI telemetry or JSON side-channel.
5. **M5:** ISO pipeline packages binaries; **user acceptance** on real hardware.

## Encrypted repos, escrow (BSFRKE1), and known limits

This section records **operational limits** and **where they are handled** so they do not get rediscovered ad hoc.

### Implemented behavior

| Topic | Status |
|--------|--------|
| **Linux CLI escrow** | `bsafe-recovery` accepts `--recovery-escrow` / `--escrow-file`, optional `--recovery-password`, optional `--escrow-binding-repo-path`; envelope may be supplied via `--password` when `--recovery-password` is empty (Windows-aligned). |
| **Empty escrow path** | If `--recovery-escrow` or `--escrow-file` is present, the path token must be non-empty; otherwise parsing fails. |
| **Recovery web UI JSON API** | `build_argv` uses `_crypto_unlock_argv`; escrow path must exist and be exactly **124 bytes** (BSFRKE1 v1) before spawning the CLI. |
| **Recovery web UI (wizard)** | Step 1 **Encrypted backups** includes the missing `#recover-repo-pw` field and a collapsible **escrow file** block; browse, get, verify, restore, snapshot list, and disk-volume list merge `recoverCryptoApiParams()`. |
| **C++20 `path::u8string()`** | `repo_escrow_linux.cpp` uses `path_utf8_from_path` so binding strings stay `std::string` UTF-8 when the standard library returns `std::u8string`. |
| **`KeyHolder` reuse** | `ResolveEncryptedRepoKeyOrThrow` clears a previously loaded key before doing new work. |
| **ctest `bsafe-recovery-escrow-selftest`** | OpenSSL builds only: synthetic `repo.encrypted` + BSFRKE1 file, `UnwrapEscrowFile` round-trip, wrong passphrase, wrong binding. Source: `bsafe_recovery_linux/test_escrow_roundtrip.cpp`. |
| **`Aes256GcmEncrypt`** | `repo_crypto_linux` exposes AES-256-GCM encrypt (mirrors decrypt) for the selftest and possible future escrow creation on Linux. |

### Remaining limits (by design or environment)

| Topic | Notes |
|--------|-------|
| **Narrow / non–UTF-8 paths (Windows builds)** | `std::filesystem::path` from `argv` on Windows may use the process ANSI code page; primary supported environment for recovery is **Linux UTF-8**. |
| **Binding normalization** | Same rules as Windows: ASCII `A–Z` to lower, `/` to `\`, trim trailing separators. Non-ASCII path casing is **not** folded on Linux or Windows. |
| **Envelope vs repo passphrase** | With escrow flags set, **`--password` is the envelope** when `--recovery-password` is omitted, not the repo PBKDF passphrase. |
| **Escrow file size** | BSFRKE1 v1 files are fixed layout (~124 bytes); other lengths are rejected. |
| **`SecretString` / `SecureZero`** | Best-effort memory wipe; does not cover `argv` literals or allocator copies. |
| **Commands without chunk decrypt** | `list`, `list-disk-volumes`, `repo-preview` do not use `ResolveEncryptedRepoKeyOrThrow` today; extra password/escrow argv is forwarded where the web UI builds those ops but the CLI may ignore credentials for plaintext paths. |

### Related implementation files

- CLI: `bsafe_recovery_linux/src/parse_args.*`, `repo_escrow_linux.*`, `repo_crypto_linux.*`, `recovery_decryption_key_linux.*`, `test_escrow_roundtrip.cpp`, `catalog_builder_linux.*`, `cmd_*_local.cpp`
- Web: `recovery-linux/recovery-webui/server.py` (`_crypto_unlock_argv`, `redact_argv_for_ui`), `static/app.js`, `static/index.html`

## Related files

- Windows recovery build: `tools/Build-RecoveryIso.ps1`, `docs/developer/bsafe/PE_RECOVERY.html`
- Linux live scaffolding: `recovery-linux/README.md`
- Linux CLI tree: `bsafe_recovery_linux/` (CMake, `list`, `repo-preview`, `browse --list-dir`, `get`, tests under `testdata/`)

## Open decisions (record answers as you go)

- [ ] Avalonia vs web UI for v1 Linux GUI  
- [ ] Whether **`bsafe_core`** becomes a **real** shared CMake target or stays MSVC-first with periodic sync  
- [ ] QCOW2 vs raw-only for P2  
- [ ] BitLocker scope on Linux (dislocker vs “restore to Windows first”)
