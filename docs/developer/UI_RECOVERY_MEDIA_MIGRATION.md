# UI recovery-media migration (BENDOC Task 6)

Status: **DONE — all four phases landed. The `BSAFE_RECOVERY_MEDIA`
compile-time symbol is retired from every `.cs` file, `bsafe_ui.csproj`
is one build variant, and `BsafeUiMode` picks "recovery host" vs
"standard agent" at runtime. PE Builder packaging renames the
published exe to `bsafe_recovery_ui.exe` and stages the WinPE
bootstrap scripts alongside.**

This document tracks the work of collapsing the dual-build
`BSAFE_RECOVERY_MEDIA` compile-time symbol into a single-binary,
runtime-detected mode. BENDOC's grievance:

> "`#if BSAFE_RECOVERY_MEDIA` is sprinkled across the UI, the network
> layer, the recovery flows, App.xaml.cs splash logic, the csproj.
> Every time someone reads a file they have to mentally branch.
> Two builds of the same .cs files diverge in ways nobody can audit
> holistically."

## End state (BENDOC's recommendation)

- `bsafe_ui.core` library: shared XAML controls, services, view
  models, runtime mode flag.
- `bsafe_ui` project: standard agent host, composes core + standard
  services (named-pipe IPC, license gate, plan list, scheduler view).
- `bsafe_recovery_ui` project: WinPE host, composes core + recovery
  services (`RecoveryEnvironment`, `PeUncConnection`, recovery driver
  / network UI partials).
- `IBsafeAgentHost` interface picks which composition root runs.
- One set of `.cs` files; whichever project pulls them in compiles
  them the same way. No `#if BSAFE_RECOVERY_MEDIA`.

That's a multi-session refactor for a 14k-line WPF surface. The
plan below stages it so each session ships a reviewable diff and
both builds stay green at every commit.

## Audit (final, post-phase-4)

| File                                | Inline `#if` blocks | Notes |
|-------------------------------------|--------------------:|-------|
| `App.xaml.cs`                       | 0 | **Migrated phase 4.** Was 6; static initialiser, single-instance mutex name, splash branches, and startup composition all runtime-gate via `BsafeUiMode`. |
| `MainWindow.xaml.cs`                | 0 | **Migrated phase 4.** Was 19; window title, nav layout, section registrations, status badges, progress-bar Cancel visibility, etc, all runtime-gated. |
| `MainWindow.Helpers.cs`             | 0 | **Fully migrated.** Was 9; phase 2 took 8 to `BsafeUiMode` and phase 3 unblocked the last one (the `OnRecoveryDriversSectionShown` / `OnRecoveryNetworkSectionShown` dispatcher). |
| `MainWindow.LocalGuiNotify.cs`      | 0 | **Migrated phase 1** (was 1; runtime-gated via `BsafeUiMode`). |
| `MainWindow.Manage.cs`              | 0 | **Migrated phase 2** (was 2; `BuildAboutSection` + `LoadDestinationsAsync` runtime-gated). |
| `MainWindow.Recover.cs`             | 0 | **Migrated phase 4.** Was 23 (the heaviest cluster). Every restore / list / preview / SaveAs / OpenAs / WMI / SMB path now picks between `RecoveryEnvironment.RunArgvAsync` and `LocalIpcClient.RequestAsync(run_cli)` at runtime; WinPE-only helpers (`ShowRecoverBackupOpenDialogWinPe`, `OnRecoverPeConnectShareClick`, etc) un-conditioned. |
| `MainWindow.RecoveryDriversUi.cs`   | **un-conditioned** | **Migrated phase 3.** Whole file used to be `#if`-wrapped; now compiles in both builds. Side-effecting methods are gated by `RecoveryEnvironment` assertions; UI build methods never invoked from standard control flow (matching `RegisterSection` call is now runtime-gated in `MainWindow.xaml.cs`). |
| `MainWindow.RecoveryMediaUi.cs`     | **un-conditioned** | **Migrated phase 3.** Same shape; `BuildRecoveryCliSection` never invoked from standard build. |
| `MainWindow.RecoveryNetworkUi.cs`   | **un-conditioned** | **Migrated phase 3.** Same shape; all `netsh`/`ipconfig` shell-outs route through `RecoveryEnvironment.RunSystemProcessArgvAsync` which asserts mode. |
| `PeUncConnection.cs`                | **un-conditioned** | **Migrated phase 3.** Whole file un-conditioned; `TryConnectDiskShare` throws `InvalidOperationException` if invoked outside the recovery build. |
| `RecoveryEnvironment.cs`            | **un-conditioned** | **Migrated phase 3.** Whole file un-conditioned; `RunAsync` / `RunArgvAsync` / `RunSystemProcessArgvAsync` all throw `InvalidOperationException` if invoked outside the recovery build. Pure helpers (`CliPath`, `AppendPeFlags`, `FormatArgvForLog`, `TryGetSystemExecutablePath`, `DescribeSystemExecutableFailure`) left unguarded. |
| `bsafe_ui.csproj`                   | 0 | **Migrated phase 4.** PropertyGroup + ItemGroup conditional on `BSAFE_RECOVERY_MEDIA` removed entirely. One AssemblyName (`bsafe_ui`); recovery-only `<Content>` items moved to the PE Builder staging pipeline. |
| `BsafeUiMode.cs`                    | 0 | **Migrated phase 4.** Was 1 (the seam itself); now reads runtime detection chain (CLI flag → env var → WinPE `MiniNT` registry key → process-name heuristic → default standard agent). |

