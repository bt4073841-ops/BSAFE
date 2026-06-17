// BENDOC Task 6 phase 3: this file was historically gated by
// `#if BSAFE_RECOVERY_MEDIA`. It is now compiled in BOTH builds so
// that the source set yields both `bsafe_ui.dll` and
// `bsafe_recovery_ui.dll` from one set of files.
//
// Why this is safe in the standard agent build:
//   - The class is `internal static`; no external assembly sees it.
//   - All current call sites (in MainWindow.xaml.cs,
//     MainWindow.Recover.cs, MainWindow.RecoveryDriversUi.cs,
//     MainWindow.RecoveryMediaUi.cs, MainWindow.RecoveryNetworkUi.cs)
//     are still inside `#if BSAFE_RECOVERY_MEDIA` blocks; the
//     standard build's control flow cannot reach this code today.
//   - The three side-effecting methods (RunAsync, RunArgvAsync,
//     RunSystemProcessArgvAsync) carry a BsafeUiMode assertion at
//     entry. Pure helpers (CliPath getter, AppendPeFlags,
//     FormatArgvForLog, TryGetSystemExecutablePath,
//     DescribeSystemExecutableFailure) are left unguarded because
//     they have no side effects and are useful as static helpers.
//   - The shell32 / kernel32 P/Invokes resolve lazily; the JIT
//     does not bind them until first call.
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;

namespace bsafe_ui;

/// <summary>Runs <c>bsafe_recovery.exe</c> next to the UI with <c>--no-reg</c> (WinPE-friendly).</summary>
internal static class RecoveryEnvironment
{
    public static string CliPath
    {
        get
        {
            var dir = AppContext.BaseDirectory.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
            var p = Path.Combine(dir, "bsafe_recovery.exe");
            return File.Exists(p) ? p : "bsafe_recovery.exe";
        }
    }

    public static string AppendPeFlags(string args)
    {
        var a = (args ?? "").Trim();
        if (a.IndexOf("--no-reg", StringComparison.OrdinalIgnoreCase) < 0)
            a += " --no-reg";
        return a;
    }

    /// <summary>Same parsing rules as <c>CreateProcess</c> for a command-line string (matches quoted recovery CLI arguments from the UI).</summary>
    private static string[] TokenizeCmdLine(string cmdLine)
    {
        var p = CommandLineToArgvW(cmdLine, out int n);
        if (p == IntPtr.Zero)
            throw new Win32Exception(Marshal.GetLastWin32Error());
        try
        {
            var args = new string[n];
            for (var i = 0; i < n; i++)
            {
                var s = Marshal.PtrToStringUni(Marshal.ReadIntPtr(p, i * IntPtr.Size));
                args[i] = s ?? "";
            }

            return args;
        }
        finally
        {
            _ = LocalFree(p);
        }
    }

    /// <param name="onStdoutLine">Optional: invoked for each stdout line as it arrives (e.g. <c>--telemetry</c> PROGRESS lines).</param>
    /// <param name="onStderrLine">Optional: invoked for each stderr line as it arrives.</param>
    public static async Task<(int exitCode, string stdout, string stderr)> RunAsync(string arguments, TimeSpan timeout,
        CancellationToken ct = default, Action<string>? onStdoutLine = null, Action<string>? onStderrLine = null)
    {
        // BENDOC Task 6 phase 3: defensive guard - bsafe_recovery.exe
        // is the WinPE-mode CLI binary; spawning it from the standard
        // agent UI would either fail (binary not present) or behave
        // unexpectedly (it expects --no-reg / no service running).
        if (!BsafeUiMode.IsRecoveryMedia)
            throw new InvalidOperationException(
                "RecoveryEnvironment.RunAsync may only be called from the recovery-media UI build.");
        var line = AppendPeFlags(arguments);
        var psi = new ProcessStartInfo
        {
            FileName = CliPath,
            UseShellExecute = false,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            StandardOutputEncoding = Encoding.UTF8,
            StandardErrorEncoding = Encoding.UTF8,
            CreateNoWindow = true
        };
        try
        {
            foreach (var tok in TokenizeCmdLine(line))
                psi.ArgumentList.Add(tok);
        }
        catch (Win32Exception)
        {
            psi.ArgumentList.Clear();
            psi.Arguments = line;
        }
        using var proc = new Process { StartInfo = psi, EnableRaisingEvents = true };
        var stdout = new StringBuilder();
        var stderr = new StringBuilder();
        proc.OutputDataReceived += (_, e) =>
        {
            if (e.Data == null) return;
            stdout.AppendLine(e.Data);
            onStdoutLine?.Invoke(e.Data);
        };
        proc.ErrorDataReceived += (_, e) =>
        {
            if (e.Data == null) return;
            stderr.AppendLine(e.Data);
            onStderrLine?.Invoke(e.Data);
        };
        proc.Start();
        proc.BeginOutputReadLine();
        proc.BeginErrorReadLine();
        using var linked = CancellationTokenSource.CreateLinkedTokenSource(ct);
        linked.CancelAfter(timeout);
        try
        {
            await proc.WaitForExitAsync(linked.Token);
        }
        catch (OperationCanceledException)
        {
            try
            {
                proc.Kill(entireProcessTree: true);
            }
            catch
            {
                /* ignore */
            }

            await proc.WaitForExitAsync(CancellationToken.None);
            var userCancel = ct.IsCancellationRequested;
            return (userCancel ? -130 : -124, stdout.ToString(), stderr.ToString());
        }

        return (proc.ExitCode, stdout.ToString(), stderr.ToString());
    }

