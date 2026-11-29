# BSAFE (community)

Windows backup and recovery: CLI agent, local Windows service, WPF UI, WinPE
and Linux recovery tooling, plus optional LiveGuard / Flashback components.

This is the **community / standalone** tree. There is **no license server**,
**no shop portal**, and **no fleet manager (removed)** fleet product in this repository.

## Important

This is backup software. Bad restores or wrong target disks can destroy data.
Test on non-critical machines. **No warranty** (see [LICENSE](LICENSE)).

## Documentation

- [Documentation home](docs/README.html)
- Developer notes under `docs/developer/`
- User notes under `docs/user/`

## Build

Open `BSAFE.sln` in Visual Studio (C++ and C#). Prefer MSBuild / Visual Studio
for native projects. `dotnet build` on the whole solution will not compile C++.

Typical outputs land under `artifacts/` (gitignored).

From the repo root you can also run `tools/Build-Bsafe.ps1`.

## Self-update

Tagged GitHub Releases (`v0.0.1` and newer) can ship `bsafe_agent.msi`. The
agent service checks the latest release by default. See
`docs/developer/UPDATES_GITHUB.md`.

## License

MIT. See [LICENSE](LICENSE).