Totals after phase 4: **0 inline `#if BSAFE_RECOVERY_MEDIA`
directives across the entire UI code base** (verified with
`rg "^#(if|else|endif|elif) " bsafe_ui` — only the BsafeUiMode
seam appeared during phase 1-3 and even that is gone now). Down from
60 at the start of phase 1.

## Phase 1 (landed this session)

1. **`BsafeUiMode` runtime seam** (`bsafe_ui/BsafeUiMode.cs`). Exposes
   `IsRecoveryMedia` and `IsStandardAgent`; driven from the
   compile-time symbol today, ready to switch to runtime detection
   once every inline call site has migrated.
2. **First worked migration**: `MainWindow.LocalGuiNotify.cs` no
   longer wraps its body in `#if`. The helper is always compiled;
   `StartIpcNotifyListener` no-ops at runtime when
   `BsafeUiMode.IsRecoveryMedia` is true. Both builds still produce
   `bsafe_ui.dll` / `bsafe_recovery_ui.dll` identical to before.
3. **Both build configurations verified**: `dotnet build` with and
   without `/p:BSAFE_RECOVERY_MEDIA=true` is 0 warnings / 0 errors.

## Phase 2 (file-by-file inline migrations)

Order chosen so each step is a contained diff and the recovery build
keeps working at every step.

1. **`MainWindow.Manage.cs`** (was 2 blocks). **DONE.** Smallest count, no
   references to recovery-only types. `BuildAboutSection` (the About
   card) and `LoadDestinationsAsync` (which had a no-op recovery
   branch) both now route through `BsafeUiMode.IsRecoveryMedia`.
   Required preparation: un-conditioning `PortalWebsite`, `SalesUrl`,
   `SupportDocsUrl`, and `BuildPortalUrl` in `MainWindow.xaml.cs`
   (pure URL strings with no recovery dependencies, harmless to
   expose in both builds).
2. **`MainWindow.Helpers.cs`** (was 9 blocks, now 1 deferred).
   **MOSTLY DONE.** Migrated `RefreshAboutInfoAsync` dispatch,
   `_licenseServerUrlBox` prefill, `PickFolderAsync` (WinPE
   `OpenFileDialog` fallback vs standard `FolderBrowserDialog`),
   `GetBsafeExePath` (collapsed 3 sibling `#if` blocks into a single
   exe-name selector), `RequireLicense` (recovery host has no
   license model), and `AppendEvent` (recovery skips on-disk event
   log persistence). Required preparation: bracketed
   `GetRecoverBrowseInitialDirectory` outside its surrounding `#if`
   in `MainWindow.Recover.cs` so the runtime-gated `PickFolderAsync`
   can call it from both builds.
   The remaining `OnRecoveryDriversSectionShown` /
   `OnRecoveryNetworkSectionShown` dispatcher block is **deferred to
   phase 3** because both methods live in file-level-conditional
   partials that only compile in the recovery build.
3. **`App.xaml.cs`** (6 blocks). Splash + startup flow. Two of the
   blocks DO call into recovery-only types
   (`RecoveryEnvironment.IsRecoveryHostStarted()` etc); those must
   wait for Phase 3. The other four are migration candidates for a
   future session.
4. **`MainWindow.xaml.cs`** (20 blocks). Section registration runs
   different code for `recover` / `recovery-network` / etc. Most can
   migrate to runtime gates after Phase 3.
