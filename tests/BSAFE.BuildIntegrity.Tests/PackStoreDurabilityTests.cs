using System.Text.RegularExpressions;
using Xunit;

namespace BSAFE.BuildIntegrity.Tests;

/// <summary>
/// Audit W11.1 / 3.1 P0: every <c>manifest.commit()</c> in the backup
/// engine must be preceded by a durability flush of any PackStore the
/// manifest references. Otherwise a power loss between the pack write
/// and the manifest rename can leave a committed manifest pointing at
/// torn or zero-length pack bytes.
///
/// The W5.1 hardening introduced <c>PackStore::FlushPending()</c>; W11.1
/// adds <c>AtomicManifest::commit(PackStore*)</c> as a self-documenting
/// overload. This test prevents future drift: any new
/// <c>manifest.commit()</c> callsite that does not either pass a
/// <c>PackStore*</c> or have a clearly preceding <c>Finalize()</c> /
/// <c>FlushPending()</c> in the same function will fail CI.
/// </summary>
public sealed class PackStoreDurabilityTests
{
    private static string RepoRoot => RepoTestPaths.FindRepoRoot();

    /// <summary>
    /// Files in the engine that contain manifest.commit() calls and are
    /// in scope for the durability invariant.
    /// </summary>
    private static readonly string[] _engineSourcesToScan = new[]
    {
        Path.Combine("bsafe", "src", "cmd_backup.cpp"),
        Path.Combine("bsafe", "src", "cmd_backup_disk.cpp"),
        Path.Combine("bsafe", "src", "cmd_diag.cpp"),
    };

    /// <summary>
    /// Allowlist for commit sites that intentionally write a manifest
    /// referencing only pre-existing chunks (no new Put() since the last
    /// Finalize). Each entry is a substring that must appear within the
    /// 30 lines preceding the manifest.commit() call.
    /// </summary>
    private static readonly string[] _safePrecedingMarkers = new[]
    {
        "store.Finalize()",
        "store.FlushPending()",
        ".commit(&store)",        // commit() overload that flushes for us
        "synth.commit(",            // synthetic full uses only existing chunks
        "// W11.1-safe: no new chunks",
    };

    [Fact]
    public void Every_manifest_commit_is_preceded_by_a_durability_flush()
    {
        var failures = new List<string>();

        foreach (var rel in _engineSourcesToScan)
        {
            var path = Path.Combine(RepoRoot, rel);
            Assert.True(File.Exists(path), $"Expected source file not found: {path}");

            var text = File.ReadAllText(path);
            var lines = text.Replace("\r\n", "\n").Split('\n');

            // Pattern: identifier followed by .commit() with NO PackStore* arg.
            // We deliberately ignore commit(&store) / commit(&pack) which is the
            // self-documenting form and is guaranteed safe by construction.
            var commitNoArg = new Regex(@"\b([A-Za-z_][A-Za-z0-9_]*)\.commit\s*\(\s*\)\s*;");

            for (int i = 0; i < lines.Length; i++)
            {
                var m = commitNoArg.Match(lines[i]);
                if (!m.Success) continue;
                var receiver = m.Groups[1].Value;

                // Synthetic-full and resolve-already-existing paths (e.g.
                // synth.commit()) reference only chunks already durable from
                // the parent backup; mark via "synth.commit(" allowlist marker.
                int windowStart = Math.Max(0, i - 30);
                var window = string.Join("\n", lines.Skip(windowStart).Take(i - windowStart + 1));

                bool safe = false;
                foreach (var marker in _safePrecedingMarkers)
                {
                    if (window.Contains(marker, StringComparison.Ordinal))
                    {
                        safe = true;
                        break;
                    }
                }

                // Allow synthetic full path explicitly: it writes a manifest
                // that references chunks already committed by an earlier
                // manifest.commit(). The receiver name being "synth" is a
                // sufficiently strong convention check.
                if (!safe && receiver == "synth") safe = true;

                if (!safe)
                {
                    failures.Add(
                        $"{rel}:{i + 1}: {receiver}.commit() has no preceding " +
                        "Finalize()/FlushPending() in the last 30 lines, and is " +
                        "not the commit(&store) overload. Either call " +
                        "store.FlushPending() / store.Finalize() before commit, " +
                        "switch to manifest.commit(&store), or add the marker " +
                        "comment '// W11.1-safe: no new chunks' if this manifest " +
                        "intentionally references only pre-durable chunks.");
                }
            }
        }

        Assert.True(failures.Count == 0,
            "manifest.commit() durability invariant violated:\n" + string.Join("\n", failures));
    }

    [Fact]
    public void Atomic_manifest_header_documents_packstore_dependency_overload()
    {
        // Sanity check: if someone deletes the W11.1 overload from the header
        // we want CI to scream, not silently revert to the no-arg commit().
        var header = Path.Combine(RepoRoot, "bsafe", "src", "bsafe_repo.h");
        Assert.True(File.Exists(header), $"Expected header not found: {header}");
        var text = File.ReadAllText(header);

        Assert.Contains("void commit(PackStore* dependentStore)", text, StringComparison.Ordinal);
        Assert.Contains("Audit W11.1", text, StringComparison.Ordinal);
    }
}
