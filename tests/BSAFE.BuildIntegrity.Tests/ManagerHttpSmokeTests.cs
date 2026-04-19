using System.Diagnostics;
using System.Net;
using System.Net.Http;
using System.Net.Sockets;
using System.Text;
using Xunit;

namespace BSAFE.BuildIntegrity.Tests;

/// <summary>
/// Audit W9.5: HTTP / WebSocket smoke coverage for <c>bsafe_manager.exe</c>.
///
/// Section 3.7 of the audit flagged that the manager (which carries the
/// fleet's auth surface, agent enrollment, dashboard sessions, and the
/// /ws/agent control plane) had no end-to-end automated test that ever
/// proves the server actually starts, refuses unauthenticated traffic, and
/// returns sane responses to authenticated callers. Every previous
/// regression in this area (silent --no-tls accept on routable binds,
/// open-relay default when apiKey was empty, WS upgrade with a missing
/// machine header, etc.) was discovered by hand. This suite gives us a
/// floor: launch a real manager process on a temp data dir + ephemeral
/// loopback port, then assert the public contract.
///
/// The tests are <see cref="SkippableFactAttribute"/>-gated so a developer
/// without a Release MSVC build of bsafe_manager.exe (e.g. a non-Windows
/// CI lane that only ran <c>dotnet test</c>) can still run the rest of
/// the suite.
///
/// We deliberately use <c>--no-tls</c> bound to <c>127.0.0.1</c>: the
/// manager refuses --no-tls outside loopback (W9.2 / W1 hardening), so this
/// test path is the only configuration that lets the suite run without
/// shipping a self-signed cert + trust step. A future TLS-on companion
/// suite can layer on top once we have a CI-friendly cert fixture.
/// </summary>
public sealed class ManagerHttpSmokeTests : IDisposable
{
    private static string RepoRoot => RepoTestPaths.FindRepoRoot();

    private static string ManagerExe =>
        Path.GetFullPath(Path.Combine(RepoRoot, "artifacts", "native", "x64", "Release", "bsafe_manager.exe"));

    private readonly string _dataDir;
    private readonly string _apiKey;
    private readonly int _port;
    private Process? _proc;

    public ManagerHttpSmokeTests()
    {
        _dataDir = Path.Combine(Path.GetTempPath(), "bsafe-manager-smoke-" + Guid.NewGuid().ToString("N").Substring(0, 12));
        Directory.CreateDirectory(_dataDir);
        // Stable enough for X-API-Key constant-time compare; the suite never
        // ships this value anywhere off-process so its predictability is fine.
        _apiKey = "smoke-" + Guid.NewGuid().ToString("N");
        _port = PickEphemeralLoopbackPort();
    }

    public void Dispose()
    {
        try
        {
            if (_proc != null && !_proc.HasExited)
            {
                try { _proc.Kill(entireProcessTree: true); } catch { /* best-effort */ }
                _proc.WaitForExit(5_000);
            }
            _proc?.Dispose();
        }
        finally
        {
            try { Directory.Delete(_dataDir, recursive: true); } catch { /* best-effort: temp dir */ }
        }
    }

    [SkippableFact]
    public async Task Manager_rejects_api_calls_without_x_api_key()
    {
        Skip.IfNot(File.Exists(ManagerExe), $"Missing {ManagerExe}. Build Release|x64 first.");
        await StartManagerAsync();

        using var client = NewLoopbackClient();
        // /api/agents/heartbeat is the simplest agent endpoint that requires
        // the shared X-API-Key. Calling it with no headers must be a hard
        // reject; this is what blocks an attacker on the same host from
        // poisoning the dashboard with fake agents.
        var req = new HttpRequestMessage(HttpMethod.Post, $"http://127.0.0.1:{_port}/api/agents/heartbeat")
        {
            Content = new StringContent("{\"machine\":\"smoke-machine\"}", Encoding.UTF8, "application/json"),
        };
        var resp = await client.SendAsync(req);
        Assert.True(resp.StatusCode == HttpStatusCode.Forbidden || resp.StatusCode == HttpStatusCode.Unauthorized,
            $"Expected 401 or 403 from unauthenticated heartbeat, got {(int)resp.StatusCode}.");
    }

