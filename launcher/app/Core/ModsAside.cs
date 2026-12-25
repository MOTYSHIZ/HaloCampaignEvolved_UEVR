using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text.Json;
using System.Threading;

namespace HaloCEVR {
    // Another mod's files in the Xbox app's copy of the game (MJOLNIR's, and the UE4SS it runs on) must not be there while
    // step 1 runs the game with its anti-cheat. This moves them out before step 1 and back after it. Files are only
    // renamed, on the same drive: never copied, never deleted, never put over another file. A ledger beside the launcher
    // says what is out, written before the first move, so whatever interrupts a run, the next one can put everything back.
    // Only files: whether the game is running is the caller's to check.
    sealed class ModsAside {
        const string Bin = @"Meteorite\Binaries\WinGDK";
        const string Paks = @"Meteorite\Content\Paks";
        const string Proxy = Bin + @"\dwmapi.dll"; // loads UE4SS; the game ships no file of this name
        const string Ue4ss = Bin + @"\ue4ss";
        const string Mjolnir = "MJOLNIR";
        public const string OtherMod = "your other mod";

        // Content: the game's folder, the one with Meteorite in it. Aside: where its files are. Items: paths relative to both.
        sealed record Ledger(string Content, string Aside, string[] Items);

        readonly string m_file;
        readonly Action<string> m_log;
        readonly object m_lock = new();
        string m_said = "";
        string? m_note;

        public ModsAside(string launcherFolder, Action<string> log) => (m_file, m_log) = (Path.Combine(launcherFolder, "HaloCEVRLauncher.set-aside.json"), log);

        // Whether files may still be out of the game's folder.
        public bool Pending => File.Exists(m_file);

        // The game's folder the ledger is about, where its files are, what to call them, and when they were moved out, which
        // is just before the first start they made way for. Null when nothing is pending.
        public (string Content, string Aside, string Name, DateTime Since)? Where {
            get {
                lock (m_lock) {
                    return Read(out _) is { } ledger ? (ledger.Content, ledger.Aside, NameOf(ledger.Items), File.GetLastWriteTime(m_file)) : null;
                }
            }
        }

        // What the player has to know about files that stayed out for good, with the folder they are in. Once; null when nothing.
        public string? TakeNote() {
            lock (m_lock) {
                var note = m_note;
                m_note = null;
                return note;
            }
        }

        // The other mod's files in this copy, relative to `content`, UE4SS's loader first. Empty when there are none.
        public static List<string> Find(string content) {
            var found = new List<string>();

            if (File.Exists(Path.Combine(content, Proxy))) {
                found.Add(Proxy);
            }

            if (Directory.Exists(Path.Combine(content, Ue4ss))) {
                found.Add(Ue4ss);
            }

            try {
                found.AddRange(Directory.EnumerateFiles(Path.Combine(content, Paks), "*" + Mjolnir + "*").Select(file => Path.Combine(Paks, Path.GetFileName(file))));
            } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                // no such folder, or not ours to look into: nothing there to move either
            }

            return found;
        }

        // What the player calls these files.
        public static string NameOf(IEnumerable<string> items) => items.Any(item => item.Contains(Mjolnir, StringComparison.OrdinalIgnoreCase)) ? Mjolnir : OtherMod;

        // UE4SS's loader. The game starts UE4SS when it is there, so it must never be there without the rest.
        static bool IsLoader(string item) => string.Equals(item, Proxy, StringComparison.OrdinalIgnoreCase);

        // A ue4ss folder in the game without UE4SS.dll is no install, only a setting or a log that something wrote there
        // while the real folder was out.
        static bool IsLeftover(string item, string inGame) =>
            string.Equals(item, Ue4ss, StringComparison.OrdinalIgnoreCase) && Directory.Exists(inGame) && !File.Exists(Path.Combine(inGame, "UE4SS.dll"));

        // Such a folder makes way for the real one. It is kept, beside the set-aside folder.
        void MoveLeftover(string inGame, string aside) {
            var to = Path.Combine(Path.GetDirectoryName(aside)!, "HaloCEVR - leftover ue4ss " + Stamp);
            Move(inGame, to);
            m_log("a ue4ss folder without UE4SS.dll was in the way; it is now " + to);
        }

        static string Stamp => DateTime.Now.ToString("yyyyMMdd-HHmmss-fff");

        // A ledger is a file anyone can edit, so only the paths Find gives are ever moved back.
        static bool IsKnown(string? item) =>
            item != null && IsLoader(item) || string.Equals(item, Ue4ss, StringComparison.OrdinalIgnoreCase) ||
            item != null && SafePath.Normalise(item) == item && string.Equals(Path.GetDirectoryName(item), Paks, StringComparison.OrdinalIgnoreCase) &&
            Path.GetFileName(item).Contains(Mjolnir, StringComparison.OrdinalIgnoreCase);