    /// <summary>
    /// Runs the recovery CLI with argv-style arguments (no shell quoting). Use this for UNC paths:
    /// <see cref="RunAsync"/> builds one string and re-parses it with <c>CommandLineToArgvW</c>, which does not match
    /// <see cref="MainWindow.EscapeCliArg"/> doubling; that mismatch can corrupt <c>\\server\share</c> and cause WNet 67.
    /// </summary>
    public static async Task<(int exitCode, string stdout, string stderr)> RunArgvAsync(
        IReadOnlyList<string> arguments,
        TimeSpan timeout,
        CancellationToken ct = default,
        Action<string>? onStdoutLine = null,
        Action<string>? onStderrLine = null)
    {
        // BENDOC Task 6 phase 3: see RunAsync for rationale.
        if (!BsafeUiMode.IsRecoveryMedia)
            throw new InvalidOperationException(
                "RecoveryEnvironment.RunArgvAsync may only be called from the recovery-media UI build.");
        if (arguments == null || arguments.Count == 0)
            throw new ArgumentException("At least the command name is required.", nameof(arguments));

        var psi = new ProcessStartInfo
        {
            FileName = CliPath,
            UseShellExecute = false,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            StandardOutputEncoding = Encoding.UTF8,
            StandardErrorEncoding = Encoding.UTF8,
            CreateNoWindow = true
        };

        foreach (var a in arguments)
            psi.ArgumentList.Add(a);

        if (!arguments.Any(x => string.Equals(x, "--no-reg", StringComparison.OrdinalIgnoreCase)))
            psi.ArgumentList.Add("--no-reg");

        using var proc = new Process { StartInfo = psi, EnableRaisingEvents = true };
        var stdout = new StringBuilder();
        var stderr = new StringBuilder();
        proc.OutputDataReceived += (_, e) =>
        {
            if (e.Data == null) return;
            stdout.AppendLine(e.Data);
            onStdoutLine?.Invoke(e.Data);
        };
        proc.ErrorDataReceived += (_, e) =>
        {
            if (e.Data == null) return;
            stderr.AppendLine(e.Data);
            onStderrLine?.Invoke(e.Data);
        };
        proc.Start();
        proc.BeginOutputReadLine();
        proc.BeginErrorReadLine();
        using var linked = CancellationTokenSource.CreateLinkedTokenSource(ct);
        linked.CancelAfter(timeout);
        try
        {
            await proc.WaitForExitAsync(linked.Token);
        }
        catch (OperationCanceledException)
        {
            try
            {
                proc.Kill(entireProcessTree: true);
            }
            catch
            {
                /* ignore */
            }

            await proc.WaitForExitAsync(CancellationToken.None);
            var userCancel = ct.IsCancellationRequested;
            return (userCancel ? -130 : -124, stdout.ToString(), stderr.ToString());
        }

        return (proc.ExitCode, stdout.ToString(), stderr.ToString());
    }

    private static readonly HashSet<string> AllowedSystemExecutables = new(StringComparer.OrdinalIgnoreCase)
    {
        "netsh", "net", "ipconfig", "drvload", "pnputil", "diskpart", "wmic",
        "ping", "route", "nslookup", "tracert", "arp"
    };

    /// <summary>Native System32 directory for this process (WinPE: usually X:\Windows\System32).</summary>
    private static string GetSystem32Directory()
    {
        try
        {
            var d = Environment.SystemDirectory;
            if (!string.IsNullOrWhiteSpace(d) && Directory.Exists(d))
                return d;
        }
        catch
        {
            /* ignore */
        }

        var win = Environment.GetFolderPath(Environment.SpecialFolder.Windows);
        if (!string.IsNullOrWhiteSpace(win))
        {
            var fallback = Path.Combine(win, "System32");
            if (Directory.Exists(fallback))
                return fallback;
        }

        return "";
    }