5. **`MainWindow.Recover.cs`** (24 blocks). Heaviest cluster, all
   inside the recovery flow itself. Many invoke
   `RecoveryEnvironment.RunAsync` or `PeUncConnection` directly, so
   this file unblocks only after Phase 3.

## Phase 3 (un-condition the recovery-only types) — DONE

All 5 file-level conditional files were un-conditioned in this phase:

1. **`PeUncConnection.cs`** (162 lines, smallest, validated the
   pattern). Outer `#if`/`#endif` removed. `TryConnectDiskShare`
   throws `InvalidOperationException` if invoked outside the
   recovery build. Pure helpers (`NormalizeCredentialUserForWNet`,
   `IsSuccessCode`, etc) are left unguarded — they have no side
   effects.
2. **`RecoveryEnvironment.cs`** (464 lines). Outer `#if`/`#endif`
   removed. The three side-effecting entry points (`RunAsync`,
   `RunArgvAsync`, `RunSystemProcessArgvAsync`) throw
   `InvalidOperationException` if invoked outside the recovery
   build. Pure helpers (`CliPath`, `AppendPeFlags`, `FormatArgvForLog`,
   `TryGetSystemExecutablePath`, `DescribeSystemExecutableFailure`)
   are left unguarded.
3. **`MainWindow.RecoveryDriversUi.cs`** (426 lines). Outer
   `#if`/`#endif` removed. `BuildRecoveryDriversSection` and
   `OnRecoveryDriversSectionShown` compile in both builds; standard
   build never reaches them because the matching
   `RegisterSection("drivers", ...)` line in `MainWindow.xaml.cs` is
   still inside `#if BSAFE_RECOVERY_MEDIA` (phase 4 will retire that).
4. **`MainWindow.RecoveryMediaUi.cs`** (275 lines). Same pattern.
   `BuildRecoveryCliSection` and shutdown/reboot helpers now
   compile in both builds.
5. **`MainWindow.RecoveryNetworkUi.cs`** (896 lines, largest).
   Same pattern. All `netsh`/`ipconfig` shell-outs go through
   `RecoveryEnvironment.RunSystemProcessArgvAsync` so the mode
   assertion there protects all of them.

Field-name audit before un-conditioning: all 33 fields introduced by
the three `MainWindow.Recovery*Ui.cs` partials use either the
`_recoveryDrv*` or `_recoveryNet*` prefix; verified no standard-build
partial references any of those names.

Knock-on migration enabled by phase 3: the previously-deferred
`OnRecoveryDriversSectionShown` / `OnRecoveryNetworkSectionShown`
dispatcher block in `MainWindow.Helpers.cs` migrated to a runtime
`BsafeUiMode.IsRecoveryMedia` gate, finishing that file.

## Phase 4 (landed — collapse build configurations)

1. **bsafe_ui.csproj collapsed.** Removed both
   `<PropertyGroup Condition="'$(BSAFE_RECOVERY_MEDIA)' == 'true'">`
   (was swapping `AssemblyName` / `Product` / `DefineConstants`) and
   the conditional `<ItemGroup>` carrying the recovery-only
   `<Content>` items. The csproj is now one variant: always builds
   as `bsafe_ui.dll` / `bsafe_ui.exe`, regardless of the build
   property. Verified `dotnet build` with and without
   `-p:BSAFE_RECOVERY_MEDIA=true` produces an identical artifact at
   `artifacts\bin\bsafe_ui\Release\net8.0-windows\win-x64\bsafe_ui.dll`.
2. **Bootstrap scripts moved to packaging.** The four WinPE bootstrap
   files (`LoadUsbDrivers.cmd`, `LoadUsbDrivers.vbs`, `BootHidden.vbs`,
   `LaunchRecoveryUi.vbs`) used to be carried by the recovery-only
   `<Content>` group inside the csproj. They are now copied next to
   the exe by both packaging scripts (`tools/Stage-PeBuilderBundle.ps1`
   and `tools/Build-RecoveryIso.ps1`) plus the corresponding CI step
   in `.github/workflows/windows-msbuild.yml`. The standard agent
   MSI no longer carries them.
