using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Threading;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using System.Windows.Interop;
using System.Windows.Threading;
using Microsoft.Win32;

namespace HaloCEVR {
    public partial class MainWindow : Window {
        const string KeepOption = "Keep my settings and calibration (a convenience, not a guarantee: if something behaves oddly, reinstall without it)";

        internal string Folder = AppContext.BaseDirectory;
        internal string ProfileFolder = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "UnrealVRMod", "HaloCampaignEvolved");

        string UevrRoot => Path.GetDirectoryName(ProfileFolder)!;
        string ConfigPath => Path.Combine(ProfileFolder, "config.txt");
        static string Stamp => DateTime.Now.ToString("yyyyMMdd-HHmmss");

        LauncherLog m_log = null!;
        LauncherSettings m_settings = new();
        DiagnosticBuild? m_diagnostic;
        Package? m_package;
        string m_blocked = "";            // why nothing can be launched from this copy, if so
        List<GameInstall> m_games = new();

        readonly DispatcherTimer m_timer = new() { Interval = TimeSpan.FromSeconds(1) };
        (int Pid, string Image)? m_running;
        int m_vrPid;                      // the game this launcher put into VR
        DateTime m_vrSince;
        string m_busy = "";               // what the big button says while something is under way
        bool m_restart;                   // updated: this program is the old one
        CancellationTokenSource? m_cancel; // of the launch being waited for, or of the download

        public MainWindow() {
            InitializeComponent();
            // As tall as the screen allows; the two columns scroll inside it.
            m_body.Height = Math.Clamp(SystemParameters.WorkArea.Height - 60, 420, 740);
        }

        // ---------------------------------------------------------------------------------------------- start-up

        async void Window_Loaded(object sender, RoutedEventArgs e) {
            m_log = new LauncherLog(Folder);
            m_log.Write($"HaloCEVRLauncher {typeof(MainWindow).Assembly.GetName().Version} in {Folder}");
            m_settings = LauncherSettings.Load(Folder);
            m_waitForMenu.IsChecked = m_settings.WaitForMenu;

            if (Updater.CleanUp(Folder) is string said) {
                m_log.Write(said);
            }

            m_diagnostic = DiagnosticBuild.Find(Folder);

            if (m_diagnostic != null) {
                ShowDiagnostic();
            }

            m_games = Game.Detect();
            m_games.ForEach(g => m_log.Write($"found the game: {g.Label} {g.Exe ?? g.Aumid}"));
            m_editions.Visibility = HasBoth ? Visibility.Visible : Visibility.Collapsed;
            (m_settings.Edition == "store" ? m_store : m_steam).IsChecked = true;

            Say("Checking this copy of the launcher...");
            await OpenPackage();

            m_timer.Tick += (_, _) => Refresh();
            m_timer.Start();
            Refresh();
            SayReady();
        }

        bool HasBoth => m_games.Any(g => g.Edition == Edition.Steam) && m_games.Any(g => g.Edition == Edition.Store);

        GameInstall? Chosen => m_games.FirstOrDefault(g => !HasBoth || g.Edition == (m_store.IsChecked == true ? Edition.Store : Edition.Steam));

        async Task OpenPackage() {
            m_package = null;
            m_blocked = WrongFolder() ?? "";

            if (m_blocked.Length == 0) {
                try {
                    m_package = await Task.Run(() => Package.Open(Folder));
                    m_log.Write($"package verified: {m_package.ReleaseTag}, {m_package.Files.Files.Count} files");
                } catch (LauncherException ex) {
                    m_blocked = ex.Antivirus
                        ? ex.Message + "\nRestore it from quarantine, or allow the launcher's folder, then start the launcher again."
                        : "This copy of the launcher is incomplete or damaged: " + ex.Message + "\nDownload it again and unzip all of it into an empty folder.";
                }
            }

            if (m_blocked.Length > 0) {
                m_log.Write("blocked: " + m_blocked);
            }

            await RefreshProfile();
        }