    /// <summary>Resolve an allowlisted System32 executable (basename only; rejects path separators).</summary>
    public static bool TryGetSystemExecutablePath(string baseName, out string fullPath)
    {
        fullPath = "";
        var n = (baseName ?? "").Trim();
        if (n.EndsWith(".exe", StringComparison.OrdinalIgnoreCase))
            n = n[..^4];
        if (n.Length == 0
            || n.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0
            || n.Contains('\\', StringComparison.Ordinal)
            || n.Contains('/', StringComparison.Ordinal)
            || n.Contains(':', StringComparison.Ordinal))
            return false;
        if (!AllowedSystemExecutables.Contains(n))
            return false;
        var sys = GetSystem32Directory();
        if (string.IsNullOrEmpty(sys))
            return false;

        if (string.Equals(n, "wmic", StringComparison.OrdinalIgnoreCase))
        {
            var wbem = Path.Combine(sys, "wbem", "wmic.exe");
            if (File.Exists(wbem))
            {
                fullPath = wbem;
                return true;
            }
        }

        fullPath = Path.Combine(sys, n + ".exe");
        return File.Exists(fullPath);
    }

    /// <summary>Human-readable reason <see cref="TryGetSystemExecutablePath"/> failed (allowlist, missing folder, or missing file).</summary>
    public static string DescribeSystemExecutableFailure(string executableBaseName)
    {
        var n = (executableBaseName ?? "").Trim();
        if (n.EndsWith(".exe", StringComparison.OrdinalIgnoreCase))
            n = n[..^4];
        if (n.Length == 0
            || n.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0
            || n.Contains('\\', StringComparison.Ordinal)
            || n.Contains('/', StringComparison.Ordinal)
            || n.Contains(':', StringComparison.Ordinal))
            return $"Invalid executable name: {executableBaseName}";

        if (!AllowedSystemExecutables.Contains(n))
            return $"{n}.exe is not an allowlisted system tool.";

        var sys = GetSystem32Directory();
        if (string.IsNullOrEmpty(sys))
            return $"Could not resolve System32 (WINDIR / SystemDirectory). Cannot run {n}.exe.";

        if (string.Equals(n, "wmic", StringComparison.OrdinalIgnoreCase))
        {
            var wbem = Path.Combine(sys, "wbem", "wmic.exe");
            var flat = Path.Combine(sys, "wmic.exe");
            return $"wmic.exe not found. Checked: \"{wbem}\" and \"{flat}\". Add WinPE scripting/WMI packages or use a full image.";
        }

        var expected = Path.Combine(sys, n + ".exe");
        return $"{n}.exe not found at \"{expected}\". This WinPE image may omit that tool; add the matching Windows optional component or use full Windows.";
    }

    /// <summary>Runs an allowlisted System32 program with argv-style arguments (no shell, safe for user-supplied tokens).</summary>
    /// <returns>exit code, combined stdout+stderr, and the exact command line (full exe path) for UI logs.</returns>
    public static async Task<(int exitCode, string combined, string commandLineForLog)> RunSystemProcessArgvAsync(string executableBaseName, IEnumerable<string> arguments)
    {
        // BENDOC Task 6 phase 3: defensive guard. Standard agent UI
        // has no business shelling out to ipconfig / netsh / etc
        // from a UI thread; that is a WinPE recovery workflow.
        if (!BsafeUiMode.IsRecoveryMedia)
            throw new InvalidOperationException(
                "RecoveryEnvironment.RunSystemProcessArgvAsync may only be called from the recovery-media UI build.");
        var argList = arguments as IList<string> ?? arguments.ToList();
        if (!TryGetSystemExecutablePath(executableBaseName, out var exe))
        {
            var err = DescribeSystemExecutableFailure(executableBaseName);
            var fallbackLog = FormatArgvForLog(executableBaseName, argList);
            return (-1, err, fallbackLog);
        }

        var commandLineForLog = FormatArgvForLog(exe, argList);

        // netsh on WinPE parses argv like cmd.exe; routing through cmd avoids missing-context errors.
        if (string.Equals(executableBaseName, "netsh", StringComparison.OrdinalIgnoreCase))
            return await RunViaCmdNoWindowAsync(exe, argList, commandLineForLog);

        var psi = new ProcessStartInfo
        {
            FileName = exe,
            Arguments = BuildWindowsProcessArguments(argList),
            UseShellExecute = false,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            StandardOutputEncoding = Encoding.UTF8,
            StandardErrorEncoding = Encoding.UTF8,
            CreateNoWindow = true
        };

        using var p = new Process { StartInfo = psi };
        try
        {
            p.Start();
        }
        catch (Exception ex)
        {
            return (-1, $"Failed to start \"{exe}\": {ex.Message}", commandLineForLog);
        }

        var stdout = await p.StandardOutput.ReadToEndAsync();
        var stderr = await p.StandardError.ReadToEndAsync();
        await p.WaitForExitAsync();
        var combined = (stdout + "\n" + stderr).Trim();
        if (string.IsNullOrWhiteSpace(combined)) combined = "(no output)";
        return (p.ExitCode, combined, commandLineForLog);
    }

