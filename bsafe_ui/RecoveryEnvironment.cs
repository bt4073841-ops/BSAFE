#if BSAFE_RECOVERY_MEDIA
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
        catch (OperationCanceledException) when (!ct.IsCancellationRequested)
        {
            try
            {
                proc.Kill(entireProcessTree: true);
            }
            catch
            {
                /* ignore */
            }

            throw;
        }

        return (proc.ExitCode, stdout.ToString(), stderr.ToString());
    }

    private static readonly HashSet<string> AllowedSystemExecutables = new(StringComparer.OrdinalIgnoreCase)
    {
        "netsh", "net", "ipconfig", "certutil", "drvload", "pnputil", "diskpart", "wmic",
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
        var argList = arguments as IList<string> ?? arguments.ToList();
        if (!TryGetSystemExecutablePath(executableBaseName, out var exe))
        {
            var err = DescribeSystemExecutableFailure(executableBaseName);
            var fallbackLog = FormatArgvForLog(executableBaseName, argList);
            return (-1, err, fallbackLog);
        }

        var commandLineForLog = FormatArgvForLog(exe, argList);

        // netsh parses the legacy command line the same way cmd.exe builds it from a string.
        // Starting netsh.exe directly from .NET (Arguments or ArgumentList) still produced
        // "The following command was not found: wlan show networks mode=bssid" on WinPE.
        // Routing through "cmd /d /c netsh.exe ..." matches a manual shell and fixes wlan.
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

    /// <summary>
    /// WinPE often leaves WLAN AutoConfig stopped; <c>netsh wlan</c> commands fail until <c>wlansvc</c> is running.
    /// If <c>BSAFE_StartWlanStack.cmd</c> exists next to the UI (written by WinRE wlansvc merge), runs it so every merged dependency starts in order.
    /// Otherwise starts <c>RpcSs</c>, <c>nsi</c>, then <c>wlansvc</c>.
    /// </summary>
    public static async Task<(int exitCode, string combined, string commandLineForLog)> TryStartWlansvcAsync()
    {
        var baseDir = AppContext.BaseDirectory.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
        var stackCmd = Path.Combine(baseDir, "BSAFE_StartWlanStack.cmd");
        if (File.Exists(stackCmd))
        {
            var sys32 = GetSystem32Directory();
            var cmdExe = string.IsNullOrEmpty(sys32) ? null : Path.Combine(sys32, "cmd.exe");
            if (!string.IsNullOrEmpty(cmdExe) && File.Exists(cmdExe))
            {
                var commandLineForLog = "cmd /d /c call \"" + stackCmd + "\"";
                var psi = new ProcessStartInfo
                {
                    FileName = cmdExe,
                    UseShellExecute = false,
                    CreateNoWindow = true,
                    RedirectStandardOutput = true,
                    RedirectStandardError = true,
                    StandardOutputEncoding = Encoding.UTF8,
                    StandardErrorEncoding = Encoding.UTF8
                };
                psi.ArgumentList.Add("/d");
                psi.ArgumentList.Add("/c");
                psi.ArgumentList.Add("call");
                psi.ArgumentList.Add(stackCmd);

                using var p = new Process { StartInfo = psi };
                try
                {
                    p.Start();
                }
                catch (Exception ex)
                {
                    return (-1, $"Failed to start WLAN stack script: {ex.Message}", commandLineForLog);
                }

                var stdout = await p.StandardOutput.ReadToEndAsync();
                var stderr = await p.StandardError.ReadToEndAsync();
                await p.WaitForExitAsync();
                var combined = (stdout + "\n" + stderr).Trim();
                if (string.IsNullOrWhiteSpace(combined)) combined = "(no output)";
                return (p.ExitCode, combined, commandLineForLog);
            }
        }

        var (c1, o1, l1) = await RunSystemProcessArgvAsync("net", new[] { "start", "RpcSs" });
        var (c2, o2, l2) = await RunSystemProcessArgvAsync("net", new[] { "start", "nsi" });
        var (c3, o3, l3) = await RunSystemProcessArgvAsync("net", new[] { "start", "Dhcp" });
        var (c4, o4, l4) = await RunSystemProcessArgvAsync("net", new[] { "start", "NlaSvc" });
        var (c5, o5, l5) = await RunSystemProcessArgvAsync("net", new[] { "start", "wlansvc" });
        var combinedFb = string.Join(Environment.NewLine, new[] { o1, o2, o3, o4, o5 }.Where(s => !string.IsNullOrWhiteSpace(s)));
        if (string.IsNullOrWhiteSpace(combinedFb)) combinedFb = "(no output)";
        var log = string.Join(Environment.NewLine, new[] { l1, l2, l3, l4, l5 }.Where(s => !string.IsNullOrWhiteSpace(s)));
        if (string.IsNullOrWhiteSpace(log)) log = "net start RpcSs; net start nsi; net start Dhcp; net start NlaSvc; net start wlansvc";
        return (c5, combinedFb, log);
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
#endif
