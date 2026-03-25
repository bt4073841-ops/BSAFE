using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.IO.Pipes;
using System.Text;

namespace bsafe_ui;

/// <summary>One decoded notify frame; wire format in <c>BSAFE_LocalGuiNotify.md</c>.</summary>
public readonly struct LocalIpcNotifyEvent
{
    public LocalIpcNotifyEvent(string verb, ulong? epoch, string source, string detail, string status)
    {
        Verb = verb;
        Epoch = epoch;
        Source = source;
        Detail = detail;
        Status = status;
    }

    public string Verb { get; }
    public ulong? Epoch { get; }
    /// <summary>ipc_query or remote_cli when <see cref="Verb"/> is manager_event.</summary>
    public string Source { get; }
    /// <summary>IPC verb (underscore) or CLI first token (often hyphenated).</summary>
    public string Detail { get; }
    public string Status { get; }
}

/// <summary>
/// Long-lived inbound connection to the service notify pipe. The service pushes license_state and manager_event
/// frames when Manager-driven work completes or local license policy changes.
/// </summary>
public static class LocalIpcNotifyClient
{
    private const int MaxMessageBytes = 65536;

    public static async Task RunAsync(Action<LocalIpcNotifyEvent> onEvent, CancellationToken ct)
    {
        var buffer = new byte[4096];
        while (!ct.IsCancellationRequested)
        {
            try
            {
                await using var pipe = new NamedPipeClientStream(
                    ".",
                    LocalGuiNotifyProtocol.PipeName,
                    PipeDirection.In,
                    PipeOptions.Asynchronous);
                using var connectCts = CancellationTokenSource.CreateLinkedTokenSource(ct);
                connectCts.CancelAfter(TimeSpan.FromMinutes(2));
                try
                {
                    await pipe.ConnectAsync(connectCts.Token).ConfigureAwait(false);
                }
                catch (OperationCanceledException) when (!ct.IsCancellationRequested)
                {
                    try { await Task.Delay(500, ct).ConfigureAwait(false); } catch (OperationCanceledException) { break; }
                    continue;
                }

                var backlog = "";
                while (!ct.IsCancellationRequested)
                {
                    var n = await pipe.ReadAsync(buffer.AsMemory(0, buffer.Length), ct).ConfigureAwait(false);
                    if (n <= 0) break;
                    backlog += Encoding.UTF8.GetString(buffer, 0, n);
                    if (backlog.Length > MaxMessageBytes)
                        backlog = "";
                    while (true)
                    {
                        var idx = backlog.IndexOf("\n\n", StringComparison.Ordinal);
                        if (idx < 0) break;
                        var msg = backlog[..(idx + 2)];
                        backlog = backlog[(idx + 2)..];
                        if (TryParseNotify(msg, out var ev))
                            onEvent(ev);
                    }
                }
            }
            catch (OperationCanceledException) when (ct.IsCancellationRequested)
            {
                break;
            }
            catch
            {
                try { await Task.Delay(2000, ct).ConfigureAwait(false); } catch (OperationCanceledException) { break; }
            }
        }
    }

    private static bool TryParseNotify(string text, out LocalIpcNotifyEvent ev)
    {
        ev = new LocalIpcNotifyEvent("", null, "", "", "");
        var fields = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        using var reader = new StringReader(text);
        while (reader.ReadLine() is { } rawLine)
        {
            var line = rawLine.Trim();
            if (line.Length == 0) break;
            var eq = line.IndexOf('=');
            if (eq <= 0) continue;
            var key = Unescape(line[..eq].Trim());
            var val = Unescape(line[(eq + 1)..].Trim());
            if (string.IsNullOrEmpty(key)) continue;
            fields[key] = val;
        }

        if (!fields.TryGetValue(LocalGuiNotifyProtocol.FieldVerb, out var verb) || string.IsNullOrEmpty(verb))
            return false;

        ulong? epoch = null;
        if (fields.TryGetValue(LocalGuiNotifyProtocol.FieldEpoch, out var ep) &&
            ulong.TryParse(ep, NumberStyles.None, CultureInfo.InvariantCulture, out var u))
            epoch = u;

        fields.TryGetValue(LocalGuiNotifyProtocol.FieldSource, out var source);
        fields.TryGetValue(LocalGuiNotifyProtocol.FieldDetail, out var detail);
        fields.TryGetValue(LocalGuiNotifyProtocol.FieldStatus, out var status);

        ev = new LocalIpcNotifyEvent(verb, epoch, source ?? "", detail ?? "", status ?? "");
        return true;
    }

    private static string Unescape(string value)
    {
        var sb = new StringBuilder(value.Length);
        for (var i = 0; i < value.Length; i++)
        {
            if (value[i] == '\\' && i + 1 < value.Length)
            {
                i++;
                var n = value[i];
                if (n == '\\') sb.Append('\\');
                else if (n == 'n') sb.Append('\n');
                else if (n == 'e') sb.Append('=');
                else sb.Append(n);
            }
            else
            {
                sb.Append(value[i]);
            }
        }
        return sb.ToString();
    }
}
