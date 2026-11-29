using System.Text.RegularExpressions;
using Xunit;

namespace BSAFE.BuildIntegrity.Tests;

/// <summary>
/// Audit W11.3 / 3.1 P0: DHR (Different Hardware Restore) must not report
/// success when zero drivers were injected. The original code path in
/// <c>bsafe_dhr.cpp</c> set <c>result.ok = true</c> with the comment
/// "Not a failure: the restore itself is fine", but on dissimilar hardware
/// a Windows image without storage drivers BSODs with
/// INACCESSIBLE_BOOT_DEVICE on first boot. This test catches future
/// regressions of that exact pattern.
///
/// We also assert the W5.2 caller-side enforcement is still in place:
/// <c>dhr_zero_drivers_is_fatal</c> returning a failure exit code unless
/// the operator passed <c>--allow-no-drivers</c>.
/// </summary>
public sealed class DhrZeroDriversTests
{
    private static string RepoRoot => RepoTestPaths.FindRepoRoot();

    [Fact]
    public void Dhr_zero_drivers_does_not_set_ok_true()
    {
        var path = Path.Combine(RepoRoot, "bsafe", "src", "bsafe_dhr.cpp");
        Assert.True(File.Exists(path), $"Expected {path}");
        var src = File.ReadAllText(path);

        // The bug pattern: comment claiming "Not a failure" near a
        // result.ok = true assignment in the zero-drivers branch.
        Assert.DoesNotContain("Not a failure: the restore itself is fine", src,
            StringComparison.Ordinal);

        // Find the injected==0 / else branch around `if (injected > 0)`.
        // Within that branch (until the closing brace) there must NOT be
        // any `result.ok = true;` assignment. If there is, a future commit
        // has reintroduced the W11.3 bug.
        var ifRegex = new Regex(@"if\s*\(\s*injected\s*>\s*0\s*\)\s*\{(?<thenBlock>[^{}]*(?:\{[^{}]*\}[^{}]*)*?)\}\s*else\s*\{(?<elseBlock>[^{}]*(?:\{[^{}]*\}[^{}]*)*?)\}",
                                RegexOptions.Singleline);
            var m = ifRegex.Match(src);
        Assert.True(m.Success, "Could not locate `if (injected > 0) { ... } else { ... }` in bsafe_dhr.cpp.");

        var elseBlock = m.Groups["elseBlock"].Value;
        Assert.DoesNotContain("result.ok = true", elseBlock, StringComparison.Ordinal);
        Assert.Contains("DhrStatus::NoDriversInjected", elseBlock, StringComparison.Ordinal);
        Assert.Contains("result.ok = false", elseBlock, StringComparison.Ordinal);
    }

    [Fact]
    public void Dhr_status_enum_is_declared_in_header()
    {
        var header = Path.Combine(RepoRoot, "bsafe", "src", "bsafe_dhr.h");
        Assert.True(File.Exists(header), $"Expected {header}");
        var src = File.ReadAllText(header);
        Assert.Contains("enum class DhrStatus", src, StringComparison.Ordinal);
        Assert.Contains("NoDriversInjected", src, StringComparison.Ordinal);
        Assert.Contains("PreflightFailed", src, StringComparison.Ordinal);
    }

    [Fact]
    public void Cmd_restore_treats_zero_drivers_as_fatal_unless_opted_out()
    {
        var path = Path.Combine(RepoRoot, "bsafe", "src", "cmd_restore.cpp");
        Assert.True(File.Exists(path), $"Expected {path}");
        var src = File.ReadAllText(path);

        // W5.2 invariant: every PerformDhr call site must consult
        // dhr_zero_drivers_is_fatal and return a non-zero exit code.
        Assert.Contains("dhr_zero_drivers_is_fatal", src, StringComparison.Ordinal);
        Assert.Contains("emit_dhr_zero_drivers_failure", src, StringComparison.Ordinal);

        // Each PerformDhr() call site is followed (within ~10 lines) by a
        // dhr_zero_drivers_is_fatal check.
        var perform = new Regex(@"PerformDhr\s*\(");
        var matches = perform.Matches(src);
        Assert.True(matches.Count >= 1, "Expected at least one PerformDhr call site.");
        foreach (Match mm in matches)
        {
            int idx = mm.Index;
            int windowEnd = Math.Min(src.Length, idx + 600);
            var window = src.Substring(idx, windowEnd - idx);
            Assert.Contains("dhr_zero_drivers_is_fatal", window,
                StringComparison.Ordinal);
        }
    }
}
