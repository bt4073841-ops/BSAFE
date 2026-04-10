# BSAFE

Windows backup and recovery: CLI agent, local service, optional GUI, and optional management server.

## Documentation

All documentation is under **docs/**:

- **[Documentation home](docs/README.html)** – user guides, developer docs, and operations.
- **[Customer launch checklist](docs/operations/CUSTOMER_LAUNCH_CHECKLIST.md)** – portal go-live, product release gates, and commercial readiness before selling.
- **User:** [User docs index](docs/user/index.html) – getting started, Agent/Manager reference, licensing, troubleshooting.
- **Developer:** [Developer docs index](docs/developer/index.html) – [solution repository guide](docs/developer/SOLUTION_REPOSITORY.html) (what to open, builds, `artifacts/`; [Markdown](docs/developer/SOLUTION_REPOSITORY.md)), architecture, protocols, deployment, [config reference](docs/developer/CONFIG_REFERENCE.md), [error handling](docs/developer/ERROR_HANDLING.md), [codebase audit](docs/developer/CODEBASE_AUDIT.md).

## Build

Open **BSAFE.sln** in Visual Studio (C++ and C# projects). The installer (WiX) and GUI (WPF) are in the solution. Product version is set in **Directory.Build.props** at the repo root.

Use **MSBuild** from Visual Studio (or **Build** in the IDE) for a full solution build. **`dotnet build` on the whole `.sln`** does not compile the C++ projects (it only builds the managed and WiX projects that MSBuild can load under `dotnet`).

Build outputs are unified under **`artifacts/`** (ignored by git). Layout is defined in **`build/Bsafe.Artifacts.props`** and **Directory.Build.props**.

| What | Where (typical) |
|------|-----------------|
| Native EXEs/DLLs (agent, service, manager, libs) | `artifacts/native/x64/<Debug\|Release\|Recovery>/` |
| WPF agent GUI (`bsafe_ui`) | `artifacts/bin/bsafe_ui/x64/<Config>/net8.0-windows/win-x64/` |
| PE Builder (`BSAFE.PeBuilder`) | `artifacts/bin/BSAFE.PeBuilder/...` |
| Agent MSI | `artifacts/installers/bsafe_agent/<Debug\|Release>/en-us/bsafe_agent.msi` (WiX en-us culture output) |
| Manager MSI | `artifacts/installers/bsafe_manager/<Debug\|Release>/bsafe_manager.msi` |
| PE Builder MSI (self-contained app + tools + RecoveryMedia + recovery-publish) | `artifacts/installers/bsafe_pe_builder/<Debug\|Release>/bsafe_pe_builder.msi` |

SDK-style projects still write **intermediate** files under each project’s own `obj\` folder (WPF/XAML codegen). **Final** managed outputs go to `artifacts/bin/`.

**Configurations:** **Debug** and **Release** are the usual developer and shipping builds. **Recovery** builds `bsafe_recovery.exe` (and related native outputs) for WinPE; the agent MSI in **Recovery\|x64** still packages the **Release** WPF payload (see `bsafe_installer.wixproj`).

**Command line (full solution, Release):** from the repo root, run **`tools/Build-Bsafe.ps1`** (optional **`-StageDist`** to copy binaries and MSIs into **`dist/Release/x64/`**).

**Licensing:** customer-facing portal work lives in **`licensing-php/`**. Older or alternate server experiments may appear under other names in **`.gitignore`**; treat **`licensing-php`** as the maintained PHP stack unless a doc says otherwise.

## License

See [docs/legal/LICENSE.txt](docs/legal/LICENSE.txt).
