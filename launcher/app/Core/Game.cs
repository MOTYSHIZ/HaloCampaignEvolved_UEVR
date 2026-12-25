using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;
using Microsoft.Win32;

namespace HaloCEVR {
    enum Route {
        Steam,  // a copy Steam has installed: its own program is started, with Steam running
        Store,  // the copy the Xbox app has installed: Windows starts it as a packaged app
        Direct, // any other copy, which neither knows about: its own program is started
    }

    // Folder: the one that holds Meteorite\. Exe: its program. Aumid: the Store build's "<package family>!<app id>".
    record GameInstall(Route Route, string Folder, string Exe, string? Aumid) {
        public string Label => Route switch { Route.Steam => "Steam", Route.Store => "Xbox app", _ => "Other" };
        public override string ToString() => Label + "  |  " + Folder;
    }

    // Finding Halo: Campaign Evolved, starting it, and finding its process. Nothing here writes into the game folder or
    // into another process.
    static class Game {
        public const string SteamAppId = "2806050";
        const string ProcessName = "HaloCampaignEvolved";
        public const string StoreFamily = "Microsoft.198377053870B_8wekyb3d8bbwe";
        const string StoreAppIdFallback = "AppHaloCampaignEvolvedShipping"; // this package's id, used when its manifest is unreadable

        // The game's own switch, since the December 2026 update (CU5) added Easy Anti-Cheat: the game runs without the
        // anti-cheat and refuses only its protected online play ("Protected multiplayer is unavailable because Easy
        // Anti-Cheat was disabled with -noeac"). The campaign and serverless Firefight still play. UEVR cannot be
        // loaded into a game running the anti-cheat, so every launch passes it. Older builds ignore it.
        public const string NoAntiCheat = "-noeac";

        // Every copy Steam and the Xbox app have installed, then the folders the player added.
        public static List<GameInstall> Detect(IEnumerable<string> added) {
            var found = new List<GameInstall>();

            foreach (var library in SteamLibraries()) {
                var apps = Path.Combine(library, "steamapps");
                var match = Regex.Match(ReadText(Path.Combine(apps, $"appmanifest_{SteamAppId}.acf")), "\"installdir\"\\s+\"([^\"]+)\"");

                if (match.Success && Find(Path.Combine(apps, "common", match.Groups[1].Value)) is { } steam) {
                    Add(found, steam with { Route = Route.Steam });
                }
            }

            if (StorePackage() is string package && PackageFolder(package) is string folder) {
                // Windows' word is enough for the Store build, whose files it may not let anyone look at.
                var store = Find(folder) ?? new GameInstall(Route.Store, folder, Path.Combine(folder, "Meteorite", "Binaries", "WinGDK", ProcessName + ".exe"), null);
                Add(found, store with { Route = Route.Store, Aumid = StoreFamily + "!" + StoreAppId(folder) });
            }

            foreach (var each in added) {
                if (Find(each) is { } other) {
                    Add(found, other);
                }
            }

            return found;
        }

        static void Add(List<GameInstall> found, GameInstall game) {
            if (!found.Any(g => SameFolder(g.Folder, game.Folder))) {
                found.Add(game);
            }
        }

        public static bool SameFolder(string a, string b) => string.Equals(a.TrimEnd('\\'), b.TrimEnd('\\'), StringComparison.OrdinalIgnoreCase);

        // The copy of the game that `path` belongs to: its folder, the Xbox app's folder around it, or anything inside it.
        // Its route is Direct until Detect finds that Steam or the Xbox app knows the same folder.
        public static GameInstall? Find(string path) {
            string? folder;

            try {
                folder = Path.TrimEndingDirectorySeparator(Path.GetFullPath(path));
            } catch (Exception ex) when (ex is ArgumentException or NotSupportedException or IOException) {
                return null;
            }

            for (int level = 0; level < 6 && folder != null; ++level, folder = Path.GetDirectoryName(folder)) {
                foreach (var root in new[] { folder, Path.Combine(folder, "Content") }) {
                    foreach (var build in new[] { "Win64", "WinGDK" }) {
                        var rel = Path.Combine("Meteorite", "Binaries", build, ProcessName + ".exe");

                        if (File.Exists(Path.Combine(root, rel))) {
                            var real = RealFolder(root);
                            return new GameInstall(Route.Direct, real, Path.Combine(real, rel), null);
                        }
                    }
                }
            }

            return null;
        }

