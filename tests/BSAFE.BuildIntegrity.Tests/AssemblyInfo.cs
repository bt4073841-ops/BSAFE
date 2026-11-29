using Xunit;

// bsafe.exe may take a process-wide mutex during startup; run tests sequentially.
[assembly: CollectionBehavior(DisableTestParallelization = true)]
