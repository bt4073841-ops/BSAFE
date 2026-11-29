namespace bsafe_ui.Flows;

/// <summary>
/// Canonical 1-based step index for the backup wizard breadcrumb: Start, Where, What, When, Plans.
/// Kept pure so transitions stay consistent between UI chrome and any automated checks.
/// </summary>
public static class BackupWizardNavigation
{
    public const int StepStart = 1;
    public const int StepWhere = 2;
    public const int StepWhat = 3;
    public const int StepWhen = 4;
    public const int StepPlans = 5;

    /// <summary>Maps coordinator view + plan sub-step to breadcrumb step (1..5).</summary>
    public static int GetLogicalStepNumber(string view, int planSubStep)
    {
        if (string.Equals(view, "intro", StringComparison.OrdinalIgnoreCase))
            return StepStart;
        if (string.Equals(view, "destination", StringComparison.OrdinalIgnoreCase))
            return StepWhere;
        if (string.Equals(view, "plan", StringComparison.OrdinalIgnoreCase))
            return planSubStep <= 0 ? StepWhat : StepWhen;
        if (string.Equals(view, "list", StringComparison.OrdinalIgnoreCase))
            return StepPlans;
        return StepStart;
    }
}
