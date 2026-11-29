using System.Text.RegularExpressions;
using Xunit;

namespace BSAFE.BuildIntegrity.Tests;

/// <summary>
/// Audit W10.2 / 3.2 follow-up: the manager and agent IPC verb allowlists
/// must not drift.
///
/// Background: the original audit found that
/// <c>bsafe_manager/src/main.cpp</c> would happily forward
/// <c>create_directory</c> from the dashboard to an agent's WebSocket
/// query channel, but <c>bsafe_service/src/service_main.cpp</c>'s
/// <c>handle_request</c> rejected the same verb as unknown. Operators saw
/// silent 4xx responses and could not figure out why. W6.4 introduced
/// <c>bsafe_service_common/ipc_verbs.h</c> as the single source of truth
/// and pointed both binaries at it.
///
/// This test makes the invariant a CI red-light:
///
///   1. Every verb in <c>BsafeIpcVerbs::kAllowedVerbs</c> must have a
///      handler branch in <c>handle_request</c> in
///      <c>bsafe_service/src/service_main.cpp</c>. If a future commit
///      adds a verb to the header but forgets the handler, this test
///      fails (and the symptom in production would be silent rejection
///      from every dashboard).
///
///   2. Every <c>req.verb == "X"</c> branch in <c>handle_request</c> is
///      EITHER in the allowlist OR in a small, hand-maintained
///      "local-only" set of verbs the agent intentionally does NOT
///      expose to the manager (e.g. <c>shutdown_service</c>,
///      <c>run_cli</c>, the <c>update_*</c> verbs that take signed
///      payloads on the local pipe). If a new branch is added without
///      either listing it in the header or adding it to the local-only
///      set below, the test fails so the reviewer is forced to make an
///      explicit choice.
///
/// The test never runs C++ code; it grep-parses the two source files
/// purely as text. That keeps it fast (sub-second) and independent of
/// whether bsafe_service.exe was built.
/// </summary>
public sealed class IpcVerbAllowlistDriftTests
{
    private static string RepoRoot => RepoTestPaths.FindRepoRoot();

    private static string SharedHeader =>
        Path.Combine(RepoRoot, "bsafe_service_common", "ipc_verbs.h");

    private static string ServiceMain =>
        Path.Combine(RepoRoot, "bsafe_service", "src", "service_main.cpp");

    /// <summary>
    /// Verbs the agent service intentionally handles only on the local
    /// named pipe (LocalSystem-trusted callers). They are NOT in the
    /// shared allowlist because the manager is NEVER allowed to forward
    /// them to a remote agent, and this test must not flag them as
    /// "missing from kAllowedVerbs".
    ///
    /// Adding to this list is a deliberate security decision; the
    /// reviewer should justify why a verb belongs here rather than in
    /// the shared header.
    /// </summary>
    private static readonly HashSet<string> _localPipeOnlyVerbs = new(StringComparer.Ordinal)
    {
        // Triggers a local shutdown of the service. Manager has its own
        // mechanism (Windows SCM); never reachable via the relay.
        "shutdown_service",

        // Runs an arbitrary bsafe.exe subcommand on behalf of a trusted
        // local caller (the bsafe_ui WPF app). Allowing the manager to
        // forward this would be equivalent to giving every operator
        // session a SYSTEM shell.
        "run_cli",

        // Persists agent->manager pairing config on this machine. The
        // server-side equivalent (agent enrollment) is the manager's own
        // /api/agents/enroll endpoint, not a relayed verb.
        "set_server",

        // Update flow: the agent applies signed update payloads delivered
        // via its existing update channel; these verbs are the local UI's
        // way to inspect / drive that, not something the manager pushes
        // through the relay.
        "update_apply",
        "update_check",
        "update_rollback",

        // LiveGuard: local Agent UI / Explorer helper only. Manager must
        // never relay capture/restore of open-file crash copies.
        "liveguard_capture",
        "liveguard_configure",
        "liveguard_get_config",
        "liveguard_list",
        "liveguard_list_versions",
        "liveguard_purge",
        "liveguard_restore",
        "liveguard_status",
        "liveguard_track",
        "liveguard_untrack",

        // Self-service recover (SHELL_SELF_SERVICE_RECOVER): local GUI
        // drives probe/list/get/job control on this machine only.
        "recover_self_get",
        "recover_self_job_cancel",
        "recover_self_job_status",
        "recover_self_list",
        "recover_self_probe",
    };

