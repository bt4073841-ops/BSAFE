using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Documents;
using System.Windows.Media;
using bsafe_ui.Flows;
using static bsafe_ui.Flows.BackupWizardNavigation;
using Run = System.Windows.Documents.Run;

namespace bsafe_ui;

public partial class MainWindow
{
    private IRecoverFlow _recoverFlow = null!;
    private IBackupFlow _backupFlow = null!;

    private sealed class RecoverWizardCoordinator : IRecoverFlow
    {
        private readonly MainWindow w;
        private readonly IRecoverWizardOperations _ops;
        private int _step = 1;

        public RecoverWizardCoordinator(MainWindow host, IRecoverWizardOperations ops)
        {
            w = host;
            _ops = ops;
        }

        public int CurrentStep => _step;

        public void ShowStep(int step)
        {
            _step = step;
            if (w._recoverStep3 != null) w._recoverStep3.Visibility = step == 1 ? Visibility.Visible : Visibility.Collapsed;
            if (w._recoverStep1 != null) w._recoverStep1.Visibility = step == 2 ? Visibility.Visible : Visibility.Collapsed;
            if (w._recoverStep1b != null) w._recoverStep1b.Visibility = step == 3 ? Visibility.Visible : Visibility.Collapsed;
            if (w._recoverStep2 != null) w._recoverStep2.Visibility = step == 4 ? Visibility.Visible : Visibility.Collapsed;
            if (w._recoverStep3a != null) w._recoverStep3a.Visibility = step == 5 ? Visibility.Visible : Visibility.Collapsed;
            if (w._recoverStep3b != null) w._recoverStep3b.Visibility = step == 6 ? Visibility.Visible : Visibility.Collapsed;
            if (w._recoverStep6 != null) w._recoverStep6.Visibility = step == 7 ? Visibility.Visible : Visibility.Collapsed;

            if (step == 4)
                _ops.RefreshSnapshotListStep();

            if (step == 5)
                _ops.SyncImageRestoreStepDescription();

            if (step == 6)
                _ops.SyncBareMetalStepDescriptionAndStartDiskList();

            if (step == 7)
                _ops.StartDiskVolumePickerLoad();

            UpdateBreadcrumb(step);
            UpdateFooter();
        }

        public void GoBack()
        {
            switch (_step)
            {
                case 1:
                    return;
                case 2:
                    ShowStep(1);
                    break;
                case 3:
                    ShowStep(2);
                    break;
                case 4:
                    ShowStep(3);
                    break;
                case 5:
                case 6:
                    ShowStep(4);
                    break;
                case 7:
                    _ops.RestoreSnapshotAfterVolumePickerBack();
                    ShowStep(4);
                    break;
            }
        }

        public async Task GoPrimaryAsync()
        {
            switch (_step)
            {
                case 1:
                    return;
                case 2:
                    if (!_ops.HasSelectedRepo())
                    {
                        _ops.NotifySelectRecoverRepo();
                        return;
                    }

                    ShowStep(3);
                    break;
                case 3:
                    if (await _ops.LoadSnapshotsAndSelectPickedManifestAsync() > 0)
                        ShowStep(4);
                    else
                        _ops.NotifyNoRestorePoints();
                    break;
                case 4:
                    _ops.ContinueFromSnapshotPrimary();
                    break;
                case 5:
                    await _ops.RestoreToImageAsync();
                    break;
                case 6:
                    await _ops.BareMetalRestoreAsync();
                    break;
                case 7:
                    _ops.CompleteVolumePick();
                    break;
            }
        }

        public void RefreshChrome()
        {
            UpdateBreadcrumb(_step);
            UpdateFooter();
        }

