# BSAFE (community)

Windows backup and recovery: CLI agent, local Windows service, WPF UI, WinPE
and Linux recovery tooling, plus optional LiveGuard / Flashback components.

This is the **community / standalone** tree. There is **no license server**,
**no shop portal**, and **no fleet Manager** product in this repository.

## Important

This is backup software. Bad restores or wrong target disks can destroy data.
Test on non-critical machines. **No warranty** (see [LICENSE](LICENSE)).

## Download → install → use

1. Open [Releases → latest](https://github.com/bt4073841-ops/BSAFE/releases/latest)
   (or tag `v0.0.1`).
2. Download **`bsafe_agent.msi`** (optional: verify with `SHA256SUMS.txt`).
3. Run the MSI as administrator. Choose standalone / do not join a Manager if asked.
4. Open **BSAFE Agent** from the Start Menu. Confirm **BSAFEService** is running
   (**Logs → Status**).
5. Create a destination and plan under **Backup**, then **Run backup**.

No license key or portal account is required. Step-by-step:
[docs/user/USER_GETTING_STARTED.html](docs/user/USER_GETTING_STARTED.html).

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

Tagged GitHub Releases (`v0.0.1` and newer) ship `bsafe_agent.msi`. The agent
service checks
`https://api.github.com/repos/bt4073841-ops/BSAFE` / releases / latest by
default. See `docs/developer/UPDATES_GITHUB.md`.

## License

MIT. See [LICENSE](LICENSE).
