# BSAFE

Windows backup and recovery: CLI agent, local Windows service, WPF UI, fleet
Manager, WinPE and Linux recovery tooling, plus optional LiveGuard / Flashback
components.

MIT-licensed open source. There is **no shop**, **no paid licensing portal**,
and **no license key** required.

## Important

This is backup software. Bad restores or wrong target disks can destroy data.
Test on non-critical machines. **No warranty** (see [LICENSE](LICENSE)).

## Download → install → use

1. Open [Releases → v0.0.1](https://github.com/bt4073841-ops/bsafe-backup/releases/tag/v0.0.1)
   (or [latest](https://github.com/bt4073841-ops/bsafe-backup/releases/latest)).
2. Download the MSI(s) you need (optional: verify with `SHA256SUMS.txt`).
3. Run each MSI as administrator.
4. Open **BSAFE Agent** from the Start Menu. Confirm **BSAFEService** is running
   (**Logs → Status**).
5. Create a destination and plan under **Backup**, then **Run backup**.

For a multi-machine fleet, also install **`bsafe_manager.msi`**, open the
dashboard (default `https://127.0.0.1:8443/`), then optionally join agents via
the Agent installer “join a Manager” step or `bsafe set-server`.

Step-by-step:
[docs/user/USER_GETTING_STARTED.html](docs/user/USER_GETTING_STARTED.html).

### Release assets

| Asset | Role |
|-------|------|
| `bsafe_agent.msi` | Agent install (CLI + service + WPF UI) |
| `bsafe_manager.msi` | Local fleet Manager (HTTPS dashboard) |
| `bsafe.exe` | Standalone CLI (also inside the agent MSI) |
| `bsafe_service.exe` | Windows service binary (also inside the agent MSI) |
| `bsafe_manager.exe` | Manager binary (also inside the manager MSI) |
| `bsafe_recovery.exe` | WinPE recovery CLI |
| `bsafe_pe_builder.msi` | WinPE USB/ISO builder |
| `bsafe_flashback.msi` | Optional Explorer previous-versions helper (needs Agent) |
| `bsafe_liveguard.msi` | Optional LiveGuard Explorer helper (needs Agent) |
| `SHA256SUMS.txt` | SHA-256 of every asset above |

Direct downloads (once attached to a release):
`https://github.com/bt4073841-ops/bsafe-backup/releases/download/<tag>/<asset-name>`

### Linux recovery ISO

Source under `recovery-linux/` (needs Linux `live-build`). A prebuilt ISO is
not always attached to every GitHub Release. See `recovery-linux/README.md`.

### Not in this repository

| Piece | Why |
|-------|-----|
| Shop / paid licensing portal | Commercial SaaS; not part of this product tree. |

## Documentation

- [Documentation home](docs/README.html)
- Developer notes under `docs/developer/`
- User notes under `docs/user/`
- Release scope: [docs/developer/RELEASE_SCOPE.md](docs/developer/RELEASE_SCOPE.md)

## Build

Open `BSAFE.sln` in Visual Studio (C++ and C#). Prefer MSBuild / Visual Studio
for native projects. `dotnet build` on the whole solution will not compile C++.

Typical outputs land under `artifacts/` (gitignored).

From the repo root you can also run `tools/Build-Bsafe.ps1`.

## Self-update

Tagged GitHub Releases (`v0.0.1` and newer) ship `bsafe_agent.msi`. The agent
service checks
`https://api.github.com/repos/bt4073841-ops/bsafe-backup` / releases / latest by
default. See `docs/developer/UPDATES_GITHUB.md`.

## License

MIT. See [LICENSE](LICENSE).
