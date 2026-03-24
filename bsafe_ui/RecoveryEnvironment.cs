#if BSAFE_RECOVERY_MEDIA
using System.Diagnostics;
using System.IO;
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

    public static async Task<(int exitCode, string stdout, string stderr)> RunAsync(string arguments, TimeSpan timeout,
        CancellationToken ct = default)
    {
        var psi = new ProcessStartInfo
        {
            FileName = CliPath,
            Arguments = AppendPeFlags(arguments),
            UseShellExecute = false,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            StandardOutputEncoding = Encoding.UTF8,
            StandardErrorEncoding = Encoding.UTF8,
            CreateNoWindow = true
        };
        using var proc = new Process { StartInfo = psi, EnableRaisingEvents = true };
        var stdout = new StringBuilder();
        var stderr = new StringBuilder();
        proc.OutputDataReceived += (_, e) => { if (e.Data != null) stdout.AppendLine(e.Data); };
        proc.ErrorDataReceived += (_, e) => { if (e.Data != null) stderr.AppendLine(e.Data); };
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
}
#endif
