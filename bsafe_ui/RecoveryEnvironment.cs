#if BSAFE_RECOVERY_MEDIA
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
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

    /// <summary>Runs a system executable (netsh, drvload, certutil, pnputil, etc.) and returns combined stdout and stderr.</summary>
    public static async Task<(int exitCode, string combined)> RunSystemProcessAsync(string fileName, string arguments)
    {
        var psi = new ProcessStartInfo
        {
            FileName = fileName,
            Arguments = arguments,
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
            return (-1, ex.Message);
        }

        var stdout = await p.StandardOutput.ReadToEndAsync();
        var stderr = await p.StandardError.ReadToEndAsync();
        await p.WaitForExitAsync();
        var combined = (stdout + "\n" + stderr).Trim();
        if (string.IsNullOrWhiteSpace(combined)) combined = "(no output)";
        return (p.ExitCode, combined);
    }

    [DllImport("shell32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern IntPtr CommandLineToArgvW(string lpCmdLine, out int pNumArgs);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern IntPtr LocalFree(IntPtr hMem);
}
#endif
