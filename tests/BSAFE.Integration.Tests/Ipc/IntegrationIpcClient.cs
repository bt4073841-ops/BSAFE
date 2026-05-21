using System.IO.Pipes;
using System.Text;

namespace BSAFE.Integration.Tests.Ipc;

/// <summary>
/// Test-side IPC client for the BSAFE local-control pipe.
///
/// This is a deliberately minimal client tailored to the integration
/// suite: we do not pull in <c>bsafe_ui</c>'s production
/// <c>LocalIpcClient</c> because:
///   * <c>bsafe_ui</c> is a WPF project (<c>net8.0-windows</c>) and the
///     integration tests target plain <c>net8.0</c> so they can be
///     hosted in a future "linux runner that builds nothing but spins
///     up a Windows agent under WSL/VM" style runner.
///   * Coupling the test to the production client would let a refactor
///     of <c>LocalIpcClient</c> that changes the framing accidentally
///     mask a wire-protocol break.
///
/// The serialization format mirrors <c>bsafe_service_common/
/// ipc_protocol.h</c>; see also <c>bsafe_ui/LocalIpcClient.cs</c> for
/// the production reader.
/// </summary>
internal sealed class IntegrationIpcMessage
{
    public string Verb { get; set; } = string.Empty;
    public Dictionary<string, string> Fields { get; } = new(StringComparer.Ordinal);
}

internal static class IntegrationIpcClient
{
    private const string PipeName = "BSAFE.LocalControl";

    /// <summary>
    /// Round-trip one verb against the running service. Connect attempt
    /// uses a 5s budget which is far more than the production UI client
    /// (2s) because integration tests should tolerate cold caches and
    /// slow CI runners.
    /// </summary>
    public static async Task<IntegrationIpcMessage> RequestAsync(
        IntegrationIpcMessage request,
        TimeSpan? responseTimeout = null,
        CancellationToken ct = default)
    {
        await using var pipe = new NamedPipeClientStream(
            ".",
            PipeName,
            PipeDirection.InOut,
            PipeOptions.Asynchronous);

        using (var connectTimeout = CancellationTokenSource.CreateLinkedTokenSource(ct))
        {
            connectTimeout.CancelAfter(TimeSpan.FromSeconds(5));
            await pipe.ConnectAsync(connectTimeout.Token);
        }

        using var ioTimeout = CancellationTokenSource.CreateLinkedTokenSource(ct);
        ioTimeout.CancelAfter(responseTimeout ?? TimeSpan.FromSeconds(30));

        var payload = Encoding.UTF8.GetBytes(Serialize(request));
        await pipe.WriteAsync(payload, ioTimeout.Token);
        await pipe.FlushAsync(ioTimeout.Token);

        var respText = await ReadUntilMessageEndAsync(pipe, ioTimeout.Token);
        return Parse(respText);
    }

    private const int MaxResponseBytes = 2 * 1024 * 1024;

    private static async Task<string> ReadUntilMessageEndAsync(
        Stream stream, CancellationToken ct)
    {
        var buffer = new byte[4096];
        var sb = new StringBuilder();
        bool prevByteWasNewline = false;
        while (sb.Length < MaxResponseBytes)
        {
            var read = await stream.ReadAsync(buffer, ct);
            if (read <= 0) break;

            bool terminator = false;
            for (int i = 0; i < read; i++)
            {
                byte b = buffer[i];
                if (b == (byte)'\n')
                {
                    if (prevByteWasNewline) { terminator = true; break; }
                    prevByteWasNewline = true;
                }
                else
                {
                    prevByteWasNewline = false;
                }
            }
            sb.Append(Encoding.UTF8.GetString(buffer, 0, read));
            if (terminator) break;
        }
        if (sb.Length >= MaxResponseBytes)
            throw new InvalidDataException(
                "Service response exceeded maximum size; possible framing bug.");
        return sb.ToString();
    }

    private static string Serialize(IntegrationIpcMessage message)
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

    private static IntegrationIpcMessage Parse(string text)
    {
        var message = new IntegrationIpcMessage();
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
        if (string.IsNullOrWhiteSpace(message.Verb))
            throw new InvalidDataException(
                "Service returned a response with no verb field; framing bug.");
        return message;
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