        // Inside UEVR's folder a fresh install would move the launcher aside with the profile; inside the game's, a game
        // update or uninstall would take it.
        string? WrongFolder() {
            const string advice = " Move it to a folder of its own, for example Documents\\HaloCEVR, and run it from there.";

            if (SafePath.IsInside(Folder, UevrRoot)) {
                return "The launcher is inside UEVR's own folder." + advice;
            }

            return m_games.Any(g => g.Exe != null && SafePath.IsInside(Folder, Path.Combine(Path.GetDirectoryName(g.Exe)!, "..", "..", "..")))
                ? "The launcher is inside the game's folder." + advice : null;
        }

        async Task RefreshProfile() {
            var release = m_package?.ReleaseTag ?? "unknown";
            var published = "";

            try {
                published = KeyValueText.Get(File.ReadAllText(Path.Combine(Folder, Package.InstalledReleaseName)), "published");
            } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
            }

            m_installed.Text = (m_diagnostic != null ? "Diagnostic build: " + (m_diagnostic.Name.Length > 0 ? m_diagnostic.Name : release) : "Installed: " + release) +
                               (published.Length > 0 ? "  (" + published + ")" : "");

            if (m_package == null) {
                m_profileText.Text = "";
                return;
            }

            var package = m_package;

            try {
                var check = await Task.Run(() => Profile.Check(ProfileFolder, package.Mod));
                m_profileText.Text = check.State switch {
                    ProfileState.Ours => "The mod is installed and matches this launcher.",
                    ProfileState.Different => (check.InstalledFrom.Length > 0 ? $"The mod in your UEVR profile is {check.InstalledFrom}" : "Another version of the mod is in your UEVR profile") +
                                              $", {check.Differing.Count + check.Missing.Count} files different from this launcher's.",
                    _ => "The mod is not in your UEVR profile yet. Launching installs it.",
                };
            } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or LauncherException) {
                m_profileText.Text = "Your UEVR profile could not be read: " + ex.Message;
            }
        }

        void ShowDiagnostic() {
            const string why = "Off in a diagnostic build: it only runs the files it came with.";
            m_diagnosticPlate.Visibility = Visibility.Visible;
            m_diagnosticTitle.Text = "Diagnostic build" + (m_diagnostic!.Name.Length > 0 ? ": " + m_diagnostic.Name : "");
            m_diagnosticText.Text = (m_diagnostic.Note.Length > 0 ? m_diagnostic.Note + "\n" : "") +
                                    "It runs the specific mod and UEVR files it came with, so updating from here is off. For normal play, use the launcher from the release page.";
            m_check.IsEnabled = false;
            m_check.ToolTip = why;
            m_log.Write($"diagnostic build: {m_diagnostic.Name} | {m_diagnostic.Note}");
        }

        // ------------------------------------------------------------------------------------------------ status

        void Say(string text) => m_status.Text = text;

        void SayReady() {
            if (m_blocked.Length > 0) {
                Say(m_blocked);
            } else if (m_games.Count == 0) {
                Say("Halo: Campaign Evolved was not found, neither in your Steam libraries nor among your Microsoft Store apps. Install it, start it once, then start the launcher again.");
            } else if (InVr) {
                Say("The game is running in VR. Put your headset on.");
            } else if (m_running != null) {
                Say("The game is already running, outside VR. At its main menu, press Enter VR or Ctrl+Shift+F9.");
            } else {
                Say("Press Launch, then put your headset on.");
            }
        }

        bool InVr => m_running is { } game && (game.Pid == m_vrPid || UevrLink.Read()?.Pid == game.Pid);

        // Once a second, and after anything that changes what can be pressed.
        void Refresh() {
            var before = m_running;
            m_running = Game.FindRunning();

            if (before != null && m_running == null) {
                m_log.Write("the game exited");
                bool early = before.Value.Pid == m_vrPid && DateTime.Now - m_vrSince < TimeSpan.FromMinutes(1) && m_waitForMenu.IsChecked != true;
                m_vrPid = 0;

                if (m_busy.Length == 0) {
                    Say(early ? "The game closed while it was starting. If it happens again, tick \"Wait for the main menu before entering VR\" and launch once more."
                              : "The game is closed. Press Launch to play again.");
                }
            } else if (before == null && m_running != null && m_busy.Length == 0) {
                SayReady(); // started outside the launcher
            }

            bool idle = m_busy.Length == 0 && m_package != null && !m_restart;
            bool running = m_running != null;
            bool vr = running && InVr;

            m_launch.Content = m_restart ? "Close launcher" : m_busy.Length > 0 ? m_busy : vr ? "Playing in VR" : running ? "Enter VR" : "Launch";
            m_launch.IsEnabled = m_restart || (idle && !vr && (running || Chosen != null));
            m_quitGame.Visibility = running && m_busy.Length == 0 ? Visibility.Visible : Visibility.Collapsed;
            m_steam.IsEnabled = m_store.IsEnabled = idle && !running;
            m_waitForMenu.IsEnabled = m_busy.Length == 0;

            // Files can only be replaced while nothing uses them. A damaged copy can still be repaired by an update.
            bool still = m_busy.Length == 0 && !running && !m_restart;
            m_reinstall.IsEnabled = still && m_package != null;
            m_install.IsEnabled = still && m_diagnostic == null && m_versionBox.SelectedItem != null;
            m_install.ToolTip = running ? "Close the game first." : null;
            m_import.IsEnabled = still && m_package != null;
            m_gameDir.IsEnabled = GameFolder != null;
            HotKey(running && !vr && idle);
        }

        // Runs one thing at a time, with its failures shown rather than lost.
        async Task Busy(string label, string failure, Func<Task> work) {
            if (m_busy.Length > 0) {
                return;
            }

            m_busy = label;
            Refresh();

            try {
                await work();
            } catch (OperationCanceledException) {
                Say("Stopped.");
            } catch (Exception ex) {
                m_log.Write("ERROR: " + failure + " | " + (ex is LauncherException ? ex.Message : ex.ToString()));
                Say(failure);
                var advice = LauncherException.IsAntivirus(ex) ? "\n\nAn antivirus blocked it. Restore the file from quarantine or allow the launcher's folder, then try again." : "";
                PromptDialog.Show(this, failure, ex.Message + advice);
            } finally {
                m_busy = "";
                m_cancel?.Dispose();
                m_cancel = null;
                m_direct.IsEnabled = true;
                m_direct.Visibility = m_cancelLaunch.Visibility = m_download.Visibility = Visibility.Collapsed;
                Refresh();
            }
        }

        // ------------------------------------------------------------------------------------------ launch and VR

        async void Launch_Click(object sender, RoutedEventArgs e) {
            if (m_restart) {
                Close();
            } else if (m_running != null) {
                await EnterRunningGame();
            } else {
                await Busy("Starting...", "The game could not be started.", LaunchGame);
            }
        }

        Task EnterRunningGame() => Busy("Entering VR...", "The game could not be put into VR.", async () => {
            if (m_running is { } game && await EnsureProfile()) {
                await EnterVr(game.Pid);
            }
        });

        async Task LaunchGame() {
            var game = Chosen;

            if (game == null || !await EnsureProfile()) {
                return;
            }

            m_cancel = new CancellationTokenSource();
            m_cancelLaunch.Visibility = Visibility.Visible;
            m_log.Write("starting the game: " + game.Label);
            Say($"Starting Halo: Campaign Evolved ({game.Label})...");
            await Task.Run(() => Game.Start(game));

            int pid = await WaitForGame(game, m_cancel.Token);
            m_log.Write("game process: " + pid);
            m_cancelLaunch.Visibility = m_direct.Visibility = Visibility.Collapsed;
            Refresh(); // knows about the game before anything is said about it

            if (m_waitForMenu.IsChecked == true) {
                Say("The game is starting. When it reaches the main menu, press Enter VR or Ctrl+Shift+F9.");
            } else {
                await EnterVr(pid);
            }
        }

        async Task<int> WaitForGame(GameInstall game, CancellationToken cancel) {
            var waited = Stopwatch.StartNew();

            while (waited.Elapsed < TimeSpan.FromMinutes(3)) {
                if (await Task.Run(Game.FindRunning, cancel) is { } running) {
                    return running.Pid;
                }

                if (game.Exe != null && waited.Elapsed > TimeSpan.FromSeconds(45) && m_direct.Visibility != Visibility.Visible) {
                    m_direct.Visibility = Visibility.Visible;
                    Say("Steam has not started the game yet. If Steam shows it as already running, or stuck on Stopping, press Start without Steam.");
                }

                await Task.Delay(100, cancel);
            }

            throw new LauncherException("Halo: Campaign Evolved did not appear within 3 minutes. Start it once without the launcher to check that it runs, then try again.");
        }

        void Direct_Click(object sender, RoutedEventArgs e) {
            if (Chosen is { Exe: not null } game) {
                m_log.Write("starting the exe directly");

                try {
                    Game.StartSteamDirect(game);
                    m_direct.IsEnabled = false;
                } catch (LauncherException ex) {
                    PromptDialog.Show(this, "The game could not be started.", ex.Message);
                }
            }
        }

        void CancelLaunch_Click(object sender, RoutedEventArgs e) => m_cancel?.Cancel();

        async Task EnterVr(int pid) {
            Say("Entering VR...");
            ConfigFile.Set(ConfigPath, "Frontend_RequestedRuntime", "openxr_loader.dll");

            try {
                await Injection.Run(m_package!, pid, m_log.Write);
            } catch (LauncherException ex) when (ex.Message.Contains("Access is denied")) {
                throw new LauncherException(ex.Message + "\n\nIf the game runs as administrator, close it and start it normally.", false, ex);
            }

            m_vrPid = pid;
            m_vrSince = DateTime.Now;
            bool reported = false;

            for (int i = 0; i < 100 && !reported; ++i) {
                reported = UevrLink.Read()?.Pid == pid;
                await Task.Delay(100);
            }

            if (await Task.Run(Game.FindRunning) == null) {
                throw new LauncherException("The game closed while it was starting. If it happens again, tick \"Wait for the main menu before entering VR\" and launch once more.");
            }

            m_log.Write(reported ? "UEVR is running in the game" : "UEVR was loaded, but has not reported itself yet");
            Say(m_waitForMenu.IsChecked == true ? "In VR. Put your headset on." : "In VR. Put your headset on. The game takes a little longer to start this way: wait for the title screen.");
            _ = FocusGame(pid);
        }

        // Once, when the game has a window to bring forward.
        async Task FocusGame(int pid) {
            for (int i = 0; i < 120 && !Game.BringToFront(pid); ++i) {
                await Task.Delay(500);
            }
        }

        async void QuitGame_Click(object sender, RoutedEventArgs e) {
            if (m_running is not { } game ||
                PromptDialog.Show(this, "Quit the game?", "Halo: Campaign Evolved closes at once. Anything since your last checkpoint is lost.", "Quit game", "Cancel") != 0) {
                return;
            }

            await Busy("Closing...", "The game could not be closed.", async () => {
                m_log.Write("the player asked to quit the game");

                if (InVr) {
                    UevrLink.Send(UevrLink.Command.Quit);
                    await Task.Delay(2000);
                }

                try {
                    using var process = Process.GetProcessById(game.Pid);
                    process.Kill();
                    await process.WaitForExitAsync(new CancellationTokenSource(TimeSpan.FromSeconds(10)).Token);
                } catch (ArgumentException) {
                    // already gone
                }

                Say("The game is closed. Press Launch to play again.");
            });
        }

        void Edition_Click(object sender, RoutedEventArgs e) {
            m_settings.Edition = m_store.IsChecked == true ? "store" : "steam";
            m_settings.Save(Folder);
            Refresh();
        }

        void WaitForMenu_Click(object sender, RoutedEventArgs e) {
            m_settings.WaitForMenu = m_waitForMenu.IsChecked == true;
            m_settings.Save(Folder);
        }

        // ---------------------------------------------------------------------------------------- the mod's profile

        // Before the game enters VR. Installs the mod when it is not there; asks when something else is. False: the player
        // backed out.
        async Task<bool> EnsureProfile() {
            var package = m_package!;
            var check = await Task.Run(() => Profile.Check(ProfileFolder, package.Mod));
            m_log.Write($"profile: {check.State}, {check.Differing.Count} differ, {check.Missing.Count} missing, installed from: {(check.InstalledFrom.Length > 0 ? check.InstalledFrom : "unknown")}");

            if (check.State == ProfileState.Ours || (check.State == ProfileState.Different && m_settings.KeepProfileFor == package.Mod.SelfSha256)) {
                return true;
            }

            if (check.State != ProfileState.Different) {
                await InstallProfile(false);
                return true;
            }

            bool keep = m_diagnostic != null;
            var answer = PromptDialog.Show(this, "A different version of the mod is installed",
                $"The mod in your UEVR profile is {(check.InstalledFrom.Length > 0 ? check.InstalledFrom : "another version")}; this launcher carries {package.ReleaseTag}. " +
                "A fresh install is recommended with every release: your current profile is renamed and kept, never deleted.\n\n" +
                $"{check.Differing.Count + check.Missing.Count} of the mod's files differ.",
                new[] { "Install " + package.ReleaseTag, "Keep what I have", "Cancel" }, KeepOption, ref keep);

            if (answer == 0) {
                await InstallProfile(keep);
            } else if (answer == 1) {
                m_settings.KeepProfileFor = package.Mod.SelfSha256;
                m_settings.Save(Folder);
                m_log.Write("the player kept the existing profile");
            } else {
                Say("Not launched.");
            }

            return answer != 2;
        }

        async Task InstallProfile(bool keepSettings) {
            var package = m_package!;
            Say($"Installing the mod ({package.ReleaseTag})...");
            var result = await Task.Run(() => Profile.InstallFresh(package.ModFiles, package.Mod, ProfileFolder, keepSettings, Stamp, package.Identity));
            m_log.Write($"installed {package.ReleaseTag}; previous profile: {result.AsideFolder ?? "none"}; carried across: {string.Join(", ", result.Carried)}");

            if (result.Warning != null) {
                m_log.Write("warning: " + result.Warning);
                PromptDialog.Show(this, "The mod is installed, with one problem", result.Warning);
            }

            Say($"Installed {package.ReleaseTag}." + (result.AsideFolder != null ? $" Your previous profile was kept as {Path.GetFileName(result.AsideFolder)}." : ""));
            await RefreshProfile();
            ReloadSettings();
        }

        async void Reinstall_Click(object sender, RoutedEventArgs e) {
            bool keep = m_diagnostic != null;

            if (PromptDialog.Show(this, "Install the mod fresh?", $"This installs {m_package!.ReleaseTag} again from this launcher's own files. Your current profile is renamed and kept, never deleted.",
                                  new[] { "Install", "Cancel" }, KeepOption, ref keep) == 0) {
                await Busy("Installing...", "The mod could not be installed.", () => InstallProfile(keep));
            }
        }

        // ------------------------------------------------------------------------------------------------ updates

        class VersionItem {
            public Release Release = null!;
            public string Text = "";
            public string Action = "";
            public override string ToString() => Text;
        }

        void SayUpdate(string text) {
            m_updateText.Text = text;
            m_updateText.Visibility = text.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
        }

        async void Check_Click(object sender, RoutedEventArgs e) {
            m_check.IsEnabled = false;
            SayUpdate("Asking GitHub...");

            try {
                using var feed = NewFeed();
                ShowReleases(await feed.List(CancellationToken.None));
            } catch (Exception ex) {
                m_log.Write("update check: " + (ex is LauncherException ? ex.Message : ex.ToString()));
                SayUpdate(ex.Message);
            } finally {
                m_check.IsEnabled = true;
            }
        }

        // Newest first. The newest full release is the one offered.
        internal void ShowReleases(List<Release> releases) {
            m_log.Write($"GitHub offers {releases.Count} release(s) with a launcher: {string.Join(", ", releases.Select(r => r.Tag))}");
            m_versions.Visibility = releases.Count > 0 ? Visibility.Visible : Visibility.Collapsed;

            if (releases.Count == 0) {
                SayUpdate("No release on GitHub comes with this launcher yet. Use the release page instead.");
                return;
            }

            var latest = releases.FirstOrDefault(r => !r.Prerelease);
            int installed = releases.FindIndex(r => r.Tag == m_package?.ReleaseTag);
            m_versionBox.ItemsSource = releases.Select((r, i) => new VersionItem {
                Release = r,
                Text = $"{r.Tag}  {r.Published:yyyy-MM-dd}" + (r == latest ? "  (latest)" : "") + (r.Prerelease ? "  (pre-release)" : "") + (i == installed ? "  (installed)" : ""),
                Action = i == installed ? "Reinstall" : installed < 0 || i < installed ? "Update" : "Go back",
            }).ToList();
            m_versionBox.SelectedIndex = latest != null ? releases.IndexOf(latest) : 0;
            SayUpdate(latest == null ? "Only pre-releases are available." : latest.Tag == m_package?.ReleaseTag ? "You have the latest release." : $"{latest.Tag} is available.");
        }

        void Version_SelectionChanged(object sender, SelectionChangedEventArgs e) {
            m_install.Content = (m_versionBox.SelectedItem as VersionItem)?.Action ?? "Install";
            Refresh();
        }

        async void Install_Click(object sender, RoutedEventArgs e) {
            if (m_versionBox.SelectedItem is not VersionItem item) {
                return;
            }

            bool keep = false;
            var release = item.Release;

            if (PromptDialog.Show(this, $"{item.Action}: {release.Tag}",
                    $"Downloads {release.Bytes / 1048576.0:0} MB from GitHub, replaces this launcher and its UEVR, and installs the mod fresh. " +
                    "Your current profile is renamed and kept, never deleted.", new[] { item.Action, "Cancel" }, KeepOption, ref keep) == 0) {
                await InstallRelease(release, keep);
            }
        }

        internal Func<ReleaseFeed> NewFeed = () => new ReleaseFeed();

        internal Task InstallRelease(Release release, bool keep) =>
            Busy("Updating...", "The update was not installed.", async () => {
                m_cancel = new CancellationTokenSource();
                m_progress.Value = 0;
                m_download.Visibility = Visibility.Visible;
                SayUpdate($"Downloading {release.Tag}...");
                var progress = new Progress<double>(done => {
                    m_progress.Value = done;

                    if (done >= 1) {
                        m_download.Visibility = Visibility.Collapsed;
                        SayUpdate("Checking and installing...");
                    }
                });

                try {
                    using var feed = NewFeed();
                    await Updater.Update(feed, release, Folder, Stamp, progress, m_cancel.Token);
                } catch {
                    SayUpdate("Nothing was changed.");
                    throw;
                }

                m_log.Write("updated to " + release.Tag);
                m_restart = true; // whatever happens next, this program is no longer the one in the folder
                SayUpdate("");
                await OpenPackage();

                m_versions.Visibility = Visibility.Collapsed;

                try {
                    if (m_package != null) {
                        await InstallProfile(keep);
                    }
                } catch (LauncherException ex) {
                    m_log.Write("the mod was not installed after the update: " + ex.Message);
                    PromptDialog.Show(this, "The launcher is updated, the mod is not yet", ex.Message + "\n\nStart the launcher again and press Launch to install it.");
                }

                Say($"{release.Tag} is installed. Close the launcher, then start it again to play.");
            });

        void CancelDownload_Click(object sender, RoutedEventArgs e) => m_cancel?.Cancel();

        // ---------------------------------------------------------------------------------------- files and help

        static void OpenInExplorer(string arguments) =>
            Process.Start(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows), "explorer.exe"), arguments)?.Dispose();

        void GlobalDir_Click(object sender, RoutedEventArgs e) {
            Directory.CreateDirectory(UevrRoot);
            OpenInExplorer(Directory.Exists(ProfileFolder) ? $"/select,\"{ProfileFolder}\"" : $"\"{UevrRoot}\"");
        }

        string? GameFolder => Path.GetDirectoryName(m_running?.Image ?? Chosen?.Exe);

        void GameDir_Click(object sender, RoutedEventArgs e) {
            if (GameFolder is string folder) {
                OpenInExplorer($"\"{folder}\"");
            }
        }

        void Log_Click(object sender, RoutedEventArgs e) => OpenInExplorer($"/select,\"{m_log.FilePath}\"");

        async void Export_Click(object sender, RoutedEventArgs e) {
            if (!Directory.Exists(ProfileFolder)) {
                PromptDialog.Show(this, "Nothing to export yet", "The mod is not in your UEVR profile. Launch the game once, or press Reinstall mod.");
                return;
            }

            await Busy("Exporting...", "The config could not be exported.", async () => {
                var zip = Path.Combine(UevrRoot, "ExportedConfigs", $"HaloCampaignEvolved-{Stamp}.zip");
                await Task.Run(() => ProfileArchive.Export(ProfileFolder, zip));
                m_log.Write("exported to " + zip);
                Say("Exported to " + Path.GetFileName(zip) + ".");
                OpenInExplorer($"/select,\"{zip}\"");
            });
        }

        async void Import_Click(object sender, RoutedEventArgs e) {
            var exported = Path.Combine(UevrRoot, "ExportedConfigs");
            var dialog = new OpenFileDialog { Title = "Import Config", Filter = "Exported config (*.zip)|*.zip", InitialDirectory = Directory.Exists(exported) ? exported : UevrRoot };

            if (dialog.ShowDialog(this) != true) {
                return;
            }

            await Busy("Importing...", "The config could not be imported.", async () => {
                var (files, hasDll) = await Task.Run(() => ProfileArchive.Inspect(dialog.FileName));
                var text = $"{files.Count} files are copied over the ones of the same name in your UEVR profile, your settings and calibration included. What is there now is exported first, so you can bring it back.";

                if (hasDll) {
                    text += "\n\nThis ZIP also holds a DLL (a plugin), which is a program that will run inside the game. Only import one from someone you trust.";
                }

                if (PromptDialog.Show(this, "Import " + Path.GetFileName(dialog.FileName) + "?", text, "Import", "Cancel") != 0) {
                    return;
                }

                var backup = Path.Combine(exported, $"HaloCampaignEvolved-{Stamp}-before-import.zip");
                await Task.Run(() => ProfileArchive.Import(dialog.FileName, ProfileFolder, backup));
                m_log.Write($"imported {files.Count} files from {dialog.FileName}");
                Say("Imported " + Path.GetFileName(dialog.FileName) + ".");
                await RefreshProfile();
                ReloadSettings();
            });
        }

        void Link_Clicked(object sender, RoutedEventArgs e) {
            if (sender is FrameworkElement { Tag: string url } && url.StartsWith("https://", StringComparison.Ordinal)) {
                Process.Start(new ProcessStartInfo(url) { UseShellExecute = true })?.Dispose();
            }
        }

        // ------------------------------------------------------------------------------------------ game settings

        void SettingsTab_Checked(object sender, RoutedEventArgs e) => ReloadSettings();

        void ReloadSettings() {
            if (m_settingsList == null || m_settingsTab.IsChecked != true) {
                return;
            }

            var rows = GameSetting.From(ConfigFile.Read(ConfigPath), SaveSetting);
            m_settingsList.ItemsSource = rows;
            m_settingsNote.Text = rows.Count > 0
                ? "UEVR's own settings for this game. The mod sets them up for you, so most players never need this list. The mod's settings are in the headset, in UEVR's menu."
                : "UEVR's settings appear here once the mod is installed.";
        }

        void SaveSetting(GameSetting setting) {
            try {
                if (ConfigFile.Set(ConfigPath, setting.Key, setting.Value)) {
                    m_log.Write($"setting: {setting.Key}={setting.Value}");
                    UevrLink.Send(UevrLink.Command.ReloadConfig);
                }
            } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                m_settingsNote.Text = "Not saved: " + ex.Message;
            }
        }

        // ------------------------------------------------------------------------------------------------- window

        void TitleBar_MouseLeftButtonDown(object sender, MouseButtonEventArgs e) => DragMove();
        void Minimize_Click(object sender, RoutedEventArgs e) => WindowState = WindowState.Minimized;
        void Close_Click(object sender, RoutedEventArgs e) => Close();

        void Window_Closing(object sender, CancelEventArgs e) {
            if (m_busy.Length > 0 && m_cancelLaunch.Visibility != Visibility.Visible && m_download.Visibility != Visibility.Visible) {
                e.Cancel = true; // files are being moved, or the game is being put into VR: it takes seconds
                return;
            }

            m_cancel?.Cancel();
            HotKey(false);
        }

        // Start scrolled to the top, whatever the layout passes on the way to the first frame do, and never let the text
        // scroll itself to bring a focused control into view.
        void Window_ContentRendered(object? sender, EventArgs e) {
            m_aboutScroll.ScrollToHome();
            m_featuresScroll.ScrollToHome();
            Dispatcher.BeginInvoke(() => { m_aboutScroll.ScrollToHome(); m_featuresScroll.ScrollToHome(); }, DispatcherPriority.ApplicationIdle);
        }

        void AboutScroll_RequestBringIntoView(object sender, RequestBringIntoViewEventArgs e) => e.Handled = true;

        // The right column's width, dragged at its right edge. Measured against the window, not the grip, because the grip
        // moves.
        double m_aboutDragStartX;
        double m_aboutDragStartWidth;

        void AboutWidth_DragStarted(object sender, DragStartedEventArgs e) {
            m_aboutDragStartX = Mouse.GetPosition(this).X;
            m_aboutDragStartWidth = m_creditsPanel.ActualWidth;
        }

        void AboutWidth_DragDelta(object sender, DragDeltaEventArgs e) {
            var widest = Math.Max(520.0, SystemParameters.WorkArea.Width - Left - (ActualWidth - m_creditsPanel.ActualWidth) - 12.0);
            m_creditsPanel.Width = Math.Clamp(m_aboutDragStartWidth + (Mouse.GetPosition(this).X - m_aboutDragStartX), 420.0, widest);
        }

        // Ctrl+Shift+F9, only while there is a game running outside VR.
        bool m_hotKey;

        void HotKey(bool on) {
            var window = new WindowInteropHelper(this).Handle;

            if (on == m_hotKey || window == IntPtr.Zero) {
                return;
            }

            if (on) {
                m_hotKey = RegisterHotKey(window, 1, 0x0002 | 0x0004 | 0x4000 /* control, shift, no repeat */, 0x78 /* F9 */);

                if (m_hotKey) {
                    HwndSource.FromHwnd(window).AddHook(OnMessage);
                }
            } else {
                UnregisterHotKey(window, 1);
                HwndSource.FromHwnd(window)?.RemoveHook(OnMessage);
                m_hotKey = false;
            }
        }

        IntPtr OnMessage(IntPtr window, int message, IntPtr wParam, IntPtr lParam, ref bool handled) {
            if (message == 0x0312 /* WM_HOTKEY */) {
                handled = true;
                _ = EnterRunningGame();
            }

            return IntPtr.Zero;
        }

        [DllImport("user32.dll")]
        static extern bool RegisterHotKey(IntPtr window, int id, uint modifiers, uint key);

        [DllImport("user32.dll")]
        static extern bool UnregisterHotKey(IntPtr window, int id);
    }
}
