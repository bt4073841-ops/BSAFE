namespace bsafe_ui;

internal enum BsafeEventLevel { Info, Success, Warning, Error }

internal enum BsafeEventKind { General, Backup, Restore, Cleanup, Ipc }

internal sealed record BsafeEvent(
    DateTime Time,
    BsafeEventLevel Level,
    BsafeEventKind Kind,
    string Title,
    string? Detail = null,
    string? Suggestion = null,
    string? RepoPath = null,
    string? PlanName = null,
    string? OutputExcerpt = null
);

/// <summary>
/// Translates raw IPC responses and activity state changes into concise,
/// human-readable events with optional "what to do" suggestions.
/// </summary>
internal static class EventTranslator
{
    /// <summary>
    /// Translate an IPC response into a human-readable event.
    /// Returns null for noisy/routine verbs that do not need to be surfaced.
    /// </summary>
    public static BsafeEvent? TranslateIpcResponse(
        string verb, bool ok, string message, string output, string errorCode)
    {
        var title = VerbTitle(verb, ok);
        if (title == null) return null;

        var level = ok ? BsafeEventLevel.Success : BsafeEventLevel.Error;
        var errorText = CombineError(message, output);
        var detail = !ok && !string.IsNullOrWhiteSpace(errorText) ? TrimTechnicalPrefix(errorText) : null;
        var suggestion = ok ? null : SuggestFix(errorText);
        return new BsafeEvent(DateTime.Now, level, BsafeEventKind.Ipc, title, detail, suggestion);
    }

    /// <summary>
    /// Translate a backup/restore activity reaching a terminal state.
    /// </summary>
    public static BsafeEvent? TranslateActivityEnd(string operation, string status, string lastError,
        string? repoPath = null, string? planName = null, string? outputExcerpt = null)
    {
        var opLabel = OperationLabel(operation);
        var kind = KindForOperation(operation);
        var excerpt = string.IsNullOrWhiteSpace(outputExcerpt) ? null : outputExcerpt.Trim();
        if (excerpt is { Length: > 480 })
            excerpt = excerpt[..477] + "\u2026";
        return status switch
        {
            "success" => new BsafeEvent(DateTime.Now, BsafeEventLevel.Success, kind, $"{opLabel} completed successfully.",
                null, null, NormalizeCtx(repoPath), NormalizeCtx(planName), excerpt),
            "cancelled" => new BsafeEvent(DateTime.Now, BsafeEventLevel.Warning, kind, $"{opLabel} was cancelled.",
                null, null, NormalizeCtx(repoPath), NormalizeCtx(planName), excerpt),
            "failure" or "failed" => new BsafeEvent(
                DateTime.Now,
                BsafeEventLevel.Error,
                kind,
                $"{opLabel} failed.",
                string.IsNullOrWhiteSpace(lastError) ? null : TrimTechnicalPrefix(lastError),
                SuggestFix(lastError ?? ""),
                NormalizeCtx(repoPath),
                NormalizeCtx(planName),
                excerpt),
            _ => null
        };
    }

    private static string? NormalizeCtx(string? s)
    {
        var t = s?.Trim();
        return string.IsNullOrEmpty(t) ? null : t;
    }

    private static BsafeEventKind KindForOperation(string? operation)
    {
        if (string.IsNullOrWhiteSpace(operation)) return BsafeEventKind.General;
        if (operation.Contains("backup", StringComparison.OrdinalIgnoreCase)) return BsafeEventKind.Backup;
        if (operation.Contains("restore", StringComparison.OrdinalIgnoreCase)) return BsafeEventKind.Restore;
        if (operation.Contains("gc", StringComparison.OrdinalIgnoreCase) ||
            operation.Contains("repack", StringComparison.OrdinalIgnoreCase))
            return BsafeEventKind.Cleanup;
        return BsafeEventKind.General;
    }

