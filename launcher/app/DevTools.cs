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
    //                        [--tab features|files|settings|report] [--prompt] [--size <width>x<height>]
    //                        [--pick <tag>]      a version in the list, as if chosen
    //                        [--open version|game] a picture of that list, opened, and <out>.window.png of the window meanwhile;
    //                                            <out>.clicks.txt lists the places where a press does not open it (empty is right)
    //                        [--browse <folder>] a folder, as if picked with Browse
    //                        [--update <package.zip>|<mod.zip>,<uevr.zip>] the whole update, from disk instead of GitHub
    //   HaloCEVRLauncher.exe --window --folder <package> [--profile <folder>]
    //                        the window itself, left of the screens, beside a launcher that may already be open
    static class DevTools {
        public static bool Run(string[] args) {
            string? Value(string name) => Array.IndexOf(args, name) is >= 0 and var i && i + 1 < args.Length ? args[i + 1] : null;

            var picture = Value("--render");

            if (picture == null && !args.Contains("--window")) {
                return false;
            }

            var window = new MainWindow { Left = -4000, Top = 0, WindowStartupLocation = WindowStartupLocation.Manual, ShowActivated = false, ShowInTaskbar = false };
            window.Folder = Path.GetFullPath(Value("--folder") ?? window.Folder);
            window.ProfileFolder = Path.GetFullPath(Value("--profile") ?? window.ProfileFolder);

            if (Value("--size")?.Split('x') is { Length: 2 } size) {
                (window.Width, window.Height) = (double.Parse(size[0]), double.Parse(size[1]));
            }

            window.Show();

            if (picture != null) {
                _ = Render(window, picture, Value, args.Contains("--prompt"));
            }

            return true;
        }

        class FromDisk : HttpMessageHandler {
            protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken cancel) =>
                Task.FromResult(new HttpResponseMessage { Content = new StreamContent(File.OpenRead(Uri.UnescapeDataString(request.RequestUri!.Query[1..]))) });

            public static Asset Asset(string file) =>
                new(Path.GetFileName(file), "https://github.com/rehearsal?" + Uri.EscapeDataString(Path.GetFullPath(file)), Manifest.HashFile(file), new FileInfo(file).Length);
        }

        static async Task Render(MainWindow window, string picture, Func<string, string?> value, bool prompt) {
            await Task.Delay(4000);

            if (value("--browse") is string folder) {
                await window.AddGame(folder);
            }

            if (value("--update")?.Split(',').Select(FromDisk.Asset).ToArray() is { } files) {
                window.NewFeed = () => new ReleaseFeed(new FromDisk());
                bool whole = files.Length == 1;
                await window.InstallRelease(new Release("rehearsal", DateTime.UtcNow, false, whole ? files[0] : null, whole ? null : files[0], whole ? null : files[1]), true, whole);
            }

            if (value("--releases") is string releases) {
                window.ShowReleases(releases == "live" ? await new ReleaseFeed().List(CancellationToken.None) : ReleaseFeed.Parse(File.ReadAllBytes(releases)));
            }

            if (value("--pick") is string tag) {
                window.ShowVersions(tag);
            }

            if (value("--tab") is string tab) {
                (tab switch { "settings" => window.m_settingsTab, "files" => window.m_filesTab, "report" => window.m_reportTab, _ => window.m_featuresTab }).IsChecked = true;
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

            var content = (FrameworkElement)VisualTreeHelper.GetChild(shown, 0); // the window's template, with its resize grip

            if (value("--open") is string list) {
                var box = list == "game" ? window.m_gameBox : window.m_versionBox;
                var ignored = new List<string>();

                foreach (int percent in new[] { 98, 75, 50, 25, 2 }) {
                    box.IsDropDownOpen = false;
                    await Task.Delay(300);
                    Press(window, box, percent / 100.0);

                    if (!box.IsDropDownOpen) {
                        ignored.Add($"a press at {percent}% of the width does not open the list");
                    }
                }

                File.WriteAllLines(Path.ChangeExtension(picture, ".clicks.txt"), ignored);
                await Task.Delay(1000);
                Save(content, shown.Background, Path.ChangeExtension(picture, ".window.png"));
                content = (FrameworkElement)((System.Windows.Controls.Primitives.Popup)box.Template.FindName("PART_Popup", box)).Child;
            }

            await Task.Delay(1000);
            Save(content, shown.Background, picture);
            Environment.Exit(0);
        }

        // What a mouse press does at that point: whatever the window has there gets it. Opening the list from code would hide a dead area.
        static void Press(Window window, FrameworkElement control, double across) {
            var point = control.TranslatePoint(new Point(control.ActualWidth * across, control.ActualHeight / 2), window);
            (window.InputHitTest(point) as UIElement)?.RaiseEvent(new System.Windows.Input.MouseButtonEventArgs(
                System.Windows.Input.Mouse.PrimaryDevice, Environment.TickCount, System.Windows.Input.MouseButton.Left) { RoutedEvent = System.Windows.Input.Mouse.MouseDownEvent });
        }

        static void Save(FrameworkElement content, Brush background, string picture) {
            const double scale = 1.5;
            var bitmap = new RenderTargetBitmap((int)(content.ActualWidth * scale), (int)(content.ActualHeight * scale), 96 * scale, 96 * scale, PixelFormats.Pbgra32);
            var backdrop = new DrawingVisual();

            using (var context = backdrop.RenderOpen()) {
                context.DrawRectangle(background, null, new Rect(0, 0, content.ActualWidth, content.ActualHeight));
            }

            bitmap.Render(backdrop);
            bitmap.Render(content);
            var encoder = new PngBitmapEncoder();
            encoder.Frames.Add(BitmapFrame.Create(bitmap));

            using (var file = File.Create(picture)) {
                encoder.Save(file);
            }
        }
    }
}
#endif
