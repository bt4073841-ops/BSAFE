using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace Bsafe.PeBuilder;

/// <summary>In-window startup overlay (brand background + banner art); no separate system splash screen.</summary>
internal static class PeStartupSplash
{
    /// <summary>
    /// Embedded <c>Resource</c> (SDK WPF) needs <c>pack://application:,,,/Assembly;component/Assets/banner-main.png</c>.
    /// A plain <c>/Assets/...</c> URI does not resolve from <c>.g.resources</c>, so the header fell back to text.
    /// </summary>
    internal static BitmapImage? TryLoadBannerMainBitmap()
    {
        var asm = typeof(PeStartupSplash).Assembly;
        var asmName = asm.GetName().Name ?? "BSAFE.PeBuilder";
        var packUris = new[]
        {
            new Uri($"pack://application:,,,/{asmName};component/Assets/banner-main.png", UriKind.Absolute),
            new Uri("pack://application:,,,/Assets/banner-main.png", UriKind.Absolute),
            new Uri("/Assets/banner-main.png", UriKind.Relative)
        };

        foreach (var uri in packUris)
        {
            try
            {
                var info = Application.GetResourceStream(uri);
                if (info?.Stream is not { } s)
                    continue;
                using (s)
                using (var ms = new MemoryStream())
                {
                    s.CopyTo(ms);
                    ms.Position = 0;
                    var bmp = new BitmapImage();
                    bmp.BeginInit();
                    bmp.CacheOption = BitmapCacheOption.OnLoad;
                    bmp.StreamSource = ms;
                    bmp.EndInit();
                    bmp.Freeze();
                    return bmp;
                }
            }
            catch
            {
                /* try next URI */
            }
        }

        try
        {
            var path = Path.Combine(AppContext.BaseDirectory, "Assets", "banner-main.png");
            if (!File.Exists(path)) return null;
            var bmp = new BitmapImage();
            bmp.BeginInit();
            bmp.CacheOption = BitmapCacheOption.OnLoad;
            bmp.UriSource = new Uri(path, UriKind.Absolute);
            bmp.EndInit();
            bmp.Freeze();
            return bmp;
        }
        catch
        {
            return null;
        }
    }

    internal static Grid CreateBannerSplashPanel()
    {
        var brandBg = new SolidColorBrush(Color.FromRgb(16, 18, 36));
        UIElement centered;
        try
        {
            var bmp = TryLoadBannerMainBitmap();
            if (bmp != null)
            {
                var img = new Image
                {
                    Source = bmp,
                    Stretch = Stretch.Uniform,
                    MaxWidth = 520,
                    MaxHeight = 280
                };
                centered = new Border
                {
                    Background = brandBg,
                    Padding = new Thickness(28, 32, 28, 32),
                    HorizontalAlignment = HorizontalAlignment.Center,
                    VerticalAlignment = VerticalAlignment.Center,
                    Child = img
                };
            }
            else
                centered = CreateSplashFallbackCentered(brandBg);
        }
        catch
        {
            centered = CreateSplashFallbackCentered(brandBg);
        }

        var grid = new Grid { Background = brandBg };
        grid.Children.Add(centered);
        return grid;
    }

    private static UIElement CreateSplashFallbackCentered(SolidColorBrush brandBg)
    {
        return new Border
        {
            Background = brandBg,
            Padding = new Thickness(40, 36, 40, 36),
            HorizontalAlignment = HorizontalAlignment.Center,
            VerticalAlignment = VerticalAlignment.Center,
            Child = new TextBlock
            {
                Text = "BSAFE",
                Foreground = Brushes.White,
                FontSize = 28,
                FontWeight = FontWeights.SemiBold
            }
        };
    }
}