        // The folder Windows' junctions lead to. A Store package is a junction, or two in a row, to XboxGames\<game>\Content.
        // One junction at a time: Windows refuses to resolve the whole chain for a folder under WindowsApps.
        public static string RealContent(string folder) {
            try {
                for (int i = 0; i < 8 && Directory.ResolveLinkTarget(folder, false) is { } target; ++i) {
                    folder = Path.TrimEndingDirectorySeparator(target.FullName);
                }
            } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                // as far as Windows lets us look
            }

            return folder;
        }

        // Moves this copy's files out; how many went. When one will not go, everything is put back and this throws.
        public int SetAside(string content) {
            lock (m_lock) {
                if (!RestoreNow()) {
                    throw new LauncherException(StillAside()); // one ledger at a time
                }

                var items = Find(content);

                if (items.Count == 0) {
                    return 0;
                }

                var name = NameOf(items);

                // The ledger would not be believed with such a name in it, and the files would stay out.
                if (items.Find(item => !IsKnown(item)) is { } unknown) {
                    m_log("not a name the ledger can hold: " + unknown);
                    throw new LauncherException("One of " + name + "'s files has a name the launcher cannot move safely, so nothing was moved and the game was not started. " +
                        "Rename or remove that file, then press Launch again:\n\n" + Path.GetFileName(unknown));
                }

                string? unused = null; // the new folder, until the ledger knows about it

                try {
                    var aside = unused = NewFolder(content);
                    Write(new Ledger(content, aside, items.ToArray()));
                    unused = null;

                    foreach (var item in items) {
                        var to = Path.Combine(aside, item);
                        Directory.CreateDirectory(Path.GetDirectoryName(to)!);
                        Move(Path.Combine(content, item), to);
                    }

                    m_log($"set aside {items.Count} of {name}'s files and folders in {aside}");
                    return items.Count;
                } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or Win32Exception) {
                    m_log("could not set " + name + " aside: " + ex.Message);

                    if (unused != null) {
                        RemoveEmpty(unused);
                    }

                    bool back = RestoreNow();
                    throw new LauncherException("The launcher could not move " + name + " out of the game's folder, so the game was not started. " +
                        "Close " + name + "'s launcher and anything else that is using the game's folder, then press Launch again." +
                        (back ? "" : "\n\n" + StillAside()) + "\n\nWindows said: " + ex.Message, false, ex);
                }
            }
        }

        // Puts back whatever is out. True when nothing is left to put back; false keeps the ledger for another try.
        public bool Restore() {
            lock (m_lock) {
                return RestoreNow();
            }
        }

        // For the player, when Restore could not put everything back.
        public string StillAside() {
            var name = Where?.Name ?? OtherMod;
            return "Some of " + name + "'s files are still out of the game's folder. Close " + name + "'s launcher and anything else that is using the game's folder, " +
                   "then press Launch again: the launcher puts them back first." + (Where is { } at ? " They are safe in " + at.Aside + "." : "");
        }

        bool RestoreNow() {
            if (Read(out bool unreadable) is not { } ledger) {
                return !unreadable;
            }

            if (!Directory.Exists(ledger.Aside)) {
                // Nothing went out, or it is all back. With the game's folder gone too, the drive may only be unplugged.
                return !Directory.Exists(ledger.Content) || Forget();
            }

            if (!Directory.Exists(ledger.Content)) {
                m_log("the game is no longer in " + ledger.Content + "; its mod files stay in " + ledger.Aside);
                m_note = "The game is no longer in " + ledger.Content + ", so " + NameOf(ledger.Items) + "'s files stay in " + ledger.Aside + ".";
                return Forget();
            }

            int moved = 0;
            var occupied = new List<string>();
            var failed = new List<(string Item, string Why)>();

            // The loader goes back last, and not while anything else could not.
            foreach (var item in ledger.Items.Reverse().OrderBy(IsLoader)) {
                var from = Path.Combine(ledger.Aside, item);
                var to = Path.Combine(ledger.Content, item);

                if (!Exists(from)) {
                    continue; // never went out, or is back already
                }

                if (IsLoader(item) && failed.Count > 0) {
                    break;
                }

                if (Exists(to) && !IsLeftover(item, to)) {
                    occupied.Add(item);
                    continue;
                }

                // An antivirus or the search indexer can hold a file for a moment.
                for (int attempt = 0; ; ++attempt) {
                    try {
                        if (Exists(to)) {
                            MoveLeftover(to, ledger.Aside);
                        }

                        Move(from, to);
                        ++moved;
                        break;
                    } catch (Win32Exception ex) {
                        if (attempt == 3 || failed.Count > 0) {
                            failed.Add((item, ex.Message));
                            break;
                        }

                        Thread.Sleep(150);
                    }
                }
            }

            if (moved > 0) {
                m_log($"put {moved} files and folders back into {ledger.Content}");
            }

            if (failed.Count > 0) {
                SayOnce($"{failed.Count} could not be put back, for example {failed[0].Item}: {failed[0].Why}");
                return false;
            }

            if (occupied.Count > 0) {
                m_log($"{occupied.Count} were in the game's folder again already, for example {occupied[0]}: those stay, and the ones set aside stay in {ledger.Aside}");
                var name = NameOf(ledger.Items);
                m_note = $"Files of {name} were installed again while the launcher had them out of the game's folder. The new ones stay in the game. The older ones are in {ledger.Aside}. If {name} works, you can delete that folder.";
            }

            RemoveEmpty(ledger.Aside);
            return Forget();
        }

        // Tries can repeat for as long as something holds a file; the log gets each reason once.
        void SayOnce(string line) {
            if (line != m_said) {
                m_log(m_said = line);
            }
        }

        bool Forget() {
            try {
                File.Delete(m_file);
            } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                SayOnce("the set-aside ledger could not be removed: " + ex.Message); // harmless: putting back twice does nothing
            }

            return true;
        }

        // Null when there is none to act on. `unreadable`: there is one, and it cannot be opened now.
        Ledger? Read(out bool unreadable) {
            unreadable = false;

            if (!Pending) {
                return null;
            }

            try {
                if (JsonSerializer.Deserialize<Ledger>(File.ReadAllText(m_file)) is { Content: { } content, Aside: { } aside, Items: { } items } ledger &&
                    Path.IsPathFullyQualified(content) && Path.IsPathFullyQualified(aside) && items.All(IsKnown)) {
                    return ledger;
                }

                Damaged();
            } catch (JsonException) {
                Damaged();
            } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                SayOnce("the set-aside ledger could not be read: " + ex.Message);
                unreadable = true;
            }

            return null;

            void Damaged() {
                SayOnce("the set-aside ledger is damaged and is not used; it is kept as " + m_file + ".damaged");

                try {
                    File.Move(m_file, m_file + ".damaged", true);
                } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                    // stays where it is, and is passed over again
                }
            }
        }

        // On the disk, whole, before any file moves.
        void Write(Ledger ledger) {
            var draft = m_file + ".new";

            using (var file = File.Create(draft)) {
                JsonSerializer.Serialize(file, ledger, new JsonSerializerOptions { WriteIndented = true });
                file.Flush(true);
            }

            File.Move(draft, m_file, true);
        }

        // A new folder on the game's drive, outside the game's own: beside it (in XboxGames), else at the top of the drive.
        static string NewFolder(string content) {
            var game = string.Equals(Path.GetFileName(content), "Content", StringComparison.OrdinalIgnoreCase) ? Path.GetDirectoryName(content) : content;
            var name = "HaloCEVR - mods set aside " + Stamp;
            var top = Path.Combine(Path.GetPathRoot(content)!, name);

            if (Path.GetDirectoryName(game) is string beside) {
                try {
                    return Directory.CreateDirectory(Path.Combine(beside, name)).FullName;
                } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                    // not ours to write to
                }
            }

            return Directory.CreateDirectory(top).FullName;
        }

        // Removes a set-aside folder and its folders as far as they are empty. A file in one keeps it.
        static void RemoveEmpty(string aside) {
            foreach (var folder in new[] { Bin, @"Meteorite\Binaries", Paks, @"Meteorite\Content", "Meteorite", "" }) {
                try {
                    Directory.Delete(Path.Combine(aside, folder), false);
                } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or ArgumentException) {
                    // not empty, or not there
                }
            }
        }

        static bool Exists(string path) => File.Exists(path) || Directory.Exists(path);

        // A rename and nothing else. .NET's own File.Move copies and deletes when the target is on another drive.
        static void Move(string from, string to) {
            static string Long(string path) => path.StartsWith(@"\\", StringComparison.Ordinal) ? path : @"\\?\" + path;

            if (!MoveFileEx(Long(from), Long(to), 0)) {
                throw new Win32Exception(Marshal.GetLastWin32Error());
            }
        }

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, EntryPoint = "MoveFileExW", SetLastError = true)]
        [return: MarshalAs(UnmanagedType.Bool)]
        static extern bool MoveFileEx(string from, string to, int flags);
    }
}
