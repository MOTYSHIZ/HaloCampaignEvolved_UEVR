using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32;

namespace HaloCEVR {
    // REPORT A PROBLEM, from the launcher. The same zip as the in-game button (src\features\report\Report.cpp): the same
    // files under the same names, in <profile>\reports\HaloVR-report-<stamp>.zip, cleaned the same way. Nothing is sent
    // anywhere. It never asks the plugin for anything, so it works when the game never started or never reached VR, and
    // packs what exists when the mod is not installed yet.
    //
    // On top of the in-game report it adds what only the launcher knows, under launcher\: its log (this run and the
    // last), its settings, the identity of the mod it carries, and a "THE LAUNCHER" part in report.txt naming the copy
    // of the game it starts. The game's module list is read from the running game when there is one.
    //
    // Keep the two in step: a file added to or a rule changed in one belongs in the other.

    // What is taken out of every text file in the report (Redactor in Report.cpp, rule for rule):
    //  - the Windows user folder, in every spelling a log or settings file writes it (backslashes, forward slashes,
    //    doubled backslashes as in JSON; UTF-8 and the system code page) -> %USERPROFILE%
    //  - the name after "<drive>:\Users\" in any other path -> %USER%
    //  - the Windows user name and the computer name as whole words, where distinctive -> %USERNAME%, %COMPUTERNAME%
    //  - the names of the game's per-account settings folders -> %ACCOUNT%
    //  - Steam account numbers (17 digits from 7656119) and Xbox account numbers (16 digits from 2533 or 2535)
    // A name written some other way (a nickname, a file name the player chose) is not found.
    //
    // Text is cleaned as BYTES, like the C++: each file is read into a string with one char per byte (Latin-1), so a
    // file in any encoding comes back out unchanged except where a name was replaced, and every name is searched for in
    // both its UTF-8 and its code-page spelling.
    class Redactor {
        static readonly Encoding Bytes = Encoding.Latin1;

        readonly List<string> m_forms = new();     // the user folder
        readonly List<string> m_users = new();     // the user name
        readonly List<string> m_computers = new(); // the computer name
        readonly List<string> m_accounts = new();  // the game's per-account settings folders

        public Redactor(string userProfile, string userName, string computerName, IEnumerable<string> accountFolders, Encoding? codePage = null) {
            var encodings = new List<Encoding> { Encoding.UTF8 };

            if (codePage != null && codePage.CodePage != Encoding.UTF8.CodePage) {
                encodings.Add(codePage);
            }

            if (userProfile.Length > 0) {
                foreach (var e in encodings) {
                    var a = InBytes(userProfile, e);

                    if (a.Length < 4) {
                        continue;
                    }

                    var dbl = a.Replace("\\", "\\\\");
                    AddOnce(m_forms, dbl);
                    AddOnce(m_forms, a);
                    AddOnce(m_forms, a.Replace('\\', '/'));
                }

                // The folder's own name: it can differ from the sign-in name.
                int slash = userProfile.LastIndexOfAny(new[] { '\\', '/' });

                if (slash >= 0) {
                    AddName(m_users, userProfile[(slash + 1)..], encodings);
                }
            }

            AddName(m_users, userName, encodings);
            AddName(m_computers, computerName, encodings);

            foreach (var folder in accountFolders) {
                // An account folder is a long id; the game's own folders beside it are short words.
                var a = InBytes(folder, Encoding.UTF8);

                if (a.Length >= 8 && a.Any(IsDigit)) {
                    AddOnce(m_accounts, a);
                }
            }
        }

        // The one for this PC and this Windows user.
        public static Redactor ForThisPc() {
            Encoding? codePage = null;

            try {
                codePage = CodePagesEncodingProvider.Instance.GetEncoding((int)GetACP());
            } catch (Exception ex) when (ex is ArgumentException or NotSupportedException) {
            }

            return new Redactor(Environment.GetEnvironmentVariable("USERPROFILE") ?? "", Environment.GetEnvironmentVariable("USERNAME") ?? "",
                                Environment.GetEnvironmentVariable("COMPUTERNAME") ?? "", GameSettingsFolders().Select(f => Path.GetFileName(f)), codePage);
        }

