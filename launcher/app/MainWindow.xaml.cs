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
        internal LauncherLog? Log => m_log; // null until the window has loaded
        ModsAside? m_aside;               // another mod's files, out of the Xbox app's copy during its step 1; null until loaded
        // Read on first use: Loaded, which picks the game and ticks the boxes, can run before OnSourceInitialized, which sizes the window.
        LauncherSettings m_settings => m_settingsRead ??= LauncherSettings.Load(Folder);
        LauncherSettings? m_settingsRead;
        DiagnosticBuild? m_diagnostic;
        Package? m_package;
        string m_blocked = "";            // why nothing can be launched from this copy, if so
        List<GameInstall> m_games = new();

        readonly DispatcherTimer m_timer = new() { Interval = TimeSpan.FromSeconds(1) };
        (int Pid, string Image)? m_running;
        int m_vrPid;                      // the game this launcher put into VR
        DateTime m_vrSince;
        (int Pid, VrLog Log)? m_vrLog;    // whether VR really started in the game UEVR is in
        VrState m_vrState;
        MainAction m_action;              // what the big button does now
        string m_busy = "";               // what the big button says while something is under way
        bool m_restart;                   // updated: this program is the old one
        CancellationTokenSource? m_cancel; // of the launch being waited for, or of the download

        public MainWindow() => InitializeComponent();

        // ---------------------------------------------------------------------------------------------- start-up

        async void Window_Loaded(object sender, RoutedEventArgs e) {
            m_log = new LauncherLog(Folder);
            m_log.Write($"HaloCEVRLauncher {typeof(MainWindow).Assembly.GetName().Version} in {Folder}");
            m_waitForMenu.IsChecked = m_settings.WaitForMenu;

            if (Updater.CleanUp(Folder) is string said) {
                m_log.Write(said);
            }

            m_diagnostic = DiagnosticBuild.Find(Folder);

            if (m_diagnostic != null) {
                ShowDiagnostic();
            }

            FindGames(m_settings.Game);
            m_aside = new ModsAside(Folder, m_log.Write);
            Application.Current.SessionEnding += (_, _) => m_sessionEnding = true;
            var copies = m_games.Where(game => game.Route == Route.Store).Select(game => game.Folder).ToArray();
            await Task.Run(() => m_aside.LookFor(copies.Select(ModsAside.RealContent)));

            if (m_aside.Where is { } left) {
                Say("Putting " + left.Name + " back in the game's folder...");
                await RepairSetAside();
            }

            Say("Checking this copy of the launcher...");
            await OpenPackage();

            m_timer.Tick += (_, _) => Refresh();
            m_timer.Start();
            Refresh();

            // The last launcher was closed, or went down, with a start of the game still on its way.
            if (m_aside.Pending && m_aside.StartMayCome(DateTime.UtcNow) && m_blocked.Length == 0 && Chosen != null && m_running == null) {
                Say("Connect your headset, then press Launch. " + SetAsideNameFirst + " goes back in the game's folder by itself in a few minutes: an earlier start of the game may still be coming up.");
                m_saidComing = true;
            } else {
                SayReady();
            }
        }

        GameInstall? Chosen => m_gameBox.SelectedItem as GameInstall;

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

            return m_games.Any(g => SafePath.IsInside(Folder, g.Folder))
                ? "The launcher is inside the game's folder." + advice : null;
        }

        // What Install puts into the profile. A diagnostic build's mod is not the release it was made from, so it never goes
        // by that release's name.
        string TheMod => m_diagnostic != null ? "this build's mod" : m_package?.ReleaseTag ?? "unknown";

        static string Files(int count) => count == 1 ? "1 file" : count + " files";

        async Task RefreshProfile() {
            var release = m_package?.ReleaseTag ?? "unknown";
            m_installed.Text = m_diagnostic == null ? "" : m_diagnostic.Name.Length > 0 ? $"{m_diagnostic.Name} (based on {release})" : "Based on " + release;
            m_profileMatches = false;
            bool different = false;

            if (m_package == null) {
                m_profileText.Text = "";
                ShowVersions(null);

                if (m_diagnostic != null) {
                    ShowDiagnosticInstall(false);
                }

                return;
            }

            var package = m_package;

            try {
                var check = await Task.Run(() => Profile.Check(ProfileFolder, package.Mod));
                m_profileMatches = check.State == ProfileState.Ours;
                different = check.State == ProfileState.Different;
                int differ = check.Differing.Count + check.Missing.Count;

                if (m_diagnostic == null) {
                    (m_installed.Text, m_profileText.Text) = check.Describe(release);
                } else {
                    m_profileText.Text = check.State switch {
                        ProfileState.Ours => "This build's mod is installed in your UEVR profile.",
                        ProfileState.Different => $"Your UEVR profile has a different mod from the one this build came with ({Files(differ)} different).",
                        _ => "The mod is not in your UEVR profile yet. Launching installs it.",
                    };
                }
            } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or LauncherException) {
                m_profileText.Text = "Your UEVR profile could not be read: " + ex.Message;
            }

            ShowVersions(m_package.ReleaseTag);

            if (m_diagnostic != null) {
                ShowDiagnosticInstall(different);
            }
        }

        // A diagnostic build cannot update, so the version section explains the build instead of offering versions.
        void ShowDiagnostic() {
            var gold = (System.Windows.Media.Brush)FindResource("BrandGoldBrush");
            m_versionPlate.BorderBrush = m_versionTick.Fill = m_versionTitle.Foreground = gold;
            m_versionPlate.BorderThickness = new Thickness(3, 1, 1, 1);
            m_versionPlate.Background = new System.Windows.Media.SolidColorBrush(System.Windows.Media.Color.FromArgb(0x14, 0xF4, 0xC5, 0x52));
            m_versionTitle.Text = "Diagnostic build";
            m_purposeText.Text = m_diagnostic!.Note;
            m_purpose.Visibility = m_diagnostic.Note.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
            m_diagnostics.Visibility = Visibility.Visible;
            m_versionBox.Visibility = m_check.Visibility = m_updateLauncher.Visibility = Visibility.Collapsed;
            m_log.Write($"diagnostic build: {m_diagnostic.Name} | {m_diagnostic.Note.Replace("\n", " / ")}");
        }

        // Launch installs a missing mod by itself and asks about a different one, until the player keeps theirs. After that
        // this button is the only way to the mod the diagnostic build came with.
        void ShowDiagnosticInstall(bool different) {
            m_install.Visibility = different ? Visibility.Visible : Visibility.Collapsed;
            System.Windows.Controls.Grid.SetColumn(m_releasePage, different ? 1 : 0);
            m_releasePage.Margin = new Thickness(different ? 8 : 0, 8, 0, 0);
            m_releasePage.Width = different ? double.NaN : 152;
            m_releasePage.HorizontalAlignment = different ? HorizontalAlignment.Stretch : HorizontalAlignment.Left;
        }

        // ------------------------------------------------------------------------------------------------ status

        void Say(string text) {
            m_status.Text = text;
            m_status.ClearValue(System.Windows.Controls.TextBlock.ForegroundProperty);
        }

        // One status line that counts while a wait runs: redrawn in place about once a second, never logged. The window's
        // current one (m_ticker) is paused while a line the player must act on is up, and carries on after it.
        sealed class StatusTicker : IDisposable {
            readonly DispatcherTimer m_timer = new() { Interval = TimeSpan.FromSeconds(1) };
            readonly Stopwatch m_watch = Stopwatch.StartNew();
            readonly Action<TimeSpan> m_show;

            public StatusTicker(Action<TimeSpan> show) {
                m_show = show;
                m_timer.Tick += (_, _) => Show();
                Show();
                m_timer.Start();
            }

            void Show() => m_show(m_watch.Elapsed);
            public void Pause() => m_timer.Stop();

            public bool Live { get; private set; } = true;

            public void Resume() {
                if (Live) {
                    Show();
                    m_timer.Start();
                }
            }

            public void Dispose() {
                Live = false;
                m_timer.Stop();
            }
        }

        StatusTicker? m_ticker;

        StatusTicker Ticking(Action<TimeSpan> show) {
            m_ticker?.Dispose();
            return m_ticker = new StatusTicker(show);
        }

        // A line the player must act on: the launcher's warning colour, its first sentence in bold.
        void SayStressed(string act, string why) {
            m_status.Inlines.Clear();
            m_status.Inlines.Add(new System.Windows.Documents.Run(act) { FontWeight = FontWeights.Bold });
            m_status.Inlines.Add(new System.Windows.Documents.Run(" " + why));
            m_status.Foreground = (System.Windows.Media.Brush)FindResource("BrandGoldBrush");
        }

        void SayReady() {
            if (m_blocked.Length > 0) {
                Say(m_blocked);
            } else if (m_games.Count == 0) {
                Say("Halo: Campaign Evolved was not found. Install it and press Detect, or press Browse and pick its folder.");
            } else if (InVr) {
                SayVr();
            } else if (m_running != null) {
                Say("The game is already running, outside VR. At its main menu, press Enter VR or Ctrl+Shift+F9.");
            } else {
                Say("Connect your headset, then press Launch.");
            }
        }

        const string ConnectFirst = "The game is closed. Connect your headset, then press Launch.";

        void SayVr() {
            Say(m_vrState switch {
                VrState.Started => "In VR. Put your headset on.",
                VrState.NoHeadset => "VR did not start: your headset was not connected, so the game is running without VR. Press Quit game, connect your headset, then launch again.",
                VrState.Failed => "VR did not start, so the game is running without it. Press Quit game, then launch again. If it keeps happening, log.txt says why: on the Files and Help tab, press Open Global Directory, then open the HaloCampaignEvolved folder.",
                _ => "Entering VR. Put your headset on and wait for the title screen.",
            });

            if (m_vrState is VrState.NoHeadset or VrState.Failed) {
                m_status.Foreground = (System.Windows.Media.Brush)FindResource("BrandGoldBrush");
            }
        }

        // UEVR being in the game does not mean VR started, so its log decides what is said.
        VrState ReadVrState(int pid) {
            if (m_vrLog?.Pid != pid) {
                if (Game.StartTime(pid) is not { } started) {
                    return VrState.Starting;
                }

                m_vrLog = (pid, new VrLog(Path.Combine(ProfileFolder, "log.txt"), started, pid, VrLog.FindSteamVrLogs()));
            }

            return m_vrLog.Value.Log.Read();
        }

        bool InVr => m_running is { } game && (game.Pid == m_vrPid || UevrLink.Read()?.Pid == game.Pid);

        bool m_shownInVr; // what the status line last had to go by

        // Once a second, and after anything that changes what can be pressed.
        void Refresh() {
            var before = m_running;
            m_running = Game.FindRunning();

            if (before != null && m_running == null) {
                m_log.Write("the game exited");
                StarterLeftBehind(gameClosed: true);
                bool flat = m_vrState is VrState.NoHeadset or VrState.Failed;
                bool early = !flat && before.Value.Pid == m_vrPid && DateTime.Now - m_vrSince < TimeSpan.FromMinutes(1) && m_waitForMenu.IsChecked != true;
                m_vrPid = 0;

                if (m_busy.Length == 0) {
                    Say(m_vrState == VrState.NoHeadset ? ConnectFirst :
                        early ? "The game closed while it was starting. If it happens again, tick \"Wait for the main menu before entering VR\" and launch once more."
                              : "The game is closed. Press Launch to play again." + (m_aside is { Pending: true } ? " " + SetAsideNameFirst + " goes back in the game's folder in a moment." : ""));
                    m_saidComing = m_aside is { Pending: true };
                }
            } else if (before == null && m_running != null && m_busy.Length == 0) {
                SayReady(); // started outside the launcher
            }

            bool idle = m_busy.Length == 0 && m_package != null && !m_restart;
            bool running = m_running != null;
            bool vr = running && InVr;

            var state = vr ? ReadVrState(m_running!.Value.Pid) : VrState.Starting;

            if (state != m_vrState && vr) {
                m_log.Write(state switch {
                    VrState.Started => "VR started",
                    VrState.Starting => "VR is starting again",
                    _ => $"VR did not start ({state}): {m_vrLog?.Log.Reason}",
                });
            }

            // Also when something else than this launcher put the game into VR.
            if (vr != m_shownInVr || state != m_vrState) {
                (m_shownInVr, m_vrState) = (vr, state);

                if (vr && m_busy.Length == 0) {
                    SayReady();
                }
            }

            (m_launch.Content, m_action) = MainButton.State(m_busy, m_restart, running, vr ? DateTime.Now - m_vrSince : null, idle, Chosen != null);
            m_launch.IsEnabled = m_action != MainAction.None;
            m_quitGame.Visibility = running && !vr && m_busy.Length == 0 ? Visibility.Visible : Visibility.Collapsed; // in VR the big button does it
            m_gameBox.IsEnabled = m_browse.IsEnabled = m_detect.IsEnabled = m_busy.Length == 0 && !running && !m_restart;
            m_waitForMenu.IsEnabled = m_storeNotice.IsEnabled = m_busy.Length == 0;

            // Files can only be replaced while nothing uses them. A damaged copy can still be repaired by an update.
            bool still = m_busy.Length == 0 && !running && !m_restart;
            var version = m_versionBox.SelectedItem as VersionItem;
            m_install.IsEnabled = still && version != null && (m_package != null || m_updateLauncher.IsChecked == true);
            m_install.ToolTip = running ? "Close the game first." : null;
            m_versionBox.IsEnabled = m_busy.Length == 0 && !m_restart;
            m_check.IsEnabled = m_busy.Length == 0 && !m_restart && !m_checking;
            m_updateLauncher.IsEnabled = still && version?.Release?.Launcher != null && m_package?.LauncherTag != version.Tag;
            m_import.IsEnabled = still && m_package != null;
            m_gameDir.IsEnabled = GameFolder != null;
            HotKey(running && !vr && idle);

            if (m_busy.Length == 0 && !m_repairing && m_aside is { Pending: true } && DateTime.Now >= m_nextRepair) {
                _ = RepairSetAside();
            }
        }

        // Runs one thing at a time, with its failures shown rather than lost.
        async Task Busy(string label, string failure, Func<Task> work) {
            if (m_busy.Length > 0 || m_leaving) {
                return;
            }

            m_busy = label;
            m_saidComing = false;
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
                m_cancelLaunch.Visibility = m_download.Visibility = Visibility.Collapsed;
                Refresh();
            }
        }

        // ------------------------------------------------------------------------------------------ launch and VR

        async void Launch_Click(object sender, RoutedEventArgs e) {
            switch (m_action) {
                case MainAction.Launch: await Busy("Starting...", "The game could not be started.", LaunchGame); break;
                case MainAction.EnterVr: await EnterRunningGame(); break;
                case MainAction.QuitGame: await QuitGame(); break;
                case MainAction.CloseLauncher: Close(); break;
            }
        }

        // Enter VR or Ctrl+Shift+F9 on a game that is already running. The launcher cannot see where the game is, and entering
        // VR during a mission can hang it, so the player confirms the main menu once for each run of the game.
        async Task EnterRunningGame() {
            if (m_busy.Length > 0 || m_asking || m_running is not { } running || !ConfirmMainMenu(running.Pid)) {
                return;
            }

            await Busy("Entering VR...", "The game could not be put into VR.", async () => {
                if (m_running is { } game && game.Pid == running.Pid && await EnsureProfile()) {
                    await EnterVr(game.Pid);
                }
            });
        }

        int m_menuConfirmed; // the game process the player said was at its main menu
        bool m_asking;       // the question is up: the hotkey must not ask it twice

        bool ConfirmMainMenu(int pid) {
            if (pid == m_menuConfirmed) {
                return true;
            }

            m_asking = true;

            try {
                Activate(); // the hotkey arrives while the game is in front
                bool yes = PromptDialog.Show(this, "Is the game at its main menu?",
                    "Enter VR only at the main menu. Entering VR during a mission can hang the game, and anything since your last checkpoint is lost.",
                    "Enter VR", "Cancel") == 0;
                m_log.Write(yes ? "main menu confirmed for " + pid : "entering VR cancelled at the main-menu question");

                if (yes) {
                    m_menuConfirmed = pid;
                }

                return yes;
            } finally {
                m_asking = false;
            }
        }

        async Task LaunchGame() {
            var game = Chosen;

            if (game == null || !await EnsureProfile()) {
                return;
            }

            m_cancel = new CancellationTokenSource();
            m_cancelLaunch.Visibility = Visibility.Visible;
            m_log.Write("starting the game: " + game);
            int pid;

            if (game.Route == Route.Store) {
                if (await LaunchStore(game, m_cancel.Token) is not int started) {
                    return; // the player said no to the two starts
                }

                pid = started;
            } else {
                using (Ticking(elapsed => Say($"Starting Halo: Campaign Evolved ({game.Label})..." + Clock.Elapsed(elapsed)))) {
                    await Task.Run(() => Game.Start(game));
                    pid = await WaitForGame(game, m_cancel.Token);
                }
            }

            m_log.Write("game process: " + pid);
            m_cancelLaunch.Visibility = Visibility.Collapsed;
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

                await Task.Delay(100, cancel);
            }

            throw new LauncherException("Halo: Campaign Evolved did not appear within 3 minutes. Start it once without the launcher to check that it runs, then try again.");
        }

        void CancelLaunch_Click(object sender, RoutedEventArgs e) => m_cancel?.Cancel();

        // ------------------------------------------------------------------------------- the Xbox app's copy (Store)

        const string StoreTwoStartsHeading = "The game will start twice";

        const string StoreTwoStartsHide = "Don't show this again";

        string StoreTwoStartsText => StoreTwoStartsIntro + (m_waitForMenu.IsChecked == true
            ? "It can take a few minutes. The launcher shows each step here as it goes."
            : "It can take a few minutes. The launcher shows each step here as it goes. VR comes on about 40 seconds after the second start is up: stay at the title screen or main menu until then.");

        const string StoreTwoStartsIntro =
            "This happens only with the Xbox app / Game Pass copy of the game.\n\n" +
            "The launcher starts the game once, closes it, then starts it again:\n" +
            "\u2022  The first start picks up the game's licence from Windows.\n" +
            "\u2022  The second start runs the game without its anti-cheat, so VR can attach to it.\n\n" +
            "If the first start shows an anti-cheat error, or closes by itself, that is expected. If it stays open, the launcher may ask you to close it.\n\n";

        // Its packaged start always runs the anti-cheat, which keeps VR out, and its exe started with -noeac inside its
        // package finds a licence only for a few minutes after a packaged start. So: a packaged start first unless Windows
        // put a licence on the PC in the last 45 seconds and that start's anti-cheat starter still runs, then the exe with
        // -noeac. Between the two the keeper holds the package in use (Keeper). One attempt; a failure stops with a message.
        // Returns once that game has kept running for 40 seconds (WatchStoreGame). Null when the player declined the two starts.
        async Task<int?> LaunchStore(GameInstall game, CancellationToken cancel) {
            // Files an earlier run left out go back before anything starts. While that run's first start may still come up
            // they stay out, which is what the first start needs anyway.
            await Task.Run(() => m_aside!.LookFor(new[] { ModsAside.RealContent(game.Folder) }), cancel);

            if (m_aside!.Pending) {
                Say("Putting " + SetAsideName + " back in the game's folder...");

                await CloseFirstStart(cancel);

                if (await PutModsBack() is var back and not (ModsAside.Back.Done or ModsAside.Back.StartComing)) {
                    throw new LauncherException(WhyNotBack(back));
                }
            }

            var licensed = await Task.Run(StoreStart.LastLicenceUtc, cancel);
            bool starter = await Task.Run(() => Game.StarterAlive(game.Folder), cancel);
            bool one = !m_aside.Pending && StoreStart.OneStartIsEnough(licensed, DateTime.UtcNow, starter); // one start would play without the files
            m_log.Write("Xbox app copy: last licence " + (licensed is { } at ? at.ToString("u") : "none in the last hour") + (starter ? ", its anti-cheat starter is running" : ", no anti-cheat starter is running") + (one ? ": one start" : ": two starts"));
            var step = "";
            DateTime? firstStart = null;

            // The notice shows before every two-start launch until the player ticks "Don't show this again"; the
            // launcher's own tick box under Launch brings it back. The step lines below show every time either way.
            if (!one && !m_settings.HideStoreTwoStarts) {
                bool hide = false;
                int choice = PromptDialog.Show(this, StoreTwoStartsHeading, StoreTwoStartsText, new[] { "Start the game", "Cancel" }, StoreTwoStartsHide, ref hide);

                if (hide) {
                    m_settings.HideStoreTwoStarts = true;
                    m_settings.Save(Folder);
                    m_log.Write("the player hid the two-start notice");
                    StoreNoticeBox();
                }

                if (choice != 0) {
                    m_log.Write("the player cancelled the two starts");
                    Say("Not started.");
                    return null;
                }
            }

            ++m_storeRuns; // from here this launch sees to late games itself
            var asked = DateTime.Now;
            var run = new StoreRun();
            Process? shell = null;
            using var joining = CancellationTokenSource.CreateLinkedTokenSource(cancel);
            var keeper = Task.CompletedTask;

            try {
                if (one) {
                    // The starter is there now, but the player can close it while Windows brings the game up. No need to
                    // wait for the keeper: it joins meanwhile.
                    keeper = StartKeeper(game, DateTime.MinValue, joining.Token);
                } else {
                    await CloseCrashReporters(game, cancel);
                    await CloseFirstStart(cancel); // an earlier launch's, if it came up only now
                    await FirstMayCome(game);
                    (run.Reserved, run.Earlier) = (true, m_aside.Start);
                    await SetModsAside(game, cancel);
                    firstStart = await StoreLicence(game, run, cancel);

                    if (m_aside.Pending) {
                        // Without a keeper the starter would have to stay for step 2, and the files cannot go back beside it.
                        if (m_keeper is not { Alive: true }) {
                            throw new LauncherException("The launcher could not keep the first start going long enough to put " + SetAsideName + " back for the second one, so it stopped here. Press Launch to try again.");
                        }

                        await PutModsBackForStepTwo(cancel);
                    }

                    step = "Step 2 of 2: ";

                    // The licence lasts only minutes, and step 2's game checks it about 2 minutes after step 2 starts. If
                    // closing step 1's game took long (the player had to), it is too old by then, and the game would quit
                    // with a message blaming the licence for the wrong reason. Normally step 2 starts within ~20 s of it.
                    if (await Task.Run(StoreStart.LastLicenceUtc, cancel) is { } got && !StoreStart.LicenceUsableForStepTwo(got, DateTime.UtcNow)) {
                        m_log.Write("the licence from " + got.ToString("u") + " is too old to start step 2");
                        throw new LauncherException("Closing the first start took too long, so the licence it picked up is too old for the second start. Press Launch again.");
                    }
                }

                m_log.Write("starting step 2: keeper " + (m_keeper is { Alive: true } ? "alive" : "none") + ", anti-cheat starter " + (Game.StarterAlive(game.Folder) ? "alive" : "gone"));
                var startedAt = DateTime.Now;
                int pid;

                using (Ticking(elapsed => Say(step + "starting the game without its anti-cheat. Windows can take up to 2 minutes to bring it up..." + Clock.Elapsed(elapsed)))) {
                    run.SecondPending = true;
                    shell = await Task.Run(() => StoreStart.StartInPackage(game), cancel);
                    var said = shell.StandardError.ReadToEndAsync();
                    _ = shell.StandardOutput.ReadToEndAsync();
                    pid = await WaitForStoreGame(game, run, shell, said, startedAt, cancel);
                    run.SecondPending = false;
                    m_aside.Start = null; // a late step-1 game is closed by WatchStoreGame from here
                }

                // A countdown to the end of the keep-running check: VR goes in then, unless the player enters VR by hand.
                using (Ticking(elapsed => Say(step + (m_waitForMenu.IsChecked == true
                           ? "the game is up. Checking that it keeps running... " + Clock.SecondsLeft(StoreKeepsRunning, elapsed) + " s"
                           : "the game is up. VR comes on in " + Seconds(Clock.SecondsLeft(StoreKeepsRunning, elapsed)) + ", once the launcher has checked that it keeps running. Stay at the title screen or main menu until then.")))) {
                    await WatchStoreGame(pid, one, game, firstStart, cancel);
                }

                return pid;
            } catch (Exception ex) {
                try {
                    if (shell is { HasExited: false }) {
                        shell.Kill();
                    }
                } catch (Exception gone) when (gone is InvalidOperationException or Win32Exception) {
                    // gone already
                }

                if (run.Reserved) {
                    m_aside.Start = run.Earlier; // stopped before Windows was asked
                }

                // Whatever stopped the launch, a start Windows is still working on would bring the game up later without VR.
                if (await FirstMayCome(game) || run.SecondPending) {
                    _ = CloseAfterStop(game, asked, ex is OperationCanceledException, run.SecondPending);
                }

                throw;
            } finally {
                shell?.Dispose();
                joining.Cancel();
                await keeper;
                EndKeeper();

                // Step 1 stopped with the files still out. Whatever may not or cannot go back now, Refresh tries again.
                if (m_aside.Pending) {
                    await CloseFirstStart();
                    await PutModsBack();
                }
            }
        }

        // ------------------------------------------------------- another mod's files, out of the way during step 1

        int m_storeRuns;        // launches of the Xbox app's copy so far: a new one takes over from CloseAfterStop
        int m_lateStarts;       // stopped launches whose game may still come up (CloseAfterStop)
        bool m_saidComing;      // the status line says that the files go back later
        bool m_repairing;       // RepairSetAside is at it
        DateTime m_nextRepair;  // when Refresh may try again
        bool m_sessionEnding;   // Windows is shutting down: no questions

        string SetAsideName => m_aside?.Where?.Name ?? ModsAside.OtherMod;

        string SetAsideNameFirst => SetAsideName is ModsAside.OtherMod ? "Your other mod" : SetAsideName; // as the first word of a sentence

        // Step 1 runs the anti-cheat, and the game must be as the Xbox app installed it then. Nothing happens, and nothing
        // is said, when no other mod is in this copy. Files that are out already stay out.
        async Task SetModsAside(GameInstall game, CancellationToken cancel) {
            var content = await Task.Run(() => ModsAside.RealContent(game.Folder));
            var found = await Task.Run(() => ModsAside.Find(content));

            if (found.Count == 0 && !m_aside!.Pending) {
                return;
            }

            var name = found.Count > 0 ? ModsAside.NameOf(found) : SetAsideName;

            using (Ticking(elapsed => Say("Step 1 of 2: moving " + name + " aside while the Xbox app checks your licence..." + Clock.Elapsed(elapsed)))) {
                await Task.Run(() => m_aside!.SetAside(content, DateTime.UtcNow));
            }

            cancel.ThrowIfCancellationRequested();
        }

        // Puts the files back if they may go back now; ModsAside.PutBack decides.
        async Task<ModsAside.Back> PutModsBack() {
            if (m_aside is not { Pending: true } aside) {
                return ModsAside.Back.Done;
            }

            var back = await Task.Run(() => aside.PutBack(DateTime.UtcNow));
            KeepNote();
            return back;
        }

        // What to tell the player when they could not.
        string WhyNotBack(ModsAside.Back back) => back switch {
            ModsAside.Back.GameUp => "The game or its anti-cheat window is still open, and " + SetAsideName + "'s files can only go back in the game's folder once it is gone. Close it, then press Launch again. " +
                                     "If you see no window, end start_protected_game.exe in Task Manager.",
            ModsAside.Back.StartComing => "Windows may still be bringing up the first start of the game, so " + SetAsideName + "'s files stay out of the game's folder for now. The launcher puts them back by itself in a few minutes.",
            ModsAside.Back.InUse => ModsAside.OtherLauncher,
            _ => m_aside!.StillAside(),
        };

        // Whether the last normal start may still bring the game up, after a look at what is there now.
        Task<bool> FirstMayCome(GameInstall game) => Task.Run(() => m_aside!.StartMayCome(game.Folder, DateTime.UtcNow));

        string m_asideNote = ""; // files that stay out for good, and where: shown under the game from then on

        void KeepNote() {
            if (m_aside?.TakeNote() is string note) {
                m_asideNote = note;
                GameNote(null);
            }
        }

        // Closes the game and the anti-cheat starter of the start the files were moved out for, and of no other. Never with
        // step 2 still to come unless the keeper is there: step 2 needs one of them.
        async Task CloseFirstStart(CancellationToken cancel = default) {
            if (m_aside?.Where is { } where) {
                await Game.CloseNormalStart(where.Content, where.Since, m_log.Write, cancel);
            }
        }

        // Between the two starts, with the keeper up: closes what is left of step 1 and puts the files back, for as long as
        // the licence allows.
        async Task PutModsBackForStepTwo(CancellationToken cancel) {
            var name = SetAsideName;
            var waited = Stopwatch.StartNew();

            using (Ticking(elapsed => Say("Step 1 of 2: putting " + name + " back in the game's folder..." + Clock.Elapsed(elapsed)))) {
                while (true) {
                    await CloseFirstStart(cancel);

                    var back = await PutModsBack();

                    if (back == ModsAside.Back.Done) {
                        return;
                    }

                    if (waited.Elapsed > TimeSpan.FromSeconds(20)) {
                        throw new LauncherException(WhyNotBack(back));
                    }

                    await Task.Delay(500, cancel);
                }
            }
        }

        readonly LeftoverStarter m_leftover = new();

        // Files left out by a run that was cut short. Never closes a game: with one up, Refresh asks again later. Only an
        // anti-cheat starter that was left behind is closed.
        async Task RepairSetAside() {
            if (m_repairing) {
                return;
            }

            m_repairing = true;

            try {
                var back = await PutModsBack();

                if (back == ModsAside.Back.GameUp && m_busy.Length == 0 && m_lateStarts == 0 && await Task.Run(() => StarterLeftBehind(gameClosed: false)) && m_busy.Length == 0) {
                    await CloseFirstStart();
                    back = await PutModsBack();
                }

                if (back == ModsAside.Back.Done && m_saidComing && m_busy.Length == 0) {
                    m_saidComing = false;
                    SayReady();
                }
            } finally {
                m_repairing = false;
                m_nextRepair = DateTime.Now.AddSeconds(5);
            }
        }

        bool StarterLeftBehind(bool gameClosed) {
            if (m_aside?.Where is not { } where) {
                return false;
            }

            var games = Game.RunningPids();
            var starters = Game.NormalStart(where.Content, where.Since).Except(games);

            // Two threads ask.
            lock (m_leftover) {
                return m_leftover.Look(starters, gameClosed || games.Any(), DateTime.UtcNow);
            }
        }

        const string AsideForGood = "Some mod files stay out of the game's folder";

        bool m_leaving, m_mayClose; // the window waits for the files to go back; it has waited

        // The launcher is being closed with the files out. `ours`: during its own step 1, so what that started is closed. A
        // start that may still come up is not waited for: the files stay out, and the next launcher puts them back.
        async Task PutModsBackAndClose(bool ours) {
            var name = SetAsideName;
            Say("Putting " + name + " back in the game's folder, then closing...");

            try {
                await Task.Delay(100); // a window cannot be closed from its own Closing event

                if (ours) {
                    await CloseFirstStart();
                }

                var back = await PutModsBack();

                if (back == ModsAside.Back.StartComing) {
                    PromptDialog.Show(this, "Some mod files are still set aside",
                        "Windows may still be bringing the game up, so " + name + "'s files stay out of the game's folder for now. They go back when you next open this launcher.\n\nUntil then they are safe in " + m_aside?.Where?.Aside + ".");
                } else if (back != ModsAside.Back.Done) {
                    PromptDialog.Show(this, "Some mod files are still set aside",
                        "The game is still open, or something else is using its folder, so " + name + "'s files could not go back in yet. Close the game, then open this launcher again: it puts them back as it starts.");
                } else if (m_asideNote.Length > 0) {
                    PromptDialog.Show(this, AsideForGood, m_asideNote);
                }
            } finally {
                m_mayClose = true;
                Close();
            }
        }

        // --------------------------------------------------------------------------------- the keeper (Core\Keeper.cs)

        Keeper? m_keeper; // up in the game's package, between step 1 and the end of step 2's start

        void EndKeeper() {
            m_keeper?.Dispose();
            m_keeper = null;
        }

        // Waits for step 1's game or starter, then has a keeper join it. m_keeper is set only once it is up. Without one the
        // launch goes on as it can: the starter, left alone, may do the same job.
        async Task StartKeeper(GameInstall game, DateTime since, CancellationToken cancel) {
            Keeper? keeper = null;

            try {
                while ((await Task.Run(() => Game.NormalStart(game.Folder, since), cancel)).Count == 0) {
                    await Task.Delay(300, cancel);
                }

                keeper = await Task.Run(() => new Keeper(game, m_log.Write));

                // Nothing waits for this alone: KeeperFirst and the launch itself give up on it sooner.
                if (await keeper.WaitUp(TimeSpan.FromMinutes(2), cancel)) {
                    (m_keeper, keeper) = (keeper, null);
                }
            } catch (OperationCanceledException) {
                // the launch stopped, or step 1 brought nothing up
            } catch (Exception ex) {
                m_log.Write("no keeper: " + ex.Message);
            } finally {
                keeper?.Dispose();
            }
        }

        // A crash reporter the game left behind keeps the package in use, and Windows would refuse step 1.
        async Task CloseCrashReporters(GameInstall game, CancellationToken cancel) {
            foreach (var pid in await Task.Run(() => Game.CrashReporters(game.Folder), cancel)) {
                Say("Step 1 of 2: closing the crash report the game left open...");
                m_log.Write("closing the game's leftover crash reporter: " + pid);

                if (!await Game.Close(pid, TimeSpan.FromSeconds(3), m_log.Write, cancel, TimeSpan.FromSeconds(5))) {
                    m_log.Write("it did not close: " + pid);
                }
            }
        }

        // SecondPending: step 2 was asked of Windows, and its game has not been dealt with. For step 1's that is
        // ModsAside.Start. Reserved: that one counts as asked for since the files went out, and Windows has not been asked
        // yet; Earlier: what it was before.
        sealed class StoreRun {
            public bool SecondPending, Reserved;
            public NormalStart? Earlier;
        }

        // A stopped launch (Cancel, or a failure) cannot stop a start Windows is already working on: the game would still
        // come up a minute or two later, without VR. So for as long as either start may still bring one up, a game of the Xbox
        // app's copy that started after Launch was pressed is closed (Game.IsLateGame says which); after Cancel the status
        // line says so first. Only that copy's own exe is closed, never Steam's. Whatever button the player presses next, this
        // goes on, until a new launch of this copy starts the game itself and sees to it, or the launcher is closed
        // (accepted: the player then sees the game come up and can close it; another mod's files stay out for it).
        async Task CloseAfterStop(GameInstall game, DateTime since, bool cancelled, bool second) {
            int launch = m_storeRuns;
            ++m_lateStarts;

            try {
                await CloseLateGames(game, since, cancelled, second, launch);

                // Another mod's files that step 1 had out go back now, unless a new launch is seeing to that itself.
                if (m_storeRuns == launch) {
                    await CloseFirstStart();
                }

                if (m_storeRuns == launch) {
                    await PutModsBack();
                }
            } finally {
                --m_lateStarts;
            }
        }

        async Task CloseLateGames(GameInstall game, DateTime since, bool cancelled, bool second, int launch) {
            m_log.Write("launch stopped: a game Windows was already starting is closed if it turns up");
            bool told = !cancelled;
            var waited = Stopwatch.StartNew();
            await Task.Delay(500);

            while (true) {
                bool first = await FirstMayCome(game);
                second &= waited.Elapsed < NormalStart.ComesWithin;

                if (m_storeRuns != launch || !first && !second) {
                    return;
                }

                if (!told && m_busy.Length == 0) {
                    told = true;
                    Say("Stopped. Windows may still bring the game up in the next few minutes; if it does, the launcher closes it." +
                        (m_aside!.Pending ? " " + SetAsideNameFirst + " goes back in the game's folder after that." : ""));
                }

                // A game the anti-cheat accepted may not tell its start time; Launch only runs with no game up, so it is ours.
                int late = Game.RunningPids().FirstOrDefault(pid => Game.IsStoreGame(pid, game) && Game.IsLateGame(Game.CommandLine(pid), cancelled, first, second) &&
                                                                    (Game.StartTime(pid) is not { } began || began >= since));

                if (late != 0) {
                    bool ofSecond = !first || Game.IsSecondStart(Game.CommandLine(late));
                    m_log.Write("closing the game that came up after the launch stopped: " + late);

                    if (!await Game.Close(late, TimeSpan.FromSeconds(10), m_log.Write)) {
                        m_log.Write("it did not close: " + late);
                        SayStressed("Close the game window that just opened.", "Launch was stopped, and that game did not close by itself.");
                        return;
                    }

                    if (m_busy.Length == 0 && (cancelled || !ofSecond)) {
                        told = true;
                        Say(cancelled ? "Stopped. The game that was already starting has been closed." : "The game that was still starting has been closed. Press Launch to try again.");
                    }

                    if (ofSecond) {
                        second = false;
                    } else if (m_storeRuns == launch) {
                        m_aside!.Start = null;
                    }
                } else if (first && m_aside!.Pending) {
                    await CloseFirstStart(); // its starter alone: closed, it brings no game up, and the files can go back
                }

                await Task.Delay(1000);
            }
        }

        static string Seconds(int count) => count == 1 ? "1 second" : count + " seconds";

        static readonly TimeSpan StoreKeepsRunning = TimeSpan.FromSeconds(40); // the keep-running check before VR

        // Goes with advice to start the game from the Xbox app: that start runs the anti-cheat, which wants the game without other mods.
        string XboxStartNote(GameInstall game) => m_aside!.Pending || ModsAside.Find(ModsAside.RealContent(game.Folder)).Count > 0
            ? " Take other mods out of the game first; for MJOLNIR, choose Set Aside Mods for Protected Play in its launcher." : "";

        static string StoreQuitAdvice(bool one) => one
            ? "The game closed by itself right after it started: the licence from the last start had already run out. Press Launch again; the launcher will start the game twice this time."
            : "The game closed by itself right after it started. Press Launch to try once more. If it keeps happening, start the game from the Xbox app once to check that it runs.";

        // The Xbox app copy's game, for its first 40 seconds, BEFORE VR goes in. Two reasons, and both are why VR waits:
        // - Without a licence the game quits about 20 seconds in. Injecting into it first would only hide why it quit.
        // - VR going in later on this copy is what has been tested: every run so far injected after this check, at or
        //   near the main menu. Going in while the game is still starting is the riskier time (the launcher's own advice
        //   for a game that closes while starting is "Wait for the main menu"), and it has not been tried on this copy.
        //   Keep this wait unless runs on this copy show earlier injection is just as reliable.
        // Meanwhile it closes step 1's game if it turns up late (never this one). Once the game is past its start, and not a
        // moment sooner, it ends the keeper and asks step 1's anti-cheat starter to close its leftover error window, as its
        // Exit button would: until then one of the two has to be there, or the game quits.
        async Task WatchStoreGame(int pid, bool one, GameInstall game, DateTime? firstStart, CancellationToken cancel) {
            var alive = Stopwatch.StartNew();

            while (alive.Elapsed < StoreKeepsRunning) {
                await Task.Delay(1000, cancel);

                foreach (var other in Game.RunningPids().Where(other => other != pid)) {
                    await CloseExtraGame(other, cancel);
                }

                if (alive.Elapsed >= StoreStart.PastItsStart) {
                    EndKeeper();

                    if (firstStart is { } began) {
                        foreach (var line in Game.CloseStarterWindows(game, began)) {
                            m_log.Write(line);
                        }
                    }
                }

                if (!Game.IsRunning(pid)) {
                    m_log.Write("the game quit " + (int)alive.Elapsed.TotalSeconds + " s after it appeared");
                    throw new LauncherException(StoreQuitAdvice(one) + (one ? "" : XboxStartNote(game)));
                }
            }
        }

        // Step 1: the packaged start, until Windows reports the licence; then whatever game it brought up is closed.
        // Returns when it started, in local time, so step 1's own anti-cheat starter can be told apart later.
        async Task<DateTime> StoreLicence(GameInstall game, StoreRun run, CancellationToken cancel) {
            const string step = "Step 1 of 2: ";
            var since = DateTime.UtcNow;
            var startedLocal = since.ToLocalTime();
            // Windows may have a question first (signed in on another device, the game is already running), in a window that
            // can sit behind this one. The game comes up, if at all, only after the answer.
            // Showing: a message is up now. Asking: it has stayed, so the player is told. Asked: that has happened.
            bool showing = false, asking = false, asked = false;
            var clock = new LicenceClock();
            var waiting = new Stopwatch();
            const string answer = "Windows is showing an Xbox message about the game. Answer it, and the launch goes on...";
            using var licenceWait = Ticking(elapsed => Say(step + (asking ? answer + Clock.Elapsed(elapsed)
                : "starting the game the usual Xbox way, so Windows picks up its licence. An anti-cheat message, or the game closing by itself, is expected here..." + Clock.Elapsed(clock.Waited(waiting.Elapsed), LicenceClock.Limit))));
            m_aside!.Start = NormalStart.At(since);
            run.Reserved = false;

            try {
                await Task.Run(() => Game.StartStoreNormally(game), cancel);
            } catch (LauncherException) {
                m_aside.Start = run.Earlier; // Windows refused on the spot: nothing comes of it
                throw;
            }

            using var looking = CancellationTokenSource.CreateLinkedTokenSource(cancel);
            var keeper = StartKeeper(game, startedLocal, looking.Token);
            using var step1 = CancellationTokenSource.CreateLinkedTokenSource(cancel);
            var question = WatchForQuestion(step1.Token);

            try {
                await PickUpLicence();
            } finally {
                looking.Cancel();
                step1.Cancel();
                await keeper;
                await question;
            }

            return startedLocal;

            // The same window also shows the game's picture while a start goes well, so only one that stays counts.
            async Task WatchForQuestion(CancellationToken over) {
                var up = Stopwatch.StartNew();

                try {
                    while (true) {
                        var (asks, came) = await Task.Run(() => (Game.GamingServicesAsks(), Game.NormalStart(game.Folder, startedLocal).Count > 0), over);
                        m_aside.Look(since, came);
                        showing = asks && !came;

                        if (showing) {
                            m_aside.WaitsForAnswer(DateTime.UtcNow);
                        } else {
                            up.Restart();
                        }

                        if (asking != up.Elapsed > TimeSpan.FromSeconds(5)) {
                            asking = !asking;
                            asked = true;
                            m_log.Write(asking ? "an Xbox message window is up and the game is not: waiting for the player's answer" : "the Xbox message window is gone, or the game came up");
                        }

                        await Task.Delay(1000, over);
                    }
                } catch (OperationCanceledException) {
                    // step 1 is over
                }
            }

            // The keeper has to join before anything of step 1 is closed. When step 1 has nothing up, none is coming.
            async Task KeeperFirst() {
                if (!keeper.IsCompleted && (await Task.Run(() => Game.NormalStart(game.Folder, startedLocal), cancel)).Count > 0) {
                    await Task.WhenAny(keeper, Task.Delay(TimeSpan.FromSeconds(25), cancel));
                }

                looking.Cancel();
                await keeper;

                if (m_keeper != null) {
                    m_aside.Look(since, true); // it only joins a start that is up
                }

                // The licence took long: a second keeper takes over from the first while step 1 is still up.
                if (m_keeper is { Old: true } old) {
                    using var soon = CancellationTokenSource.CreateLinkedTokenSource(cancel);
                    soon.CancelAfter(TimeSpan.FromSeconds(20));
                    await StartKeeper(game, startedLocal, soon.Token);

                    if (m_keeper != old) {
                        old.Dispose();
                    }
                }

                cancel.ThrowIfCancellationRequested();
            }

            async Task PickUpLicence() {
                waiting.Start();

                // The licence's short life counts from when it is installed, so waiting longer here costs nothing.
                if (!await StoreStart.WaitForLicence(since, () => clock.Over(waiting.Elapsed, showing), cancel)) {
                    // Four minutes on, this start's game is up if it is coming at all, and the advice is to start the game from
                    // the Xbox app to check it: nothing is left for the clean-up after a stopped launch to close. After a
                    // message that is not certain, so then the start keeps the time it has left (NormalStart).
                    if (!asked && !showing) {
                        m_aside.Start = null;
                    }

                    ThrowIfRefused();
                    throw new LauncherException("Windows did not report a licence for the game within 4 minutes of starting it. Start the game once from the Xbox app to check that it runs, then press Launch again." + XboxStartNote(game));
                }

                m_log.Write("licence installed");
                licenceWait.Dispose();
                using var closing = Ticking(elapsed => Say(step + (asking ? answer : "licence picked up. Closing that start of the game...") + Clock.Elapsed(elapsed)));
                var waited = Stopwatch.StartNew();
                var unanswered = Stopwatch.StartNew();

                // The anti-cheat's start may still be bringing the game up; give it a moment to appear, then close it. A
                // question from Windows gets as long as the licence did, and the moment starts again after the answer.
                while (waited.Elapsed < TimeSpan.FromSeconds(15)) {
                    if (asking && unanswered.Elapsed < LicenceClock.Limit) {
                        waited.Restart();
                    }

                    if (Game.FindRunning() is { } first) {
                        bool earlier = Game.StartTime(first.Pid) is { } began && began < startedLocal; // a stopped launch's, late
                        await KeeperFirst();
                        await CloseExtraGame(first.Pid, cancel);

                        if (!earlier) {
                            m_aside.Start = null; // come and gone
                        }

                        return;
                    }

                    await Task.Delay(500, cancel);
                }

                await KeeperFirst(); // the starter alone, or nothing
                ThrowIfRefused();
            }

            // Windows would not start the game, and has said so.
            void ThrowIfRefused() {
                if (m_keeper == null && Game.NormalStart(game.Folder, startedLocal).Count == 0 && (asked || Game.GamingServicesAsks())) {
                    m_log.Write("step 1 brought nothing up, and an Xbox message window is or was showing");
                    throw new LauncherException("Windows did not start the game, and its Xbox message says why. Answer or close that message, then press Launch again. If it says the game is already running and none is open, restart the PC.");
                }
            }
        }

        // Closes a game the anti-cheat started (step 1's). If the launcher cannot close it (a game the anti-cheat accepted
        // may refuse it), the player is asked to, and the launcher carries on as soon as it is gone. Cancel works throughout.
        async Task CloseExtraGame(int pid, CancellationToken cancel) {
            m_log.Write("closing the game the anti-cheat started: " + pid);

            // Short automatic tries (step 1's game took about 6 s to close here), so a player who has to close it keeps most
            // of the minute the licence allows before step 2.
            if (await Game.Close(pid, TimeSpan.FromSeconds(8), m_log.Write, cancel, afterEnd: TimeSpan.FromSeconds(5))) {
                return;
            }

            m_log.Write("it did not close; asking the player to close it: " + pid);
            var before = m_status.Text;
            var outer = m_ticker;
            outer?.Pause();
            var limit = TimeSpan.FromMinutes(5);

            try {
                using (m_ticker = new StatusTicker(elapsed => SayStressed("Close the game window that just opened (the first start).",
                           "It did not close by itself. The launcher carries on as soon as it is gone." + Clock.Elapsed(elapsed, limit)))) {
                    Game.BringToFront(pid);

                    if (!await Game.WaitGone(pid, limit, cancel)) {
                        throw new LauncherException("The game from the first start is still open. Close it, or end HaloCampaignEvolved.exe in Task Manager, then press Launch again.");
                    }
                }
            } finally {
                m_ticker = outer;
            }

            m_log.Write("the player closed it: " + pid);

            if (outer is { Live: true }) {
                outer.Resume();
            } else {
                Say(before);
            }
        }

        // Step 2's game: this copy's exe, started after `startedAt`, asked to run without the anti-cheat (its command line
        // says -noeac; when that cannot be read, not protected decides), and open to UEVR. Any other copy that turns up,
        // such as step 1's game arriving late, is closed, never taken; time the player spends closing it is not counted
        // against step 2's 4 minutes, and one last look is taken before giving up.
        async Task<int> WaitForStoreGame(GameInstall game, StoreRun run, Process shell, Task<string> said, DateTime startedAt, CancellationToken cancel) {
            var budget = TimeSpan.FromMinutes(4);
            var waited = Stopwatch.StartNew();

            while (waited.Elapsed < budget) {
                if (shell.HasExited && shell.ExitCode != 0) {
                    var why = (await said).Trim();
                    m_log.Write("Invoke-CommandInDesktopPackage failed: " + why.Replace("\r", " ").Replace("\n", " | "));
                    run.SecondPending = false; // Windows did not take it: no game is coming from it
                    throw new LauncherException(StoreStart.PackageFailure(why));
                }

                var (take, other, note) = await Task.Run(() => FindStepTwoGame(game, startedAt), cancel);

                if (take is int pid) {
                    m_log.Write(note);
                    return pid;
                }

                if (other is int extra) {
                    var closing = Stopwatch.StartNew();
                    await CloseExtraGame(extra, cancel);
                    budget += closing.Elapsed;
                }

                await Task.Delay(500, cancel);
            }

            if (await Task.Run(() => FindStepTwoGame(game, startedAt), cancel) is { Take: int last } found) {
                m_log.Write(found.Note + " (found at the last look)");
                return last;
            }

            throw new LauncherException("The game did not appear within 4 minutes of starting it without its anti-cheat. Press Launch to try again.");
        }

        // Step 2's game if it is up (Take, with a line for the log), else another copy of this game to close (Other).
        static (int? Take, int? Other, string Note) FindStepTwoGame(GameInstall game, DateTime startedAt) {
            int? other = null;

            foreach (var pid in Game.RunningPids().Where(pid => Game.IsStoreGame(pid, game))) {
                bool late = Game.StartTime(pid) is { } began && began < startedAt;
                bool? asksNoAntiCheat = Game.CommandLine(pid) is { } line ? Game.AsksNoAntiCheat(line) : null;

                if (!late && asksNoAntiCheat != false && Game.CanLoadInto(pid) != Game.Access.Protected) {
                    return (pid, null, "step 2's game: " + pid + (asksNoAntiCheat == true ? ", started with " + Game.NoAntiCheat : ", command line unreadable"));
                }

                other ??= pid;
            }

            return (null, other, "");
        }

        const string ProtectedAdvice =
            "Halo: Campaign Evolved is running with its anti-cheat, which keeps VR out. Close the game, then start it with Launch here: " +
            "the launcher starts it without the anti-cheat. Starting it from Steam, the Xbox app or the Start menu turns the anti-cheat on.";

        const string AdminAdvice = "The game runs as administrator, and the launcher does not. Close the game and start it normally.";

        async Task EnterVr(int pid) {
            Say("Entering VR...");
            var access = await Task.Run(() => Game.CanLoadInto(pid));
            m_log.Write("access to the game: " + access);

            if (access == Game.Access.Protected) {
                throw new LauncherException(ProtectedAdvice);
            }

            if (access == Game.Access.Elevated) {
                throw new LauncherException(AdminAdvice);
            }

            ConfigFile.Set(ConfigPath, "Frontend_RequestedRuntime", "openxr_loader.dll");

            try {
                await Injection.Run(m_package!, pid, m_log.Write);
            } catch (LauncherException ex) when (ex.Message.Contains("(5)")) { // access denied, by its number: the words are in Windows' language
                bool shielded = await Task.Run(() => Game.CanLoadInto(pid)) == Game.Access.Protected;
                throw new LauncherException(ex.Message + "\n\n" + (shielded ? ProtectedAdvice : "If the game runs as administrator, close it and start it normally."), false, ex);
            }

            m_vrPid = pid;
            m_vrSince = DateTime.Now;
            Refresh();
            bool reported = false;

            for (int i = 0; i < 100 && !reported; ++i) {
                reported = UevrLink.Read()?.Pid == pid;
                await Task.Delay(100);
            }

            if (await Task.Run(Game.FindRunning) == null) {
                throw new LauncherException("The game closed while it was starting. If it happens again, tick \"Wait for the main menu before entering VR\" and launch once more.");
            }

            m_log.Write(reported ? "UEVR is running in the game" : "UEVR was loaded, but has not reported itself yet");
            SayVr();
            _ = FocusGame(pid);
        }

        // Once, when the game has a window to bring forward.
        async Task FocusGame(int pid) {
            for (int i = 0; i < 120 && !Game.BringToFront(pid); ++i) {
                await Task.Delay(500);
            }
        }

        async void QuitGame_Click(object sender, RoutedEventArgs e) => await QuitGame();

        async Task QuitGame() {
            if (m_running is not { } game ||
                PromptDialog.Show(this, "Quit the game?", "Halo: Campaign Evolved closes at once. Anything since your last checkpoint is lost.", "Quit game", "Cancel") != 0 ||
                m_running?.Pid != game.Pid) { // it closed by itself meanwhile
                return;
            }

            await Busy("Closing...", "The game could not be closed.", async () => {
                m_log.Write("the player asked to quit the game");
                var closed = m_vrState == VrState.NoHeadset ? ConnectFirst : "The game is closed. Press Launch to play again.";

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
                } catch (OperationCanceledException) {
                    throw new LauncherException("The game was told to close, but is still there after 10 seconds. Give it a moment. If it stays, end HaloCampaignEvolved.exe in Task Manager, or restart the PC.");
                }

                m_vrPid = 0; // closed on purpose, so not "it closed while it was starting"
                Say(closed);
            });
        }

        void WaitForMenu_Click(object sender, RoutedEventArgs e) {
            m_settings.WaitForMenu = m_waitForMenu.IsChecked == true;
            m_settings.Save(Folder);
        }

        // Only the Xbox app's copy starts twice, so only its players see the box that brings the notice back.
        void StoreNoticeBox() {
            m_storeNotice.IsChecked = !m_settings.HideStoreTwoStarts;
            m_storeNotice.Visibility = Chosen?.Route == Route.Store ? Visibility.Visible : Visibility.Collapsed;
        }

        void StoreNotice_Click(object sender, RoutedEventArgs e) {
            m_settings.HideStoreTwoStarts = m_storeNotice.IsChecked != true;
            m_settings.Save(Folder);
        }

        // ---------------------------------------------------------------------------------------- game installations

        void FindGames(string choose) {
            m_games = Game.Detect(m_settings.GameFolders);
            m_games.ForEach(g => m_log.Write("found the game: " + g));
            m_gameBox.ItemsSource = m_games;
            m_gameBox.SelectedIndex = Math.Max(m_games.FindIndex(g => Game.SameFolder(g.Folder, choose)), m_games.Count > 0 ? 0 : -1);
            GameNote(null);
        }

        void GameNote(string? text) {
            text ??= Chosen == null ? "No installation found." :
                     Chosen.Route == Route.Direct ? "Neither Steam nor the Xbox app lists this copy, so its own program is started. Only copies from Steam and the Xbox app are tested and supported." : "";
            text = string.Join("\n", new[] { text, m_asideNote }.Where(part => part.Length > 0));
            m_gameNote.Text = text;
            m_gameNote.Visibility = text.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
        }

        void Game_SelectionChanged(object sender, SelectionChangedEventArgs e) {
            GameNote(null);
            StoreNoticeBox();

            if (Chosen != null && m_gameBox.IsDropDownOpen) {
                m_settings.Game = Chosen.Folder;
                m_settings.Save(Folder);
                Refresh();
            }
        }

        void Detect_Click(object sender, RoutedEventArgs e) {
            FindGames(Chosen?.Folder ?? m_settings.Game);
            Refresh();
            SayReady();
        }

        async void Browse_Click(object sender, RoutedEventArgs e) {
            using var dialog = new System.Windows.Forms.FolderBrowserDialog {
                Description = "Choose the folder Halo: Campaign Evolved is installed in", UseDescriptionForTitle = true, ShowNewFolderButton = false,
                SelectedPath = Chosen?.Folder ?? "",
            };

            if (dialog.ShowDialog(new DialogOwner(new WindowInteropHelper(this).Handle)) == System.Windows.Forms.DialogResult.OK) {
                await AddGame(dialog.SelectedPath);
            }
        }

        record DialogOwner(IntPtr Handle) : System.Windows.Forms.IWin32Window;

        internal async Task AddGame(string path) {
            if (Game.Find(path) is not { } game) {
                GameNote("Halo: Campaign Evolved is not in that folder. Pick the folder that has \"Meteorite\" in it.");
                return;
            }

            if (!m_games.Any(g => Game.SameFolder(g.Folder, game.Folder))) {
                m_settings.GameFolders = m_settings.GameFolders.Append(game.Folder).ToArray();
            }

            m_settings.Game = game.Folder;
            m_settings.Save(Folder);
            FindGames(game.Folder);
            await OpenPackage(); // the launcher may be inside the folder just picked
            Refresh();
            SayReady();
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

            bool keep = check.PlayerFiles > 0 || m_diagnostic != null;

            if (check.State != ProfileState.Different) {
                if (check.PlayerFiles > 0 &&
                    PromptDialog.Show(this, "The mod is missing from your UEVR profile",
                        "Your settings or calibration are there, but the mod itself (halo_vr.dll) is not. If you did not remove it, your antivirus may have: check its quarantine.\n\n" +
                        $"Installing {TheMod} puts the mod back. Your current profile is renamed and kept, never deleted.",
                        new[] { "Install " + TheMod, "Cancel" }, KeepOption, ref keep) != 0) {
                    Say("Not launched.");
                    return false;
                }

                await InstallProfile(keep);
                return true;
            }

            keep = m_diagnostic != null;
            int differ = check.Differing.Count + check.Missing.Count;
            var answer = m_diagnostic != null
                ? PromptDialog.Show(this, "Install this build's mod?",
                    $"This diagnostic build came with its own copy of the mod. Your UEVR profile has {(check.InstalledFrom.Length > 0 ? check.InstalledFrom : "a different one")} ({Files(differ)} different).\n\n" +
                    DiagnosticInstall + "\n\nIf you keep your mod, only this build's UEVR is used.",
                    new[] { "Install this build's mod", "Keep my mod", "Cancel" }, KeepOption, ref keep)
                : PromptDialog.Show(this, "A different version of the mod is installed",
                    $"The mod in your UEVR profile is {(check.InstalledFrom.Length > 0 ? check.InstalledFrom : "another version")}; this launcher carries {package.ReleaseTag}. " +
                    "A fresh install is recommended with every release: your current profile is renamed and kept, never deleted.\n\n" +
                    $"{Files(differ)} of the mod {(differ == 1 ? "is" : "are")} different.",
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

        const string DiagnosticInstall = "Installing renames your current profile and keeps it; nothing is deleted. To go back afterwards, open your normal launcher and press Install.";

        async Task InstallProfile(bool keepSettings) {
            var package = m_package!;
            Say(m_diagnostic != null ? "Installing this build's mod..." : $"Installing the mod ({package.ReleaseTag})...");

            // The first release_tag is the one read back, so a normal launcher says later what is really there.
            var identity = m_diagnostic == null ? package.Identity :
                           "release_tag=the diagnostic build" + (m_diagnostic.Name.Length > 0 ? $" \"{m_diagnostic.Name}\"" : "") + "\n" + package.Identity;
            var result = await Task.Run(() => Profile.InstallFresh(package.ModFiles, package.Mod, ProfileFolder, keepSettings, Stamp, identity));
            m_log.Write($"installed {TheMod} ({package.ReleaseTag}); previous profile: {result.AsideFolder ?? "none"}; carried across: {string.Join(", ", result.Carried)}; problem reports moved: {result.ReportsMoved}");

            if (result.Warning != null) {
                m_log.Write("warning: " + result.Warning);
                PromptDialog.Show(this, "The mod is installed, with one problem", result.Warning);
            }

            Say($"Installed {TheMod}." + (result.AsideFolder != null ? $" Your previous profile was kept as {Path.GetFileName(result.AsideFolder)}." : ""));
            await RefreshProfile();
            ReloadSettings();
        }

        // ----------------------------------------------------------------------------------------------- versions

        // One row of the version list: a release on GitHub, the version this launcher has here, or both at once.
        class VersionItem {
            public string Tag = "", Text = "", Action = "";
            public Release? Release;
            public bool Here;
            public bool Newest; // the newest full release, or a pre-release after it
            public override string ToString() => Text;
        }

        List<Release>? m_releases; // null until GitHub is asked
        bool m_checking;
        bool m_profileMatches;     // the mod in the UEVR profile is the version this launcher has here

        void SayUpdate(string text) {
            m_updateText.Text = text;
            m_updateText.Visibility = text.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
        }

        async void Check_Click(object sender, RoutedEventArgs e) => await CheckReleases();

        // The list needs GitHub, which is only asked when the player wants to see it.
        async void Version_DropDownOpened(object sender, EventArgs e) {
            if (m_releases == null && m_check.IsEnabled) {
                await CheckReleases();
            }
        }

        async Task CheckReleases() {
            m_checking = true;
            Refresh();
            SayUpdate("Asking GitHub...");

            try {
                using var feed = NewFeed();
                ShowReleases(await feed.List(CancellationToken.None));
            } catch (Exception ex) {
                m_log.Write("update check: " + (ex is LauncherException ? ex.Message : ex.ToString()));
                SayUpdate(ex.Message);
            } finally {
                m_checking = false;
                Refresh();
            }
        }

        // The newest full release is the one offered.
        internal void ShowReleases(List<Release> releases) {
            m_log.Write($"GitHub offers {releases.Count} release(s): {string.Join(", ", releases.Select(r => r.Tag + (r.Launcher != null ? " (with a launcher)" : "")))}");
            m_releases = releases;
            var latest = releases.FirstOrDefault(r => !r.Prerelease);
            ShowVersions((latest ?? releases.FirstOrDefault())?.Tag);
            SayUpdate(releases.Count == 0 ? "GitHub has no release to install." : latest == null ? "Only pre-releases are available." :
                      latest.Tag == m_package?.ReleaseTag ? $"{latest.Tag} is the latest version." : $"{latest.Tag} is available.");
        }

        // Newest first, with the version this launcher has here marked, or on top when GitHub does not have it.
        internal void ShowVersions(string? choose) {
            var releases = m_releases ?? new List<Release>();
            var here = m_package?.ReleaseTag;
            int current = releases.FindIndex(r => r.Tag == here);
            int latest = releases.FindIndex(r => !r.Prerelease);
            var local = m_profileMatches ? "Reinstall" : "Install";
            var mark = m_profileMatches ? "  (installed)" : "  (in this launcher)";
            var items = releases.Select((r, i) => new VersionItem {
                Tag = r.Tag, Release = r, Here = i == current, Newest = i <= Math.Max(latest, 0),
                Text = $"{r.Tag}  |  {r.Published:yyyy-MM-dd}" + (i == latest ? "  (latest)" : "") + (r.Prerelease ? "  (pre-release)" : "") + (i == current ? mark : ""),
                Action = i == current ? local : current < 0 || i < current ? "Install update" : "Install older version",
            }).ToList();

            if (here != null && current < 0) {
                items.Insert(0, new VersionItem { Tag = here, Here = true, Text = here + mark, Action = local });
            }

            m_versionBox.ItemsSource = items;
            m_versionBox.SelectedIndex = Math.Max(items.FindIndex(i => i.Tag == choose), items.Count > 0 ? 0 : -1);
        }

        // Each version chosen resets the tick to the usual answer: the launcher goes forward with the mod, and stays when the
        // mod goes back, since an older launcher may not have this list.
        void Version_SelectionChanged(object sender, SelectionChangedEventArgs e) {
            var item = m_versionBox.SelectedItem as VersionItem;
            m_install.Content = m_diagnostic != null ? "Install this build's mod" : item?.Action ?? "Install";
            m_releasePage.Content = item?.Release != null ? $"Release page ({item.Tag})" : "Release page";
            m_releasePage.Tag = item?.Release?.Page ?? ReleaseFeed.ReleasePage;
            m_updateLauncher.IsChecked = item is { Newest: true, Release.Launcher: not null } && m_package?.LauncherTag != item.Tag;
            LauncherNote();
            Refresh();
        }

        void UpdateLauncher_Click(object sender, RoutedEventArgs e) {
            LauncherNote();
            Refresh();
        }

        void LauncherNote() {
            var item = m_versionBox.SelectedItem as VersionItem;
            var own = m_package?.LauncherTag;
            bool ticked = m_updateLauncher.IsChecked == true;
            var note = item?.Release is not { } release ? "" :
                       release.Launcher == null ? $"{item.Tag} comes without a launcher, so only the mod changes. This launcher stays." :
                       own == item.Tag ? "This launcher is already the one from " + own + "." :
                       ticked && !item.Newest ? "The launcher goes back too. An older one may not have this version list." :
                       ticked ? "" : "Only the mod and UEVR change. This launcher stays at " + (own ?? "its version") + ".";
            bool warn = item?.Release != null && (item.Release.Launcher == null || (ticked && !item.Newest));
            m_launcherNote.Text = note;
            m_launcherNote.Foreground = (System.Windows.Media.Brush)FindResource(warn ? "BrandGoldBrush" : "BrandMistBrush");
            m_launcherNote.Visibility = note.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
        }

        async void Install_Click(object sender, RoutedEventArgs e) {
            if (m_versionBox.SelectedItem is not VersionItem item) {
                return;
            }

            const string aside = " Your current profile is renamed and kept, never deleted.";
            bool replaceLauncher = m_updateLauncher.IsChecked == true;
            bool keep = m_diagnostic != null;

            if (m_diagnostic != null) {
                if (PromptDialog.Show(this, "Install this build's mod?", DiagnosticInstall, new[] { "Install this build's mod", "Cancel" }, KeepOption, ref keep) == 0) {
                    await Busy("Installing...", "The mod could not be installed.", () => InstallProfile(keep));
                }

                return;
            }

            if (item.Here && !replaceLauncher) {
                if (PromptDialog.Show(this, $"{item.Action}: {item.Tag}", $"Installs the mod fresh from this launcher's own files.{aside}", new[] { item.Action, "Cancel" }, KeepOption, ref keep) == 0) {
                    await Busy("Installing...", "The mod could not be installed.", () => InstallProfile(keep));
                }

                return;
            }

            if (item.Release is not { } release) {
                return;
            }

            var what = replaceLauncher ? "replaces this launcher and its UEVR" :
                       release.Launcher != null || release.Uevr != null ? "replaces the UEVR this launcher uses" : "keeps the UEVR you have (this version has none of its own)";
            var text = $"Downloads {release.Needed.Sum(a => a.Bytes) / 1048576.0:0.#} MB from GitHub, {what}, and installs the mod fresh.{aside}";

            if (PromptDialog.Show(this, $"{item.Action}: {release.Tag}", text, new[] { item.Action, "Cancel" }, KeepOption, ref keep) == 0) {
                await InstallRelease(release, keep, replaceLauncher);
            }
        }

        internal Func<ReleaseFeed> NewFeed = () => new ReleaseFeed();

        internal Task InstallRelease(Release release, bool keep, bool replaceLauncher) =>
            Busy("Installing...", $"{release.Tag} was not installed.", async () => {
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
                    await Updater.Update(feed, release, Folder, Stamp, replaceLauncher, progress, m_cancel.Token);
                } catch (UnfinishedSwapException ex) {
                    SayUpdate("");
                    m_blocked = ex.Message;
                    m_restart = true; // the next start puts the rest back
                    throw;
                } catch {
                    SayUpdate("Nothing was changed.");
                    throw;
                }

                m_log.Write($"changed to {release.Tag}, {(replaceLauncher ? "launcher included" : "launcher kept")}");
                m_restart = replaceLauncher; // if so, this program is no longer the one in the folder, whatever happens next
                SayUpdate("");
                await OpenPackage();

                try {
                    if (m_package != null) {
                        await InstallProfile(keep);
                    }
                } catch (LauncherException ex) {
                    m_log.Write("the mod was not installed after the download: " + ex.Message);
                    PromptDialog.Show(this, $"{release.Tag} is here, but not in your UEVR profile yet", ex.Message + "\n\n" +
                                      (replaceLauncher ? "Start the launcher again and press Launch to install it." : "Press Launch to install it."));
                }

                Say(m_blocked.Length > 0 ? m_blocked : $"{release.Tag} is installed. " + (replaceLauncher ? "Close the launcher, then start it again to play." : "Press Launch to play."));
            });

        void CancelDownload_Click(object sender, RoutedEventArgs e) => m_cancel?.Cancel();

        // ---------------------------------------------------------------------------------------- files and help

        // A button that opens something outside the launcher: a failure is said, never left to close the window.
        void Attempt(string failure, Action action) {
            try {
                action();
            } catch (Exception ex) when (ex is Win32Exception or InvalidOperationException or IOException or UnauthorizedAccessException) {
                m_log.Write("ERROR: " + failure + " | " + ex.Message);
                PromptDialog.Show(this, failure, ex.Message);
            }
        }

        void OpenInExplorer(string arguments) => Attempt("The folder could not be opened.", () =>
            Process.Start(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows), "explorer.exe"), arguments)?.Dispose());

        void GlobalDir_Click(object sender, RoutedEventArgs e) => Attempt("The folder could not be opened.", () => {
            Directory.CreateDirectory(UevrRoot);
            OpenInExplorer(Directory.Exists(ProfileFolder) ? $"/select,\"{ProfileFolder}\"" : $"\"{UevrRoot}\"");
        });

        string? GameFolder => Path.GetDirectoryName(m_running?.Image ?? Chosen?.Exe);

        void GameDir_Click(object sender, RoutedEventArgs e) {
            if (GameFolder is string folder) {
                OpenInExplorer($"\"{folder}\"");
            }
        }

        void Log_Click(object sender, RoutedEventArgs e) => OpenInExplorer($"/select,\"{m_log.FilePath}\"");

        async void Export_Click(object sender, RoutedEventArgs e) {
            if (!Directory.Exists(ProfileFolder)) {
                PromptDialog.Show(this, "Nothing to export yet", "The mod is not in your UEVR profile. Launch the game once, or press Install.");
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

                var state = (await Task.Run(() => Profile.Check(ProfileFolder, m_package!.Mod))).State;
                bool installFirst = state is ProfileState.Absent or ProfileState.NoMod;

                if (installFirst) {
                    text += $"\n\nThe mod is not in your UEVR profile yet, so {TheMod} is installed first.";
                }

                if (hasDll) {
                    text += "\n\nThis ZIP also holds a DLL (a plugin), which is a program that will run inside the game. Only import one from someone you trust.";
                }

                if (PromptDialog.Show(this, "Import " + Path.GetFileName(dialog.FileName) + "?", text, "Import", "Cancel") != 0) {
                    return;
                }

                // Launching would otherwise install the mod afresh, and set the imported files aside.
                if (installFirst) {
                    await InstallProfile(true);
                }

                var backup = Path.Combine(exported, $"HaloCampaignEvolved-{Stamp}-before-import.zip");
                await Task.Run(() => ProfileArchive.Import(dialog.FileName, ProfileFolder, backup));
                m_log.Write($"imported {files.Count} files from {dialog.FileName}");
                Say("Imported " + Path.GetFileName(dialog.FileName) + ".");
                await RefreshProfile();
                ReloadSettings();
            });
        }

        // ------------------------------------------------------------------------------------------ report a problem

        bool m_reporting;

        // What the launcher knows that the files do not say: for the report's "THE LAUNCHER" part.
        string LauncherFacts() {
            var facts = new System.Text.StringBuilder();
            facts.Append($"Launcher: {typeof(MainWindow).Assembly.GetName().Version} in {Folder}\n");
            facts.Append($"Mod in this launcher: {(m_package != null ? m_package.ReleaseTag : "none read")}{(m_diagnostic != null ? " (a diagnostic build" + (m_diagnostic.Name.Length > 0 ? $" \"{m_diagnostic.Name}\")" : ")") : "")}\n");

            if (m_blocked.Length > 0) {
                facts.Append($"Launching is blocked: {m_blocked}\n");
            }

            facts.Append($"Profile: {m_installed.Text} {m_profileText.Text}".TrimEnd() + "\n");
            facts.Append($"Chosen copy of the game: {(Chosen is { } chosen ? chosen.ToString() : "none")}\n");

            foreach (var game in m_games) {
                facts.Append($"Found: {game}\n");
            }

            facts.Append($"Wait for the main menu before entering VR: {(m_settings.WaitForMenu ? "on" : "off")}\n");
            facts.Append($"Explain the Xbox app copy's two starts: {(m_settings.HideStoreTwoStarts ? "off" : "on")}\n");
            facts.Append(m_running is { } running
                ? $"The game is running (process {running.Pid}, {running.Image}); {(InVr ? "UEVR is in it" : "UEVR is not in it")}; VR state: {m_vrState}\n"
                : "The game is not running\n");
            return facts.ToString();
        }

        async void CreateReport_Click(object sender, RoutedEventArgs e) {
            if (m_reporting) {
                return;
            }

            m_reporting = true;
            m_createReport.IsEnabled = false;
            m_reportStatus.Text = "Making the report...";
            m_log.Write("making a problem report" + (m_reportDump.IsChecked == true ? ", with the crash dump" : ""));

            var request = new ReportRequest {
                Profile = ProfileFolder,
                Description = m_reportText.Text,
                WithDump = m_reportDump.IsChecked == true,
                LauncherFolder = Folder,
                LauncherFacts = LauncherFacts(),
                Game = Chosen,
                GamePid = m_running?.Pid ?? 0,
            };

            try {
                var made = await Task.Run(() => ProblemReport.Create(request));
                m_log.Write($"problem report: {made.FileName}, {made.Entries.Count} files, {made.Size} bytes{(made.DumpIncluded ? ", crash dump included" : "")}");
                var appData = Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData);
                var shown = Path.GetDirectoryName(made.FilePath)!;

                if (shown.StartsWith(appData, StringComparison.OrdinalIgnoreCase)) {
                    shown = "%APPDATA%" + shown[appData.Length..]; // the same place, without the Windows user name on screen
                }

                m_reportStatus.Text = $"Made {made.FileName} ({SizeText(made.Size)}) in {shown}. Attach it where you ask for help." +
                                      (request.WithDump && !made.DumpIncluded ? " There was no crash dump to include, or it was too large." : "");
            } catch (Exception ex) { // a report that fails must never take the launcher down with it
                m_log.Write("ERROR: the problem report could not be made | " + ex.Message);
                m_reportStatus.Text = "The report could not be made: " + ex.Message;
            } finally {
                m_reporting = false;
                m_createReport.IsEnabled = true;
            }
        }

        static string SizeText(long bytes) => bytes >= 1024 * 1024 ? $"{bytes / 1048576.0:0.0} MB" : $"{Math.Max(1, bytes / 1024)} KB";

        void OpenReports_Click(object sender, RoutedEventArgs e) {
            var reports = ProblemReport.ReportsFolder(ProfileFolder);

            if (!Directory.Exists(reports)) {
                m_reportStatus.Text = "There are no reports yet. Press Create report to make one.";
                return;
            }

            OpenInExplorer($"\"{reports}\"");
        }

        void Link_Clicked(object sender, RoutedEventArgs e) {
            var url = sender switch { FrameworkElement { Tag: string tag } => tag, FrameworkContentElement { Tag: string tag } => tag, _ => null }; // a button, or a link in text

            if (url != null && url.StartsWith("https://", StringComparison.Ordinal)) {
                Attempt("No web browser opened the link.", () => {
                    try {
                        Process.Start(new ProcessStartInfo(url) { UseShellExecute = true })?.Dispose();
                    } catch (Win32Exception ex) {
                        throw new InvalidOperationException(ex.Message + "\n\nThe address is " + url, ex);
                    }
                });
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

        void SettingText_LostFocus(object sender, RoutedEventArgs e) {
            if (sender is TextBox { DataContext: GameSetting setting } box) {
                box.GetBindingExpression(TextBox.TextProperty)?.UpdateSource(); // what was typed a moment ago
                setting.RestoreIfEmpty();
            }
        }

        // ------------------------------------------------------------------------------------------------- window

        void Minimize_Click(object sender, RoutedEventArgs e) => WindowState = WindowState.Minimized;
        void Maximize_Click(object sender, RoutedEventArgs e) => WindowState = WindowState == WindowState.Maximized ? WindowState.Normal : WindowState.Maximized;
        void Close_Click(object sender, RoutedEventArgs e) => Close();

        void Window_Closing(object sender, CancelEventArgs e) {
            if (!m_mayClose && m_busy.Length > 0 && m_cancelLaunch.Visibility != Visibility.Visible && m_download.Visibility != Visibility.Visible) {
                e.Cancel = true; // files are being moved, or the game is being put into VR: it takes seconds
                return;
            }

            // Step 1 was under way, or an earlier run left files out. What cannot go back now does when the launcher next starts.
            if (!m_mayClose && m_aside?.Where is { } where) {
                bool ours = m_cancelLaunch.Visibility == Visibility.Visible || m_lateStarts > 0; // else a game that is up is the player's own
                m_cancel?.Cancel();

                if (m_aside.PutBack(DateTime.UtcNow) is var back and not ModsAside.Back.Done) {
                    m_log.Write("closing with " + where.Name + "'s files still in " + where.Aside + ": " + back);

                    if (!m_sessionEnding) {
                        e.Cancel = true;

                        if (!m_leaving) {
                            m_leaving = true;
                            _ = PutModsBackAndClose(ours);
                        }

                        return;
                    }
                } else if (m_aside.TakeNote() is string note && !m_sessionEnding) {
                    PromptDialog.Show(this, AsideForGood, note);
                }
            }

            KeepLayout();
            m_cancel?.Cancel();
            HotKey(false);
        }

        // Start scrolled to the top, whatever the layout passes on the way to the first frame do, and never let the text
        // scroll itself to bring a focused control into view.
        void Window_ContentRendered(object? sender, EventArgs e) {
            m_aboutScroll.ScrollToHome();
            m_troubleScroll.ScrollToHome();
            Dispatcher.BeginInvoke(() => { m_aboutScroll.ScrollToHome(); m_troubleScroll.ScrollToHome(); }, DispatcherPriority.ApplicationIdle);
        }

        void AboutScroll_RequestBringIntoView(object sender, RequestBringIntoViewEventArgs e) => e.Handled = true;

        // Before the window is first shown: the size and proportions it was closed with, as far as this screen allows.
        protected override void OnSourceInitialized(EventArgs e) {
            base.OnSourceInitialized(e);
            var screen = SystemParameters.WorkArea;
            Width = Math.Clamp(m_settings.Width > 0 ? m_settings.Width : Width, MinWidth, Math.Max(MinWidth, screen.Width));
            Height = Math.Clamp(m_settings.Height > 0 ? m_settings.Height : Height, MinHeight, Math.Max(MinHeight, screen.Height));

            if (m_settings.LeftShare is > 0 and < 1) {
                m_leftColumn.Width = new GridLength(m_settings.LeftShare, GridUnitType.Star);
                m_rightColumn.Width = new GridLength(1 - m_settings.LeftShare, GridUnitType.Star);
            }

            if (WindowStartupLocation == WindowStartupLocation.CenterScreen) {
                Left = screen.Left + (screen.Width - Width) / 2;
                Top = screen.Top + (screen.Height - Height) / 2;
            }

            if (m_settings.Maximized) {
                WindowState = WindowState.Maximized;
            }
        }

        void KeepLayout() {
            m_settings.Maximized = WindowState == WindowState.Maximized;
            (m_settings.Width, m_settings.Height) = (RestoreBounds.Width, RestoreBounds.Height);
            m_settings.LeftShare = m_leftColumn.ActualWidth / (m_leftColumn.ActualWidth + m_rightColumn.ActualWidth);
            m_settings.Save(Folder);
        }

        // Windows places a maximized window's resize edges outside the screen; the margin brings the contents back inside.
        void Window_StateChanged(object? sender, EventArgs e) {
            bool maximized = WindowState == WindowState.Maximized;
            m_frame.Margin = new Thickness(maximized ? 8 : 0);
            m_maximizeIcon.Kind = maximized ? MaterialDesignThemes.Wpf.PackIconKind.WindowRestore : MaterialDesignThemes.Wpf.PackIconKind.WindowMaximize;
        }

        // The upper part may take what it needs, but always leaves the tabs this much.
        void Left_SizeChanged(object sender, SizeChangedEventArgs e) =>
            m_upper.MaxHeight = m_upperRow.MaxHeight = Math.Max(m_upperRow.MinHeight, m_left.ActualHeight - 160);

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
