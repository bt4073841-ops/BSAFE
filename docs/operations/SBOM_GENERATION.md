# SBOM generation

This document explains how every shippable BSAFE artifact gets a Software
Bill of Materials (SBOM), and where to find them. It is the artifact a
customer in a regulated industry (finance, healthcare, public sector)
will ask for as part of their procurement security review.

## Format

Every SBOM is **CycloneDX 1.5 JSON**. We picked CycloneDX over SPDX
because the audience for these SBOMs is procurement security teams whose
tooling (Snyk, Mend, Anchore, Trivy, OWASP Dependency-Track) consumes
CycloneDX without conversion.

Each SBOM has:

* A `serialNumber` (random `urn:uuid:...`) so reissues can be tracked.
* A `metadata.timestamp` (UTC ISO 8601).
* A `metadata.tools` entry naming the BSAFE script that produced it.
* A `metadata.component` describing the artifact itself, with a SHA-256
  hash of the binary on disk where applicable.
* A `components` array, one entry per dependency or shipped subcomponent.

## What gets an SBOM

| Artifact | SBOM file | Generator | When |
|----------|-----------|-----------|------|
| Manager + agent + PE Builder MSIs and the loose CLI/service binaries | `sbom.cyclonedx.json` (in the release ZIP) | `syft` from a release runner | `.github/workflows/release.yml` (W3.11) |
| Recovery Linux ISO | `<iso-name>.cdx.json` next to the ISO | `recovery-linux/build/generate-sbom.sh` | At the end of `recovery-linux/build/build-debian-live.sh` (W13.C) |
| WinPE recovery ISO | `<iso-name>.cdx.json` next to the ISO | `tools/Generate-WinPeSbom.ps1` | Mid-build, before DISM commit, in `tools/Build-RecoveryIso.ps1` (W13.C) |

The first row is the existing audit W3.11 release-pipeline SBOM. The
remaining two were added under W13.C to close audit section 5 row 6
("No bills of materials for the recovery ISO and WinPE").

## How the recovery-Linux SBOM is produced

`recovery-linux/build/generate-sbom.sh` runs after `lb build`. It:

1. Locates the largest `*.squashfs` under `binary/` (the live rootfs).
2. Extracts only `var/lib/dpkg/status` from that squashfs into a temp dir.
3. Parses each "installed" package: name, version, architecture, source,
   maintainer.
4. Emits one `library` component per package, with a Debian PURL
   (`pkg:deb/debian/<name>@<version>?arch=<arch>`).
5. Adds a top-level `operating-system` component with the ISO file name,
   SHA-256, and byte size.

Dependencies: `unsquashfs` (from `squashfs-tools`) and `python3`. Both
are required by other parts of the live build, so this adds no new
package to the build host.

If the SBOM step fails, the build still produces a usable ISO. A
warning is logged and the `BSAFE_SBOM_PATH` line is omitted from
`work/live-build/.bsafe-build-report.meta`.

## How the WinPE SBOM is produced

`tools/Generate-WinPeSbom.ps1` runs while the WinPE image is still
mounted and committed packages are present. It calls:

* `dism /Image:<MountDir> /Get-Packages` to enumerate optional
  components (WinPE-WMI, WinPE-PowerShell, WinPE-EnhancedStorage,
  language packs, etc.) with their state, release type, install time.
* `dism /Image:<MountDir> /Get-Drivers /All` to enumerate every driver
  INF in the offline driver store, including inbox drivers and any the
  PE Builder injected.

The base WinPE version is read from the file version of
`Windows\System32\ntoskrnl.exe` inside the mounted image.

Outputs are emitted as `application` components (for packages) and
`firmware` components (for drivers), each with a `pkg:winpe/...` or
`pkg:winpe-driver/...` PURL. The top-level component records the ISO
SHA-256 if `-IsoPath` is supplied.

The script lives next to `Build-RecoveryIso.ps1`. It runs as a
child PowerShell process so a parsing error inside the SBOM step
cannot leave the parent script with a half-built `$ErrorActionPreference`
state. A non-zero exit from the SBOM step is logged and ignored: the
DISM unmount + commit must always run.

## Verifying an SBOM

You can sanity-check any SBOM with:

```powershell
$sbom = Get-Content .\BSAFE-Recovery.cdx.json -Raw | ConvertFrom-Json
$sbom.bomFormat                                      # "CycloneDX"
$sbom.specVersion                                    # "1.5"
$sbom.metadata.component.hashes[0].content           # SHA-256 of the ISO
$sbom.components.Count                               # number of subcomponents
```

For deep validation, run [`cyclonedx-cli`](https://github.com/CycloneDX/cyclonedx-cli):

```powershell
cyclonedx-cli validate --input-file .\BSAFE-Recovery.cdx.json --input-format json --fail-on-errors
```

## Roadmap

* Sign each SBOM with the same Authenticode certificate that signs the
  installer once the EV cert is provisioned (audit residual).
* Publish per-release SBOMs to a public Dependency-Track instance so
  customers can subscribe to CVE notifications by SBOM.
* Extend the WinPE SBOM script to embed the OS Build number from
  `HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion` inside the
  mounted hive (currently we report ntoskrnl FileVersion only).
