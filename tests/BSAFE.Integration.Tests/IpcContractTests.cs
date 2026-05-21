using BSAFE.Integration.Tests.Ipc;
using Xunit;

namespace BSAFE.Integration.Tests;

/// <summary>
/// BENDOC Task 10: the smallest concrete integration test the harness
/// can sustain. Each test sends a real verb over the production pipe
/// against a live <c>bsafe_service.exe --console</c> and asserts the
/// response shape contract that the UI and manager depend on.
///
/// The verbs chosen for this first pass (`health`, `metrics`,
/// `<unknown>`) are deliberate:
///   * They take no inputs and have no backup-slot / license / disk
///     side effects, so the test cannot accidentally mutate production
///     state on the dev machine.
///   * They cover the three dispatcher branches that matter most for
///     "is this service up?" monitoring: a verb that produces JSON, a
///     verb that produces Prometheus text, and a verb the dispatcher
///     must reject.
///
/// Expanding coverage: add a class per verb family
/// (license_*, plan_*, etc), each in this collection so they share the
/// fixture and serialize through the single pipe.
/// </summary>
[Collection("LiveService")]
public sealed class IpcContractTests
{
    private readonly BsafeServiceFixture _svc;

    public IpcContractTests(BsafeServiceFixture svc) => _svc = svc;

    [SkippableFact]
    public async Task Health_verb_returns_well_formed_json_with_overall_field()
    {
        Skip.IfNot(_svc.IsReady, _svc.ReadinessError ?? "Service fixture not ready");

        var req = new IntegrationIpcMessage { Verb = "health" };
        var resp = await IntegrationIpcClient.RequestAsync(req);

        Assert.Equal("response", resp.Verb);
        // `make_result` (bsafe_service/src/service_main.cpp) emits
        // `ok="0"` or `ok="1"` (not "true"/"false"); locking that wire
        // format here means any future "I'll just change it to a real
        // boolean" attempt fails this contract test before it can break
        // every UI caller.
        Assert.True(resp.Fields.TryGetValue("ok", out var okVal),
            "health response missing 'ok' field");
        Assert.True(okVal == "0" || okVal == "1",
            $"health 'ok' field expected '0'/'1' (bsafe_service make_result format), got '{okVal}'");

        // The body lives in the `output` field (NOT 'body' - the
        // dispatcher uses the same field name across every verb so
        // callers can read it uniformly).
        Assert.True(resp.Fields.TryGetValue("output", out var body),
            "health response missing 'output' field; HealthRegistry JSON should land there");
        Assert.False(string.IsNullOrWhiteSpace(body),
            "health output is empty; HealthRegistry::Aggregate returned nothing");
        Assert.Contains("\"overall\"", body);

        // Status enum (HealthStatus in health_registry.h) is one of
        // ok / degraded / down. The handler also hoists this to its
        // own field so the manager does not have to parse JSON just
        // to render a red/yellow/green pip.
        Assert.True(resp.Fields.TryGetValue("overall", out var overall),
            "health response missing dedicated 'overall' convenience field");
        Assert.True(overall is "ok" or "degraded" or "down",
            $"health 'overall' must be ok/degraded/down, got '{overall}'");

        // Content type contract: documented as application/json so the
        // manager dashboard can pass the body straight to JSON.parse.
        Assert.True(resp.Fields.TryGetValue("contentType", out var ct),
            "health response missing 'contentType'");
        Assert.Contains("application/json", ct);
    }

    [SkippableFact]
    public async Task Metrics_verb_returns_prometheus_text_with_seeded_counters()
    {
        Skip.IfNot(_svc.IsReady, _svc.ReadinessError ?? "Service fixture not ready");

        var req = new IntegrationIpcMessage { Verb = "metrics" };
        var resp = await IntegrationIpcClient.RequestAsync(req);

        Assert.Equal("response", resp.Verb);
        Assert.True(resp.Fields.TryGetValue("ok", out var ok) && ok == "1",
            $"metrics verb must succeed; got ok='{ok}'");
        Assert.True(resp.Fields.TryGetValue("output", out var body),
            "metrics response missing 'output' field with Prometheus text");

        // register_default_observability() in service_main.cpp seeds
        // these metrics at startup; their absence means either the
        // seed call was removed or the dispatcher returned the wrong
        // registry.
        Assert.Contains("bsafe_service_starts_total", body);
        Assert.Contains("bsafe_service_up", body);

        // Prometheus 0.0.4 text-exposition rules: every metric we
        // declared has a HELP and a TYPE line preceding its sample
        // line. We assert the format on bsafe_service_up because it
        // is the simplest gauge and any drift here is structural.
        Assert.Contains("# HELP bsafe_service_up", body);
        Assert.Contains("# TYPE bsafe_service_up gauge", body);

        // Content type contract: documented Prometheus 0.0.4 so a
        // scrape collector can demux the body without sniffing.
        Assert.True(resp.Fields.TryGetValue("contentType", out var ct),
            "metrics response missing 'contentType'");
        Assert.Contains("text/plain", ct);
        Assert.Contains("0.0.4", ct);
    }

    [SkippableFact]
    public async Task Unknown_verb_returns_explicit_error_code()
    {
        Skip.IfNot(_svc.IsReady, _svc.ReadinessError ?? "Service fixture not ready");

        var req = new IntegrationIpcMessage
        {
            Verb = "definitely_not_a_real_verb_2026"
        };
        var resp = await IntegrationIpcClient.RequestAsync(req);

        Assert.Equal("response", resp.Verb);
        Assert.True(resp.Fields.TryGetValue("ok", out var ok),
            "missing 'ok' field on unknown-verb rejection");
        Assert.Equal("0", ok);

        // The dispatcher always populates errorCode (defaults to
        // "error.internal" when not overridden). For an unknown verb
        // we MUST get a non-empty machine-parseable code so the UI
        // can branch programmatically rather than substring-matching
        // on a human message.
        Assert.True(resp.Fields.TryGetValue("errorCode", out var code),
            "unknown verb rejection must include 'errorCode'");
        Assert.False(string.IsNullOrWhiteSpace(code),
            $"errorCode must be non-empty for an unknown verb; got: '{code}'");
        Assert.True(code!.StartsWith("error.", StringComparison.Ordinal),
            $"errorCode must follow the documented 'error.<domain>.<reason>' shape; got '{code}'");

        // A human-readable message is also part of the contract so
        // surfacing the rejection in a dialog doesn't require the UI
        // to localise an error code into prose.
        Assert.True(resp.Fields.TryGetValue("message", out var msg),
            "unknown verb rejection missing 'message'");
        Assert.False(string.IsNullOrWhiteSpace(msg));
    }
}
