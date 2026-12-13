using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Reflection;
using System.Threading;
using System.Threading.Tasks;

namespace HaloCEVR {
    // A swap that failed, and could not be undone completely either. The next start finishes undoing it.
    class UnfinishedSwapException : LauncherException {
        public UnfinishedSwapException(string message, bool antivirus, Exception inner) : base(message, antivirus, inner) { }
    }

    // Replaces the launcher's own package folder with another release's, with or without the launcher itself. It starts no
    // other program: the download is unpacked here, checked against the package's own list, and moved into place file by
    // file. Windows lets a running exe be renamed but not replaced, so the old files go to a ".previous-" folder that the
    // next start clears.
    static class Updater {
        const string LauncherName = "HaloCEVRLauncher.exe";
        const string StagingName = ".update";
        const string PreviousPrefix = ".previous-";
        const string UnfinishedName = "SWAP-NOT-FINISHED";
        const string PreviousManifestName = "PREVIOUS-MANIFEST.sha256";

        // The launcher's own programs. They are replaced together or kept together: each is only tried with the other.
        static readonly string[] OwnPrograms = { LauncherName, "UEVR\\HaloCEVRInject.exe" };

        const int MaxEntries = 4096;
        const long MaxExpandedBytes = 1024L * 1024 * 1024;

        public static async Task Update(ReleaseFeed feed, Release release, string folder, string stamp, bool replaceLauncher, IProgress<double>? progress, CancellationToken cancel) {
            if (DiagnosticBuild.Find(folder) != null) {
                throw new LauncherException("This is a diagnostic build. It only runs the files it came with, so it cannot be updated.");
            }

            if (replaceLauncher && release.Launcher == null) {
                throw new LauncherException(release.Tag + " comes without a launcher.");
            }

            var staging = Path.Combine(folder, StagingName);
            var launcherTag = replaceLauncher ? release.Tag : Package.LauncherTagIn(folder);

            try {
                RemoveStaging(staging);
                string Zip(Asset asset) => Path.Combine(staging, "download", asset.Name);
                long all = release.Needed.Sum(a => a.Bytes), before = 0;

                foreach (var asset in release.Needed) {
                    long start = before;
                    await feed.Download(asset, Zip(asset), progress == null ? null : new Part(done => progress.Report((double)(start + done) / all)), cancel);
                    before += asset.Bytes;
                }

                var unpacked = Path.Combine(staging, "package");
                await Task.Run(() => {
                    if (release.Launcher != null) {
                        Unpack(Zip(release.Launcher), unpacked, true);
                        CheckUnpacked(unpacked);
                    } else {
                        Assemble(Zip(release.Mod!), release.Uevr == null ? null : Zip(release.Uevr), folder, unpacked, release.Tag);
                    }

                    if (!replaceLauncher) {
                        KeepLauncher(folder, unpacked);
                        CheckUnpacked(unpacked);
                    }

                    cancel.ThrowIfCancellationRequested(); // the last moment to stop: from here it finishes or rolls back
                    Swap(folder, unpacked, stamp, replaceLauncher);
                }, CancellationToken.None);
            } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or InvalidDataException) {
                bool antivirus = LauncherException.IsAntivirus(ex);
                throw new LauncherException((antivirus ? "Windows Security (or your antivirus) blocked the update: " : "The update could not be installed: ") +
                                            ex.Message.Trim() + " The version you had is still in place.", antivirus, ex);
            } finally {
                try {
                    RemoveStaging(staging);
                } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                    // the next update clears it
                }
            }

