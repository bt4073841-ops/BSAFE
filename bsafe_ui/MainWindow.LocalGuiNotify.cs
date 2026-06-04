using System;
using System.Windows;
using System.Windows.Threading;

namespace bsafe_ui;

public partial class MainWindow
{
    // BENDOC Task 6: the IPC notify listener was historically
    // compiled out of the recovery-media build entirely. The
    // listener helpers (LocalIpcNotifyClient, LocalGuiNotifyProtocol,
    // LocalIpcNotifyEvent) are unconditional, so the file no longer
    // needs the outer #if; we use the runtime mode seam instead so a
    // single set of .cs files is identical across both builds. The
    // recovery host MUST NOT bring up the listener because the
    // bsafe_service named pipe is not present in WinPE.
    private void StartIpcNotifyListener()
    {
        if (BsafeUiMode.IsRecoveryMedia) return;
        _ipcNotifyCts?.Cancel();
        _ipcNotifyCts?.Dispose();
        _ipcNotifyCts = new CancellationTokenSource();
        LocalIpcNotifyClient.RunAsync(OnLocalIpcNotifyEvent, _ipcNotifyCts.Token)
            .FireAndForget("local IPC notify listener loop");
    }

    private void OnLocalIpcNotifyEvent(LocalIpcNotifyEvent evt)
    {
        // Dispatcher.BeginInvoke returns a DispatcherOperation, not a
        // Task; the synchronous "schedule then return" is the contract
        // we want (we are called from the notify reader thread and
        // must not block it). The discard makes the lack of result
        // intentional - if marshalling itself fails the WPF dispatcher
        // surfaces it via DispatcherUnhandledException.
        _ = Dispatcher.BeginInvoke(new Action(() => HandleLocalIpcNotifyEvent(evt)));
    }

    private void HandleLocalIpcNotifyEvent(LocalIpcNotifyEvent evt)
    {
        if (string.Equals(evt.Verb, LocalGuiNotifyProtocol.VerbLicenseState, StringComparison.OrdinalIgnoreCase))
        {
            if (evt.Epoch.HasValue)
                _lastSeenLicenseEpoch = evt.Epoch.Value;
            ExecuteIpcAsync("license_status", null, allowDuringBusy: true, silent: true)
                .FireAndForget("notify: license_state -> refresh license_status");
            return;
        }

        if (!string.Equals(evt.Verb, LocalGuiNotifyProtocol.VerbManagerEvent, StringComparison.OrdinalIgnoreCase))
            return;

        RefreshActivityStateAsync()
            .FireAndForget("notify: manager_event -> refresh activity state");
        RefreshManagerStatusAsync()
            .FireAndForget("notify: manager_event -> refresh manager status");

        var reloadPlans = string.Equals(evt.Source, LocalGuiNotifyProtocol.SourceIpcQuery, StringComparison.OrdinalIgnoreCase)
            ? NotifyEventShouldReloadPlansForIpcVerb(evt.Detail)
            : NotifyEventShouldReloadPlansForRemoteCliOp(evt.Detail);
        if (reloadPlans)
        {
            LoadDestinationsAsync()
                .FireAndForget("notify: manager_event -> reload destinations");
            ListPlansAsync()
                .FireAndForget("notify: manager_event -> reload plans");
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
}
