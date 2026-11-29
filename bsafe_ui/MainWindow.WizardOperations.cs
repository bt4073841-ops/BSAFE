using System.Threading.Tasks;
using bsafe_ui.Flows;

namespace bsafe_ui;

public partial class MainWindow
{
    private sealed class RecoverWizardOperations : IRecoverWizardOperations
    {
        private readonly MainWindow w;

        public RecoverWizardOperations(MainWindow host) => w = host;

        public void RefreshSnapshotListStep()
        {
            w.UpdateRecoverStep2Description();
            w.UpdateRecoverSnapshotActionButtons();
        }

        public void SyncImageRestoreStepDescription()
        {
            if (w._recoverStep3aDesc != null && w._recoverSelectedSnapshot != null)
                w._recoverStep3aDesc.Text = MainWindow.FormatSnapshotDescLine(w._recoverSelectedSnapshot);
        }

        public void SyncBareMetalStepDescriptionAndStartDiskList()
        {
            if (w._recoverStep3bDesc != null && w._recoverSelectedSnapshot != null)
                w._recoverStep3bDesc.Text = MainWindow.FormatSnapshotDescLine(w._recoverSelectedSnapshot);
            _ = w.RefreshBareMetalDiskListAsync();
        }

        public void StartDiskVolumePickerLoad() => _ = w.LoadDiskVolumesAsync();

        public void RestoreSnapshotAfterVolumePickerBack() =>
            w._recoverSelectedSnapshot = w._recoverOriginalDiskSnapshot;

        public bool HasSelectedRepo() => !string.IsNullOrWhiteSpace(w._recoverSelectedRepo);

        public void NotifySelectRecoverRepo() =>
            w.ShowFeedbackOnDispatcher("Browse to bsafe.bst or a .bsm/.bdm snapshot file.", true);

        public async Task<int> LoadSnapshotsAndSelectPickedManifestAsync()
        {
            await w.ListSnapshotsForRecoverAsync();
            w.SelectRecoverSnapshotByPickedManifestHint();
            return w._recoverSnapshots.Count;
        }

        public void NotifyNoRestorePoints() =>
            w.ShowFeedbackOnDispatcher("No restore points found in this backup.", true);

        public void ContinueFromSnapshotPrimary() => w.ContinueRecoverWithSelectedSnapshot();

        public Task RestoreToImageAsync() => w.RestoreToImageFromRecoverAsync();

        public Task BareMetalRestoreAsync() => w.BareMetalRestoreAsync();

        public void CompleteVolumePick() => w.RecoverWizardCompleteVolumePick();
    }

    private sealed class BackupWizardOperations : IBackupWizardOperations
    {
        private readonly MainWindow w;

        public BackupWizardOperations(MainWindow host) => w = host;

        public void RenderPlanListForWizard() => w.RenderPlanList();

        public Task RefreshPlansAsync() => w.ListPlansAsync();

        public Task SavePlanAsync() => w.SavePlanAsync();

        public Task<bool> AdvanceFromDestinationWizardAsync() => w.TryAdvanceFromDestinationWizardAsync();

        public bool CanAdvanceFromDestinationWizard() => w.CanAdvanceFromDestinationWizard();

        public bool CanAdvanceFromPlanBasics() => w.CanBackupPlanWizardPage0();

        public bool CanSavePlanForm() => w.CanBackupPlanWizardProceed();
    }
}