        private void UpdateFooter()
        {
            if (w._recoverWizardBackBtn == null || w._recoverWizardNextBtn == null)
                return;

            var s = _step;
            w._recoverWizardBackBtn.IsEnabled = s > 1;
            w._recoverWizardNextBtn.Visibility = Visibility.Visible;

            switch (s)
            {
                case 1:
                    w._recoverWizardNextBtn.Visibility = Visibility.Visible;
                    w._recoverWizardNextBtn.IsEnabled = false;
                    w._recoverWizardNextBtn.Content = "Next \u203A";
                    break;
                case 2:
                    w._recoverWizardNextBtn.Content = "Next \u203A";
                    w._recoverWizardNextBtn.IsEnabled = !string.IsNullOrWhiteSpace(w._recoverSelectedRepo);
                    break;
                case 3:
                    w._recoverWizardNextBtn.Content = "Next \u203A";
                    w._recoverWizardNextBtn.IsEnabled = !string.IsNullOrWhiteSpace(w._recoverSelectedRepo);
                    break;
                case 4:
                    w._recoverWizardNextBtn.IsEnabled = w._recoverSelectedSnapshot != null;
                    w._recoverWizardNextBtn.Content = GetSnapshotPrimaryLabel();
                    break;
                case 5:
                    w._recoverWizardNextBtn.Content = "Restore";
                    w._recoverWizardNextBtn.IsEnabled = !string.IsNullOrWhiteSpace(w._recoverImgOutPath.Text?.Trim());
                    break;
                case 6:
                    w._recoverWizardNextBtn.Content = "Restore to Disk";
                    w._recoverWizardNextBtn.IsEnabled = w._recoverBmSelectedDisk >= 0;
                    break;
                case 7:
                    w._recoverWizardNextBtn.Content = "Continue \u203A";
                    w._recoverWizardNextBtn.IsEnabled = w._recoverDiskVolList?.SelectedItem != null;
                    break;
                default:
                    w._recoverWizardNextBtn.Visibility = Visibility.Collapsed;
                    break;
            }
        }

        private string GetSnapshotPrimaryLabel()
        {
            if (w._recoverSelectedSnapshot == null)
                return "Next \u203A";
            var isDisk = w._recoverSelectedSnapshot.IsDisk;
            return w._recoverChosenAction switch
            {
                RecoverActionBrowse => isDisk ? "Select Volume to Open" : "Open Browser",
                RecoverActionImage => isDisk ? "Continue to Full Disk Restore Options" : "Continue to Restore Options",
                RecoverActionBareMetal => isDisk ? "Continue to Full Disk Restore Options" : "Continue to Restore Options",
                _ => "Next \u203A"
            };
        }

        private void UpdateBreadcrumb(int step)
        {
            if (w._recoverBreadcrumb == null) return;
            w._recoverBreadcrumb.Inlines.Clear();

            var activeColor = System.Windows.Media.Color.FromArgb(255, 240, 244, 248);
            var currentColor = System.Windows.Media.Color.FromArgb(255, 59, 130, 246);
            var dimColor = System.Windows.Media.Color.FromArgb(150, 145, 155, 185);
            var sepColor = System.Windows.Media.Color.FromArgb(115, 130, 140, 170);
            var hoverColor = System.Windows.Media.Color.FromArgb(255, 100, 170, 255);

            void AddPart(string text, bool visited, bool current, int targetStep)
            {
                var fg = current ? currentColor : (visited ? activeColor : dimColor);
                var run = new Run
                {
                    Text = text,
                    Foreground = new SolidColorBrush(fg),
                    FontWeight = current ? FontWeights.SemiBold : FontWeights.Normal
                };

                if (visited && !current)
                {
                    run.Cursor = System.Windows.Input.Cursors.Hand;
                    run.TextDecorations = null;
                    var normalBrush = new SolidColorBrush(fg);
                    var hoverBrush = new SolidColorBrush(hoverColor);
                    run.MouseEnter += (_, _) => run.Foreground = hoverBrush;
                    run.MouseLeave += (_, _) => run.Foreground = normalBrush;
                    run.MouseLeftButtonDown += (_, _) => ShowStep(targetStep);
                }

                w._recoverBreadcrumb.Inlines.Add(run);
            }

            void Sep() => w._recoverBreadcrumb.Inlines.Add(new Run
            {
                Text = "  \u203A  ",
                Foreground = new SolidColorBrush(sepColor)
            });

            AddPart("Action", step >= 1, step == 1, 1);
            Sep();
            AddPart("Open backup", step >= 2, step == 2, 2);
            Sep();
            AddPart("Review", step >= 3, step == 3, 3);
            Sep();
            AddPart("Snapshot", step >= 4, step == 4, 4);
            if (step == 7)
            {
                Sep();
                AddPart("Select Volume", true, true, 7);
            }
            else if (step >= 5)
            {
                Sep();
                if (step == 6)
                    AddPart("Bare Metal", true, true, 6);
                else
                    AddPart("Image Restore", true, step == 5, 5);
            }
        }
    }

    private sealed class BackupWizardCoordinator : IBackupFlow
    {
        private readonly MainWindow w;
        private readonly IBackupWizardOperations _ops;
        private string _view = "intro";
        private int _planSubStep;

