# BSAFE solution repository (Windows)

**Styled HTML (browse in browser):** [SOLUTION_REPOSITORY.html](SOLUTION_REPOSITORY.html)

This note explains how to work in the **BSAFE** repo: what to open, how to build, where outputs go, and how that differs from a plain .NET-only tree.

## What you open

- **`BSAFE.sln`** at the repo root is the main entry point for Visual Studio.
- Solution Explorer uses virtual folders (they do not move files on disk):
  - **src-native** – C++ projects (`bsafe`, `bsafe_engine`, `bsafe_core`, `bsafe_service`, `bsafe_manager`)
  - **src-dotnet** – `bsafe_ui`, **BSAFE PE Builder**
  - **installers** – WiX: `bsafe_installer`, `bsafe_manager_installer`, `bsafe_pe_builder_installer`
  - **tests** – `BSAFE.BuildIntegrity.Tests`

## Prerequisites

- **Visual Studio 2022** (or Build Tools) with:
  - Desktop development with **C++**
  - **.NET desktop** workload (WPF)
- **.NET 8 SDK** (for `dotnet` CLI where used)
- **WiX Toolset** is pulled via **NuGet** (`WixToolset.Sdk` on installer projects); no separate WiX install is required for command-line builds if restore works.

## How to build (important)