    [SkippableFact]
    public async Task Manager_rejects_api_calls_with_wrong_x_api_key()
    {
        Skip.IfNot(File.Exists(ManagerExe), $"Missing {ManagerExe}. Build Release|x64 first.");
        await StartManagerAsync();

        using var client = NewLoopbackClient();
        var req = new HttpRequestMessage(HttpMethod.Post, $"http://127.0.0.1:{_port}/api/agents/heartbeat")
        {
            Content = new StringContent("{\"machine\":\"smoke-machine\"}", Encoding.UTF8, "application/json"),
        };
        // A wrong key should be rejected with the same status as no key at
        // all. constant_time_eq in the manager is what makes that safe; if
        // a future refactor swaps it for ==, this test stays green but the
        // C++ side has its own lint, so we only assert the rejection.
        req.Headers.Add("X-API-Key", "definitely-not-the-real-key");
        req.Headers.Add("X-Machine", "smoke-machine");
        var resp = await client.SendAsync(req);
        Assert.True(resp.StatusCode == HttpStatusCode.Forbidden || resp.StatusCode == HttpStatusCode.Unauthorized,
            $"Expected 401 or 403 with wrong API key, got {(int)resp.StatusCode}.");
    }

    [SkippableFact]
    public async Task Manager_serves_login_page_anonymously()
    {
        Skip.IfNot(File.Exists(ManagerExe), $"Missing {ManagerExe}. Build Release|x64 first.");
        await StartManagerAsync();

        using var client = NewLoopbackClient();
        // The dashboard's login page MUST be reachable anonymously - otherwise
        // the very first admin can never bootstrap. We just want a 200 with
        // some HTML; the exact wording is a UI concern that lives elsewhere.
        var resp = await client.GetAsync($"http://127.0.0.1:{_port}/login");
        // The manager may serve "/" or "/login" depending on the build. Both
        // are valid; the contract is "anonymous browser gets a usable HTML
        // page that contains a login form".
        var status = (int)resp.StatusCode;
        Assert.True(status == 200 || status == 302,
            $"Expected 200 or 302 from /login when anonymous, got {status}.");
        if (status == 200)
        {
            var body = await resp.Content.ReadAsStringAsync();
            Assert.Contains("BSAFE", body, StringComparison.OrdinalIgnoreCase);
        }
    }

    [SkippableFact]
    public async Task Manager_websocket_upgrade_rejects_missing_api_key()
    {
        Skip.IfNot(File.Exists(ManagerExe), $"Missing {ManagerExe}. Build Release|x64 first.");
        await StartManagerAsync();

        // The /ws/agent endpoint requires X-API-Key BEFORE accepting the
        // upgrade. A request with the right Upgrade headers but no API key
        // must NOT receive a 101; the manager should send 4xx instead.
        // We do the upgrade by hand because HttpClient does not expose the
        // raw status when the server refuses the protocol switch.
        using var tcp = new TcpClient();
        await tcp.ConnectAsync("127.0.0.1", _port);
        var request =
            "GET /ws/agent HTTP/1.1\r\n" +
            "Host: 127.0.0.1:" + _port + "\r\n" +
            "Upgrade: websocket\r\n" +
            "Connection: Upgrade\r\n" +
            "Sec-WebSocket-Key: " + Convert.ToBase64String(Guid.NewGuid().ToByteArray()) + "\r\n" +
            "Sec-WebSocket-Version: 13\r\n" +
            "\r\n";
        var bytes = Encoding.ASCII.GetBytes(request);
        var stream = tcp.GetStream();
        await stream.WriteAsync(bytes, 0, bytes.Length);

        var buf = new byte[1024];
        var n = await ReadWithTimeoutAsync(stream, buf, TimeSpan.FromSeconds(5));
        var statusLine = Encoding.ASCII.GetString(buf, 0, n).Split('\n')[0];
        Assert.False(statusLine.Contains(" 101 ", StringComparison.Ordinal),
            $"WS upgrade must NOT succeed without API key. Got: {statusLine}");
        Assert.True(
            statusLine.Contains(" 401 ", StringComparison.Ordinal) ||
            statusLine.Contains(" 403 ", StringComparison.Ordinal) ||
            statusLine.Contains(" 400 ", StringComparison.Ordinal),
            $"Expected 4xx on unauthenticated WS upgrade, got: {statusLine}");
    }