        public BackupWizardCoordinator(MainWindow host, IBackupWizardOperations ops)
        {
            w = host;
            _ops = ops;
        }

        public string CurrentView => _view;

        public int PlanWizardSubStep => _planSubStep;

        public void SetPlanWizardSubStep(int subStep) => _planSubStep = subStep;

        public void EnterHome()
        {
            _view = "intro";
            _planSubStep = 0;
            if (w._backupLandingView != null) w._backupLandingView.Visibility = Visibility.Visible;
            if (w._planListView != null) w._planListView.Visibility = Visibility.Collapsed;
            if (w._planFormView != null) w._planFormView.Visibility = Visibility.Collapsed;
            if (w._destinationsView != null) w._destinationsView.Visibility = Visibility.Collapsed;
            UpdatePlanPagesVisibility();
            UpdateBreadcrumb();
            UpdateFooter();
            w.ShowFeedback(null, false);
        }

        public void EnterListView()
        {
            _ops.RenderPlanListForWizard();
            _planSubStep = 0;
            if (w._backupLandingView != null) w._backupLandingView.Visibility = Visibility.Collapsed;
            if (w._planListView != null) w._planListView.Visibility = Visibility.Visible;
            if (w._planFormView != null) w._planFormView.Visibility = Visibility.Collapsed;
            if (w._destinationsView != null) w._destinationsView.Visibility = Visibility.Collapsed;
            _view = "list";
            UpdatePlanPagesVisibility();
            UpdateBreadcrumb();
            UpdateFooter();
            w.ShowFeedback(null, false);
        }

        public void EnterPlanForm() => FocusPlanStep(0);

        public void EnterDestinationView()
        {
            _planSubStep = 0;
            if (w._backupLandingView != null) w._backupLandingView.Visibility = Visibility.Collapsed;
            if (w._planListView != null) w._planListView.Visibility = Visibility.Collapsed;
            if (w._planFormView != null) w._planFormView.Visibility = Visibility.Collapsed;
            if (w._destinationsView != null) w._destinationsView.Visibility = Visibility.Visible;
            _view = "destination";
            UpdatePlanPagesVisibility();
            UpdateBreadcrumb();
            UpdateFooter();
            w.ShowFeedback(null, false);
            _ = w.LoadDestinationsAsync();
        }

        private void FocusPlanStep(int subStep)
        {
            _planSubStep = subStep;
            if (w._backupLandingView != null) w._backupLandingView.Visibility = Visibility.Collapsed;
            if (w._planListView != null) w._planListView.Visibility = Visibility.Collapsed;
            if (w._planFormView != null) w._planFormView.Visibility = Visibility.Visible;
            if (w._destinationsView != null) w._destinationsView.Visibility = Visibility.Collapsed;
            _view = "plan";
            UpdatePlanPagesVisibility();
            w.RefreshPlanFormHeaderTexts();
            UpdateBreadcrumb();
            UpdateFooter();
            w.ShowFeedback(null, false);
        }

        public void UpdatePlanPagesVisibility()
        {
            if (w._planFormPage0 == null || w._planFormPage1 == null) return;
            var onPlan = string.Equals(_view, "plan", StringComparison.OrdinalIgnoreCase);
            w._planFormPage0.Visibility = onPlan && _planSubStep == 0 ? Visibility.Visible : Visibility.Collapsed;
            w._planFormPage1.Visibility = onPlan && _planSubStep == 1 ? Visibility.Visible : Visibility.Collapsed;
            w.RefreshPlanFormHeaderTexts();
        }

        public void GoBack()
        {
            if (_view == "intro")
                return;
            if (string.Equals(_view, "plan", StringComparison.OrdinalIgnoreCase) && _planSubStep > 0)
            {
                _planSubStep--;
                UpdatePlanPagesVisibility();
                UpdateFooter();
                return;
            }

            if (string.Equals(_view, "plan", StringComparison.OrdinalIgnoreCase) && _planSubStep == 0)
            {
                EnterDestinationView();
                return;
            }

            if (_view == "destination")
            {
                EnterHome();
                return;
            }

            if (_view == "list")
            {
                EnterHome();
                return;
            }
        }

