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
            "failure" or "failed" => BuildFailureEvent(opLabel, kind, lastError, repoPath, planName, excerpt),
            _ => null
        };
    }

    private static BsafeEvent BuildFailureEvent(string opLabel, BsafeEventKind kind,
        string lastError, string? repoPath, string? planName, string? excerpt)
    {
        var cleanError = CleanErrorMessage(lastError);
        var causeLabel = DiagnoseCause(lastError);
        var title = causeLabel != null ? $"{opLabel} failed: {causeLabel}" : $"{opLabel} failed.";
        var suggestion = SuggestFix(lastError ?? "");
        return new BsafeEvent(
            DateTime.Now,
            BsafeEventLevel.Error,
            kind,
            title,
            cleanError,
            suggestion,
            NormalizeCtx(repoPath),
            NormalizeCtx(planName),
            null);
    }

    /// <summary>
    /// Extract a short cause label from the error text for the title line.
    /// Returns null when the cause is not recognizable.
    /// </summary>
    private static string? DiagnoseCause(string? errorText)
    {
        if (string.IsNullOrWhiteSpace(errorText)) return null;
        var t = errorText.ToLowerInvariant();

        if (IsEncryptionPasswordMissing(t))
            return "encryption password not stored";
        if (IsEncryptionPasswordFailure(t))
            return "encryption password mismatch";
        if (t.Contains("insufficient free space") || t.Contains("not enough space") || t.Contains("disk full"))
            return "not enough space on destination";
        if (t.Contains("unc path") || t.Contains("unc requires") || t.Contains("network share") ||
            t.Contains("cannot access") || t.Contains("cannot reach"))
            return "destination not reachable";
        if (t.Contains("pipe") || t.Contains("could not connect") || t.Contains("service may not be running"))
            return "service not running";
        if (t.Contains("licence") || t.Contains("license") || t.Contains("not allowed") || t.Contains("license limit"))
            return "license issue";
        if (t.Contains("vss") || t.Contains("shadow copy") || t.Contains("snapshot") || t.Contains("vsssnapshot"))
            return "VSS snapshot failed";
        if (t.Contains("access denied") || t.Contains("permission denied"))
            return "access denied";
        if (t.Contains("timeout") || t.Contains("timed out"))
            return "timed out";
        if (t.Contains("repo") && t.Contains("lock"))
            return "repo is locked by another operation";
        if (t.Contains("bitlocker"))
            return "BitLocker key required";
        if (t.Contains("no data to backup") || t.Contains("extent list produced zero"))
            return "volume appears empty";
        return null;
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
        // License failures before generic "cannot reach" (license text says "cannot reach server").
        if (t.Contains("license invalid") || t.Contains("licence invalid") ||
            t.Contains("license expired") || t.Contains("licence expired") ||
            t.Contains("license required") || t.Contains("licence required") ||
            t.Contains("license limit") || t.Contains("not licensed") ||
            t.Contains("grace period") || t.Contains("license-activate") ||
            t.Contains("cannot reach server") ||
            t.Contains("not allowed"))
            return "Open Manage > License and refresh, or reconnect to your license server and activate again.";
        if (t.Contains("unc path") || t.Contains("unc requires") || t.Contains("network share") || t.Contains("cannot access") || t.Contains("cannot reach"))
            return "Check that the network share is reachable and credentials are set under Manage > Destinations.";
        if (t.Contains("pipe") || t.Contains("could not connect") || t.Contains("service may not be running"))
            return "The BSAFE service may not be running. Start it from Manage > Service.";
        if (t.Contains("not saved") && t.Contains("plan"))
            return "Save the plan first using the Save button before running it.";
        // Be specific: bare "snapshot" matches innocent log lines like
        // "could not be opened on the snapshot" (USN-acceleration WARN).
        // Match only phrases that actually indicate a VSS failure.
        if (t.Contains("vss failed") || t.Contains("vsssnapshot") ||
            t.Contains("dosnapshotset") || t.Contains("vss create") ||
            t.Contains("shadow copy service") || t.Contains("snapshot failed") ||
            t.Contains("createvssbackupcomponents") || t.Contains("snapshot creation"))
            return "VSS snapshot failed. Try again; if it persists, check the Windows Volume Shadow Copy service is running.";
        if (IsEncryptionPasswordMissing(t))
            return "Open the plan, enter the encryption password again, and save it so the service can store it for scheduled and Manager-triggered runs.";
        if (IsEncryptionPasswordFailure(t))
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
        var prefixes = new[] { "error: ", "exception: ", "[bsafe] error: ", "system error: " };
        var lower = msg.ToLowerInvariant();
        foreach (var pfx in prefixes)
        {
            if (lower.StartsWith(pfx, StringComparison.Ordinal))
                return msg[pfx.Length..].TrimStart();
        }
        return msg.Length > 220 ? msg[..220] + "\u2026" : msg;
    }

    private static bool IsEncryptionPasswordFailure(string lowerText)
    {
        if (lowerText.Contains("literal --password") || lowerText.Contains("command line is visible"))
            return false;
        if (IsEncryptionPasswordMissing(lowerText))
            return false;

        return lowerText.Contains("password mismatch") ||
               lowerText.Contains("wrong password") ||
               lowerText.Contains("invalid password") ||
               lowerText.Contains("incorrect password") ||
               lowerText.Contains("decrypt") ||
               lowerText.Contains("decryption") ||
               lowerText.Contains("repo encryption marker missing") ||
               lowerText.Contains("encrypted payload") ||
               lowerText.Contains("authentication tag") ||
               lowerText.Contains("mac check failed");
    }

    private static bool IsEncryptionPasswordMissing(string lowerText)
    {
        return lowerText.Contains("no decryption key supplied") ||
               lowerText.Contains("missing --password") ||
               lowerText.Contains("no encryption password") ||
               lowerText.Contains("password is required to store for scheduled backups");
    }

    /// <summary>
    /// Strip timestamps, log-level prefixes, and noisy WARNING lines from raw
    /// error text so the event card shows a clean, readable message.
    /// </summary>
    private static string? CleanErrorMessage(string? raw)
    {
        if (string.IsNullOrWhiteSpace(raw)) return null;
        var lines = raw.Replace("\r", "").Split('\n');
        var cleaned = new System.Collections.Generic.List<string>();
        foreach (var rawLine in lines)
        {
            var line = rawLine.Trim();
            if (string.IsNullOrEmpty(line)) continue;
            // Skip pure progress lines (tab-delimited numbers)
            if (line.StartsWith("PROGRESS", StringComparison.OrdinalIgnoreCase)) continue;
            // Skip JSON telemetry lines
            if (line.StartsWith("{") && line.EndsWith("}")) continue;
            // Strip ISO timestamp prefix like [2026-05-07T06:22:00.724Z]
            if (line.StartsWith("[") && line.Length > 26 && line[25] == ']')
                line = line[26..].TrimStart();
            // Strip log level tags like "WARN [backup]", "ERROR [backup]"
            foreach (var tag in new[] { "WARN [backup] ", "WARN [vss] ", "ERROR [backup] ", "ERROR [vss] ",
                                        "INFO [backup] ", "WARN ", "ERROR ", "INFO " })
            {
                if (line.StartsWith(tag, StringComparison.OrdinalIgnoreCase))
                { line = line[tag.Length..].TrimStart(); break; }
            }
            if (string.IsNullOrEmpty(line)) continue;
            // Deduplicate identical lines
            if (cleaned.Count > 0 && cleaned[^1] == line) continue;
            cleaned.Add(line);
        }
        if (cleaned.Count == 0) return null;
        var result = string.Join("\n", cleaned);
        return result.Length > 300 ? result[..297] + "\u2026" : result;
    }
}