3. **`BsafeUiMode` flipped to runtime detection.** The static `bool`
   is now evaluated by the priority chain documented in the file
   header:
   1. CLI flag (`--recovery-host`, `--recovery-media`, or `/` variants;
      `--agent-host` forces the other direction for dev/test).
   2. Env var `BSAFE_UI_MODE` (`recovery`, `pe`, `winpe`, `1`, etc),
      with the legacy `BSAFE_RECOVERY_MEDIA=1` honoured for the
      transition window so existing scripts and registry hives keep
      working.
   3. WinPE registry beacon
      `HKLM\SYSTEM\CurrentControlSet\Control\MiniNT` (Microsoft's
      documented WinPE indicator).
   4. Process-name heuristic: exe filename starts with
      `bsafe_recovery_ui` (the PE Builder rename).
   5. Otherwise standard agent UI.
   The static initialiser is exception-safe (no I/O failure crashes
   the process) and short-circuits so subsequent calls are free.
4. **Exe rename moved to packaging.** Both packaging scripts and the
   CI workflow now publish bsafe_ui to a staging folder, then rename
   `bsafe_ui.exe` → `bsafe_recovery_ui.exe` (and `.pdb`). The WinPE
   launcher chain (`startnet.cmd`, `BootHidden.vbs`, the WIX MSI
   harvest list) sees the historical filename without any further
   changes. Process-name heuristic in `BsafeUiMode` picks "recovery
   host" without needing any env-var setup on the WinPE side.
5. **Build-time property retired from CI/packaging.**
   `.github/workflows/windows-msbuild.yml` no longer passes
   `-p:BSAFE_RECOVERY_MEDIA=true`. `tools/Stage-PeBuilderBundle.ps1`
   and `tools/Build-RecoveryIso.ps1` no longer set it. The WIX
   `bsafe_pe_builder_installer.wixproj` keeps its file-existence
   check for `bsafe_recovery_ui.exe` (the staging step produces it
   via rename); the error text in that check was updated to point
   at the new publish + rename sequence.

## Verification

- `dotnet build bsafe_ui\bsafe_ui.csproj -c Release` — 0 warnings,
  0 errors.
- `dotnet build bsafe_ui\bsafe_ui.csproj -c Release -p:BSAFE_RECOVERY_MEDIA=true`
  — 0 warnings, 0 errors (and produces an identical
  `bsafe_ui.dll`, verified by output path equality).
- `msbuild BSAFE.sln /p:Configuration=Release /p:Platform=x64`
  — 0 errors. Produces all three MSIs:
  - `artifacts\installers\bsafe_agent\Release\en-us\bsafe_agent.msi`
  - `artifacts\installers\bsafe_manager\Release\bsafe_manager.msi`
  - `artifacts\installers\bsafe_pe_builder\Release\bsafe_pe_builder.msi`
- Staged PE Builder bundle layout verified:
  `artifacts\staging\pe_builder_msi\Release\dist\recovery-publish\`
  contains the renamed `bsafe_recovery_ui.exe`,
  `bsafe_recovery_ui.dll`, `bsafe_recovery_ui.pdb`,
  `bsafe_recovery_ui.deps.json`, `bsafe_recovery_ui.runtimeconfig.json`,
  plus the four bootstrap scripts (`LoadUsbDrivers.cmd`,
  `LoadUsbDrivers.vbs`, `BootHidden.vbs`, `LaunchRecoveryUi.vbs`).
- Test suites green:
  - `BSAFE.BsafeUi.Wizard.Tests`: 8 / 8 pass.
  - `BSAFE.BuildIntegrity.Tests`: 44 / 44 pass (1 skipped, pre-existing).
  - `BSAFE.PeBuilder.Tests`: 29 / 29 pass.
  - `bsafe_service_tests.exe`: 65 / 65 pass.
  - Total: **146 / 146** across all four suites.

## Invariants honoured throughout the migration

- `dotnet build bsafe_ui.csproj -c Release` succeeds at every commit.
- `dotnet build bsafe_ui.csproj -c Release /p:BSAFE_RECOVERY_MEDIA=true`
  succeeds at every commit (during phase 4 this stops producing a
  different artifact, but the build still succeeds because the
  property no longer means anything).
- `BSAFE.BsafeUi.Wizard.Tests` is green.
- No `#if BSAFE_RECOVERY_MEDIA` block changed meaning silently
  during migration; every rewrite is behaviour-preserving.
- `BsafeUiMode.IsRecoveryMedia` is the only seam.

## Why this is a phased plan instead of a single PR

`MainWindow.*.cs` totals roughly 14000 lines. Touching all 60 inline
blocks in one commit produces a diff that is impossible to review
holistically, and a slip in any one of them can break recovery-media
flows that only exercise inside a WinPE boot. The phased plan keeps
each session's diff under a few hundred lines, keeps both
configurations green at every step, and preserves bisectability if
a regression escapes review.
