using System.Runtime.CompilerServices;

namespace bsafe_ui;

/// <summary>
/// BENDOC "smaller things": consolidate the fire-and-forget pattern.
///
/// The agent UI used to scatter <c>_ = SomeAsync()</c> across the
/// MainWindow partials. That worked, but it had two real-world cost
/// modes that bit us during incident response:
///
///   1. Failure latency. A throwing fire-and-forget task only
///      surfaces when the GC finalises its Task object and the
///      runtime fires <c>TaskScheduler.UnobservedTaskException</c>.
///      That can be minutes after the actual failure. By the time
///      <see cref="AppCrashLog"/> records it, the user has already
///      filed a "the UI just stopped updating" ticket and the
///      original stack frame is long gone.
///   2. Triage cost. The unobserved-task callback only sees the
///      exception itself: no information about which call site
///      kicked off the task. Two refresh loops failing for two
///      different reasons look identical in the log.
///
/// <see cref="FireAndForget"/> fixes both: it attaches a tagged
/// continuation that runs as soon as the task faults (no GC
/// dependency) and logs both the caller-supplied context string and
/// the file + line of the call site via
/// <c>[CallerMemberName]</c> / <c>[CallerFilePath]</c> /
/// <c>[CallerLineNumber]</c>. The original
/// <c>UnobservedTaskException</c> handler in <c>App.xaml.cs</c>
/// stays as a safety net for any future code path that bypasses
/// this helper, but production code should not need it.
///
/// Conventions:
///   * Pass a short, human-readable <c>context</c> for the call
///     site (e.g. "MainWindow startup refresh"). It lands in the
///     log next to the exception type and the source location so
///     an on-call operator can map a one-line failure back to the
///     code that started it without grepping for the method name.
///   * Do NOT use this for tasks where the caller actually cares
///     about the result; await them or chain a real continuation.
///     This helper exists for "I started this and I trust it to
///     either work or log its own failure" cases like dispatcher
///     timer ticks, event-handler fan-outs, and startup priming.
/// </summary>
internal static class TaskExtensions
{
    public static void FireAndForget(
        this Task task,
        string context,
        [CallerMemberName] string memberName = "",
        [CallerFilePath] string filePath = "",
        [CallerLineNumber] int lineNumber = 0)
    {
        if (task is null) return;

        if (task.IsCompletedSuccessfully) return;

        if (task.IsFaulted)
        {
            LogFault(task.Exception, context, memberName, filePath, lineNumber);
            return;
        }

        // ContinueWith with OnlyOnFaulted runs synchronously where
        // possible (ExecuteSynchronously) so the log line appears
        // before any subsequent UI tick observes the failure. We
        // intentionally do NOT use Task.Run / async lambda here -
        // the whole point is to keep the failure path zero-cost
        // when nothing throws.
        task.ContinueWith(
            t => LogFault(t.Exception, context, memberName, filePath, lineNumber),
            CancellationToken.None,
            TaskContinuationOptions.OnlyOnFaulted | TaskContinuationOptions.ExecuteSynchronously,
            TaskScheduler.Default);
    }

    private static void LogFault(
        AggregateException? agg,
        string context,
        string memberName,
        string filePath,
        int lineNumber)
    {
        if (agg is null) return;

        var extra = $"context='{context}' caller={memberName} at {ShortFile(filePath)}:{lineNumber}";

        var flat = agg.Flatten();
        if (flat.InnerExceptions.Count == 1)
        {
            AppCrashLog.Write("FireAndForget", flat.InnerException, extra);
        }
        else
        {
            AppCrashLog.Write("FireAndForget", flat, extra);
        }
    }

    private static string ShortFile(string filePath)
    {
        if (string.IsNullOrEmpty(filePath)) return "(unknown)";

        var idx = filePath.LastIndexOfAny(new[] { '/', '\\' });
        return idx >= 0 ? filePath[(idx + 1)..] : filePath;
    }
}
