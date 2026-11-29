namespace bsafe_ui;

/// <summary>
/// Constants for the Local GUI Notify pipe. Must stay aligned with
/// <c>bsafe_service_common/BSAFE_LocalGuiNotify.md</c> and <c>local_gui_notify_protocol.h</c>.
/// </summary>
public static class LocalGuiNotifyProtocol
{
    public const int Version = 1;

    public const string PipeName = "BSAFE.LocalNotify";

    public const string VerbLicenseState = "license_state";
    public const string VerbManagerEvent = "manager_event";

    public const string FieldVerb = "verb";
    public const string FieldEpoch = "epoch";
    public const string FieldSource = "source";
    public const string FieldDetail = "detail";
    public const string FieldStatus = "status";

    public const string SourceIpcQuery = "ipc_query";
    public const string SourceRemoteCli = "remote_cli";

    public const string StatusCompleted = "completed";
    public const string StatusFailed = "failed";
    public const string StatusCancelled = "cancelled";
    public const string StatusDenied = "denied";

    public const string DetailPolicyBlocked = "policy_blocked";
    public const string DetailUnknown = "unknown";
    public const string DetailInvalidVerb = "invalid_verb";
}
