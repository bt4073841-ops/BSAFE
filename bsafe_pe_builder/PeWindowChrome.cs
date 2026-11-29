using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Interop;

namespace Bsafe.PeBuilder;

/// <summary>Dark non-client area and Win11 polish so the shell does not flash default light chrome.</summary>
internal static class PeWindowChrome
{
    private const int DwmwaUseImmersiveDarkMode = 20;
    private const int DwmwaBorderColor = 34;
    private const int DwmwaCaptionColor = 35;
    private const int DwmwaTextColor = 36;
    private const int DwmwaWindowCornerPreference = 33;

    /// <summary>COLORREF 0x00bbggrr for PeBg #101224 (RGB 16,18,36).</summary>
    private const int CaptionFillColorRef = unchecked((int)0x00241210);

    private const int CaptionTextColorRef = unchecked((int)0x00F8ECE8);
    private const int DwmwcpRound = 2;

    [DllImport("dwmapi.dll")]
    private static extern int DwmSetWindowAttribute(IntPtr hwnd, int attr, ref int value, int size);

    /// <summary>Applies dark caption, border, optional rounded corners, and caption text. Safe to call more than once.</summary>
    internal static void TryApplyDarkFrame(Window window)
    {
        try
        {
            var hwnd = new WindowInteropHelper(window).EnsureHandle();
            var build = Environment.OSVersion.Version.Build;
            if (build < 17763)
                return;

            var useDark = 1;
            _ = DwmSetWindowAttribute(hwnd, DwmwaUseImmersiveDarkMode, ref useDark, sizeof(int));
            var chrome = CaptionFillColorRef;
            _ = DwmSetWindowAttribute(hwnd, DwmwaCaptionColor, ref chrome, sizeof(int));
            if (build >= 22000)
            {
                _ = DwmSetWindowAttribute(hwnd, DwmwaBorderColor, ref chrome, sizeof(int));
                var round = DwmwcpRound;
                _ = DwmSetWindowAttribute(hwnd, DwmwaWindowCornerPreference, ref round, sizeof(int));
            }

            if (build >= 22621)
            {
                var text = CaptionTextColorRef;
                _ = DwmSetWindowAttribute(hwnd, DwmwaTextColor, ref text, sizeof(int));
            }
        }
        catch
        {
            /* policy or older shell */
        }
    }
}
