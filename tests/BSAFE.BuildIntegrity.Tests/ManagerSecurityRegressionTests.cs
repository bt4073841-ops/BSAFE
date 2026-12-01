using Xunit;

namespace BSAFE.BuildIntegrity.Tests;

public sealed class ManagerSecurityRegressionTests
{
    private static string RepoRoot => RepoTestPaths.FindRepoRoot();

    [Fact]
    public void Manager_fmtTs_never_returns_raw_untrusted_timestamp()
    {
        var jsPath = Path.Combine(RepoRoot, "bsafe_manager", "static", "js", "manager.js");
        Assert.True(File.Exists(jsPath), $"Expected manager.js at {jsPath}");
        var js = File.ReadAllText(jsPath);

        Assert.DoesNotContain("if (isNaN(d.getTime())) return s;", js, StringComparison.Ordinal);
        Assert.Contains("if (isNaN(d.getTime())) return '-';", js, StringComparison.Ordinal);
    }

    [Fact]
    public void Manager_dashboard_agent_ws_events_are_secret_redacted()
    {
        var cppPath = Path.Combine(RepoRoot, "bsafe_manager", "src", "main.cpp");
        Assert.True(File.Exists(cppPath), $"Expected Manager source at {cppPath}");
        var cpp = File.ReadAllText(cppPath);

        Assert.Contains("\\\"type\\\":\\\"agent_ack\\\"", cpp, StringComparison.Ordinal);
        Assert.Contains("\\\"type\\\":\\\"agent_result\\\"", cpp, StringComparison.Ordinal);
        Assert.DoesNotContain("payload\\\":\" + json", cpp, StringComparison.Ordinal);
        Assert.Contains("payload\\\":\" + mask_secret_fields(json)", cpp, StringComparison.Ordinal);
        Assert.Contains("mask_secret_fields(json)", cpp, StringComparison.Ordinal);
    }

    [Fact]
    public void Manager_existing_agent_token_recovery_requires_pairing_secret()
    {
        var cppPath = Path.Combine(RepoRoot, "bsafe_manager", "src", "main.cpp");
        Assert.True(File.Exists(cppPath), $"Expected Manager source at {cppPath}");
        var cpp = File.ReadAllText(cppPath);

        Assert.Contains("consume_agent_enrollment(st, machine, pairingSecret)", cpp, StringComparison.Ordinal);
        Assert.Contains("Agent token missing. Administrator must issue a pairing secret to recover this machine.", cpp, StringComparison.Ordinal);
        Assert.DoesNotContain("Agent token missing. Call /api/heartbeat or /api/register first so the agent can recover.", cpp, StringComparison.Ordinal);
    }

    [Fact]
    public void Manager_enrollment_ticket_can_be_issued_for_recovery()
    {
        var cppPath = Path.Combine(RepoRoot, "bsafe_manager", "src", "main.cpp");
        Assert.True(File.Exists(cppPath), $"Expected Manager source at {cppPath}");
        var cpp = File.ReadAllText(cppPath);

        Assert.Contains("X-Pairing-Secret header on first connect or token recovery.", cpp, StringComparison.Ordinal);
        Assert.DoesNotContain("Machine already has an agent token. Use POST /api/agents/", cpp, StringComparison.Ordinal);
    }

    [Fact]
    public void Manager_dashboard_websocket_validates_origin()
    {
        var cppPath = Path.Combine(RepoRoot, "bsafe_manager", "src", "main.cpp");
        Assert.True(File.Exists(cppPath), $"Expected Manager source at {cppPath}");
        var cpp = File.ReadAllText(cppPath);

        Assert.Contains("dashboard_origin_allowed", cpp, StringComparison.Ordinal);
        Assert.Contains("Invalid WebSocket origin", cpp, StringComparison.Ordinal);
    }

    [Fact]
    public void Manager_secret_files_are_acl_hardened_after_write()
    {
        var cppPath = Path.Combine(RepoRoot, "bsafe_manager", "src", "main.cpp");
        Assert.True(File.Exists(cppPath), $"Expected Manager source at {cppPath}");
        var cpp = File.ReadAllText(cppPath);

        Assert.Contains("restrict_credentials_file_acl(passPath)", cpp, StringComparison.Ordinal);
        Assert.Contains("restrict_credentials_file_acl(keyFile)", cpp, StringComparison.Ordinal);
        Assert.Contains("restrict_credentials_file_acl(p)", cpp, StringComparison.Ordinal);
    }

    [Fact]
    public void Manager_has_no_commercial_portal_link_hooks()
    {
        // Public tree ships without a shop/licensing portal. Guard against
        // reintroducing portal account-link helpers that previously needed
        // safePortalBaseUrl / linkAcct scheme checks.
        var jsPath = Path.Combine(RepoRoot, "bsafe_manager", "static", "js", "manager.js");
        Assert.True(File.Exists(jsPath), $"Expected manager.js at {jsPath}");
        var js = File.ReadAllText(jsPath);

        Assert.DoesNotContain("function safePortalBaseUrl", js, StringComparison.Ordinal);
        Assert.DoesNotContain("linkAcct.removeAttribute('href')", js, StringComparison.Ordinal);
        Assert.DoesNotContain("licensing-php", js, StringComparison.OrdinalIgnoreCase);
    }

    [Fact]
    public void Manager_activity_cache_is_bounded()
    {
        var jsPath = Path.Combine(RepoRoot, "bsafe_manager", "static", "js", "manager.js");
        Assert.True(File.Exists(jsPath), $"Expected manager.js at {jsPath}");
        var js = File.ReadAllText(jsPath);

        Assert.Contains("if (activities.length > 600)", js, StringComparison.Ordinal);
        Assert.Contains("activities.length = 600;", js, StringComparison.Ordinal);
    }

    [Fact]
    public void Manager_backup_plan_draft_and_source_validation_helpers_present()
    {
        var jsPath = Path.Combine(RepoRoot, "bsafe_manager", "static", "js", "manager.js");
        Assert.True(File.Exists(jsPath), $"Expected manager.js at {jsPath}");
        var js = File.ReadAllText(jsPath);

        Assert.Contains("function planBackupSourcesValidationMessage", js, StringComparison.Ordinal);
        Assert.Contains("function loadPlanIntoFormFromAgent", js, StringComparison.Ordinal);
        Assert.Contains("function savePlanFormDraft", js, StringComparison.Ordinal);
    }
}
