using System.IO;
using System.IO.Pipes;
using System.Text;

namespace BsafeLiveGuard;

internal sealed class IpcMessage
{
    public string Verb { get; set; } = string.Empty;
    public Dictionary<string, string> Fields { get; } = new(StringComparer.Ordinal);
}

internal static class LocalIpc
{
    private const string PipeName = "BSAFE.LocalControl";
    private static readonly TimeSpan ConnectTimeout = TimeSpan.FromSeconds(2);

    public static Task<IpcMessage> RequestAsync(IpcMessage request, CancellationToken ct = default)
        => RequestAsync(request, TimeSpan.FromSeconds(30), ct);

    public static async Task<IpcMessage> RequestAsync(IpcMessage request, TimeSpan ioTimeout, CancellationToken ct = default)
    {
        Exception? lastConnectError = null;
        NamedPipeClientStream? pipe = null;
        for (var attempt = 0; attempt < 6; attempt++)
        {
            var candidate = new NamedPipeClientStream(".", PipeName, PipeDirection.InOut, PipeOptions.Asynchronous);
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
            throw new IOException("Could not connect to BSAFE service pipe.", lastConnectError);

        using (pipe)
        {
            using var ioCts = CancellationTokenSource.CreateLinkedTokenSource(ct);
            ioCts.CancelAfter(ioTimeout);
            var payload = Encoding.UTF8.GetBytes(Serialize(request));
            await pipe.WriteAsync(payload, ioCts.Token);
            await pipe.FlushAsync(ioCts.Token);
            var respText = await ReadUntilMessageEndAsync(pipe, ioCts.Token);
            if (!TryParse(respText, out var response) ||
                !string.Equals(response.Verb, "response", StringComparison.OrdinalIgnoreCase))
            {
                throw new InvalidDataException("Service returned an invalid response.");
            }
            return response;
        }
    }

    private static async Task<string> ReadUntilMessageEndAsync(Stream stream, CancellationToken ct)
    {
        const int maxBytes = 1024 * 1024;
        var buffer = new byte[4096];
        var sb = new StringBuilder();
        bool sawTerminator = false;
        bool prevByteWasNewline = false;
        while (sb.Length < maxBytes)
        {
            var read = await stream.ReadAsync(buffer, ct);
            if (read <= 0) break;
            for (int i = 0; i < read; i++)
            {
                if (buffer[i] == (byte)'\n')
                {
                    if (prevByteWasNewline) { sawTerminator = true; break; }
                    prevByteWasNewline = true;
                }
                else prevByteWasNewline = false;
            }
            sb.Append(Encoding.UTF8.GetString(buffer, 0, read));
            if (sawTerminator) break;
        }
        if (sb.Length >= maxBytes)
            throw new InvalidDataException("Service response exceeded maximum size.");
        return sb.ToString();
    }

    private static string Serialize(IpcMessage message)
    {
        var sb = new StringBuilder();
        sb.Append("verb=").Append(Escape(message.Verb)).Append('\n');
        foreach (var kv in message.Fields)
            sb.Append(Escape(kv.Key)).Append('=').Append(Escape(kv.Value)).Append('\n');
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
            line = line.Trim(' ', '\t', '\r', '\n');
            if (line.Length == 0) break;
            var idx = line.IndexOf('=');
            if (idx < 0) continue;
            var key = Unescape(line[..idx]);
            var value = Unescape(line[(idx + 1)..]);
            if (string.Equals(key, "verb", StringComparison.Ordinal))
                message.Verb = value;
            else
                message.Fields[key] = value;
        }
        return !string.IsNullOrWhiteSpace(message.Verb);
    }

    private static string Escape(string value)
    {
        var sb = new StringBuilder(value.Length + 8);
        foreach (var c in value)
        {
            if (c == '\\') sb.Append("\\\\");
            else if (c == '\n') sb.Append("\\n");
            else if (c == '=') sb.Append("\\e");
            else sb.Append(c);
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
                sb.Append(value[i] switch { 'n' => '\n', 'e' => '=', '\\' => '\\', var n => n });
            }
            else sb.Append(value[i]);
        }
        return sb.ToString();
    }
}