    /// <summary>
    /// Maps a known error string to a brief, user-actionable suggestion.
    /// Returns null when the error is not recognizable.
    /// </summary>
    public static string? SuggestFix(string? errorText)
    {
        if (string.IsNullOrWhiteSpace(errorText)) return null;
        var t = errorText.ToLowerInvariant();

        if (t.Contains("insufficient free space") || t.Contains("not enough space") || t.Contains("disk full"))
            return "Free up space on the backup destination, or switch to one with more capacity.";
        if (t.Contains("unc path") || t.Contains("unc requires") || t.Contains("network share") || t.Contains("cannot access") || t.Contains("cannot reach"))
            return "Check that the network share is reachable and credentials are set under Manage > Destinations.";
        if (t.Contains("pipe") || t.Contains("could not connect") || t.Contains("service may not be running"))
            return "The BSAFE service may not be running. Start it from Manage > Service.";
        if (t.Contains("not saved") && t.Contains("plan"))
            return "Save the plan first using the Save button before running it.";
        if (t.Contains("licence") || t.Contains("license") || t.Contains("not allowed") || t.Contains("license limit"))
            return "Check your license status in the Manage tab.";
        if (t.Contains("vss") || t.Contains("shadow copy") || t.Contains("snapshot") || t.Contains("vsssnapshot"))
            return "VSS snapshot failed. Try again; if it persists, check the Windows Volume Shadow Copy service is running.";
        if (t.Contains("encryption") || t.Contains("password") || t.Contains("decrypt"))
            return "Check that the correct encryption password is stored in the plan settings.";
        if (t.Contains("access denied") || t.Contains("permission denied"))
            return "Check that the backup destination allows write access for the BSAFE service account.";
        if (t.Contains("timeout") || t.Contains("timed out"))
            return "The operation timed out. The system or network may be under heavy load.";
        if (t.Contains("no data to backup") || t.Contains("extent list produced zero"))
            return "The volume appears empty or NTFS extent enumeration failed. Check disk health.";
        if (t.Contains("preflight"))
            return "Pre-backup checks failed. See the raw log for details, or try a different coexist mode.";
        if (t.Contains("bitlocker"))
            return "A BitLocker key may be needed. Check the repo for stored recovery keys.";
        if (t.Contains("cancelled"))
            return null; // user-initiated, no suggestion needed
        if (t.Contains("smtp") || t.Contains("email") || t.Contains("mail"))
            return "Check SMTP host, port (587 for TLS, 465 for SSL), credentials, and firewall rules.";
        if (t.Contains("cert") || t.Contains("certificate") || t.Contains("ssl"))
            return "TLS certificate verification failed. Use a certificate trusted by this machine, or see product documentation for any administrator-approved dev bypass.";

        return null;
    }

    // ── Private helpers ──────────────────────────────────────────────────────

    private static string? VerbTitle(string verb, bool ok) => (verb, ok) switch
    {
        ("plan_run", true)  => "Backup started.",
        ("plan_run", false) => "Could not start backup.",
        ("plan_add", true)  or ("plan_update", true)  => "Backup plan saved.",
        ("plan_add", false) or ("plan_update", false) => "Could not save plan.",
        ("plan_delete", true)  => "Plan deleted.",
        ("plan_delete", false) => "Could not delete plan.",
        ("destination_add", true)  or ("destination_update", true)  => "Destination saved.",
        ("destination_add", false) or ("destination_update", false) => "Could not save destination.",
        ("destination_delete", true)  => "Destination removed.",
        ("destination_delete", false) => "Could not remove destination.",
        ("license_activate", true)  => "License activated.",
        ("license_activate", false) => "License activation failed.",
        ("license_refresh", true)  => "License refreshed.",
        ("license_refresh", false) => "License refresh failed.",
        ("backup_cancel", true)  => "Backup cancel requested.",
        ("backup_cancel", false) => "Cancel request failed.",
        ("restore", true)  => "Restore started.",
        ("restore", false) => "Restore failed.",
        ("gc", true)  => "Cleanup completed.",
        ("gc", false) => "Cleanup failed.",
        ("report_email_test", true)  => "Test email sent successfully.",
        ("report_email_test", false) => "Test email failed.",
        ("report_email_set", true) => "Email reporting settings saved.",
        // Routine / chatty verbs - do not surface
        ("status", _)          => null,
        ("activity_status", _) => null,
        ("plan_list", true)    => null,
        ("plan_volumes", _)    => null,
        ("plan_run_status", _) => null,
        ("license_status", _)  => null,
        ("destination_list", _) => null,
        ("diag", _)            => null,
        _ => null
    };

    private static string OperationLabel(string? op)
    {
        if (string.IsNullOrWhiteSpace(op)) return "Operation";
        if (op.Contains("backup", StringComparison.OrdinalIgnoreCase)) return "Backup";
        if (op.Contains("restore", StringComparison.OrdinalIgnoreCase)) return "Restore";
        if (op.Contains("gc", StringComparison.OrdinalIgnoreCase)) return "Cleanup";
        return char.ToUpperInvariant(op[0]) + op[1..];
    }

    private static string CombineError(string message, string output)
    {
        // Prefer the message field; fall back to scanning output for the first ERROR line.
        if (!string.IsNullOrWhiteSpace(message)) return message;
        if (string.IsNullOrWhiteSpace(output)) return string.Empty;
        foreach (var line in output.Replace("\r", "").Split('\n'))
        {
            var l = line.Trim();
            if (l.StartsWith("ERROR:", StringComparison.OrdinalIgnoreCase) ||
                l.StartsWith("error.", StringComparison.OrdinalIgnoreCase) ||
                l.Contains("ERROR", StringComparison.OrdinalIgnoreCase))
                return l;
        }
        return string.Empty;
    }

    private static string TrimTechnicalPrefix(string msg)
    {
        // Remove common technical prefixes that are not user-friendly.
        var prefixes = new[] { "error: ", "exception: ", "[bsafe] error: ", "system error: " };
        var lower = msg.ToLowerInvariant();
        foreach (var pfx in prefixes)
        {
            if (lower.StartsWith(pfx, StringComparison.Ordinal))
                return msg[pfx.Length..].TrimStart();
        }
        // Truncate very long messages so they do not flood the detail line.
        return msg.Length > 220 ? msg[..220] + "\u2026" : msg;
    }
}
