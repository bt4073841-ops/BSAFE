using System.IO;
using System.Text;

namespace bsafe_ui;

/// <summary>
/// Best-effort crash log for the WPF UI process. Writes a one-line-per-event
/// log so that if BuildUi or any other startup step throws, an operator on a
/// remote target machine has SOMETHING durable to look at instead of staring
/// at a silent empty window. Never throws.
///
/// File: %ProgramData%\BSAFE\Agent\agent_ui_crash.log
///
/// The agent_events.jsonl path (AgentEventLog) is reserved for service-level
/// backup/restore events that the UI surfaces in the Logs tab. Startup
/// failures cannot be written there because AgentEventLog itself requires a
/// constructed MainWindow; this file deliberately depends only on Path/IO so
/// it works no matter how early the failure happens.
/// </summary>
internal static class AppCrashLog
{
    private static readonly object Sync = new();

    public static string Directory =>
        Path.Combine(
            Environment.GetFolderPath(Environment.SpecialFolder.CommonApplicationData),
            "BSAFE",
            "Agent");

    public static string FilePath => Path.Combine(Directory, "agent_ui_crash.log");

    public static void Write(string source, Exception? ex, string? extra = null)
    {
        try
        {
            lock (Sync)
            {
                System.IO.Directory.CreateDirectory(Directory);
                var sb = new StringBuilder(512);
                sb.Append('[').Append(DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss.fff")).Append("] ");
                sb.Append(source).Append(": ");
                if (ex is null)
                {
                    sb.Append(extra ?? "(no exception, no extra)");
                }
                else
                {
                    sb.Append(ex.GetType().FullName).Append(": ").Append(ex.Message);
                    if (!string.IsNullOrEmpty(extra))
                    {
                        sb.Append(" | ").Append(extra);
                    }

                    var st = ex.StackTrace;
                    if (!string.IsNullOrEmpty(st))
                    {
                        sb.Append('\n').Append(st);
                    }

                    var inner = ex.InnerException;
                    var depth = 0;
                    while (inner is not null && depth < 5)
                    {
                        sb.Append("\n -> ").Append(inner.GetType().FullName).Append(": ").Append(inner.Message);
                        if (!string.IsNullOrEmpty(inner.StackTrace))
                        {
                            sb.Append('\n').Append(inner.StackTrace);
                        }

                        inner = inner.InnerException;
                        depth++;
                    }
                }

                sb.Append('\n');
                File.AppendAllText(FilePath, sb.ToString(), Encoding.UTF8);
            }
        }
        catch
        {
            /* never throw from the crash logger */
        }
    }
}
