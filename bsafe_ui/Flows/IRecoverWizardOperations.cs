using System.Threading.Tasks;

namespace bsafe_ui.Flows;

public interface IRecoverWizardOperations
{
    void RefreshSnapshotListStep();

    void SyncImageRestoreStepDescription();

    void SyncBareMetalStepDescriptionAndStartDiskList();

    void StartDiskVolumePickerLoad();

    void RestoreSnapshotAfterVolumePickerBack();

    bool HasSelectedRepo();

    void NotifySelectRecoverRepo();

    Task<int> LoadSnapshotsAndSelectPickedManifestAsync();

    void NotifyNoRestorePoints();

    void ContinueFromSnapshotPrimary();

    Task RestoreToImageAsync();

    Task BareMetalRestoreAsync();

    void CompleteVolumePick();
}
