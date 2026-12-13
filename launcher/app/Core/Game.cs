using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;
using Microsoft.Win32;

namespace HaloCEVR {
    enum Edition { Steam, Store }

    // Exe: the Steam build's shipping exe; null for the Store, whose install is an encrypted container.
    // Aumid: the Store build's "<package family>!<app id>".
    record GameInstall(Edition Edition, string Label, string? Exe, string? Aumid);

    // Finding Halo: Campaign Evolved, starting it, and finding its process. Nothing here writes into the game folder or
    // into another process.
    static class Game {
        public const string SteamAppId = "2806050";
        const string ProcessName = "HaloCampaignEvolved";
        const string StoreFamily = "Microsoft.198377053870B_8wekyb3d8bbwe";
        const string StoreAppIdFallback = "AppHaloCampaignEvolvedShipping"; // this package's id, used when its manifest is unreadable

        public static List<GameInstall> Detect() {
            var found = new List<GameInstall>();

            foreach (var library in SteamLibraries()) {
                var apps = Path.Combine(library, "steamapps");
                var match = Regex.Match(ReadText(Path.Combine(apps, $"appmanifest_{SteamAppId}.acf")), "\"installdir\"\\s+\"([^\"]+)\"");
                var folder = match.Success ? match.Groups[1].Value : "Halo Campaign Evolved";
                var exe = Path.Combine(apps, "common", folder, "Meteorite", "Binaries", "Win64", ProcessName + ".exe");

                if (File.Exists(exe) && !found.Any(g => string.Equals(g.Exe, exe, StringComparison.OrdinalIgnoreCase))) {
                    found.Add(new GameInstall(Edition.Steam, "Steam", exe, null));
                }
            }

            var store = StorePackage();

            if (store != null) {
                found.Add(new GameInstall(Edition.Store, "Microsoft Store / Game Pass", null, StoreFamily + "!" + StoreAppId(store)));
            }

            return found;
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
            var libraries = new List<string> { Path.GetFullPath(steam) };

            foreach (Match match in Regex.Matches(libraryFolders, "\"path\"\\s+\"([^\"]+)\"")) {
                var path = match.Groups[1].Value.Replace("\\\\", "\\");

                if (Path.IsPathFullyQualified(path) && !libraries.Contains(Path.GetFullPath(path), StringComparer.OrdinalIgnoreCase)) {
                    libraries.Add(Path.GetFullPath(path));
                }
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

        static string StoreAppId(string fullName) {
            uint length = 0;

            if (GetPackagePathByFullName(fullName, ref length, null) == ErrorInsufficientBuffer) {
                var path = new StringBuilder((int)length);

                if (GetPackagePathByFullName(fullName, ref length, path) == 0) {
                    var match = Regex.Match(ReadText(Path.Combine(path.ToString(), "AppxManifest.xml")), "<Application[^>]*\\sId=\"([^\"]+)\"");

                    if (match.Success) {
                        return match.Groups[1].Value;
                    }
                }
            }

            return StoreAppIdFallback;
        }

        // Steam: its own steam:// route. Store: packaged activation, the route the Start menu uses; a packaged game started
        // from its exe would have no package identity, so no licence.
        public static void Start(GameInstall game) {
            if (game.Edition == Edition.Store) {
                var manager = (IApplicationActivationManager)new ApplicationActivationManager();
                int result = manager.ActivateApplication(game.Aumid!, null, 0, out _);
                Marshal.ReleaseComObject(manager);

                if (result < 0) {
                    throw new LauncherException($"Windows could not start the Microsoft Store game (0x{result:X8}).");
                }

                return;
            }

            try {
                Process.Start(new ProcessStartInfo("steam://rungameid/" + SteamAppId) { UseShellExecute = true })?.Dispose();
            } catch (Win32Exception ex) {
                throw new LauncherException("Windows could not hand the launch to Steam (" + ex.Message + "). Is Steam installed?", false, ex);
            }
        }

        // For when Steam refuses to launch because it thinks the game is still running: the exe directly, with the app id in
        // its environment so Steamworks accepts it. Nothing is written into the game folder.
        public static void StartSteamDirect(GameInstall game) {
            var info = new ProcessStartInfo(game.Exe!) { UseShellExecute = false, WorkingDirectory = Path.GetDirectoryName(game.Exe!) };
            info.Environment.Remove("__COMPAT_LAYER");
            info.Environment["SteamAppId"] = SteamAppId;
            info.Environment["SteamGameId"] = SteamAppId;

            try {
                Process.Start(info)?.Dispose();
            } catch (Win32Exception ex) {
                throw new LauncherException("Could not start " + game.Exe + ": " + ex.Message, false, ex);
            }
        }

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

        [DllImport("kernel32.dll", SetLastError = true)]
        static extern IntPtr OpenProcess(int access, bool inherit, int pid);

        [DllImport("kernel32.dll")]
        static extern bool CloseHandle(IntPtr handle);

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, EntryPoint = "QueryFullProcessImageNameW", SetLastError = true)]
        static extern bool QueryFullProcessImageName(IntPtr process, int flags, StringBuilder path, ref int length);

        [DllImport("user32.dll")]
        static extern bool SetForegroundWindow(IntPtr window);

        [ComImport, Guid("2e941141-7f97-4756-ba1d-9decde894a3d"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        interface IApplicationActivationManager {
            [PreserveSig]
            int ActivateApplication([MarshalAs(UnmanagedType.LPWStr)] string appUserModelId, [MarshalAs(UnmanagedType.LPWStr)] string? arguments, int options, out uint processId);
        }

        [ComImport, Guid("45BA127D-10A8-46EA-8AB7-56EA9078943C")]
        class ApplicationActivationManager { }
    }
}
