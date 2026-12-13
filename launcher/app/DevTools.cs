#if HALOCEVR_DEV
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Net.Http;
using System.Threading;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace HaloCEVR {
    // Pictures of the window without a player, for checking the layout. Compiled out of every release.
    //   HaloCEVRLauncher.exe --render <out.png> --folder <package> [--profile <folder>] [--releases <GitHub answer.json>|live]
    //                        [--tab settings|trouble] [--prompt]
    //                        [--update <package.zip>]   the whole update, with the ZIP served from disk instead of GitHub
    static class DevTools {
        public static bool Run(string[] args) {
            string? Value(string name) => Array.IndexOf(args, name) is >= 0 and var i && i + 1 < args.Length ? args[i + 1] : null;

            if (Value("--render") is not string picture) {
                return false;
            }

            var window = new MainWindow { Left = -4000, Top = 0, WindowStartupLocation = WindowStartupLocation.Manual, ShowActivated = false, ShowInTaskbar = false };
            window.Folder = Path.GetFullPath(Value("--folder") ?? window.Folder);
            window.ProfileFolder = Path.GetFullPath(Value("--profile") ?? window.ProfileFolder);
            window.Show();
            _ = Render(window, picture, Value("--releases"), Value("--tab"), args.Contains("--prompt"), Value("--update"));
            return true;
        }

        class FromDisk : HttpMessageHandler {
            public string File = "";

            protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken cancel) =>
                Task.FromResult(new HttpResponseMessage { Content = new StreamContent(System.IO.File.OpenRead(File)) });
        }

        static async Task Render(MainWindow window, string picture, string? releases, string? tab, bool prompt, string? update) {
            await Task.Delay(4000);

            if (update != null) {
                window.NewFeed = () => new ReleaseFeed(new FromDisk { File = update });
                await window.InstallRelease(new Release("rehearsal", DateTime.UtcNow, false, "HaloCEVR-Launcher.zip",
                    "https://github.com/rehearsal", Manifest.HashFile(update), new FileInfo(update).Length), true);
            }

            if (releases != null) {
                window.ShowReleases(releases == "live" ? await new ReleaseFeed().List(CancellationToken.None) : ReleaseFeed.Parse(File.ReadAllBytes(releases)));
            }

            if (tab != null) {
                (tab == "settings" ? window.m_settingsTab : window.m_troubleTab).IsChecked = true;
            }

            Window shown = window;

            if (prompt) {
                bool ticked = false;
                _ = window.Dispatcher.BeginInvoke(() => PromptDialog.Show(window, "A different version of the mod is installed",
                    "The mod in your UEVR profile is v0.9.0; this launcher carries v0.9.1. A fresh install is recommended with every release: your current profile is renamed and kept, never deleted.\n\n12 of the mod's files differ.",
                    new[] { "Install v0.9.1", "Keep what I have", "Cancel" }, "Keep my settings and calibration (a convenience, not a guarantee: if something behaves oddly, reinstall without it)", ref ticked));
                await Task.Delay(1500);
                shown = window.OwnedWindows[0];
            }

            await Task.Delay(1000);
            var content = (FrameworkElement)shown.Content;
            const double scale = 1.5;
            var bitmap = new RenderTargetBitmap((int)(content.ActualWidth * scale), (int)(content.ActualHeight * scale), 96 * scale, 96 * scale, PixelFormats.Pbgra32);
            var backdrop = new DrawingVisual();

            using (var context = backdrop.RenderOpen()) {
                context.DrawRectangle(shown.Background, null, new Rect(0, 0, content.ActualWidth, content.ActualHeight));
            }

            bitmap.Render(backdrop);
            bitmap.Render(content);
            var encoder = new PngBitmapEncoder();
            encoder.Frames.Add(BitmapFrame.Create(bitmap));

            using (var file = File.Create(picture)) {
                encoder.Save(file);
            }

            Environment.Exit(0);
        }
    }
}
#endif