| Goal | What to use |
|------|-------------|
| Full solution (C++, C#, WiX) | **Visual Studio: Build Solution**, or **`MSBuild.exe`** on **`BSAFE.sln`** with **`Configuration`** and **`Platform=x64`**. |
| Managed / WiX only | **`dotnet build`** on specific **`.csproj`** / **`.wixproj`** can work, but **`dotnet build BSAFE.sln`** does **not** build **`.vcxproj`** C++ projects (you will see errors or skipped native projects). |

Example **Release** build from a **Developer Command Prompt** or PowerShell (adjust path to `MSBuild.exe` via **vswhere** if needed):

```bat
msbuild BSAFE.sln /m /p:Configuration=Release /p:Platform=x64
```

Helper script (same idea):

```powershell
.\tools\Build-Bsafe.ps1 -Configuration Release
```

Optional: copy common binaries and MSIs into **`dist\<Configuration>\x64\`**:

```powershell
.\tools\Build-Bsafe.ps1 -Configuration Release -StageDist
```

## Product version

- **`Directory.Build.props`** at the repo root defines **`<BsafeVersion>`** (four parts). It flows to C++ version resources, .NET assemblies, and WiX **`BSAFE_VERSION`**.
- Release/CI override: `msbuild /p:BsafeVersion=1.2.3.4`

## Where build outputs go (`artifacts/`)

Build outputs are **not** scattered under each project’s **`bin`** for shipping binaries. They are centralized under **`artifacts/`** (listed in **`.gitignore`**, not committed).

| Output | Typical path (x64) |
|--------|-------------------|
| Native EXEs/DLLs | **`artifacts/native/x64/<Debug|Release|Recovery>/`** |
| WPF agent GUI | **`artifacts/bin/bsafe_ui/x64/<Config>/net8.0-windows/win-x64/`** |
| PE Builder (dev build) | **`artifacts/bin/BSAFE.PeBuilder/...`** |
| Agent MSI | **`artifacts/installers/bsafe_agent/<Debug|Release>/en-us/bsafe_agent.msi`** |
| Manager MSI | **`artifacts/installers/bsafe_manager/<Debug|Release>/bsafe_manager.msi`** |
| PE Builder MSI | **`artifacts/installers/bsafe_pe_builder/<Debug|Release>/bsafe_pe_builder.msi`** |
| Flashback MSI | **`artifacts/installers/bsafe_flashback/<Debug|Release>/bsafe_flashback.msi`** (may also land under `en-us\`) |

**Note:** The agent MSI lands under **`en-us\`** because the WiX project builds a localized package (`Package.en-us.wxl`). The filename is still **`bsafe_agent.msi`**.

**Intermediate** files for SDK-style projects (especially **WPF** codegen) still live under each project’s **`obj\`** folder. Only **final** managed build outputs are redirected to **`artifacts/bin/`** via **`Directory.Build.props`**.

**Implementation details:** **`build/Bsafe.Artifacts.props`** defines **`BsafeArtifactRoot`**; **`Directory.Build.props`** sets native **`OutDir`/`IntDir`** and SDK **`BaseOutputPath`**.

## Solution configurations (Debug / Release / Recovery)

- **Debug** / **Release**: normal development and shipping native + managed bits under **`artifacts/native/x64/<Config>/`**.
- **Recovery**: builds **`bsafe_recovery.exe`** (and related native outputs) under **`artifacts/native/x64/Recovery/`** for WinPE. Several projects map **Recovery** to **Release** for managed or installer pieces; see **`bsafe_installer.wixproj`** and **`bsafe_manager_installer.wixproj`** if you need exact behavior.

## Installers (WiX)

| Project | MSI | Installs (summary) |
|---------|-----|---------------------|
| `bsafe_installer` | `bsafe_agent.msi` | Agent CLI, service, self-contained WPF UI, drivers path, Explorer associations for BSAFE extensions, etc. |
| `bsafe_manager_installer` | `bsafe_manager.msi` | Manager exe + service + HTTPS dashboard |
| `bsafe_pe_builder_installer` | `bsafe_pe_builder.msi` | Self-contained **BSAFE.PeBuilder.exe** plus **`StagePeBuilderBundle`** payload (`tools/`, `bsafe_ui/RecoveryMedia/`, `dist/recovery-publish/`, etc.) |
| `bsafe_flashback_installer` | `bsafe_flashback.msi` | **BSAFE Flashback** — Explorer previous-versions UI + shell verbs (requires Agent with self-service recover) |

Building **`bsafe_pe_builder_installer`** runs **`dotnet publish`** with **`StagePeBuilderBundle`** and can take noticeably longer (Recovery native + recovery UI publish).

**Agent MSI** is also produced automatically after **`bsafe_service`** builds in **Release|x64** (see **`AutoBuildInstallerMsi`** in **`bsafe_service.vcxproj`**). Building the **whole solution** in Release still builds all installer projects that are enabled for that configuration.

More detail: **[INSTALLER_NOTES.html](ops/INSTALLER_NOTES.html)**.

## Clean

- **Clean Solution** in Visual Studio runs each project’s **Clean** targets and clears outputs MSBuild tracks (including under **`artifacts/`** for those projects).
- **`tools/Clean-LegacyBuildOutputs.ps1`** removes **leftover** folders from the **old** layout (for example repo-root **`x64\`**, per-project **`x64\`**, stale installer **`bin/obj`** under project dirs). Use if you migrated machines or see duplicate/stray outputs. Optional **`-IncludeGitignoredLinuxBuildRoots`** removes local **`build-linux-recovery-*`** roots at the repo top.

## Tests

```powershell
dotnet test tests/BSAFE.BuildIntegrity.Tests/BSAFE.BuildIntegrity.Tests.csproj -c Release
```

No C++ test runner in this repo; integrity tests are lightweight .NET checks.

## Git: what usually stays out of commits

- **`artifacts/`**, **`dist/`** (local staging), **`bin/`**, **`obj/`** (per **`.gitignore`** patterns)
- Secrets and runtime data under **`licensing-php/`** (see **`.gitignore`**)
- IDE folders such as **`.vs/`**

Commit **source**, **projects**, **`Directory.Build.props`**, **`build/`**, **`tools/`**, **`docs/`**, etc.

## Linux / recovery ISO (separate from the Windows solution)

- **`bsafe_recovery_linux/`** – CMake CLI for Linux recovery.
- **`recovery-linux/`** – Debian live ISO build scripts and web UI scaffolding.

See **[RECOVERY_LINUX_PORT.md](bsafe/RECOVERY_LINUX_PORT.md)** and **[recovery-linux/README.md](../../recovery-linux/README.md)** (repo root).

## Related documentation

- Root **`README.md`** – short build summary and links into **`docs/`**.
- **[ARCHITECTURE_BASELINE.html](protocol/ARCHITECTURE_BASELINE.html)** – solution components.
- **[INSTALLER_NOTES.html](ops/INSTALLER_NOTES.html)** – MSI arguments and build commands.
- **[PE_RECOVERY.html](bsafe/PE_RECOVERY.html)** – WinPE / recovery media.
- **[CONFIG_REFERENCE.md](CONFIG_REFERENCE.md)** – registry and environment.