    // ---- helpers --------------------------------------------------------

    private async Task StartManagerAsync()
    {
        if (_proc != null) return;
        var psi = new ProcessStartInfo
        {
            FileName = ManagerExe,
            UseShellExecute = false,
            RedirectStandardInput = true,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            CreateNoWindow = true,
            WorkingDirectory = _dataDir,
        };
        psi.ArgumentList.Add("--port");
        psi.ArgumentList.Add(_port.ToString(System.Globalization.CultureInfo.InvariantCulture));
        psi.ArgumentList.Add("--bind");
        psi.ArgumentList.Add("127.0.0.1");
        psi.ArgumentList.Add("--no-tls");
        psi.ArgumentList.Add("--api-key");
        psi.ArgumentList.Add(_apiKey);
        psi.ArgumentList.Add("--data-dir");
        psi.ArgumentList.Add(_dataDir);

        _proc = Process.Start(psi);
        Assert.NotNull(_proc);
        try { _proc!.StandardInput.Close(); } catch { /* best-effort */ }

        // Drain stdout / stderr to a buffer so the OS pipe never fills up;
        // the manager prints a multi-KB ready banner on startup.
        _ = Task.Run(() => { try { _proc!.StandardOutput.ReadToEnd(); } catch { } });
        _ = Task.Run(() => { try { _proc!.StandardError.ReadToEnd(); } catch { } });

        // Poll until the listener accepts. The manager binds before printing
        // the banner, so a TCP connect is the cheapest readiness signal.
        var deadline = DateTime.UtcNow.AddSeconds(20);
        Exception? lastErr = null;
        while (DateTime.UtcNow < deadline)
        {
            try
            {
                using var probe = new TcpClient();
                var connectTask = probe.ConnectAsync("127.0.0.1", _port);
                if (await Task.WhenAny(connectTask, Task.Delay(500)) == connectTask)
                {
                    await connectTask; // surface any exception
                    return;
                }
            }
            catch (Exception ex) { lastErr = ex; }
            await Task.Delay(150);
        }
        try { _proc!.Kill(entireProcessTree: true); } catch { }
        throw new Xunit.Sdk.XunitException(
            $"bsafe_manager.exe did not accept connections on 127.0.0.1:{_port} within 20s. last={lastErr?.Message}");
    }

    private static HttpClient NewLoopbackClient()
    {
        var c = new HttpClient();
        c.Timeout = TimeSpan.FromSeconds(10);
        return c;
    }

    private static int PickEphemeralLoopbackPort()
    {
        // Bind a TcpListener to port 0 to ask the OS for a free port, then
        // immediately release it. There is a tiny race window where another
        // process could grab the same port; in practice this has been fine
        // in every other CI suite that uses the same trick.
        var l = new TcpListener(IPAddress.Loopback, 0);
        l.Start();
        try { return ((IPEndPoint)l.LocalEndpoint).Port; }
        finally { l.Stop(); }
    }

    private static async Task<int> ReadWithTimeoutAsync(NetworkStream stream, byte[] buf, TimeSpan timeout)
    {
        using var cts = new System.Threading.CancellationTokenSource(timeout);
        try { return await stream.ReadAsync(buf, 0, buf.Length, cts.Token); }
        catch (OperationCanceledException) { return 0; }
    }
}
