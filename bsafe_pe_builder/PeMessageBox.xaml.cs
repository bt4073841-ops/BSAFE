using System.Windows;
using System.Windows.Input;
using System.Windows.Media;

namespace Bsafe.PeBuilder;

public partial class PeMessageBox
{
    public MessageBoxResult Result { get; private set; } = MessageBoxResult.None;

    /// <summary>Parameterless constructor used only by <see cref="ShowSuccess"/> after <see cref="InitializeComponent"/>.</summary>
    public PeMessageBox()
    {
    }

    public PeMessageBox(string message, string caption, MessageBoxButton button, MessageBoxImage image,
        MessageBoxResult defaultResult)
    {
        InitializeComponent();
        Title = caption;
        HeaderText.Visibility = Visibility.Collapsed;
        BodyText.Text = message;
        ApplyChrome(image, successCelebration: false);
        ApplyButtons(button, defaultResult);
        PreviewKeyDown += OnPreviewKeyDown;
    }

    protected override void OnSourceInitialized(EventArgs e)
    {
        base.OnSourceInitialized(e);
        PeWindowChrome.TryApplyDarkFrame(this);
    }

    private void ApplyChrome(MessageBoxImage image, bool successCelebration)
    {
        GlyphHost.Visibility = Visibility.Collapsed;
        if (successCelebration)
        {
            GlyphHost.Visibility = Visibility.Visible;
            GlyphText.Text = "\uE73E";
            AccentBar.Background = new SolidColorBrush(Color.FromRgb(34, 197, 94));
            AccentBar.Visibility = Visibility.Visible;
            return;
        }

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

    /// <summary>Headline + body + green check treatment for completed builds (clearer than a generic information box).</summary>
    public static MessageBoxResult ShowSuccess(Window? owner, string headline, string detail,
        string caption = "BSAFE PE Builder")
    {
        var w = new PeMessageBox();
        w.InitializeComponent();
        w.Title = caption;
        w.HeaderText.Text = headline;
        w.HeaderText.Visibility = Visibility.Visible;
        w.BodyText.Text = detail;
        w.ApplyChrome(MessageBoxImage.None, successCelebration: true);
        w.ApplyButtons(MessageBoxButton.OK, MessageBoxResult.OK);
        w.PreviewKeyDown += w.OnPreviewKeyDown;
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

    /// <summary>Headline plus body (USB erase confirm and similar warnings).</summary>
    public static MessageBoxResult ShowHeadline(Window? owner, string headline, string body, string caption,
        MessageBoxButton button, MessageBoxImage icon, MessageBoxResult defaultResult)
    {
        var w = new PeMessageBox();
        w.InitializeComponent();
        w.Title = caption;
        w.HeaderText.Text = headline;
        w.HeaderText.Visibility = Visibility.Visible;
        if (icon == MessageBoxImage.Warning || icon == MessageBoxImage.Error)
            w.HeaderText.Foreground = new SolidColorBrush(Color.FromRgb(254, 202, 202));
        w.BodyText.Text = body;
        w.ApplyChrome(icon, successCelebration: false);
        w.ApplyButtons(button, defaultResult);
        w.PreviewKeyDown += w.OnPreviewKeyDown;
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