        [DllImport("kernel32.dll")]
        static extern uint GetACP();

        // <LocalAppData>\Meteorite\Saved\Config\<account>\ for each account, and the same under the Store package's own
        // AppData, where a packaged game's writes can land when seen from outside it.
        public static IEnumerable<string> GameSettingsFolders() {
            var local = Environment.GetEnvironmentVariable("LOCALAPPDATA") ?? "";

            if (local.Length == 0) {
                yield break;
            }

            foreach (var config in new[] { Path.Combine(local, "Meteorite", "Saved", "Config"),
                                           Path.Combine(local, "Packages", Game.StoreFamily, "LocalCache", "Local", "Meteorite", "Saved", "Config") }) {
                string[] subs;

                try {
                    subs = Directory.Exists(config) ? Directory.GetDirectories(config) : Array.Empty<string>();
                } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                    continue;
                }

                foreach (var sub in subs.OrderBy(s => s, StringComparer.OrdinalIgnoreCase)) {
                    if (!Path.GetFileName(sub).StartsWith('.')) {
                        yield return sub;
                    }
                }
            }
        }

        static string InBytes(string text, Encoding e) => Bytes.GetString(e.GetBytes(text));

        static void AddOnce(List<string> list, string s) {
            if (!list.Contains(s, StringComparer.Ordinal)) {
                list.Add(s);
            }
        }

        static void AddName(List<string> list, string name, List<Encoding> encodings) {
            if (name.Length == 0) {
                return;
            }

            foreach (var e in encodings) {
                var a = InBytes(name, e);

                if (Distinctive(a)) {
                    AddOnce(list, a);
                }
            }
        }

        static readonly string[] Common = { "user", "users", "admin", "administrator", "owner", "default", "public", "guest", "desktop", "laptop",
            "windows", "steam", "xbox", "halo", "game", "games", "gamer", "gaming", "home", "test", "player", "local", "system", "unknown", "none",
            "null", "true", "false" };

        // A name that is safe to replace wherever it stands as a word: long enough, and not an everyday word that a log
        // would also use for something else.
        public static bool Distinctive(string name) => name.Length >= 4 && !Common.Contains(Lower(name));

        public byte[] Clean(byte[] data) => Bytes.GetBytes(Clean(Bytes.GetString(data)));

        // Text made here (report.txt, the module list): written out as UTF-8.
        public byte[] CleanText(string text) => Clean(Encoding.UTF8.GetBytes(text));

        // `text` holds one char per byte.
        string Clean(string text) {
            foreach (var f in m_forms) {
                text = Replace(text, f, "%USERPROFILE%", false);
            }

            text = ReplaceUsersPaths(text);

            foreach (var a in m_accounts) {
                text = Replace(text, a, "%ACCOUNT%", true);
            }

            foreach (var u in m_users) {
                text = Replace(text, u, "%USERNAME%", true);
            }

            foreach (var c in m_computers) {
                text = Replace(text, c, "%COMPUTERNAME%", true);
            }

            text = ReplaceIdDigits(text, "7656119", 17, "%STEAMID%");
            text = ReplaceIdDigits(text, "2533", 16, "%XBOXID%");
            return ReplaceIdDigits(text, "2535", 16, "%XBOXID%");
        }

        static bool IsDigit(char c) => c is >= '0' and <= '9';
        static char LowerAscii(char c) => c is >= 'A' and <= 'Z' ? (char)(c + 32) : c;
        static string Lower(string s) => new(s.Select(LowerAscii).ToArray());
        static bool IsAlnumAscii(char c) => c is >= '0' and <= '9' or >= 'a' and <= 'z' or >= 'A' and <= 'Z';
        static bool IsSlash(char c) => c is '\\' or '/';