    /// <summary>Runs <paramref name="executableFullPath"/> with argv via <c>cmd /d /c</c> (CREATE_NO_WINDOW). Used for netsh on WinPE.</summary>
    private static async Task<(int exitCode, string combined, string commandLineForLog)> RunViaCmdNoWindowAsync(
        string executableFullPath, IList<string> argList, string commandLineForLog)
    {
        var sys32 = GetSystem32Directory();
        var cmdExe = Path.Combine(sys32, "cmd.exe");
        if (string.IsNullOrEmpty(sys32) || !File.Exists(cmdExe))
            return (-1, "cmd.exe not found under System32.", commandLineForLog);

        var inner = new StringBuilder();
        AppendWindowsProcessArgument(inner, executableFullPath);
        for (var i = 0; i < argList.Count; i++)
        {
            inner.Append(' ');
            AppendWindowsProcessArgument(inner, argList[i] ?? "");
        }

        var cmdArgs = "/d /c " + QuoteForCmdPassThrough(inner.ToString());

        var psi = new ProcessStartInfo
        {
            FileName = cmdExe,
            Arguments = cmdArgs,
            UseShellExecute = false,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            StandardOutputEncoding = Encoding.UTF8,
            StandardErrorEncoding = Encoding.UTF8,
            CreateNoWindow = true
        };

        using var p = new Process { StartInfo = psi };
        try
        {
            p.Start();
        }
        catch (Exception ex)
        {
            return (-1, $"Failed to start \"{cmdExe}\": {ex.Message}", commandLineForLog);
        }

        var stdout = await p.StandardOutput.ReadToEndAsync();
        var stderr = await p.StandardError.ReadToEndAsync();
        await p.WaitForExitAsync();
        var combined = (stdout + "\n" + stderr).Trim();
        if (string.IsNullOrWhiteSpace(combined)) combined = "(no output)";
        return (p.ExitCode, combined, commandLineForLog);
    }

    /// <summary>Wraps a string for <c>cmd /c "..."</c> when the payload may contain <c>&amp;</c> or spaces (inner <c>"</c> doubled).</summary>
    private static string QuoteForCmdPassThrough(string s)
    {
        return "\"" + s.Replace("\"", "\"\"", StringComparison.Ordinal) + "\"";
    }

    /// <summary>Formatted command line for logs (argv joined; pass full path to match what was executed).</summary>
    public static string FormatArgvForLog(string executablePathOrBase, IEnumerable<string> arguments) =>
        executablePathOrBase + " " + string.Join(" ", arguments.Select(FormatLogArg));

    private static string FormatLogArg(string a)
    {
        if (string.IsNullOrEmpty(a)) return "\"\"";
        if (a.Contains(' ', StringComparison.Ordinal) || a.Contains('"', StringComparison.Ordinal))
            return "\"" + a.Replace("\"", "\\\"", StringComparison.Ordinal) + "\"";
        return a;
    }

    /// <summary>Builds the tail passed to CreateProcess so CommandLineToArgvW and legacy tools (notably netsh) see separate arguments.</summary>
    private static string BuildWindowsProcessArguments(IList<string> args)
    {
        if (args == null || args.Count == 0)
            return "";

        var sb = new StringBuilder();
        for (var i = 0; i < args.Count; i++)
        {
            if (i > 0)
                sb.Append(' ');
            AppendWindowsProcessArgument(sb, args[i] ?? "");
        }

        return sb.ToString();
    }

    private static void AppendWindowsProcessArgument(StringBuilder sb, string arg)
    {
        if (arg.Length == 0)
        {
            sb.Append("\"\"");
            return;
        }

        var needsQuotes = false;
        foreach (var c in arg)
        {
            if (char.IsWhiteSpace(c) || c == '"')
            {
                needsQuotes = true;
                break;
            }
        }

        if (!needsQuotes)
        {
            sb.Append(arg);
            return;
        }

        sb.Append('"');
        foreach (var c in arg)
        {
            if (c == '"')
                sb.Append('\\');
            sb.Append(c);
        }

        sb.Append('"');
    }

    [DllImport("shell32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern IntPtr CommandLineToArgvW(string lpCmdLine, out int pNumArgs);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern IntPtr LocalFree(IntPtr hMem);
}
