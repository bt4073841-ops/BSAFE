namespace Bsafe.PeBuilder;

/// <summary>Machine-local mutex so only one elevated WinPE media build runs at a time for this Windows session user.</summary>
internal sealed class PeBuildExclusiveGate
{
    private Mutex? _mutex;

    /// <summary>Returns true if this process now owns the build gate.</summary>
    internal bool TryAcquire()
    {
        try
        {
            var m = new Mutex(false, @"Local\BSAFE.PeBuilder.ElevatedMediaBuild");
            if (!m.WaitOne(0))
            {
                m.Dispose();
                return false;
            }

            _mutex = m;
            return true;
        }
        catch
        {
            return false;
        }
    }

    internal void Release()
    {
        var m = Interlocked.Exchange(ref _mutex, null);
        if (m is null) return;
        try
        {
            m.ReleaseMutex();
        }
        catch
        {
            /* abandoned or not owner */
        }

        try
        {
            m.Dispose();
        }
        catch
        {
            /* ignore */
        }
    }
}