    [Fact]
    public void Every_allowlisted_verb_has_a_handler_in_service_main()
    {
        Assert.True(File.Exists(SharedHeader), $"Missing {SharedHeader}");
        Assert.True(File.Exists(ServiceMain), $"Missing {ServiceMain}");

        var allowlist = ParseAllowlist(File.ReadAllText(SharedHeader));
        var handled = ParseHandledVerbs(File.ReadAllText(ServiceMain));

        var missingHandlers = allowlist.Except(handled, StringComparer.Ordinal).ToArray();
        Assert.True(missingHandlers.Length == 0,
            "These verbs are in BsafeIpcVerbs::kAllowedVerbs but have no `req.verb == \"<v>\"` branch in handle_request:\n  " +
            string.Join("\n  ", missingHandlers) +
            "\nA missing handler is the original drift bug: the manager will forward the verb and the agent will silently reject it as unknown.");
    }

    [Fact]
    public void Every_handled_verb_is_either_allowlisted_or_explicitly_local_only()
    {
        Assert.True(File.Exists(SharedHeader), $"Missing {SharedHeader}");
        Assert.True(File.Exists(ServiceMain), $"Missing {ServiceMain}");

        var allowlist = ParseAllowlist(File.ReadAllText(SharedHeader));
        var handled = ParseHandledVerbs(File.ReadAllText(ServiceMain));

        var unaccounted = handled
            .Where(v => !allowlist.Contains(v) && !_localPipeOnlyVerbs.Contains(v))
            .OrderBy(v => v, StringComparer.Ordinal)
            .ToArray();

        Assert.True(unaccounted.Length == 0,
            "These verbs have a handler in handle_request but are neither in BsafeIpcVerbs::kAllowedVerbs nor in this test's _localPipeOnlyVerbs allowlist:\n  " +
            string.Join("\n  ", unaccounted) +
            "\nDecide explicitly: either expose the verb to the manager (add to bsafe_service_common/ipc_verbs.h) or document it as local-only (add to _localPipeOnlyVerbs in this test). Silent additions are how privilege escalation gets shipped.");
    }

    private static HashSet<string> ParseAllowlist(string headerSource)
    {
        // Find the kAllowedVerbs[] = { ... } block and extract every
        // double-quoted token. We do NOT also strip the comments because
        // any "// foo" in there does not contain a quoted verb literal,
        // so the regex is fine as-is.
        var startIdx = headerSource.IndexOf("kAllowedVerbs[]", StringComparison.Ordinal);
        Assert.True(startIdx >= 0, "Could not find kAllowedVerbs[] in shared header.");
        var openBrace = headerSource.IndexOf('{', startIdx);
        var closeBrace = headerSource.IndexOf("};", openBrace, StringComparison.Ordinal);
        Assert.True(openBrace >= 0 && closeBrace > openBrace, "Could not parse kAllowedVerbs body.");
        var body = headerSource.Substring(openBrace, closeBrace - openBrace);

        var set = new HashSet<string>(StringComparer.Ordinal);
        foreach (Match m in Regex.Matches(body, "\"([a-z][a-z0-9_]*)\""))
        {
            set.Add(m.Groups[1].Value);
        }
        Assert.True(set.Count >= 20,
            $"Suspiciously small allowlist parsed from shared header (count={set.Count}). Regex broken?");
        return set;
    }

    private static HashSet<string> ParseHandledVerbs(string serviceSource)
    {
        var set = new HashSet<string>(StringComparer.Ordinal);
        foreach (Match m in Regex.Matches(serviceSource, "req\\.verb\\s*==\\s*\"([a-z][a-z0-9_]*)\""))
        {
            set.Add(m.Groups[1].Value);
        }
        Assert.True(set.Count >= 20,
            $"Suspiciously few handled verbs parsed from service_main.cpp (count={set.Count}). Regex broken?");
        return set;
    }
}