        // Every occurrence of `what`, compared without regard to ASCII case; with `word`, only where no letter or digit
        // stands on either side, so a name inside a longer word is left alone.
        static string Replace(string text, string what, string with, bool word) {
            if (what.Length < 4 || text.Length < what.Length) {
                return text;
            }

            var lowWhat = Lower(what);
            var output = new StringBuilder();
            int i = 0, copied = 0, last = text.Length - what.Length;

            while (i <= last) {
                bool hit = true;

                for (int k = 0; hit && k < what.Length; ++k) {
                    hit = LowerAscii(text[i + k]) == lowWhat[k];
                }

                hit = hit && (!word || ((i == 0 || !IsAlnumAscii(text[i - 1])) && (i + what.Length >= text.Length || !IsAlnumAscii(text[i + what.Length]))));

                if (!hit) {
                    ++i;
                    continue;
                }

                output.Append(text, copied, i - copied).Append(with);
                i += what.Length;
                copied = i;
            }

            return copied == 0 ? text : output.Append(text, copied, text.Length - copied).ToString();
        }

        static readonly string[] Shared = { "public", "default", "default user", "all users", "%user%" };

        // Replace the folder name after "<drive>:\Users\" (any slash, single or doubled) with %USER%: another program's
        // path to a user folder, which may not be the profile this process runs under. Only where a slash ends the name
        // on the same line, so a sentence about "C:\Users" is not cut up.
        static string ReplaceUsersPaths(string text) {
            var output = new StringBuilder();
            int copied = 0;

            for (int i = 2; i + 6 < text.Length; ++i) {
                if (!IsSlash(text[i]) || text[i - 1] != ':') {
                    continue;
                }

                int j = i;

                while (j < text.Length && IsSlash(text[j])) {
                    ++j;
                }

                if (j + 5 >= text.Length) {
                    break;
                }

                if (Lower(text.Substring(j, 5)) != "users" || !IsSlash(text[j + 5])) {
                    continue;
                }

                int name = j + 5;

                while (name < text.Length && IsSlash(text[name])) {
                    ++name;
                }

                int end = name;

                while (end < text.Length && end - name <= 64 && !IsSlash(text[end]) && "\r\n\"<>|*?:".IndexOf(text[end]) < 0) {
                    ++end;
                }

                if (end >= text.Length || end == name || !IsSlash(text[end])) {
                    continue;
                }

                if (Shared.Contains(Lower(text[name..end]))) {
                    continue;
                }

                output.Append(text, copied, name - copied).Append("%USER%");
                copied = end;
                i = end;
            }

            return copied == 0 ? text : output.Append(text, copied, text.Length - copied).ToString();
        }

