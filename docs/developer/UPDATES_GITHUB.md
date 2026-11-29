# Agent self-update (GitHub Releases)

Community builds check GitHub Releases for newer agent MSIs.

## Default feed

- API: `https://api.github.com/repos/bt4073841-ops/bsafe-backup/releases/latest`
- Expected asset name: `bsafe_agent.msi`
- Optional companion hash file in the same release (`SHA256SUMS.txt`)

Override with registry `HKLM\\SOFTWARE\\bsafe\\Config\\UpdateServerUrl` set to the
repo API root, e.g. `https://api.github.com/repos/<owner>/<repo>`.

## Versioning

Product version starts at **0.0.1** (`Directory.Build.props` -> `0.0.1.0`).
Tag releases as `v0.0.1`, `v0.0.2`, ... The release workflow pads to four-part
WiX versions automatically.

## No license portal

Update checks do not require a license key or Manager connection.
