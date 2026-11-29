using System.IO;
using System.IO.Pipes;
using System.Text;

namespace bsafe_ui;

public sealed class IpcMessage
{
    public string Verb { get; set; } = string.Empty;
    public Dictionary<string, string> Fields { get; } = new(StringComparer.Ordinal);
}

public static class LocalIpcClient
{
    private const string PipeName = "BSAFE.LocalControl";
    private static readonly TimeSpan ConnectTimeout = TimeSpan.FromSeconds(2);

    public static async Task<IpcMessage> RequestAsync(IpcMessage request, CancellationToken ct = default)
    {
        Exception? lastConnectError = null;
        NamedPipeClientStream? pipe = null;
        for (var attempt = 0; attempt < 6; attempt++)
        {
            var candidate = new NamedPipeClientStream(
                ".",
                PipeName,
                PipeDirection.InOut,
                PipeOptions.Asynchronous);
            try
            {
                using var connectTimeout = CancellationTokenSource.CreateLinkedTokenSource(ct);
                connectTimeout.CancelAfter(ConnectTimeout);
                await candidate.ConnectAsync(connectTimeout.Token);
                pipe = candidate;
                break;
            }
            catch (OperationCanceledException ex) when (!ct.IsCancellationRequested)
            {
                lastConnectError = ex;
                candidate.Dispose();
                await Task.Delay(125, ct);
            }
            catch (IOException ex)
            {
                lastConnectError = ex;
                candidate.Dispose();
                await Task.Delay(125, ct);
            }
            catch (UnauthorizedAccessException ex)
            {
                candidate.Dispose();
                throw new IOException("Access denied while connecting to BSAFE service pipe.", ex);
            }
        }

        if (pipe is null)
        {
            throw new IOException("Could not connect to BSAFE service pipe.", lastConnectError);
        }

        using (pipe)
        {
            using var ioTimeout = CancellationTokenSource.CreateLinkedTokenSource(ct);
            ioTimeout.CancelAfter(GetResponseTimeoutForVerb(request.Verb));
            var payload = Encoding.UTF8.GetBytes(Serialize(request));
            await pipe.WriteAsync(payload, ioTimeout.Token);
            await pipe.FlushAsync(ioTimeout.Token);

            var respText = await ReadUntilMessageEndAsync(pipe, ioTimeout.Token);
            if (!TryParse(respText, out var response) ||
                !string.Equals(response.Verb, "response", StringComparison.OrdinalIgnoreCase))
            {
                throw new InvalidDataException("Service returned an invalid response.");
            }

            return response;
        }
    }

    private static TimeSpan GetResponseTimeoutForVerb(string verb)
    {
        var v = (verb ?? string.Empty).Trim().ToLowerInvariant();
        if (v is "update_apply" or "update_rollback")
        {
            return TimeSpan.FromMinutes(25);
        }

        if (v is "run_cli")
        {
            return TimeSpan.FromHours(6.5);
        }

        if (v is "update_check")
        {
            return TimeSpan.FromMinutes(5);
        }

        if (v is "report_email_test")
        {
            return TimeSpan.FromSeconds(60);
        }

        if (v is "plan_run")
        {
            return TimeSpan.FromSeconds(90);
        }

        if (v is "activity_status")
        {
            return TimeSpan.FromSeconds(8);
        }

        return TimeSpan.FromSeconds(45);
    }

    private const int MaxResponseBytes = 2 * 1024 * 1024; // 2MB, match order of service request limit

    private static async Task<string> ReadUntilMessageEndAsync(Stream stream, CancellationToken ct)
    {
        // Audit W6.8: previous version called sb.ToString().Contains("\n\n")
        // after every read. ToString() copies the entire StringBuilder to a
        // fresh string and Contains scans it from the start; for a 2 MB
        // response that arrives in 4 KB chunks that is roughly O(n^2) and
        // pinned a UI core whenever a snapshot list came back large.
        // We now scan only the bytes that arrived in the latest read (with a
        // 1-byte overlap to catch a "\n\n" that straddles a chunk boundary).
        var buffer = new byte[4096];
        var sb = new StringBuilder();
        bool sawTerminator = false;
        bool prevByteWasNewline = false;
        while (sb.Length < MaxResponseBytes)
        {
            var read = await stream.ReadAsync(buffer, ct);
            if (read <= 0)
                break;

            // Look for "\n\n" inside this freshly-read window before appending.
            for (int i = 0; i < read; i++)
            {
                byte b = buffer[i];
                if (b == (byte)'\n')
                {
                    if (prevByteWasNewline)
                    {
                        sawTerminator = true;
                        break;
                    }
                    prevByteWasNewline = true;
                }
                else
                {
                    prevByteWasNewline = false;
                }
            }

            sb.Append(Encoding.UTF8.GetString(buffer, 0, read));
            if (sawTerminator)
                break;
        }
        if (sb.Length >= MaxResponseBytes)
            throw new InvalidDataException("Service response exceeded maximum size.");
        return sb.ToString();
    }

    private static string Serialize(IpcMessage message)
    {
        var sb = new StringBuilder();
        sb.Append("verb=").Append(Escape(message.Verb)).Append('\n');
        foreach (var kv in message.Fields)
        {
            sb.Append(Escape(kv.Key)).Append('=').Append(Escape(kv.Value)).Append('\n');
        }
        sb.Append('\n');
        return sb.ToString();
    }

    private static bool TryParse(string text, out IpcMessage message)
    {
        message = new IpcMessage();
        using var reader = new StringReader(text);
        string? line;
        while ((line = reader.ReadLine()) is not null)
        {
            line = Trim(line);
            if (line.Length == 0)
            {
                break;
            }

            var idx = line.IndexOf('=');
            if (idx < 0)
            {
                continue;
            }

            var key = Unescape(line[..idx]);
            var value = Unescape(line[(idx + 1)..]);
            if (string.Equals(key, "verb", StringComparison.Ordinal))
            {
                message.Verb = value;
            }
            else
            {
                message.Fields[key] = value;
            }
        }

        return !string.IsNullOrWhiteSpace(message.Verb);
    }

    private static string Escape(string value)
    {
        var sb = new StringBuilder(value.Length + 8);
        foreach (var c in value)
        {
            if (c == '\\')
            {
                sb.Append("\\\\");
            }
            else if (c == '\n')
            {
                sb.Append("\\n");
            }
            else if (c == '=')
            {
                sb.Append("\\e");
            }
            else
            {
                sb.Append(c);
            }
        }
        return sb.ToString();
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
                if (n == '\\')
                {
                    sb.Append('\\');
                }
                else if (n == 'n')
                {
                    sb.Append('\n');
                }
                else if (n == 'e')
                {
                    sb.Append('=');
                }
                else
                {
                    sb.Append(n);
                }
            }
            else
            {
                sb.Append(value[i]);
            }
        }
        return sb.ToString();
    }

    private static string Trim(string value)
    {
        return value.Trim(' ', '\t', '\r', '\n');
    }
}
