using System;
using System.Windows;
using System.Windows.Threading;

namespace bsafe_ui;

public partial class MainWindow
{
#if !BSAFE_RECOVERY_MEDIA
    private void StartIpcNotifyListener()
    {
        _ipcNotifyCts?.Cancel();
        _ipcNotifyCts?.Dispose();
        _ipcNotifyCts = new CancellationTokenSource();
        _ = LocalIpcNotifyClient.RunAsync(OnLocalIpcNotifyEvent, _ipcNotifyCts.Token);
    }

    private void OnLocalIpcNotifyEvent(LocalIpcNotifyEvent evt)
    {
        _ = Dispatcher.BeginInvoke(new Action(() => HandleLocalIpcNotifyEvent(evt)));
    }

    private void HandleLocalIpcNotifyEvent(LocalIpcNotifyEvent evt)
    {
        if (string.Equals(evt.Verb, LocalGuiNotifyProtocol.VerbLicenseState, StringComparison.OrdinalIgnoreCase))
        {
            if (evt.Epoch.HasValue)
                _lastSeenLicenseEpoch = evt.Epoch.Value;
            _ = ExecuteIpcAsync("license_status", null, allowDuringBusy: true, silent: true);
            return;
        }

        if (!string.Equals(evt.Verb, LocalGuiNotifyProtocol.VerbManagerEvent, StringComparison.OrdinalIgnoreCase))
            return;

        _ = RefreshActivityStateAsync();

        var reloadPlans = string.Equals(evt.Source, LocalGuiNotifyProtocol.SourceIpcQuery, StringComparison.OrdinalIgnoreCase)
            ? NotifyEventShouldReloadPlansForIpcVerb(evt.Detail)
            : NotifyEventShouldReloadPlansForRemoteCliOp(evt.Detail);
        if (reloadPlans)
        {
            _ = LoadDestinationsAsync();
            _ = ListPlansAsync();
        }
    }

    private static bool NotifyEventShouldReloadPlansForIpcVerb(string verb)
    {
        if (string.IsNullOrWhiteSpace(verb)) return false;
        var d = verb.Trim().ToLowerInvariant().Replace('_', '-');
        return d is "plan-add" or "plan-update" or "plan-delete"
            or "add-destination" or "delete-destination" or "set-destination-credentials"
            or "set-backup-path" or "set-backup-credentials"
            or "scheduler-catchup-set"
            or "report-email-set" or "report-email-clear" or "report-email-test"
            or "set-repo-encrypt-password" or "delete-repo-encrypt-password"
            or "update-plan";
    }

    private static bool NotifyEventShouldReloadPlansForRemoteCliOp(string op)
    {
        if (string.IsNullOrWhiteSpace(op)) return false;
        var d = op.Trim().ToLowerInvariant().Replace('_', '-');
        var blocked = LocalGuiNotifyProtocol.DetailPolicyBlocked.Replace('_', '-');
        if (d == blocked || string.Equals(d, LocalGuiNotifyProtocol.DetailUnknown, StringComparison.OrdinalIgnoreCase))
            return false;
        return d.Contains("plan-", StringComparison.Ordinal)
            || d.Contains("destination", StringComparison.Ordinal)
            || d.Contains("set-server", StringComparison.Ordinal)
            || d.Contains("unset-server", StringComparison.Ordinal)
            || d.Contains("report-email", StringComparison.Ordinal)
            || d.Contains("scheduler-catchup", StringComparison.Ordinal)
            || d.Contains("encrypt", StringComparison.Ordinal)
            || d.Contains("backup-path", StringComparison.Ordinal)
            || d == "update-plan";
    }
#endif
}
