using System.Windows;
using System.Windows.Input;
using System.Windows.Media;

namespace Bsafe.PeBuilder;

public partial class PeMessageBox
{
    public MessageBoxResult Result { get; private set; } = MessageBoxResult.None;

    public PeMessageBox(string message, string caption, MessageBoxButton button, MessageBoxImage image,
        MessageBoxResult defaultResult)
    {
        InitializeComponent();
        Title = caption;
        BodyText.Text = message;
        ApplyAccent(image);
        ApplyButtons(button, defaultResult);
        PreviewKeyDown += OnPreviewKeyDown;
    }

    protected override void OnSourceInitialized(EventArgs e)
    {
        base.OnSourceInitialized(e);
        PeWindowChrome.TryApplyDarkFrame(this);
    }

    private void ApplyAccent(MessageBoxImage image)
    {
        switch (image)
        {
            case MessageBoxImage.None:
                AccentBar.Visibility = Visibility.Collapsed;
                break;
            case MessageBoxImage.Question:
            case MessageBoxImage.Information:
                AccentBar.Background = new SolidColorBrush(Color.FromRgb(59, 130, 246));
                AccentBar.Visibility = Visibility.Visible;
                break;
            case MessageBoxImage.Warning:
                // No accent strip: amber reads as a loud “stripe” on short confirmations; body text carries severity.
                AccentBar.Visibility = Visibility.Collapsed;
                break;
            case MessageBoxImage.Error:
                AccentBar.Background = new SolidColorBrush(Color.FromRgb(248, 113, 113));
                AccentBar.Visibility = Visibility.Visible;
                break;
            default:
                AccentBar.Visibility = Visibility.Collapsed;
                break;
        }
    }

    private void ApplyButtons(MessageBoxButton button, MessageBoxResult defaultResult)
    {
        BtnOk.Visibility = Visibility.Collapsed;
        BtnYes.Visibility = Visibility.Collapsed;
        BtnNo.Visibility = Visibility.Collapsed;
        BtnCancel.Visibility = Visibility.Collapsed;
        BtnOk.IsDefault = false;
        BtnYes.IsDefault = false;
        BtnNo.IsDefault = false;
        BtnCancel.IsDefault = false;
        BtnOk.IsCancel = false;
        BtnYes.IsCancel = false;
        BtnNo.IsCancel = false;
        BtnCancel.IsCancel = false;

        switch (button)
        {
            case MessageBoxButton.OK:
                BtnOk.Visibility = Visibility.Visible;
                BtnOk.IsDefault = defaultResult is MessageBoxResult.None or MessageBoxResult.OK;
                break;
            case MessageBoxButton.OKCancel:
                BtnOk.Visibility = Visibility.Visible;
                BtnCancel.Visibility = Visibility.Visible;
                BtnOk.IsDefault = defaultResult is MessageBoxResult.None or MessageBoxResult.OK;
                BtnCancel.IsDefault = defaultResult == MessageBoxResult.Cancel;
                BtnCancel.IsCancel = true;
                break;
            case MessageBoxButton.YesNo:
                BtnYes.Visibility = Visibility.Visible;
                BtnNo.Visibility = Visibility.Visible;
                BtnYes.IsDefault = defaultResult is MessageBoxResult.None or MessageBoxResult.Yes;
                BtnNo.IsDefault = defaultResult == MessageBoxResult.No;
                BtnNo.IsCancel = true;
                break;
            case MessageBoxButton.YesNoCancel:
                BtnYes.Visibility = Visibility.Visible;
                BtnNo.Visibility = Visibility.Visible;
                BtnCancel.Visibility = Visibility.Visible;
                BtnYes.IsDefault = defaultResult is MessageBoxResult.None or MessageBoxResult.Yes;
                BtnNo.IsDefault = defaultResult == MessageBoxResult.No;
                BtnCancel.IsDefault = defaultResult == MessageBoxResult.Cancel;
                BtnCancel.IsCancel = true;
                break;
        }

        Loaded += (_, _) =>
        {
            var focus = button switch
            {
                MessageBoxButton.OK => BtnOk,
                MessageBoxButton.OKCancel => defaultResult == MessageBoxResult.Cancel ? BtnCancel : BtnOk,
                MessageBoxButton.YesNo => defaultResult == MessageBoxResult.No ? BtnNo : BtnYes,
                MessageBoxButton.YesNoCancel => defaultResult switch
                {
                    MessageBoxResult.No => BtnNo,
                    MessageBoxResult.Cancel => BtnCancel,
                    _ => BtnYes
                },
                _ => BtnOk
            };
            if (focus.Visibility == Visibility.Visible)
                focus.Focus();
        };
    }

    private void OnPreviewKeyDown(object sender, KeyEventArgs e)
    {
        if (e.Key != Key.Escape)
            return;
        if (BtnCancel.Visibility == Visibility.Visible)
        {
            OnCancelClick(sender, new RoutedEventArgs());
            e.Handled = true;
            return;
        }

        if (BtnNo.Visibility == Visibility.Visible && BtnNo.IsCancel)
        {
            OnNoClick(sender, new RoutedEventArgs());
            e.Handled = true;
            return;
        }

        if (BtnOk.Visibility == Visibility.Visible && BtnYes.Visibility != Visibility.Visible)
        {
            OnOkClick(sender, new RoutedEventArgs());
            e.Handled = true;
        }
    }

    private void OnOkClick(object sender, RoutedEventArgs e)
    {
        Result = MessageBoxResult.OK;
        DialogResult = true;
    }

    private void OnYesClick(object sender, RoutedEventArgs e)
    {
        Result = MessageBoxResult.Yes;
        DialogResult = true;
    }

    private void OnNoClick(object sender, RoutedEventArgs e)
    {
        Result = MessageBoxResult.No;
        DialogResult = true;
    }

    private void OnCancelClick(object sender, RoutedEventArgs e)
    {
        Result = MessageBoxResult.Cancel;
        DialogResult = true;
    }

    /// <summary>Themed dialog matching BSAFE PE Builder colors (replaces system MessageBox).</summary>
    public static MessageBoxResult Show(Window? owner, string messageBoxText, string caption = "BSAFE PE Builder",
        MessageBoxButton button = MessageBoxButton.OK, MessageBoxImage icon = MessageBoxImage.None,
        MessageBoxResult defaultResult = MessageBoxResult.None)
    {
        var w = new PeMessageBox(messageBoxText, caption, button, icon, defaultResult);
        if (owner != null)
        {
            w.Owner = owner;
            w.WindowStartupLocation = WindowStartupLocation.CenterOwner;
        }
        else
            w.WindowStartupLocation = WindowStartupLocation.CenterScreen;

        w.ShowDialog();
        return w.Result;
    }
}