        // Replace a run of exactly `total` digits that starts with `prefix` and has no digit on either side.
        static string ReplaceIdDigits(string text, string prefix, int total, string with) {
            if (text.Length < total) {
                return text;
            }

            var output = new StringBuilder();
            int copied = 0;

            for (int i = 0; i + total <= text.Length; ++i) {
                if (text[i] != prefix[0] || (i > 0 && IsDigit(text[i - 1])) || string.CompareOrdinal(text, i, prefix, 0, prefix.Length) != 0) {
                    continue;
                }

                int n = 0;

                while (i + n < text.Length && IsDigit(text[i + n])) {
                    ++n;
                }

                if (n != total) {
                    i += n - 1;
                    continue;
                }

                output.Append(text, copied, i - copied).Append(with);
                copied = i + total;
                i = copied - 1;
            }

            return copied == 0 ? text : output.Append(text, copied, text.Length - copied).ToString();
        }
    }

    class ReportRequest {
        public string Profile { get; init; } = "";              // the UEVR profile folder; it need not exist
        public string Description { get; init; } = "";          // what the player typed
        public bool WithDump { get; init; }                    // crash.dmp, which cannot be cleaned
        public string LauncherFolder { get; init; } = "";       // the launcher's own folder: its log, settings and package
        public string LauncherFacts { get; init; } = "";        // lines for the report's "THE LAUNCHER" part
        public GameInstall? Game { get; init; }                // the copy of the game the launcher starts
        public int GamePid { get; init; }                      // the running game, or 0
        public Redactor? Redactor { get; init; }               // null: the one for this PC
        public DateTime Now { get; init; } = DateTime.Now;
        public bool DescribePc { get; init; } = true;           // false in the tests: the PC's own facts are not theirs to check
        public IEnumerable<string>? GameSettings { get; init; } // the game's per-account settings folders; null: this PC's
    }

    class ReportResult {
        public string FileName = "";
        public string FilePath = "";
        public long Size;
        public bool DumpIncluded;
        public List<string> Entries = new();     // the names inside the zip, in order
    }

    static class ProblemReport {
        // Limits, the same as the in-game report's: a report must fit a chat attachment (10 MB is a common ceiling), so
        // the logs are cut to their newest part, which is where the problem is.
        const int LogTail = 3 * 1024 * 1024;      // log.txt
        const int PrevLogTail = 1024 * 1024;      // log.prev.txt (the session before)
        const int LayerTail = 256 * 1024;         // apilayer\halo_vr_layer.log
        const int SmallFile = 256 * 1024;         // any settings file larger than this is skipped
        const int DumpMax = 4 * 1024 * 1024;      // crash.dmp
        const int DescriptionMax = 64 * 1024;     // what the player wrote
        const int LauncherLogTail = 1024 * 1024;  // the launcher's own logs

        public const string FolderName = "reports";
        public const string LauncherFolderInZip = "launcher/";

        public static string ReportsFolder(string profile) => Path.Combine(profile, FolderName);

        public static ReportResult Create(ReportRequest request) {
            var red = request.Redactor ?? Redactor.ForThisPc();
            var p = request.Profile;
            var now = request.Now;
            var result = new ReportResult { FileName = $"HaloVR-report-{now:yyyyMMdd-HHmmss}.zip" };
            var dir = ReportsFolder(p);
            bool hadProfile = Directory.Exists(p);
            Directory.CreateDirectory(dir);
            result.FilePath = Path.Combine(dir, result.FileName);

            try {
                using (var stream = new FileStream(result.FilePath, FileMode.Create, FileAccess.Write, FileShare.None))
                using (var zip = new ZipArchive(stream, ZipArchiveMode.Create)) {
                    Pack(zip, request, red, result, hadProfile);
                }
            } catch {
                try {
                    File.Delete(result.FilePath);
                } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                }

                throw;
            }

            result.Size = new FileInfo(result.FilePath).Length;
            return result;
        }

        static void Pack(ZipArchive zip, ReportRequest request, Redactor red, ReportResult result, bool hadProfile) {
            var p = request.Profile;
            var notes = new StringBuilder();

            void Add(string name, byte[] data) {
                var entry = zip.CreateEntry(name, CompressionLevel.Optimal);
                entry.LastWriteTime = request.Now;
                using var to = entry.Open();
                to.Write(data, 0, data.Length);
                result.Entries.Add(name);
            }

            void AddText(string path, string name, int limit, bool tail) {
                var fi = new FileInfo(path);

                if (!fi.Exists) {
                    return;
                }

                if (!tail && fi.Length > limit) {
                    notes.Append($"  {name}: left out ({fi.Length} bytes)\r\n");
                    return;
                }

                if (ReadTail(path, limit) is not { } read) {
                    notes.Append($"  {name}: could not be read\r\n");
                    return;
                }

                var (data, cut) = read;

                Add(name, red.Clean(data));
                notes.Append($"  {name}: {fi.Length} bytes, written {TimeText(fi.LastWriteTime)}{(cut ? " (newest part only)" : "")}\r\n");
            }

            // The settings files in one folder: small text files by extension. `skip` names are the shipped reference texts,
            // which every player has unchanged, and the files the in-game menu talks to the plugin through.
            void AddFolder(string folder, string prefix, string[] skip) {
                foreach (var file in Files(folder)) {
                    var name = Path.GetFileName(file);

                    if (!new[] { ".cfg", ".txt", ".json", ".ini" }.Any(e => name.EndsWith(e, StringComparison.OrdinalIgnoreCase)) ||
                        skip.Contains(name, StringComparer.OrdinalIgnoreCase) || !name.All(c => c >= 32 && c < 127)) {
                        continue; // a name outside plain ASCII is left out, as in-game
                    }

                    AddText(file, prefix + name, SmallFile, false);
                }
            }

            AddText(Path.Combine(p, "log.txt"), "log.txt", LogTail, true);
            AddText(Path.Combine(p, "log.prev.txt"), "log.prev.txt", PrevLogTail, true);
            AddText(Path.Combine(p, "apilayer", "halo_vr_layer.log"), "apilayer/halo_vr_layer.log", LayerTail, true);
            AddFolder(p, "", new[] { "halo_vr_user_reference.txt", "halo_vr_vehicle_mesh_reference.txt", "log.txt", "log.prev.txt" });
            AddFolder(Path.Combine(p, "data"), "data/", new[] { "halo_vr_user_reference.txt", "halo_vr_report_text.txt", "halo_vr_report_status.txt", "halo_vr_menu_set.txt" });

            // The game's own settings (graphics, controls): <LocalAppData>\Meteorite\Saved\Config\<id>\*GameUserSettings.ini.
            // The folder between is an account id, so only the file name goes into the report.
            var gameDone = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

            foreach (var sub in request.GameSettings ?? Redactor.GameSettingsFolders()) {
                foreach (var file in Files(sub).Where(f => f.EndsWith("GameUserSettings.ini", StringComparison.OrdinalIgnoreCase))) {
                    if (gameDone.Add(Path.GetFileName(file))) { // a second account's copy: the first found is enough
                        AddText(file, "game/" + Path.GetFileName(file), 256 * 1024, false);
                    }
                }
            }

            var dump = new FileInfo(Path.Combine(p, "crash.dmp"));

            if (dump.Exists && request.WithDump && dump.Length <= DumpMax && ReadTail(dump.FullName, DumpMax) is { } dumpRead) {
                Add("crash.dmp", dumpRead.Data);
                result.DumpIncluded = true;
                notes.Append($"  crash.dmp: {dump.Length} bytes, written {TimeText(dump.LastWriteTime)} (a memory snapshot: not cleaned of names)\r\n");
            } else if (dump.Exists) {
                notes.Append($"  crash.dmp: NOT included{(request.WithDump && dump.Length > DumpMax ? ", too large" : "")} ({dump.Length} bytes, written {TimeText(dump.LastWriteTime)})\r\n");
            }

            Add("modules.txt", red.CleanText(ListModules(request.GamePid)));

            // The launcher's own files, which the in-game report cannot have.
            var launcherNotes = new StringBuilder();
            var before = notes.Length;
            var lf = request.LauncherFolder;

            if (lf.Length > 0) {
                AddText(Path.Combine(lf, "HaloCEVRLauncher.log"), LauncherFolderInZip + "HaloCEVRLauncher.log", LauncherLogTail, true);
                AddText(Path.Combine(lf, "HaloCEVRLauncher.previous.log"), LauncherFolderInZip + "HaloCEVRLauncher.previous.log", LauncherLogTail, true);
                AddText(Path.Combine(lf, "HaloCEVRLauncher.settings.json"), LauncherFolderInZip + "HaloCEVRLauncher.settings.json", SmallFile, false);
                AddText(Path.Combine(lf, Package.InstalledReleaseName), LauncherFolderInZip + Package.InstalledReleaseName, SmallFile, false);
                AddText(Path.Combine(lf, Package.DiagnosticName), LauncherFolderInZip + Package.DiagnosticName, SmallFile, false);
                AddText(Path.Combine(lf, "ModFiles", "BUILD-IDENTITY.txt"), LauncherFolderInZip + "BUILD-IDENTITY.txt", SmallFile, false);
            }

            launcherNotes.Append(notes, before, notes.Length - before);
            notes.Length = before;

            var description = request.Description.Length > DescriptionMax ? request.Description[..DescriptionMax] : request.Description;
            var report = new StringBuilder();
            report.Append("Halo: Campaign Evolved VR -- problem report\r\n");
            report.Append($"Made {request.Now:yyyy-MM-dd HH:mm:ss} local time, from the launcher\r\n\r\n");
            report.Append("WHAT THE PLAYER WROTE\r\n---------------------\r\n");
            report.Append(description.Trim().Length == 0 ? "(nothing)\r\n" : description.Replace("\r\n", "\n").Replace("\n", "\r\n"));
            report.Append("\r\n\r\nTHE GAME AND THE MOD\r\n--------------------\r\n");
            DescribeBinaries(report, request);

            if (request.DescribePc) {
                report.Append("\r\nTHE PC\r\n------\r\n");
                DescribeSystem(report);
            }

            report.Append("\r\nTHE LAUNCHER\r\n------------\r\n");
            report.Append(request.LauncherFacts.Replace("\r\n", "\n").Replace("\n", "\r\n"));

            if (!request.LauncherFacts.EndsWith('\n')) {
                report.Append("\r\n");
            }

            report.Append("\r\nFILES IN THIS REPORT\r\n--------------------\r\n");
            report.Append("In every text file the Windows user folder is written as %USERPROFILE%, and the user name, the\r\n" +
                          "computer name and Steam or Xbox account numbers are replaced where they could be found.\r\n");

            if (!hadProfile) {
                report.Append("  (the mod's profile folder does not exist yet: the mod has not been installed)\r\n");
            }

            report.Append(notes);
            report.Append(request.GamePid != 0 ? "  modules.txt: every module loaded into the game\r\n" : "  modules.txt: the game was not running when this report was made\r\n");
            report.Append(launcherNotes);
            Add("report.txt", red.CleanText(report.ToString()));
        }

        // A folder's files by name, or none when it cannot be read.
        static IEnumerable<string> Files(string folder) {
            try {
                return Directory.Exists(folder) ? Directory.GetFiles(folder).OrderBy(f => f, StringComparer.OrdinalIgnoreCase).ToArray() : Array.Empty<string>();
            } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                return Array.Empty<string>();
            }
        }

        static string TimeText(DateTime local) => local.ToString("yyyy-MM-dd HH:mm");

        // The newest `max` bytes of a file, opened with full sharing (UEVR and the launcher may be writing their logs);
        // null when it cannot be opened.
        static (byte[] Data, bool Cut)? ReadTail(string path, int max) {
            try {
                using var f = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
                long size = f.Length;
                bool cut = size > max;

                if (cut) {
                    f.Seek(size - max, SeekOrigin.Begin);
                }

                var data = new byte[cut ? max : size];
                int got = 0, n;

                while (got < data.Length && (n = f.Read(data, got, data.Length - got)) > 0) {
                    got += n;
                }

                return (got == data.Length ? data : data[..got], cut);
            } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                return null;
            }
        }

        static string? Reg(RegistryKey root, string key, string value) {
            try {
                using var k = root.OpenSubKey(key);
                return k?.GetValue(value, null, RegistryValueOptions.DoNotExpandEnvironmentNames)?.ToString();
            } catch (Exception ex) when (ex is System.Security.SecurityException or IOException or UnauthorizedAccessException) {
                return null;
            }
        }

        // The game's exe, the mod's plugin and the release that installed it, and UEVR's settings from its config.txt:
        // what the in-game report asks UEVR for, read from disk instead.
        static void DescribeBinaries(StringBuilder lines, ReportRequest request) {
            if (request.Game is { } game) {
                var fi = new FileInfo(game.Exe);
                var low = game.Exe.ToLowerInvariant();
                var store = low.Contains("\\wingdk\\") ? "Microsoft Store / Game Pass" : low.Contains("\\win64\\") ? "Steam" : "unknown";
                var size = Exists(fi) ? $"{fi.Length} bytes, {TimeText(fi.LastWriteTime)}" : "not readable from outside the game";
                lines.Append($"Game: {game.Exe} ({size}) -- {store} build, started through {game.Label}\r\n");
            } else {
                lines.Append("Game: no copy of the game chosen in the launcher\r\n");
            }

            var p = request.Profile;
            var dll = new FileInfo(Path.Combine(p, "plugins", "halo_vr.dll"));
            lines.Append(dll.Exists ? $"Mod plugin: {dll.FullName} ({dll.Length} bytes, {TimeText(dll.LastWriteTime)})\r\n" : "Mod plugin: not installed\r\n");

            var record = Path.Combine(p, Profile.InstallRecord);
            var release = File.Exists(record) ? KeyValueText.Get(SafeRead(record), "release_tag") : "";
            lines.Append($"Mod release: {(release.Length > 0 ? release : "no install record")}\r\n");

            var config = Path.Combine(p, "config.txt");

            if (File.Exists(config)) {
                var text = SafeRead(config);

                foreach (var key in new[] { "VR_RenderingMethod", "VR_SyncedSequentialMethod", "VR_NativeStereoFix", "VR_GhostingFix", "OpenXR_ResolutionScale",
                                            "VR_AimMethod", "VR_DecoupledPitch", "UI_FollowView", "UI_Distance", "VR_2DScreenMode", "FrameworkConfig_AdvancedMode",
                                            "VR_WorldScale" }) {
                    if (KeyValueText.Get(text, key) is { Length: > 0 } value) {
                        lines.Append($"UEVR {key} = {value} (config.txt)\r\n");
                    }
                }
            }
        }

        static bool Exists(FileInfo fi) {
            try {
                return fi.Exists;
            } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                return false;
            }
        }

        static string SafeRead(string file) {
            try {
                using var f = new FileStream(file, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
                using var r = new StreamReader(f);
                return r.ReadToEnd();
            } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                return "";
            }
        }

        // What the PC is: describe_system in Report.cpp. Registry and API reads only; nothing here starts another program.
        static void DescribeSystem(StringBuilder lines) {
            const string nt = @"SOFTWARE\Microsoft\Windows NT\CurrentVersion";
            var lm = Registry.LocalMachine;
            object? ubr = null;

            try {
                using var k = lm.OpenSubKey(nt);
                ubr = k?.GetValue("UBR");
            } catch (Exception ex) when (ex is System.Security.SecurityException or IOException or UnauthorizedAccessException) {
            }

            lines.Append($"Windows: {Reg(lm, nt, "ProductName")} {Reg(lm, nt, "DisplayVersion")}, build {Reg(lm, nt, "CurrentBuild")}.{ubr ?? 0}\r\n");
            lines.Append($"Processor: {Reg(lm, @"HARDWARE\DESCRIPTION\System\CentralProcessor\0", "ProcessorNameString")}\r\n");

            var mem = new MemoryStatusEx { Length = (uint)Marshal.SizeOf<MemoryStatusEx>() };

            if (GlobalMemoryStatusEx(ref mem)) {
                lines.Append($"Memory: {mem.TotalPhys / 1073741824.0:0.0} GB, {mem.AvailPhys / 1073741824.0:0.0} GB free\r\n");
            }

            // Graphics cards and their driver versions. One line per card, however many outputs it has.
            var seen = new List<string>();

            for (uint i = 0; i < 16; ++i) {
                var dd = new DisplayDevice { Cb = (uint)Marshal.SizeOf<DisplayDevice>() };

                if (!EnumDisplayDevices(null, i, ref dd, 0)) {
                    break;
                }

                if (seen.Contains(dd.DeviceString)) {
                    continue;
                }

                seen.Add(dd.DeviceString);
                string? driver = null, date = null;
                const string machine = @"\Registry\Machine\";

                if (dd.DeviceKey.StartsWith(machine, StringComparison.OrdinalIgnoreCase)) {
                    var sub = dd.DeviceKey[machine.Length..];
                    driver = Reg(lm, sub, "DriverVersion");
                    date = Reg(lm, sub, "DriverDate");
                }

                lines.Append($"Graphics card: {dd.DeviceString} (driver {(string.IsNullOrEmpty(driver) ? "?" : driver)}, {(string.IsNullOrEmpty(date) ? "?" : date)})\r\n");
            }

            // OpenXR: the runtime Windows hands to every program, an override in the environment, and the layers that load
            // into every OpenXR program (a value of 0 is switched on).
            const string xr = @"SOFTWARE\Khronos\OpenXR\1";
            lines.Append($"OpenXR active runtime: {Reg(lm, xr, "ActiveRuntime")}\r\n");

            // The launcher's own environment, then the user's saved one: a game started later takes the saved value.
            foreach (var (scope, label) in new[] { (EnvironmentVariableTarget.Process, "in the launcher"), (EnvironmentVariableTarget.User, "saved for this user") }) {
                if (Environment.GetEnvironmentVariable("XR_RUNTIME_JSON", scope) is { Length: > 0 } env) {
                    lines.Append($"XR_RUNTIME_JSON (overrides the active runtime; {label}): {env}\r\n");
                }
            }

            foreach (var (root, who) in new[] { (Registry.LocalMachine, "all users"), (Registry.CurrentUser, "this user") }) {
                try {
                    using var k = root.OpenSubKey(xr + @"\ApiLayers\Implicit");

                    if (k == null) {
                        continue;
                    }

                    foreach (var name in k.GetValueNames().Take(64)) {
                        bool on = k.GetValueKind(name) == RegistryValueKind.DWord && k.GetValue(name) is int v && v == 0;
                        lines.Append($"OpenXR layer ({who}, {(on ? "on" : "off")}): {name}\r\n");
                    }
                } catch (Exception ex) when (ex is System.Security.SecurityException or IOException or UnauthorizedAccessException) {
                }
            }
        }

        // Every module loaded into the running game, with its size: overlays, capture tools and other injected software
        // show up here and nowhere else.
        static string ListModules(int pid) {
            if (pid == 0) {
                return "The game was not running when this report was made, so no module list.\r\n";
            }

            var output = new StringBuilder();

            try {
                using var process = Process.GetProcessById(pid);

                foreach (ProcessModule module in process.Modules) {
                    var path = module.FileName ?? "";
                    var fi = new FileInfo(path);
                    var size = Exists(fi) ? fi.Length : 0;
                    var time = Exists(fi) ? TimeText(fi.LastWriteTime) : "?";
                    output.Append($"{size,10}  {time}  {path}\r\n");
                }
            } catch (Exception ex) when (ex is ArgumentException or InvalidOperationException or System.ComponentModel.Win32Exception or NotSupportedException) {
                output.Append("could not list modules: " + ex.Message + "\r\n");
            }

            return output.ToString();
        }

        [StructLayout(LayoutKind.Sequential)]
        struct MemoryStatusEx {
            public uint Length, MemoryLoad;
            public ulong TotalPhys, AvailPhys, TotalPageFile, AvailPageFile, TotalVirtual, AvailVirtual, AvailExtendedVirtual;
        }

        [DllImport("kernel32.dll", SetLastError = true)]
        static extern bool GlobalMemoryStatusEx(ref MemoryStatusEx buffer);

        [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
        struct DisplayDevice {
            public uint Cb;
            [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string DeviceName;
            [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] public string DeviceString;
            public uint StateFlags;
            [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] public string DeviceID;
            [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] public string DeviceKey;
        }

        [DllImport("user32.dll", CharSet = CharSet.Unicode, EntryPoint = "EnumDisplayDevicesW")]
        static extern bool EnumDisplayDevices(string? device, uint index, ref DisplayDevice info, uint flags);
    }
}
