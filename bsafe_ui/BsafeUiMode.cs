// Copyright (C) BSAFE Software
//
// BsafeUiMode: single source of truth for "is this process running
// as the recovery-media (WinPE) UI vs the normal agent UI?"
//
// Why this exists. BENDOC Task 6: "#if BSAFE_RECOVERY_MEDIA is
// sprinkled across the UI, the network layer, the recovery flows,
// App.xaml.cs splash logic, the csproj. Every time someone reads a
// file they have to mentally branch. Two builds of the same .cs
// files diverge in ways nobody can audit holistically."
//
// Phase 4 end state (this file). The compile-time `BSAFE_RECOVERY_MEDIA`
// symbol has been retired from every .cs file. There is now a single
// `bsafe_ui.dll` / `bsafe_ui.exe` build artifact. The PE Builder
// packaging step renames the published exe to `bsafe_recovery_ui.exe`
// and stages the bootstrap scripts alongside it; on first launch the
// runtime asks `BsafeUiMode.IsRecoveryMedia` to pick the right host.
//
// Detection priority (first match wins):
//   1. CLI flag `--recovery-host` / `--recovery-media`. Highest
//      priority so devs can force-test the recovery UI on a normal
//      desktop without setting an env var.
//   2. Environment variable `BSAFE_UI_MODE`. Values `recovery`,
//      `recovery-media`, `pe`, `winpe`, or `1` mean recovery. Legacy
//      env var `BSAFE_RECOVERY_MEDIA=1` is also honoured for the
//      transition window so existing scripts keep working.
//   3. WinPE registry beacon `HKLM\SYSTEM\CurrentControlSet\Control\MiniNT`.
//      This key only exists in a booted WinPE image; it is the
//      canonical signal documented in Microsoft's WinPE guide.
//   4. Process-name heuristic. If the exe is `bsafe_recovery_ui*` the
//      packaging step renamed it so default to recovery. This is the
//      common path: a customer running the staged BSAFE PE Builder
//      output does not need any environment configuration.
//   5. Otherwise standard agent UI.
//
// Why a process-name heuristic at all. The PE Builder pipeline
// (`tools/Stage-PeBuilderBundle.ps1`, `tools/Build-RecoveryIso.ps1`)
// publishes `bsafe_ui` once and then renames the exe so launcher
// scripts (`startnet.cmd`, `BootHidden.vbs`, etc.) and the WinPE
// boot path can keep using the historical `bsafe_recovery_ui.exe`
// filename. Detecting the rename gives the recovery host its mode
// without forcing the launcher chain to set extra environment.
//
// Why this code runs early. App.xaml.cs's static initializer reads
// `BsafeUiMode.IsRecoveryMedia` before the WPF Application object is
// constructed (to set `WPF_DISABLE_HW_ACCELERATION` before any WPF
// type is touched). The static initializer here therefore must not
// touch WPF, must be exception-safe (no I/O failure should crash the
// process), and must short-circuit so subsequent calls are free.
//
// Migration policy. New code MUST use `BsafeUiMode.IsRecoveryMedia`.
// Old `#if BSAFE_RECOVERY_MEDIA` blocks have all been migrated to
// runtime gates (see `docs/developer/UI_RECOVERY_MEDIA_MIGRATION.md`
// for the audit trail). The remaining packaging-time difference is
// the exe rename + the bootstrap scripts staged by the PE pipeline.

using System;
using System.IO;
using Microsoft.Win32;

namespace bsafe_ui;

internal static class BsafeUiMode
{
    /// <summary>
    /// True when this process is the recovery-media (WinPE) UI host.
    /// Evaluated exactly once at first use and cached for the lifetime
    /// of the process. See file header for the detection priority.
    /// </summary>
    public static bool IsRecoveryMedia { get; } = DetectIsRecoveryMedia();

    /// <summary>
    /// Inverse of <see cref="IsRecoveryMedia"/>. Provided for symmetry
    /// because most call sites read more naturally as "if we are the
    /// standard agent UI" than "if we are not the recovery UI".
    /// </summary>
    public static bool IsStandardAgent => !IsRecoveryMedia;

