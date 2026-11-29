using System.Linq;
using System.Windows;
using ListBox = System.Windows.Controls.ListBox;
using WpfColor = System.Windows.Media.Color;
using WpfBrush = System.Windows.Media.SolidColorBrush;

namespace bsafe_ui;

internal static class EventHistoryDialog
{
    public static void Show(Window owner, string title, IReadOnlyList<BsafeEvent> events)
    {
        var w = new Window
        {
            Title = title,
            Width = 560,
            Height = 440,
            WindowStartupLocation = WindowStartupLocation.CenterOwner,
            Background = new WpfBrush(WpfColor.FromRgb(16, 18, 36)),
            Foreground = new WpfBrush(WpfColor.FromRgb(220, 225, 240)),
            Owner = owner,
            ShowInTaskbar = false
        };
        var lb = new ListBox
        {
            Margin = new Thickness(14),
            FontSize = 12,
            Background = new WpfBrush(WpfColor.FromRgb(24, 28, 48)),
            BorderBrush = new WpfBrush(WpfColor.FromArgb(80, 90, 110, 160)),
            Foreground = new WpfBrush(WpfColor.FromRgb(220, 225, 240))
        };
        foreach (var e in events.OrderByDescending(x => x.Time))
        {
            var line = FormatLine(e);
            lb.Items.Add(line);
        }
        if (lb.Items.Count == 0)
            lb.Items.Add("No entries in the saved log yet.");
        w.Content = lb;
        w.ShowDialog();
    }

    private static string FormatLine(BsafeEvent e)
    {
        var when = e.Time == DateTime.MinValue ? "?" : e.Time.ToString("g");
        var tail = string.IsNullOrWhiteSpace(e.Detail) ? "" : " — " + e.Detail;
        var ctx = "";
        if (!string.IsNullOrWhiteSpace(e.PlanName)) ctx += " | plan: " + e.PlanName;
        if (!string.IsNullOrWhiteSpace(e.RepoPath)) ctx += " | repo: " + e.RepoPath;
        if (!string.IsNullOrWhiteSpace(e.OutputExcerpt)) ctx += " | log: " + e.OutputExcerpt.Replace("\r\n", " ", StringComparison.Ordinal).Replace('\n', ' ');
        var hint = string.IsNullOrWhiteSpace(e.Suggestion) ? "" : " => " + e.Suggestion;
        return $"[{when}] {e.Title}{ctx}{tail}{hint}";
    }
}
