using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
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
    // The set-aside folder holds a copy of it, for a launcher that was unzipped somewhere else since. It also keeps the
    // normal start they are out for, because they may not go back while that one can still come up.
    sealed class ModsAside {
        const string Bin = @"Meteorite\Binaries\WinGDK";
        const string Paks = @"Meteorite\Content\Paks";
        const string Proxy = Bin + @"\dwmapi.dll"; // loads UE4SS; the game ships no file of this name
        const string Ue4ss = Bin + @"\ue4ss";
        const string Mjolnir = "MJOLNIR";
        public const string OtherMod = "your other mod";
        const string LedgerName = "HaloCEVRLauncher.set-aside.json";
        const string FolderName = "HaloCEVR - mods set aside "; // then the time

        // Content: the game's folder, the one with Meteorite in it. Aside: where its files are. Items: paths relative to both.
        // Out: when the first of them went out, in UTC. Start: the normal start that may still come up, if one may.
        // Launcher, LauncherStarted: the process that wrote it, by its id and when it started (UTC).
        sealed record Ledger(string Content, string Aside, string[] Items, DateTime? Out, NormalStart? Start, int Launcher, DateTime? LauncherStarted);

        // What came of trying to put the files back. StartComing and GameUp: not yet. InUse: another launcher that is running
        // has them out. Stuck: something holds a file.
        public enum Back { Done, StartComing, GameUp, InUse, Stuck }

        readonly string m_file;
        readonly Action<string> m_log;
        readonly object m_lock = new();
        readonly Func<string, bool> m_running;
        readonly Func<string, DateTime, bool> m_up;
        readonly Func<bool> m_asks;
        NormalStart? m_start;
        DateTime m_startKept; // From, as the ledger has it
        string[] m_contents = Array.Empty<string>(); // the copies to look for set-aside folders beside
        readonly HashSet<string> m_adopted = new(StringComparer.OrdinalIgnoreCase);
        string m_said = "";
        string? m_note;

        // `running`: whether the game or its anti-cheat starter in this folder runs. `up`: whether anything of a normal start
        // of it, asked for at this time (UTC), does. `asks`: whether an Xbox message is up. The tests bring their own.
        public ModsAside(string launcherFolder, Action<string> log, Func<string, bool>? running = null, Func<string, DateTime, bool>? up = null, Func<bool>? asks = null) {
            (m_file, m_log) = (Path.Combine(launcherFolder, LedgerName), log);
            m_running = running ?? (content => !Game.ModsMayGoBack(content));
            m_up = up ?? ((content, asked) => Game.NormalStart(content, asked.ToLocalTime()).Count > 0);
            m_asks = asks ?? Game.GamingServicesAsks;
            m_start = Read(out _)?.Start;
        }

        // Whether files may still be out of the game's folder.
        public bool Pending => File.Exists(m_file);

        // The last normal start the launcher asked for, until it has come and gone; null when there is none to expect. Kept
        // here with files out or not, and in the ledger while they are, so the next launcher knows of it too.
        public NormalStart? Start {
            get {
                lock (m_lock) {
                    return m_start;
                }
            }
            set {
                lock (m_lock) {
                    m_start = value;
                    KeepStart();
                }
            }
        }

        public bool StartMayCome(DateTime now) => Start?.MayStillCome(now) == true;

        // The same, after a look at what is there now of this copy (its folder).
        public bool StartMayCome(string content, DateTime now) {
            lock (m_lock) {
                if (m_start is { } start) {
                    bool up = m_up(content, start.Asked);
                    Look(start.Asked, up);

                    if (!up && m_asks()) {
                        WaitsForAnswer(now);
                    }
                }

                return StartMayCome(now);
            }
        }

        // What was seen of the start asked for at `asked`. A newer one is not touched.
        public void Look(DateTime asked, bool up) {
            lock (m_lock) {
                if (m_start is { } start && start.Asked == asked && start.Look(up) is var seen && seen != start) {
                    Start = seen;
                }
            }
        }

        // An Xbox message about the game is up. Asked every second, so the ledger hears of it only now and then.
        public void WaitsForAnswer(DateTime now) {
            lock (m_lock) {
                if (m_start?.WaitsForAnswer(now) is { } start && start != m_start) {
                    m_start = start;

                    if (now - m_startKept > TimeSpan.FromSeconds(30)) {
                        KeepStart();
                    }
                }
            }
        }

        // A ledger that cannot be written now still holds the start as it was, which only keeps the files out longer.
        void KeepStart() {
            m_startKept = m_start?.From ?? default;

            if (Read(out _) is { } ledger && ledger.Start != m_start && !InUse(ledger)) {
                try {
                    Write(ledger with { Start = m_start });
                } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                    SayOnce("the set-aside ledger could not be updated: " + ex.Message);
                }
            }
        }

        // Takes over what an earlier launcher left out of these copies (their real folders), whichever folder it ran from. The
        // ledger beside this launcher comes first; without one, the set-aside folders beside the game are looked through.
        public void LookFor(IEnumerable<string> contents) {
            lock (m_lock) {
                m_contents = contents.ToArray();

                if (Read(out bool unreadable) is not { } ledger) {
                    if (!unreadable) {
                        Adopt();
                    }
                } else if (!InUse(ledger)) {
                    try {
                        Write(ledger); // now this launcher's
                    } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                        SayOnce("the set-aside ledger could not be updated: " + ex.Message);
                    }
                }
            }
        }

        // Makes the ledger of one set-aside folder this launcher's own. False when there is none to take over. It is believed
        // only about the folder it is in and the copy beside it, and each folder is taken over once.
        bool Adopt() {
            if (Pending) {
                return false;
            }

            foreach (var (content, folder) in m_contents.SelectMany(content => AsideFolders(content).Select(folder => (content, folder)))) {
                var file = Path.Combine(folder, LedgerName);

                if (m_adopted.Contains(folder) || !File.Exists(file)) {
                    continue;
                }

                try {
                    if (Parse(file) is not { } ledger || !Game.SameFolder(ledger.Aside, folder) || !Game.SameFolder(ledger.Content, content)) {
                        SayOnce("the ledger in " + folder + " is damaged, or not about this folder and this copy of the game, and is not used");
                    } else if (InUse(ledger)) {
                        SayOnce("another launcher is using " + folder);
                    } else {
                        Write(ledger);
                        m_adopted.Add(folder);
                        m_log("an earlier launcher left files in " + folder);

                        if (m_start == null || ledger.Start?.From > m_start.From) {
                            m_start = ledger.Start;
                        }

                        KeepStart();
                        return true;
                    }
                } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                    SayOnce("the ledger in " + folder + " could not be taken over: " + ex.Message);
                }
            }

            return false;
        }

        // Whether the launcher that wrote it is another one, and still running.
        static bool InUse(Ledger ledger) =>
            ledger.Launcher != Environment.ProcessId && ledger.LauncherStarted is { } started && Game.IsSameProcess(ledger.Launcher, started);

        // The game's folder the ledger is about, where its files are, what to call them, and when they were moved out, which
        // is just before the first start they made way for. Null when nothing is pending.
        public (string Content, string Aside, string Name, DateTime Since)? Where {
            get {
                lock (m_lock) {
                    return Read(out _) is { } ledger ? (ledger.Content, ledger.Aside, NameOf(ledger.Items), ledger.Out!.Value.ToLocalTime()) : null;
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

        // Moves this copy's files out for a normal start that is about to be asked for; how many are out then. Files that are
        // out already stay out, and what has turned up in the game since joins them. From here on that start counts as asked
        // for: the caller sets Start when it really is, or back to what it was when it is not. When a file will not go, this
        // throws, and what it moved is put back unless an earlier start may still come up.
        public int SetAside(string content, DateTime now) {
            lock (m_lock) {
                var items = Find(content);
                var pending = Read(out bool unreadable);

                if (pending != null && InUse(pending) || OtherLauncherUses(content)) {
                    throw new LauncherException(OtherLauncher);
                }

                if (pending != null && !Directory.Exists(pending.Aside) && RestoreNow()) {
                    pending = null; // nothing of it is out any more
                }

                if (unreadable || pending != null && !(Directory.Exists(pending.Aside) && Game.SameFolder(pending.Content, content))) {
                    throw new LauncherException(StillAside()); // one ledger at a time
                }

                if (pending == null && items.Count == 0) {
                    return 0;
                }

                var name = NameOf(items.Concat(pending?.Items ?? Array.Empty<string>()));

                // The ledger would not be believed with such a name in it, and the files would stay out.
                if (items.Find(item => !IsKnown(item)) is { } unknown) {
                    m_log("not a name the ledger can hold: " + unknown);
                    throw new LauncherException("One of " + name + "'s files has a name the launcher cannot move safely, so nothing was moved and the game was not started. " +
                        "Rename or remove that file, then press Launch again:\n\n" + Path.GetFileName(unknown));
                }

                // Installed again while the older ones are out: two of a file, and one place for it.
                var twice = items.Where(item => pending != null && Exists(Path.Combine(pending.Aside, item))).ToList();

                if (twice.Any(item => !IsLeftover(item, Path.Combine(content, item)))) {
                    m_log("in the game's folder again while the older one is in " + pending!.Aside + ": " + twice[0]);
                    throw new LauncherException("Files of " + name + " were installed again while the launcher had them out of the game's folder, and Windows may still be bringing up an earlier start of the game. " +
                        "Wait a few minutes, then press Launch again: the launcher sorts the files out first.");
                }

                string? unused = null; // the new folder, until the ledger knows about it
                var earlier = m_start;

                try {
                    foreach (var item in twice) {
                        MoveLeftover(Path.Combine(content, item), pending!.Aside);
                        items.Remove(item);
                    }

                    var start = NormalStart.At(now);
                    var aside = pending?.Aside ?? (unused = NewFolder(content));
                    var ledger = pending == null ? new Ledger(content, aside, items.ToArray(), now, start, 0, null)
                                                 : pending with { Items = pending.Items.Union(items, StringComparer.OrdinalIgnoreCase).ToArray(), Start = start };
                    Write(ledger);
                    m_start = start;
                    unused = null;

                    foreach (var item in items) {
                        var to = Path.Combine(aside, item);
                        Directory.CreateDirectory(Path.GetDirectoryName(to)!);
                        Move(Path.Combine(content, item), to);
                    }

                    m_log($"set aside {items.Count} of {name}'s files and folders in {aside}" + (pending != null ? $", {ledger.Items.Length} in all" : ""));
                    return ledger.Items.Length;
                } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or Win32Exception) {
                    m_log("could not set " + name + " aside: " + ex.Message);

                    if (unused != null) {
                        RemoveEmpty(unused);
                    }

                    bool back = pending == null && earlier?.MayStillCome(now) != true && RestoreNow();
                    Start = earlier;
                    throw new LauncherException("The launcher could not move " + name + " out of the game's folder, so the game was not started. " +
                        "Close " + name + "'s launcher and anything else that is using the game's folder, then press Launch again." +
                        (back ? "" : "\n\n" + StillAside()) + "\n\nWindows said: " + ex.Message, false, ex);
                }
            }
        }

        // THE RULE for when another mod's files may go back into the Xbox app's copy, and the only way they do: not while the
        // game or its anti-cheat starter runs, and not while a normal start the launcher asked for may still come up. Of that
        // one nothing may be running yet, so the processes alone would say yes too soon. Puts back whatever is out if so.
        public Back PutBack(DateTime now) {
            lock (m_lock) {
                do {
                    if (Read(out bool unreadable) is not { } ledger) {
                        if (unreadable) {
                            return Back.Stuck;
                        }

                        continue; // to the next folder an earlier launcher left, if any
                    }

                    if (InUse(ledger)) {
                        return Back.InUse;
                    }

                    bool coming = StartMayCome(ledger.Content, now); // looks first: what came up since then is seen by the next line

                    if (m_running(ledger.Content)) {
                        return Back.GameUp;
                    }

                    if (coming) {
                        return Back.StartComing;
                    }

                    if (!RestoreNow()) {
                        return Back.Stuck;
                    }
                } while (Adopt());

                return Back.Done;
            }
        }

        // Two launchers can run at once only for two Windows users.
        public const string OtherLauncher = "Another HaloCEVR launcher on this PC is starting the Xbox app's copy of the game and has moved another mod's files out of its folder. Close that launcher, then press Launch again.";

        static bool OtherLauncherUses(string content) => AsideFolders(content).Any(folder => {
            try {
                return Parse(Path.Combine(folder, LedgerName)) is { } ledger && Game.SameFolder(ledger.Content, content) && InUse(ledger);
            } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                return false; // most have no ledger any more
            }
        });

        // For the player, when not everything could be put back.
        public string StillAside() {
            var name = Where?.Name ?? OtherMod;
            return "Some of " + name + "'s files are still out of the game's folder. Close " + name + "'s launcher and anything else that is using the game's folder, " +
                   "then press Launch again: the launcher puts them back first." + (Where is { } at ? " They are safe in " + at.Aside + "." : "");
        }

        // True when nothing is left to put back; false keeps the ledger for another try.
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
                RemoveEmpty(ledger.Aside);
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
                if (Parse(m_file) is { } ledger) {
                    return ledger;
                }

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

        // Null when it is damaged, or says anything a launcher would not have written.
        static Ledger? Parse(string file) {
            try {
                if (JsonSerializer.Deserialize<Ledger>(File.ReadAllText(file)) is { Content: { } content, Aside: { } aside, Items: { } items } ledger &&
                    Path.IsPathFullyQualified(content) && Path.IsPathFullyQualified(aside) && items.All(IsKnown)) {
                    if (ledger.Out != null) {
                        return ledger;
                    }

                    // From a launcher that did not write the times: it wrote the ledger just before it asked for the start.
                    var written = File.GetLastWriteTimeUtc(file);
                    return ledger with { Out = written, Start = NormalStart.At(written) };
                }
            } catch (JsonException) {
                // not a ledger
            }

            return null;
        }

        static readonly DateTime s_started = Process.GetCurrentProcess().StartTime.ToUniversalTime();

        // On the disk, whole, before any file moves: beside the launcher, and in the set-aside folder.
        void Write(Ledger ledger) {
            ledger = ledger with { Launcher = Environment.ProcessId, LauncherStarted = s_started };
            WriteTo(m_file);

            if (Directory.Exists(ledger.Aside)) {
                WriteTo(Path.Combine(ledger.Aside, LedgerName));
            }

            void WriteTo(string path) {
                using (var file = File.Create(path + ".new")) {
                    JsonSerializer.Serialize(file, ledger, new JsonSerializerOptions { WriteIndented = true });
                    file.Flush(true);
                }

                File.Move(path + ".new", path, true);
            }
        }

        // Where a set-aside folder can be: on the game's drive, outside the game's own folder. Beside it (in XboxGames), or
        // at the top of the drive when that is not ours to write to.
        static IEnumerable<string> Homes(string content) {
            var game = string.Equals(Path.GetFileName(content), "Content", StringComparison.OrdinalIgnoreCase) ? Path.GetDirectoryName(content) : content;
            return new[] { Path.GetDirectoryName(game), Path.GetPathRoot(content) }.OfType<string>().Distinct(StringComparer.OrdinalIgnoreCase);
        }

        static string NewFolder(string content) {
            var name = FolderName + Stamp;

            foreach (var home in Homes(content).SkipLast(1)) {
                try {
                    return Directory.CreateDirectory(Path.Combine(home, name)).FullName;
                } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                    // the next one, then
                }
            }

            return Directory.CreateDirectory(Path.Combine(Homes(content).Last(), name)).FullName;
        }

        static List<string> AsideFolders(string content) {
            var found = new List<string>();

            foreach (var home in Homes(content)) {
                try {
                    found.AddRange(Directory.GetDirectories(home, FolderName + "*"));
                } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                    // not there, or not ours to look into
                }
            }

            return found;
        }

        // Removes a set-aside folder's ledger, then the folder and its folders as far as they are empty. A file in one keeps it.
        static void RemoveEmpty(string aside) {
            foreach (var name in new[] { LedgerName, LedgerName + ".new" }) {
                try {
                    File.Delete(Path.Combine(aside, name));
                } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                    // it is found again next time, with nothing left to put back
                }
            }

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