            try {
                File.WriteAllText(Path.Combine(folder, Package.InstalledReleaseName), $"release={release.Tag}\npublished={release.Published:yyyy-MM-dd}\nlauncher={launcherTag}\n");
            } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                // only what is shown beside the version is lost
            }
        }

        // Passes a report on at once. Progress<T> would queue it, and the parts would arrive out of order.
        class Part : IProgress<long> {
            readonly Action<long> m_report;
            public Part(Action<long> report) => m_report = report;
            public void Report(long value) => m_report(value);
        }

        // A package from a release's separate downloads. Without a UEVR build among them, the one already here stays.
        // KeepLauncher completes it.
        static void Assemble(string modZip, string? uevrZip, string folder, string unpacked, string tag) {
            var mod = Path.Combine(unpacked, "ModFiles");
            Unpack(modZip, mod, false);
            Manifest.Write(mod, "INSTALL-MANIFEST.sha256");
            File.WriteAllText(Path.Combine(mod, "BUILD-IDENTITY.txt"), $"release_tag={tag}\n");

            if (uevrZip == null) {
                CopyOwn(folder, unpacked, rel => rel.StartsWith("UEVR\\", StringComparison.OrdinalIgnoreCase));
                return;
            }

            var uevr = Path.Combine(unpacked, "UEVR");
            Unpack(uevrZip, uevr, true);

            // UEVR's own window is not part of a launcher package: this launcher does its job.
            File.Delete(Path.Combine(uevr, "UEVRInjector.exe"));
            var sums = Path.Combine(uevr, "SHA256SUMS.txt");

            if (File.Exists(sums)) {
                File.WriteAllLines(sums, File.ReadAllLines(sums).Where(l => !l.EndsWith("  UEVRInjector.exe", StringComparison.OrdinalIgnoreCase)));
            }
        }

        // This folder's launcher in place of whatever the package has, and the package's list to match.
        static void KeepLauncher(string folder, string unpacked) {
            CopyOwn(folder, unpacked, IsOwnProgram);
            Manifest.Write(unpacked, Package.ManifestName);
        }

        // Files of the package in `folder`, each checked against its list, since they go on as part of another one.
        static void CopyOwn(string folder, string to, Func<string, bool> which) {
            foreach (var entry in Manifest.Read(Path.Combine(folder, Package.ManifestName), false).Files.Where(f => which(f.Rel))) {
                var file = Path.Combine(to, entry.Rel);

                if (Manifest.HashFile(Path.Combine(folder, entry.Rel)) != entry.Sha256) {
                    throw new LauncherException("This copy of the launcher is damaged: " + entry.Rel + ". Download the launcher again and unzip all of it into an empty folder.");
                }

                Directory.CreateDirectory(Path.GetDirectoryName(file)!);
                File.Copy(Path.Combine(folder, entry.Rel), file, true);
            }
        }

        static void RemoveStaging(string staging) {
            if (Directory.Exists(staging)) {
                Directory.Delete(staging, true);
            }
        }

        // Every name is checked before the first file is written. With `hasTop`, the archive is one folder, which is dropped.
        public static void Unpack(string zip, string to, bool hasTop) {
            using var archive = ZipFile.OpenRead(zip);

            if (archive.Entries.Count > MaxEntries) {
                throw new LauncherException("The package holds more files than expected.");
            }

            var files = new List<(ZipArchiveEntry Entry, string Rel)>();
            var names = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            string? top = null;

            foreach (var entry in archive.Entries) {
                var name = entry.FullName.Replace('\\', '/');

                if (((entry.ExternalAttributes >> 16) & 0xF000) == 0xA000) {
                    throw new LauncherException("The package holds a link, which it never should: " + name);
                }

                bool folder = name.EndsWith('/');
                var rel = SafePath.Normalise(folder ? name[..^1] : name);

                if (rel == null) {
                    throw new LauncherException("The package holds an unsafe file name: " + name);
                }

                int slash = hasTop ? rel.IndexOf('\\') : -1;

                if (hasTop) {
                    var first = slash < 0 ? rel : rel[..slash];
                    top ??= first;

                    if (!string.Equals(top, first, StringComparison.OrdinalIgnoreCase) || (slash < 0 && !folder)) {
                        throw new LauncherException("The package is not laid out as expected.");
                    }
                }

                if (!folder) {
                    if (!names.Add(rel)) {
                        throw new LauncherException("The package holds a file twice: " + name);
                    }

                    files.Add((entry, rel[(slash + 1)..]));
                }
            }

            // "a" as a file and "a\b" as another cannot both exist.
            foreach (var name in names) {
                for (int at = name.IndexOf('\\'); at >= 0; at = name.IndexOf('\\', at + 1)) {
                    if (names.Contains(name[..at])) {
                        throw new LauncherException("The package uses a name as both a file and a folder: " + name[..at]);
                    }
                }
            }

            long written = 0;
            var buffer = new byte[1 << 17];

            foreach (var (entry, rel) in files) {
                var file = Path.Combine(to, rel);
                Directory.CreateDirectory(Path.GetDirectoryName(file)!);
                using var input = entry.Open();
                using var output = new FileStream(file, FileMode.CreateNew, FileAccess.Write, FileShare.None);

                // Counted as it unpacks: the sizes a ZIP states about itself prove nothing.
                for (int got; (got = input.Read(buffer, 0, buffer.Length)) > 0;) {
                    if ((written += got) > MaxExpandedBytes) {
                        throw new LauncherException("The package is larger than expected.");
                    }

                    output.Write(buffer, 0, got);
                }
            }
        }

        // The package is complete and intact, and holds nothing its own list does not name.
        public static void CheckUnpacked(string unpacked) {
            var package = Package.Open(unpacked);

            if (!OwnPrograms.All(l => package.Files.Files.Any(f => f.Rel.Equals(l, StringComparison.OrdinalIgnoreCase)))) {
                throw new LauncherException("The package holds no launcher.");
            }

            if (DiagnosticBuild.Find(unpacked) != null) {
                throw new LauncherException("The package is a diagnostic build, which is never installed as an update.");
            }

            var listed = package.Files.Files.Select(f => f.Rel).Append(Package.ManifestName).ToHashSet(StringComparer.OrdinalIgnoreCase);
            var extra = Directory.EnumerateFiles(unpacked, "*", SearchOption.AllDirectories)
                                 .Select(f => Path.GetRelativePath(unpacked, f)).FirstOrDefault(f => !listed.Contains(f));

            if (extra != null) {
                throw new LauncherException("The package holds a file its list does not name: " + extra);
            }
        }

        // Old package files out, new ones in. Files the player added to the folder stay where they are, and so does the
        // launcher unless it is replaced too. Any failure puts everything back. `move` is File.Move, or a test's.
        public static void Swap(string folder, string unpacked, string stamp, bool replaceLauncher, Action<string, string>? move = null) {
            move ??= File.Move;
            LoadEverything();

            var previous = Path.Combine(folder, PreviousPrefix + stamp);
            var unfinished = Path.Combine(previous, UnfinishedName);
            Directory.CreateDirectory(previous);

            var oldManifest = Path.Combine(folder, Package.ManifestName);
            var old = new List<string>();

            if (File.Exists(oldManifest)) {
                File.Copy(oldManifest, Path.Combine(previous, PreviousManifestName));

                try {
                    old.AddRange(Manifest.Read(oldManifest, false).Files.Select(f => f.Rel));
                } catch (LauncherException) {
                    // A damaged list: the new package's names are still moved aside below.
                }
            }

            var fresh = Directory.EnumerateFiles(unpacked, "*", SearchOption.AllDirectories).Select(f => Path.GetRelativePath(unpacked, f)).ToList();

            if (!replaceLauncher) {
                old.RemoveAll(IsOwnProgram);
                fresh.RemoveAll(IsOwnProgram);
            }

            var leaving = old.Concat(fresh).Distinct(StringComparer.OrdinalIgnoreCase).Where(r => File.Exists(Path.Combine(folder, r))).ToList();
            var moved = new Stack<(string From, string To)>();

            void Move(string fromFolder, string toFolder, string rel) {
                var (from, to) = (Path.Combine(fromFolder, rel), Path.Combine(toFolder, rel));
                Directory.CreateDirectory(Path.GetDirectoryName(to)!);
                move(from, to);
                moved.Push((from, to));
            }

            File.WriteAllText(unfinished, "");

            try {
                // The launcher goes last, so that a swap cut short leaves one that can start and put things back.
                foreach (bool launcher in new[] { false, true }) {
                    leaving.Where(r => IsLauncher(r) == launcher).ToList().ForEach(r => Move(folder, previous, r));
                    fresh.Where(r => IsLauncher(r) == launcher).ToList().ForEach(r => Move(unpacked, folder, r));
                }
            } catch (Exception ex) {
                int stuck = 0;

                // One file that will not move back must not keep the others from it.
                while (moved.Count > 0) {
                    var (from, to) = moved.Pop();
                    stuck += MoveBack(to, from, move) ? 0 : 1;
                }

                if (stuck > 0) { // `unfinished` stays, for CleanUp
                    throw new UnfinishedSwapException($"The update failed ({ex.Message.Trim()}), and {stuck} file(s) could not be put back yet. " +
                                                      $"Close the launcher and start it again: it then puts the previous version back from {Path.GetFileName(previous)}.", LauncherException.IsAntivirus(ex), ex);
                }

                File.Delete(unfinished);
                throw;
            }

            File.Delete(unfinished);
        }

        // Something holding a file, such as an antivirus reading it, mostly lets go within a second.
        static bool MoveBack(string from, string to, Action<string, string> move) {
            for (int attempt = 1; ; ++attempt) {
                try {
                    move(from, to);
                    return true;
                } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                    if (attempt == 5) {
                        return false;
                    }

                    Thread.Sleep(200);
                }
            }
        }

        static bool IsLauncher(string rel) => rel.Equals(LauncherName, StringComparison.OrdinalIgnoreCase);
        static bool IsOwnProgram(string rel) => OwnPrograms.Contains(rel, StringComparer.OrdinalIgnoreCase);

        // .NET opens the parts of a single-file program by path, when first needed. Once the exe at that path is a different
        // one, a part not loaded yet would be read from the wrong file, so they are all loaded before the swap.
        static void LoadEverything() {
            var seen = new HashSet<string>();
            var waiting = new Queue<Assembly>();
            waiting.Enqueue(typeof(Updater).Assembly);

            while (waiting.Count > 0) {
                foreach (var name in waiting.Dequeue().GetReferencedAssemblies()) {
                    if (!seen.Add(name.FullName)) {
                        continue;
                    }

                    try {
                        waiting.Enqueue(Assembly.Load(name));
                    } catch (Exception ex) when (ex is IOException or BadImageFormatException) {
                        // an optional part that is not shipped
                    }
                }
            }
        }

        // At start-up. Puts an interrupted swap back, then clears what finished swaps left: only files that are exactly the
        // old package's. Anything else found there is the player's and stays. Returns a line for the log, or null.
        public static string? CleanUp(string folder) {
            string? said = null;

            foreach (var previous in Directory.EnumerateDirectories(folder, PreviousPrefix + "*").ToList()) {
                try {
                    if (File.Exists(Path.Combine(previous, UnfinishedName))) {
                        foreach (var file in Directory.EnumerateFiles(previous, "*", SearchOption.AllDirectories).ToList()) {
                            var rel = Path.GetRelativePath(previous, file);

                            if (rel != UnfinishedName && rel != PreviousManifestName && !IsLauncher(rel)) {
                                Directory.CreateDirectory(Path.GetDirectoryName(Path.Combine(folder, rel))!);
                                File.Move(file, Path.Combine(folder, rel), true);
                            }
                        }

                        File.Delete(Path.Combine(previous, UnfinishedName));
                        said = "an update was interrupted; the previous version was put back";
                    }

                    var list = Path.Combine(previous, PreviousManifestName);

                    if (File.Exists(list)) {
                        foreach (var entry in Manifest.Read(list, false).Files) {
                            var file = Path.Combine(previous, entry.Rel);

                            if (File.Exists(file) && Manifest.HashFile(file) == entry.Sha256) {
                                File.Delete(file);
                            }
                        }

                        File.Delete(Path.Combine(previous, Package.ManifestName));
                        File.Delete(list);
                    }

                    foreach (var empty in Directory.EnumerateDirectories(previous, "*", SearchOption.AllDirectories).OrderByDescending(d => d.Length).Append(previous).ToList()) {
                        if (!Directory.EnumerateFileSystemEntries(empty).Any()) {
                            Directory.Delete(empty);
                        }
                    }
                } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or LauncherException) {
                    said ??= "could not clear " + previous + ": " + ex.Message;
                }
            }

            return said;
        }
    }
}