        public async Task GoPrimaryAsync()
        {
            switch (_view)
            {
                case "intro":
                    EnterDestinationView();
                    break;
                case "list":
                    await _ops.RefreshPlansAsync();
                    break;
                case "plan":
                    if (_planSubStep == 0)
                    {
                        if (!_ops.CanAdvanceFromPlanBasics())
                            return;
                        _planSubStep = 1;
                        UpdatePlanPagesVisibility();
                        UpdateFooter();
                    }
                    else
                    {
                        await _ops.SavePlanAsync();
                    }

                    break;
                case "destination":
                    if (await _ops.AdvanceFromDestinationWizardAsync())
                        EnterPlanForm();
                    break;
            }
        }

        public void RefreshChrome()
        {
            UpdateBreadcrumb();
            UpdateFooter();
        }

        private int GetBackupWizardStep() => GetLogicalStepNumber(_view, _planSubStep);

        private void UpdateBreadcrumb()
        {
            if (w._backupBreadcrumb == null) return;
            w._backupBreadcrumb.Inlines.Clear();

            var activeColor = System.Windows.Media.Color.FromArgb(255, 240, 244, 248);
            var currentColor = System.Windows.Media.Color.FromArgb(255, 59, 130, 246);
            var dimColor = System.Windows.Media.Color.FromArgb(150, 145, 155, 185);
            var sepColor = System.Windows.Media.Color.FromArgb(115, 130, 140, 170);
            var hoverColor = System.Windows.Media.Color.FromArgb(255, 100, 170, 255);

            void AddPart(string text, bool visited, bool current, Action? onClick = null)
            {
                var fg = current ? currentColor : (visited ? activeColor : dimColor);
                var run = new Run
                {
                    Text = text,
                    Foreground = new SolidColorBrush(fg),
                    FontWeight = current ? FontWeights.SemiBold : FontWeights.Normal
                };

                if (visited && !current && onClick != null)
                {
                    run.Cursor = System.Windows.Input.Cursors.Hand;
                    var normalBrush = new SolidColorBrush(fg);
                    var hoverBrush = new SolidColorBrush(hoverColor);
                    run.MouseEnter += (_, _) => run.Foreground = hoverBrush;
                    run.MouseLeave += (_, _) => run.Foreground = normalBrush;
                    run.MouseLeftButtonDown += (_, _) => onClick();
                }

                w._backupBreadcrumb.Inlines.Add(run);
            }

            void Sep() => w._backupBreadcrumb.Inlines.Add(new Run
            {
                Text = "  \u203A  ",
                Foreground = new SolidColorBrush(sepColor)
            });

            var s = GetBackupWizardStep();

            AddPart("Start", s >= StepStart, s == StepStart, s > StepStart ? EnterHome : null);
            Sep();
            AddPart("Where", s >= StepWhere, s == StepWhere, s > StepWhere ? EnterDestinationView : null);
            Sep();
            AddPart("What", s >= StepWhat, s == StepWhat, s == StepWhen ? () => FocusPlanStep(0) : null);
            Sep();
            AddPart("When", s >= StepWhen, s == StepWhen, null);
            Sep();
            AddPart("Plans", s >= StepPlans, s == StepPlans, null);
        }

        private void UpdateFooter()
        {
            if (w._backupWizardBackBtn == null || w._backupWizardNextBtn == null)
                return;

            var v = _view;
            w._backupWizardBackBtn.IsEnabled = v != "intro";

            switch (v)
            {
                case "intro":
                    w._backupWizardNextBtn.Content = "Next \u203A";
                    w._backupWizardNextBtn.IsEnabled = true;
                    break;
                case "list":
                    w._backupWizardNextBtn.Content = "Refresh";
                    w._backupWizardNextBtn.IsEnabled = true;
                    break;
                case "plan":
                    if (_planSubStep == 0)
                    {
                        w._backupWizardNextBtn.Content = "Next \u203A";
                        w._backupWizardNextBtn.IsEnabled = _ops.CanAdvanceFromPlanBasics();
                    }
                    else
                    {
                        w._backupWizardNextBtn.Content = "Save plan";
                        w._backupWizardNextBtn.IsEnabled = _ops.CanSavePlanForm();
                    }

                    break;
                case "destination":
                    w._backupWizardNextBtn.Content = "Next \u203A";
                    w._backupWizardNextBtn.IsEnabled = _ops.CanAdvanceFromDestinationWizard();
                    break;
                default:
                    w._backupWizardNextBtn.Content = "Next \u203A";
                    w._backupWizardNextBtn.IsEnabled = false;
                    break;
            }
        }
    }
}