        // Windows registers a Store install under WindowsApps as a junction to the folder on the player's game drive.
        // Resolved, the two are one copy and are listed once.
        static string RealFolder(string folder) {
            try {
                return Directory.ResolveLinkTarget(folder, false)?.FullName ?? folder;
            } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                return folder;
            }
        }

        static IEnumerable<string> SteamLibraries() {
            var steam = Registry.GetValue(@"HKEY_CURRENT_USER\Software\Valve\Steam", "SteamPath", null) as string;

            if (string.IsNullOrEmpty(steam)) {
                steam = Registry.GetValue(@"HKEY_LOCAL_MACHINE\SOFTWARE\WOW6432Node\Valve\Steam", "InstallPath", null) as string;
            }

            if (string.IsNullOrEmpty(steam)) {
                return Array.Empty<string>();
            }

            return SteamLibraries(steam, ReadText(Path.Combine(steam, "steamapps", "libraryfolders.vdf")));
        }

        public static List<string> SteamLibraries(string steam, string libraryFolders) {
            var libraries = new List<string>();

            foreach (Match match in Regex.Matches(libraryFolders, "\"path\"\\s+\"([^\"]+)\"")) {
                var path = match.Groups[1].Value.Replace("\\\\", "\\");

                if (Path.IsPathFullyQualified(path) && !libraries.Contains(Path.GetFullPath(path), StringComparer.OrdinalIgnoreCase)) {
                    libraries.Add(Path.GetFullPath(path));
                }
            }

            // Last: Steam's own list names this one too, spelled as on disk, which the registry is not.
            if (!libraries.Contains(Path.GetFullPath(steam), StringComparer.OrdinalIgnoreCase)) {
                libraries.Add(Path.GetFullPath(steam));
            }

            return libraries;
        }

