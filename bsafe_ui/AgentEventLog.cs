using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace bsafe_ui;

/// <summary>
/// Persists agent-facing events under ProgramData\BSAFE\Agent\agent_events.jsonl so history survives UI clears and app upgrades.
/// Terminal backup/restore activity is also written by the Windows service when the UI is closed.
/// </summary>
internal static class AgentEventLog
{
    private static readonly JsonSerializerOptions JsonRead = new()
    {
        PropertyNameCaseInsensitive = true,
        ReadCommentHandling = JsonCommentHandling.Disallow,
        AllowTrailingCommas = false
    };

    private static readonly JsonSerializerOptions JsonWrite = new()
    {
        WriteIndented = false,
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
        DefaultIgnoreCondition = JsonIgnoreCondition.WhenWritingNull
    };

    private static readonly object FileLock = new();

    public static string LogDirectory =>
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.CommonApplicationData), "BSAFE", "Agent");

    public static string EventsFilePath => Path.Combine(LogDirectory, "agent_events.jsonl");

    private const long RotateAboveBytes = 5_000_000;

    private sealed class StoredEvent
    {
        public string? Time { get; set; }
        public string? Level { get; set; }
        public string? Kind { get; set; }
        public string? Title { get; set; }
        public string? Detail { get; set; }
        public string? Suggestion { get; set; }
        public string? RepoPath { get; set; }
        public string? PlanName { get; set; }
        public string? OutputExcerpt { get; set; }
    }

    public static void Append(BsafeEvent evt)
    {
        try
        {
            var row = new StoredEvent
            {
                Time = evt.Time.ToString("o", CultureInfo.InvariantCulture),
                Level = evt.Level.ToString(),
                Kind = evt.Kind.ToString(),
                Title = evt.Title,
                Detail = evt.Detail,
                Suggestion = evt.Suggestion,
                RepoPath = evt.RepoPath,
                PlanName = evt.PlanName,
                OutputExcerpt = evt.OutputExcerpt
            };
            var line = JsonSerializer.Serialize(row, JsonWrite) + Environment.NewLine;
            lock (FileLock)
            {
                Directory.CreateDirectory(LogDirectory);
                var path = EventsFilePath;
                MaybeRotateUnlocked(path);
                File.AppendAllText(path, line, Encoding.UTF8);
            }
        }
        catch (Exception ex)
        {
            System.Diagnostics.Debug.WriteLine($"[AgentEventLog] Append failed: {ex.Message}");
        }
    }

    private static void MaybeRotateUnlocked(string path)
    {
        try
        {
            if (!File.Exists(path)) return;
            var len = new FileInfo(path).Length;
            if (len < RotateAboveBytes) return;
            var stamp = DateTime.Now.ToString("yyyyMMdd_HHmmss", CultureInfo.InvariantCulture);
            for (var n = 0; n < 200; n++)
            {
                var rotated = n == 0
                    ? Path.Combine(LogDirectory, $"agent_events_archived_{stamp}.jsonl")
                    : Path.Combine(LogDirectory, $"agent_events_archived_{stamp}_{n}.jsonl");
                if (File.Exists(rotated)) continue;
                File.Move(path, rotated);
                return;
            }
        }
        catch (Exception ex)
        {
            Debug.WriteLine($"[AgentEventLog] Rotate failed: {ex.Message}");
        }
    }

    /// <summary>Read parsed events from disk (newest rows win if the file is huge; tail is scanned).</summary>
    public static List<BsafeEvent> ReadRecent(int maxLines = 2000)
    {
        var list = new List<BsafeEvent>(256);
        try
        {
            if (!File.Exists(EventsFilePath)) return list;
            string[] lines;
            lock (FileLock)
            {
                lines = File.ReadAllLines(EventsFilePath, Encoding.UTF8);
            }
            var start = Math.Max(0, lines.Length - maxLines);
            for (var i = start; i < lines.Length; i++)
            {
                var line = lines[i].Trim();
                if (line.Length == 0) continue;
                if (TryParseLine(line, out var evt) && evt != null)
                    list.Add(EnrichFromDisk(evt));
            }
        }
        catch (Exception ex)
        {
            System.Diagnostics.Debug.WriteLine($"[AgentEventLog] ReadRecent failed: {ex.Message}");
        }
        return list;
    }

    public static bool TryParseLine(string line, out BsafeEvent? evt)
    {
        evt = null;
        try
        {
            var row = JsonSerializer.Deserialize<StoredEvent>(line, JsonRead);
            if (row?.Title == null || row.Time == null) return false;
            var t = ParseTime(row.Time);
            if (!Enum.TryParse<BsafeEventLevel>(row.Level, true, out var level))
                level = BsafeEventLevel.Info;
            if (!Enum.TryParse<BsafeEventKind>(row.Kind, true, out var kind))
                kind = BsafeEventKind.General;
            evt = new BsafeEvent(t, level, kind, row.Title, row.Detail, row.Suggestion,
                row.RepoPath, row.PlanName, row.OutputExcerpt);
            return true;
        }
        catch
        {
            return false;
        }
    }

    /// <summary>Fills in suggestion from known error patterns when older rows or the service wrote null.</summary>
    internal static BsafeEvent EnrichFromDisk(BsafeEvent e)
    {
        if (!string.IsNullOrWhiteSpace(e.Suggestion)) return e;
        // Never attach an error-style "suggestion" to a successful or info row.
        // The substring matchers in SuggestFix are tuned for ERROR text; running
        // them against a successful backup's log tail produces false positives
        // (e.g. a benign USN WARN containing the word "snapshot" was triggering
        // "VSS snapshot failed. Try again..." on green Backup completed rows).
        if (e.Level == BsafeEventLevel.Success || e.Level == BsafeEventLevel.Info) return e;
        var fromDetail = EventTranslator.SuggestFix(e.Detail);
        if (!string.IsNullOrWhiteSpace(fromDetail)) return e with { Suggestion = fromDetail };
        var fromExcerpt = EventTranslator.SuggestFix(e.OutputExcerpt);
        if (!string.IsNullOrWhiteSpace(fromExcerpt)) return e with { Suggestion = fromExcerpt };
        return e;
    }

    private static DateTime ParseTime(string s)
    {
        if (DateTime.TryParse(s, null, DateTimeStyles.RoundtripKind, out var dt))
            return dt;
        if (DateTime.TryParse(s, CultureInfo.InvariantCulture, DateTimeStyles.AssumeLocal, out dt))
            return dt;
        return DateTime.MinValue;
    }

    public static void OpenLogFolder()
    {
        try
        {
            Directory.CreateDirectory(LogDirectory);
            Process.Start(new ProcessStartInfo
            {
                FileName = LogDirectory,
                UseShellExecute = true
            });
        }
        catch (Exception ex)
        {
            System.Diagnostics.Debug.WriteLine($"[AgentEventLog] OpenLogFolder: {ex.Message}");
        }
    }
}
