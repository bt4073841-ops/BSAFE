using System.Diagnostics;
using System.IO.Pipes;
using Xunit;

namespace BSAFE.Integration.Tests;

/// <summary>
/// xUnit collection fixture that spawns <c>bsafe_service.exe --console</c>
/// once, exposes a connected pipe to every test in the collection, and
/// terminates the service on disposal.
///
/// Design notes:
///   * The service hard-codes its pipe name (<c>BSAFE.LocalControl</c>),
///     so the fixture is process-wide and tests run serially in this
///     collection. xUnit's <c>[CollectionDefinition(DisableParallelization)]</c>
///     enforces this.
///   * We deliberately do NOT install the service via Windows SCM in
///     the test; console mode is identical at the IPC layer
///     (<c>handle_request</c> is the same code path) and avoids the
///     "machine state escapes the test" failure mode.
///   * If the service binary is not present we leave the fixture in a
///     "not ready" state. Every test reports SKIP rather than FAIL via
///     <see cref="Skip.IfNot"/>. That matches the behaviour of
///     <c>BSAFE.BuildIntegrity.Tests</c>' golden-CLI tests which also
///     opt out cleanly when no build is present.
///   * Pipe-readiness is polled by trying to connect with a short
///     timeout, not by trusting <c>Process.WaitForInputIdle()</c> (which
///     does not exist for non-GUI processes).
/// </summary>
public sealed class BsafeServiceFixture : IDisposable
{
    public string? ServiceExePath { get; }
    public bool IsReady { get; private set; }
    public string? ReadinessError { get; private set; }

    private readonly Process? _process;

    public BsafeServiceFixture()
    {
        if (!RepoTestPaths.TryFindServiceExe(out var exe))
        {
            ReadinessError =
                "bsafe_service.exe is not built. Run msbuild bsafe_service.vcxproj /p:Configuration=Release /p:Platform=x64 first.";
            return;
        }
        ServiceExePath = exe;

        // Defensive cleanup: any leftover instance owns the pipe.
        StopLingeringServiceInstances();

        var psi = new ProcessStartInfo
        {
            FileName = exe,
            Arguments = "--console",
            UseShellExecute = false,
            CreateNoWindow = true,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            // Service writes audit/event logs under
            // %ProgramData%\BSAFE; tests inherit that location and rely
            // on the fact that the service's startup never blocks on it.
        };

        // The default IPC trust mode is "enforced" which requires the
        // caller to (a) be running under one of the allowlisted exe
        // names from under Program Files, and (b) hold a SYSTEM or
        // elevated-Administrator token. A xUnit test runner satisfies
        // neither, so we lower the gate to "off" for the lifetime of
        // the spawned service process only. We do NOT mutate the
        // production registry value because that would leak weakening
        // policy onto the host machine if a test crashed mid-run.
        psi.EnvironmentVariables["BSAFE_LOCAL_IPC_TRUST_MODE"] = "off";

        try
        {
            _process = Process.Start(psi);
        }
        catch (Exception ex)
        {
            ReadinessError = $"Could not start bsafe_service.exe: {ex.Message}";
            return;
        }

        if (_process is null)
        {
            ReadinessError = "Process.Start returned null for bsafe_service.exe.";
            return;
        }

        // Drain stdout / stderr so the child does not block on a full
        // pipe buffer. We do not assert on the contents here; future
        // tests can grep the captured text for specific audit lines.
        _process.BeginOutputReadLine();
        _process.BeginErrorReadLine();

        IsReady = WaitForPipeReady(TimeSpan.FromSeconds(10));
        if (!IsReady)
        {
            ReadinessError =
                "Service started but the local-control pipe did not become available within 10s.";
        }
    }

    public void Dispose()
    {
        if (_process is null) return;

        try
        {
            if (!_process.HasExited)
            {
                // Console mode listens for Ctrl+C via SetConsoleCtrlHandler;
                // GenerateConsoleCtrlEvent requires us to be attached to the
                // same console group, which a test runner is not. Kill is
                // the pragmatic choice and matches what Windows SCM does
                // when the service stop timeout expires.
                _process.Kill(entireProcessTree: true);
                _process.WaitForExit(5_000);
            }
        }
        catch
        {
            // Best-effort cleanup. The next fixture instance will deal
            // with any straggler via StopLingeringServiceInstances().
        }

        _process.Dispose();
    }

    private static void StopLingeringServiceInstances()
    {
        try
        {
            foreach (var p in Process.GetProcessesByName("bsafe_service"))
            {
                try
                {
                    p.Kill(entireProcessTree: true);
                    p.WaitForExit(2_000);
                }
                catch
                {
                    // Ignore: a process we cannot kill belongs to the
                    // installed Windows service and we should not be
                    // running these integration tests on a host where
                    // the production agent is installed.
                }
                finally
                {
                    p.Dispose();
                }
            }
        }
        catch
        {
            // Process enumeration can fail on locked-down hosts; tests
            // will simply fail to start the fixture, which we surface
            // via ReadinessError.
        }
    }

    private static bool WaitForPipeReady(TimeSpan budget)
    {
        var deadline = DateTime.UtcNow + budget;
        while (DateTime.UtcNow < deadline)
        {
            try
            {
                using var pipe = new NamedPipeClientStream(
                    ".", "BSAFE.LocalControl", PipeDirection.InOut);
                pipe.Connect(250);
                return true;
            }
            catch
            {
                Thread.Sleep(150);
            }
        }
        return false;
    }
}

/// <summary>
/// Single collection that owns the service fixture; every test class
/// that talks to a live service should join this collection so they
/// share one process and serialize through the pipe.
/// </summary>
[CollectionDefinition("LiveService", DisableParallelization = true)]
public sealed class LiveServiceCollection : ICollectionFixture<BsafeServiceFixture> { }