    private static bool DetectIsRecoveryMedia()
    {
        // 1. CLI flag.
        try
        {
            var argv = Environment.GetCommandLineArgs();
            // Start at 1: argv[0] is the exe path.
            for (var i = 1; i < argv.Length; i++)
            {
                var arg = argv[i];
                if (string.IsNullOrEmpty(arg)) continue;
                if (string.Equals(arg, "--recovery-host", StringComparison.OrdinalIgnoreCase)
                    || string.Equals(arg, "--recovery-media", StringComparison.OrdinalIgnoreCase)
                    || string.Equals(arg, "/recovery-host", StringComparison.OrdinalIgnoreCase)
                    || string.Equals(arg, "/recovery-media", StringComparison.OrdinalIgnoreCase))
                    return true;
                if (string.Equals(arg, "--agent-host", StringComparison.OrdinalIgnoreCase)
                    || string.Equals(arg, "/agent-host", StringComparison.OrdinalIgnoreCase))
                    return false;
            }
        }
        catch
        {
            /* fall through */
        }

        // 2. Environment variable. Honour the legacy
        // `BSAFE_RECOVERY_MEDIA=1` so existing CI scripts and the
        // recovery launcher's set commands keep working during the
        // transition; the canonical new var is `BSAFE_UI_MODE`.
        try
        {
            var ev = Environment.GetEnvironmentVariable("BSAFE_UI_MODE");
            if (IsRecoveryModeValue(ev))
                return true;
            var legacy = Environment.GetEnvironmentVariable("BSAFE_RECOVERY_MEDIA");
            if (IsRecoveryModeValue(legacy))
                return true;
            if (string.Equals(ev, "agent", StringComparison.OrdinalIgnoreCase)
                || string.Equals(ev, "standard", StringComparison.OrdinalIgnoreCase)
                || string.Equals(ev, "0", StringComparison.Ordinal))
                return false;
        }
        catch
        {
            /* fall through */
        }

        // 3. WinPE registry beacon. HKLM\SYSTEM\CurrentControlSet\
        // Control\MiniNT exists exactly when the running Windows is a
        // WinPE image; Microsoft documents this as the supported way
        // to detect PE from a process.
        try
        {
            using var key = Registry.LocalMachine.OpenSubKey(
                @"SYSTEM\CurrentControlSet\Control\MiniNT", writable: false);
            if (key != null)
                return true;
        }
        catch
        {
            /* fall through */
        }

        // 4. Process-name heuristic. The PE Builder packaging renames
        // bsafe_ui.exe -> bsafe_recovery_ui.exe; if we see that
        // rename we're the recovery host.
        try
        {
            var procPath = Environment.ProcessPath;
            if (!string.IsNullOrEmpty(procPath))
            {
                var name = Path.GetFileNameWithoutExtension(procPath);
                if (!string.IsNullOrEmpty(name)
                    && name.StartsWith("bsafe_recovery_ui", StringComparison.OrdinalIgnoreCase))
                    return true;
            }
        }
        catch
        {
            /* fall through */
        }

        // 5. Default: standard agent UI.
        return false;
    }

    private static bool IsRecoveryModeValue(string? value)
    {
        if (string.IsNullOrWhiteSpace(value)) return false;
        var v = value.Trim();
        return string.Equals(v, "1", StringComparison.Ordinal)
            || string.Equals(v, "true", StringComparison.OrdinalIgnoreCase)
            || string.Equals(v, "yes", StringComparison.OrdinalIgnoreCase)
            || string.Equals(v, "recovery", StringComparison.OrdinalIgnoreCase)
            || string.Equals(v, "recovery-media", StringComparison.OrdinalIgnoreCase)
            || string.Equals(v, "recoverymedia", StringComparison.OrdinalIgnoreCase)
            || string.Equals(v, "pe", StringComparison.OrdinalIgnoreCase)
            || string.Equals(v, "winpe", StringComparison.OrdinalIgnoreCase);
    }
}