        static string ReadText(string file) {
            try {
                return File.ReadAllText(file);
            } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                return "";
            }
        }

        static string? StorePackage() {
            uint count = 0, length = 0;

            if (GetPackagesByPackageFamily(StoreFamily, ref count, null, ref length, null) != ErrorInsufficientBuffer || count == 0) {
                return null;
            }

            var names = new IntPtr[count];
            var buffer = new char[length];

            if (GetPackagesByPackageFamily(StoreFamily, ref count, names, ref length, buffer) != 0 || count == 0) {
                return null;
            }

            int end = Array.IndexOf(buffer, '\0'); // the names follow each other in the buffer; the first is enough
            return end > 0 ? new string(buffer, 0, end) : null;
        }

        static string? PackageFolder(string fullName) {
            uint length = 0;

            if (GetPackagePathByFullName(fullName, ref length, null) != ErrorInsufficientBuffer) {
                return null;
            }

            var path = new StringBuilder((int)length);
            return GetPackagePathByFullName(fullName, ref length, path) == 0 ? path.ToString() : null;
        }

        static string StoreAppId(string folder) {
            var match = Regex.Match(ReadText(Path.Combine(folder, "AppxManifest.xml")), "<Application[^>]*\\sId=\"([^\"]+)\"");
            return match.Success ? match.Groups[1].Value : StoreAppIdFallback;
        }

        // Steam: its exe, with Steam running; Steam's own route goes through the anti-cheat's launcher. Any other copy: its
        // exe. The Xbox app's copy has its own two steps (StoreStart and MainWindow.LaunchStore).
        public static void Start(GameInstall game) {
            if (game.Route == Route.Store) {
                throw new InvalidOperationException("The Xbox app's copy starts through StoreStart.");
            }

            if (game.Route == Route.Steam) {
                WaitForSteam();
            }

            StartExe(game);
        }

        // The Xbox app's copy, the way the Start menu starts it: packaged activation, which reaches the anti-cheat's starter
        // and so starts the game WITH the anti-cheat. Used only to have Windows put a fresh licence on the PC.
        public static void StartStoreNormally(GameInstall game) {
            var manager = (IApplicationActivationManager)new ApplicationActivationManager();
            int result = manager.ActivateApplication(game.Aumid!, null, 0, out _);
            Marshal.ReleaseComObject(manager);

            if (result < 0) {
                throw new LauncherException($"Windows could not start the Xbox app's copy of the game (0x{result:X8}).");
            }
        }

        // Steam has to be running and signed in before the game starts, or Steamworks has no account to check the game
        // against. Starts Steam if it is not running, and waits for the sign-in.
        static void WaitForSteam() {
            if (SteamSignedIn()) {
                return;
            }

            try {
                Process.Start(new ProcessStartInfo("steam://open/main") { UseShellExecute = true })?.Dispose();
            } catch (Win32Exception ex) {
                throw new LauncherException("Windows could not start Steam (" + ex.Message + "). Is Steam installed?", false, ex);
            }

            var waited = Stopwatch.StartNew();

            while (!SteamSignedIn()) {
                if (waited.Elapsed > TimeSpan.FromMinutes(2)) {
                    throw new LauncherException("Steam did not finish starting within 2 minutes. Start Steam, sign in, then press Launch again.");
                }

                System.Threading.Thread.Sleep(500);
            }
        }

        // Steam keeps its running process and signed-in account under ActiveProcess in the current user's registry.
        static bool SteamSignedIn() {
            using var key = Registry.CurrentUser.OpenSubKey(@"Software\Valve\Steam\ActiveProcess");

            if (key?.GetValue("pid") is not int pid || pid == 0 || key.GetValue("ActiveUser") is not int user || user == 0) {
                return false;
            }

            try {
                using var steam = Process.GetProcessById(pid);
                return steam.ProcessName.Equals("steam", StringComparison.OrdinalIgnoreCase);
            } catch (ArgumentException) {
                return false; // a pid left behind by a Steam that has exited
            }
        }

        // The exe itself, without the anti-cheat. The app id in its environment tells Steamworks which game this is, so it
        // does not ask Steam to start it again; Steam still has to be running, and to own the game. Nothing is written into
        // the game folder.
        public static void StartExe(GameInstall game) {
            var info = new ProcessStartInfo(game.Exe) { UseShellExecute = false, WorkingDirectory = Path.GetDirectoryName(game.Exe) };
            info.ArgumentList.Add(NoAntiCheat);
            info.Environment.Remove("__COMPAT_LAYER");
            info.Environment["SteamAppId"] = SteamAppId;
            info.Environment["SteamGameId"] = SteamAppId;

            try {
                Process.Start(info)?.Dispose();
            } catch (Win32Exception ex) {
                throw new LauncherException("Could not start " + game.Exe + ": " + ex.Message, false, ex);
            }
        }

        // Every running copy of the game, by process id. More than one can be up for a moment while the Xbox app's copy
        // starts twice.
        public static List<int> RunningPids() {
            var found = new List<int>();

            foreach (var process in Process.GetProcessesByName(ProcessName)) {
                using (process) {
                    if (ImagePath(process.Id) is { } image && IsGameImage(image)) {
                        found.Add(process.Id);
                    }
                }
            }

            return found;
        }

        // Whether this process is still running. When it cannot be asked (an anti-cheat can take the rights away that
        // HasExited needs), the process list decides.
        public static bool IsRunning(int pid) {
            try {
                using var process = Process.GetProcessById(pid);
                return !process.HasExited;
            } catch (ArgumentException) {
                return false;
            } catch (Exception ex) when (ex is InvalidOperationException or Win32Exception) {
                return InProcessList(pid);
            }
        }

        // Whether a process with this id is in Windows' process list. Needs no handle to the process, so it also works
        // on a game whose anti-cheat strips the rights a handle-based wait (WaitForExit, HasExited) needs.
        public static bool InProcessList(int pid) {
            bool found = false;

            foreach (var process in Process.GetProcesses()) {
                using (process) {
                    found |= process.Id == pid;
                }
            }

            return found;
        }

        // Waits until the process is gone from the process list, or `limit` passes. False if it is still there.
        public static Task<bool> WaitGone(int pid, TimeSpan limit, CancellationToken cancel) =>
            WaitUntil(() => !InProcessList(pid), limit, TimeSpan.FromMilliseconds(500), cancel);

        // The running game, matched by its image path (either store's build), or null.
        public static (int Pid, string Image)? FindRunning() {
            (int, string)? found = null;

            foreach (var process in Process.GetProcessesByName(ProcessName)) {
                using (process) {
                    var image = found == null ? ImagePath(process.Id) : null;

                    if (image != null && IsGameImage(image)) {
                        found = (process.Id, image);
                    }
                }
            }

            return found;
        }

        public static DateTime? StartTime(int pid) {
            try {
                using var process = Process.GetProcessById(pid);
                return process.StartTime;
            } catch (Exception ex) when (ex is ArgumentException or InvalidOperationException or System.ComponentModel.Win32Exception) {
                return null; // gone, or not ours to ask
            }
        }

        // Whether process `pid` is the one that started then. Windows gives ids out again, so the time has to agree. One that
        // will not tell it (another user's) counts when it has this program's name.
        public static bool IsSameProcess(int pid, DateTime startedUtc) {
            try {
                using var process = Process.GetProcessById(pid);

                try {
                    return (process.StartTime.ToUniversalTime() - startedUtc).Duration() < TimeSpan.FromSeconds(2);
                } catch (Win32Exception) {
                    using var self = Process.GetCurrentProcess();
                    return process.ProcessName == self.ProcessName;
                }
            } catch (Exception ex) when (ex is ArgumentException or InvalidOperationException) {
                return false; // gone
            }
        }

        // Whether UEVR can be loaded into the game. Protected: it opens, but without the rights to load anything (the
        // anti-cheat takes them away), or Windows runs it as a protected process. Elevated: it runs as administrator and
        // this program does not, so it does not open at all. Asks only for rights; changes nothing in the game.
        public enum Access { Open, Protected, Elevated, Unknown }

        public static Access CanLoadInto(int pid) {
            const int load = 0x0002 /* CREATE_THREAD */ | 0x0008 /* VM_OPERATION */ | 0x0020 /* VM_WRITE */ | 0x1000 /* QUERY_LIMITED_INFORMATION */;
            var handle = OpenProcess(load, false, pid);

            if (handle == IntPtr.Zero) {
                return Marshal.GetLastWin32Error() == 5 && IsElevated(pid) == true && IsElevated(Environment.ProcessId) == false ? Access.Elevated : Access.Unknown;
            }

            try {
                if (GetProcessInformation(handle, 7 /* ProcessProtectionLevelInfo */, out uint level, 4) && level != 0xFFFFFFFE /* PROTECTION_LEVEL_NONE */) {
                    return Access.Protected;
                }

                var basic = new byte[56]; // PUBLIC_OBJECT_BASIC_INFORMATION: Attributes, then GrantedAccess
                return NtQueryObject(handle, 0 /* ObjectBasicInformation */, basic, basic.Length, out _) == 0 && (BitConverter.ToInt32(basic, 4) & load) != load
                    ? Access.Protected : Access.Open;
            } finally {
                CloseHandle(handle);
            }
        }

        static bool? IsElevated(int pid) {
            var process = OpenProcess(0x1000, false, pid);

            if (process == IntPtr.Zero) {
                return null;
            }

            try {
                if (!OpenProcessToken(process, 0x0008 /* TOKEN_QUERY */, out var token)) {
                    return null;
                }

                try {
                    return GetTokenInformation(token, 20 /* TokenElevation */, out int elevated, 4, out _) ? elevated != 0 : null;
                } finally {
                    CloseHandle(token);
                }
            } finally {
                CloseHandle(process);
            }
        }

        // Asks the game to close (its window), then ends it if it is still there after `grace`. False if it stays.
        // Nothing here needs a handle to the game: a game the anti-cheat accepted can refuse the rights a handle-based
        // wait needs, and ending it is the right anti-cheats most often refuse. So it watches the process list, and a
        // refused end is logged and watched past, never taken as "it did not close" on the spot.
        public static Task<bool> Close(int pid, TimeSpan grace, Action<string>? log = null, CancellationToken cancel = default, TimeSpan? afterEnd = null) =>
            CloseWith(() => AskToClose(pid), () => !InProcessList(pid), () => TryEnd(pid, log), grace, afterEnd ?? TimeSpan.FromSeconds(10), TimeSpan.FromMilliseconds(500), cancel);

        // Close's steps, apart from the process they act on, so they can be tested with fakes.
        public static async Task<bool> CloseWith(Func<bool> askToClose, Func<bool> gone, Func<bool> end, TimeSpan grace, TimeSpan afterEnd, TimeSpan poll, CancellationToken cancel) {
            askToClose();

            if (await WaitUntil(gone, grace, poll, cancel)) {
                return true;
            }

            end(); // refused or not, what counts is whether it goes
            return await WaitUntil(gone, afterEnd, poll, cancel);
        }

        static async Task<bool> WaitUntil(Func<bool> done, TimeSpan limit, TimeSpan poll, CancellationToken cancel) {
            var waited = Stopwatch.StartNew();

            while (!done()) {
                if (waited.Elapsed >= limit) {
                    return false;
                }

                await Task.Delay(poll, cancel);
            }

            return true;
        }

        // Its main window is found by process id, so this needs no handle to the game either.
        static bool AskToClose(int pid) {
            try {
                using var process = Process.GetProcessById(pid);
                return process.CloseMainWindow();
            } catch (Exception ex) when (ex is ArgumentException or InvalidOperationException or Win32Exception) {
                return false; // gone, or no window to ask
            }
        }

        static bool TryEnd(int pid, Action<string>? log) {
            try {
                using var process = Process.GetProcessById(pid);
                process.Kill();
                return true;
            } catch (ArgumentException) {
                return true; // gone already
            } catch (Exception ex) when (ex is InvalidOperationException or Win32Exception) {
                log?.Invoke("ending " + pid + " was refused (" + ex.Message + "); still watching for it to close");
                return false;
            }
        }

        // After step 1 of the Xbox app copy's two starts, the anti-cheat's starter can sit on its own error window
        // ("Unrecognized game client") for the whole session. This asks that window to close, exactly as its Exit button
        // does, and nothing more: no process is ended, and only a starter from this game's package that was started at
        // or after `since` is asked. The package is matched by its folder name, because Windows shows the same package
        // under more than one path (C:\Program Files\WindowsApps and a drive's own WindowsApps folder).
        // Returns a log line for each starter it finds, once per starter, so a run that leaves the window open says why.
        public static List<string> CloseStarterWindows(GameInstall game, DateTime since) {
            var said = new List<string>();

            foreach (var process in Process.GetProcessesByName(StarterName)) {
                using (process) {
                    if (s_starterSeen.Contains(process.Id)) {
                        continue;
                    }

                    string? outcome;

                    try {
                        var image = ImagePath(process.Id);
                        outcome = image == null ? "its path could not be read"
                            : !IsStarterOf(image, game.Folder) ? null // another game's: not ours to mention
                            : process.StartTime < since ? "it started before the first start"
                            : process.MainWindowHandle == IntPtr.Zero ? "no window yet"
                            : process.CloseMainWindow() ? "asked its window to close"
                            : "its window did not take the close request";
                    } catch (Exception ex) when (ex is InvalidOperationException or Win32Exception) {
                        outcome = "gone, or not ours to ask (" + ex.Message + ")";
                    }

                    // "No window yet" is asked again next time; anything else is settled for this starter.
                    if (outcome != "no window yet") {
                        s_starterSeen.Add(process.Id);
                    }

                    if (outcome != null && outcome != "no window yet") {
                        said.Add("anti-cheat starter " + process.Id + ": " + outcome);
                    }
                }
            }

            return said;
        }

        static readonly HashSet<int> s_starterSeen = new();

        public static bool IsStarterOf(string image, string folder) =>
            string.Equals(Path.GetFileName(image), "start_protected_game.exe", StringComparison.OrdinalIgnoreCase) &&
            InPackage(Path.GetDirectoryName(image) ?? "", folder);

        const string StoreExeTail = @"\Meteorite\Binaries\WinGDK\HaloCampaignEvolved.exe";

        // The Xbox app copy's own game exe, of the copy installed in `folder` (never Steam's Win64 one).
        public static bool IsStoreGameOf(string image, string folder) =>
            image.EndsWith(StoreExeTail, StringComparison.OrdinalIgnoreCase) && InPackage(image[..^StoreExeTail.Length], folder);

        const string StarterName = "start_protected_game";

        // The running games and anti-cheat starters, of any copy and any game, that `wanted` picks.
        static List<int> GamesAndStarters(Func<int, bool> wanted) {
            var found = new List<int>();

            foreach (var name in new[] { ProcessName, StarterName }) {
                foreach (var process in Process.GetProcessesByName(name)) {
                    using (process) {
                        if (wanted(process.Id)) {
                            found.Add(process.Id);
                        }
                    }
                }
            }

            return found;
        }

        // The part of the rule for another mod's files (ModsAside.PutBack) that processes answer: they may not go back into the
        // Xbox app's copy while its game or its anti-cheat starter runs. The starter can outlive the game.
        public static bool ModsMayGoBack(string folder) => GamesAndStarters(pid => HoldsModsBack(ImagePath(pid), folder)).Count == 0;

        // One whose path cannot be read counts: it may be this copy's.
        public static bool HoldsModsBack(string? image, string folder) => image == null || IsStoreGameOf(image, folder) || IsStarterOf(image, folder);

        // What a normal start of the Xbox app's copy, made at or after `since`, has running: its starter and its game.
        public static List<int> NormalStart(string folder, DateTime since) =>
            GamesAndStarters(pid => IsOfNormalStart(ImagePath(pid), CommandLine(pid), StartTime(pid), since, folder));

        public static bool IsOfNormalStart(string? image, string? commandLine, DateTime? started, DateTime since, string folder) =>
            image != null && (IsStoreGameOf(image, folder) || IsStarterOf(image, folder)) && started >= since && !(commandLine != null && AsksNoAntiCheat(commandLine));

        // Whether a game of the Xbox app's copy that came up after a launch was stopped is one of that launch's, to be closed.
        // `first`, `second`: whether that start may still bring one up. After Cancel every one is. After a failure one the
        // player started from the Xbox app must be left alone, so only the kind that is still expected is closed.
        public static bool IsLateGame(string? commandLine, bool cancelled, bool first, bool second) =>
            cancelled || (IsSecondStart(commandLine) ? second : first);

        // Step 2's game says -noeac. A command line that cannot be read is a protected game's: step 1's.
        public static bool IsSecondStart(string? commandLine) => commandLine != null && AsksNoAntiCheat(commandLine);

        // Whether the anti-cheat's starter of this copy is running, whenever it was started.
        public static bool StarterAlive(string folder) => GamesAndStarters(pid => ImagePath(pid) is { } image && IsStarterOf(image, folder)).Count > 0;

        // Closes what a normal start made at or after `since` left running, the way Close does: at most 8 seconds for each.
        public static async Task CloseNormalStart(string folder, DateTime since, Action<string> log, CancellationToken cancel = default) {
            foreach (var pid in await Task.Run(() => NormalStart(folder, since), cancel)) {
                log("closing what the first start left running: " + pid);
                await Close(pid, TimeSpan.FromSeconds(3), log, cancel, TimeSpan.FromSeconds(5));
            }
        }

        const string CrashReporterTail = @"\Engine\Binaries\Win64\CrashReportClient.exe";

        // The Xbox app copy's own crash reporter. Left open after a crash, it keeps the package in use, and Windows then
        // refuses a normal start ("This game is already running").
        public static bool IsCrashReporterOf(string image, string folder) =>
            image.EndsWith(CrashReporterTail, StringComparison.OrdinalIgnoreCase) && InPackage(image[..^CrashReporterTail.Length], folder);

        public static List<int> CrashReporters(string folder) {
            var found = new List<int>();

            foreach (var process in Process.GetProcessesByName("CrashReportClient")) {
                using (process) {
                    if (ImagePath(process.Id) is { } image && IsCrashReporterOf(image, folder)) {
                        found.Add(process.Id);
                    }
                }
            }

            return found;
        }

        // Whether the Xbox app's own message window is up, which is where it says that a game is already running.
        public static bool GamingServicesAsks() {
            bool up = false;

            foreach (var process in Process.GetProcessesByName("gamingservicesui")) {
                using (process) {
                    try {
                        up |= process.MainWindowHandle != IntPtr.Zero;
                    } catch (InvalidOperationException) {
                        // gone
                    }
                }
            }

            return up;
        }

        // The package a process runs in, by family name, or null for none.
        public static string? PackageFamily(int pid) {
            var handle = OpenProcess(0x1000 /* PROCESS_QUERY_LIMITED_INFORMATION */, false, pid);

            if (handle == IntPtr.Zero) {
                return null;
            }

            try {
                var name = new StringBuilder(256);
                uint length = (uint)name.Capacity;
                return GetPackageFamilyName(handle, ref length, name) == 0 ? name.ToString() : null;
            } finally {
                CloseHandle(handle);
            }
        }

        public static bool IsStoreGame(int pid, GameInstall game) => ImagePath(pid) is { } image && IsStoreGameOf(image, game.Folder);

        // Whether `root`, the folder a running program of the package is in, is the package installed in `folder`. Windows
        // can show one package under more than one path (C:\Program Files\WindowsApps\<package> and a drive's own
        // WindowsApps folder, or an XboxGames\<game>\Content folder), so it is: the same folder, or a folder named after
        // this game's package (its family name up to the first '_', then '_'), or the folder either one is a junction to.
        // A drive's WindowsApps\<package> folder is a junction to XboxGames\<game>\Content, and a running game reports
        // that target as its path. Not just any folder with the same last name: every XboxGames install's is "Content".
        static bool InPackage(string root, string folder) {
            var name = Path.GetFileName(root.TrimEnd('\\'));
            return SameFolder(root, folder) ||
                   name.StartsWith(StoreFamily[..(StoreFamily.IndexOf('_') + 1)], StringComparison.OrdinalIgnoreCase) ||
                   SameFolder(RealFolder(root), RealFolder(folder));
        }

        // The command line a process was started with, or null when it cannot be read. Asks only for the limited
        // query right, as ImagePath does. Windows 8.1 and later.
        public static string? CommandLine(int pid) {
            var handle = OpenProcess(0x1000 /* PROCESS_QUERY_LIMITED_INFORMATION */, false, pid);

            if (handle == IntPtr.Zero) {
                return null;
            }

            try {
                NtQueryInformationProcess(handle, 60 /* ProcessCommandLineInformation */, IntPtr.Zero, 0, out int size);

                if (size <= 0 || size > 1 << 20) {
                    return null;
                }

                var buffer = Marshal.AllocHGlobal(size);

                try {
                    if (NtQueryInformationProcess(handle, 60, buffer, size, out _) != 0) {
                        return null;
                    }

                    // A UNICODE_STRING: its length in bytes, then (aligned) a pointer to the text, which sits in the buffer.
                    int length = (ushort)Marshal.ReadInt16(buffer);
                    var text = Marshal.ReadIntPtr(buffer, IntPtr.Size);
                    return text == IntPtr.Zero ? "" : Marshal.PtrToStringUni(text, length / 2);
                } finally {
                    Marshal.FreeHGlobal(buffer);
                }
            } finally {
                CloseHandle(handle);
            }
        }

        // Whether a command line asks the game to run without its anti-cheat.
        public static bool AsksNoAntiCheat(string commandLine) =>
            Regex.IsMatch(commandLine, @"(^|\s)" + Regex.Escape(NoAntiCheat) + @"(\s|$)", RegexOptions.IgnoreCase);

        public static bool IsGameImage(string image) =>
            image.EndsWith(@"\Meteorite\Binaries\Win64\HaloCampaignEvolved.exe", StringComparison.OrdinalIgnoreCase) ||
            image.EndsWith(@"\Meteorite\Binaries\WinGDK\HaloCampaignEvolved.exe", StringComparison.OrdinalIgnoreCase);

        static string? ImagePath(int pid) {
            var handle = OpenProcess(0x1000 /* PROCESS_QUERY_LIMITED_INFORMATION */, false, pid);

            if (handle == IntPtr.Zero) {
                return null;
            }

            try {
                var path = new StringBuilder(2048);
                int length = path.Capacity;
                return QueryFullProcessImageName(handle, 0, path, ref length) ? path.ToString() : null;
            } finally {
                CloseHandle(handle);
            }
        }

        // The game's main window to the front, once it has one. False while it has none.
        public static bool BringToFront(int pid) {
            try {
                using var process = Process.GetProcessById(pid);

                if (process.MainWindowHandle == IntPtr.Zero) {
                    return false;
                }

                SetForegroundWindow(process.MainWindowHandle);
                return true;
            } catch (Exception ex) when (ex is ArgumentException or InvalidOperationException or Win32Exception) {
                return true; // gone: nothing left to bring forward
            }
        }

        const int ErrorInsufficientBuffer = 122;

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
        static extern int GetPackagesByPackageFamily(string family, ref uint count, [Out] IntPtr[]? names, ref uint length, [Out] char[]? buffer);

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
        static extern int GetPackagePathByFullName(string fullName, ref uint length, StringBuilder? path);

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
        static extern int GetPackageFamilyName(IntPtr process, ref uint length, StringBuilder name);

        [DllImport("kernel32.dll", SetLastError = true)]
        static extern IntPtr OpenProcess(int access, bool inherit, int pid);

        [DllImport("kernel32.dll")]
        static extern bool CloseHandle(IntPtr handle);

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, EntryPoint = "QueryFullProcessImageNameW", SetLastError = true)]
        static extern bool QueryFullProcessImageName(IntPtr process, int flags, StringBuilder path, ref int length);

        [DllImport("user32.dll")]
        static extern bool SetForegroundWindow(IntPtr window);

        [DllImport("kernel32.dll", SetLastError = true)]
        static extern bool GetProcessInformation(IntPtr process, int infoClass, out uint information, int size);

        [DllImport("ntdll.dll")]
        static extern int NtQueryInformationProcess(IntPtr process, int infoClass, IntPtr information, int size, out int returned);

        [DllImport("ntdll.dll")]
        static extern int NtQueryObject(IntPtr handle, int infoClass, byte[] information, int size, out int returned);

        [DllImport("advapi32.dll", SetLastError = true)]
        static extern bool OpenProcessToken(IntPtr process, int access, out IntPtr token);

        [DllImport("advapi32.dll", SetLastError = true)]
        static extern bool GetTokenInformation(IntPtr token, int infoClass, out int information, int size, out int returned);

        [ComImport, Guid("2e941141-7f97-4756-ba1d-9decde894a3d"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        interface IApplicationActivationManager {
            [PreserveSig]
            int ActivateApplication([MarshalAs(UnmanagedType.LPWStr)] string appUserModelId, [MarshalAs(UnmanagedType.LPWStr)] string? arguments, int options, out uint processId);
        }

        [ComImport, Guid("45BA127D-10A8-46EA-8AB7-56EA9078943C")]
        class ApplicationActivationManager { }
    }
}
