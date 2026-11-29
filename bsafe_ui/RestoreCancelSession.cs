namespace bsafe_ui;

/// <summary>Tracks an in-flight restore so the UI can cancel and clean up partial file output.</summary>
internal sealed class RestoreCancelSession : IDisposable
{
    private readonly CancellationTokenSource _cts = new();

    public CancellationToken Token => _cts.Token;

    /// <summary>Restore --out path (file or \\.\PhysicalDriveN).</summary>
    public string OutputPath { get; init; } = "";

    /// <summary>Image format tag when restoring to a file (vhdx-dynamic, raw, wim, etc.).</summary>
    public string? FormatTag { get; init; }

    public bool IsPhysicalTarget { get; init; }

    public bool CancelRequested => _cts.IsCancellationRequested;

    public void RequestCancel()
    {
        if (!_cts.IsCancellationRequested)
            _cts.Cancel();
    }

    public void Dispose() => _cts.Dispose();
}
