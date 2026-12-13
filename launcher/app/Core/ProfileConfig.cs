using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Linq;

namespace HaloCEVR {
    // UEVR's config.txt: "key=value" lines. UEVR writes it too, while the game runs, so a change re-reads the file and
    // replaces that one line.
    static class ConfigFile {
        public static Dictionary<string, string> Read(string file) {
            var values = new Dictionary<string, string>();

            if (File.Exists(file)) {
                foreach (var line in File.ReadAllLines(file)) {
                    int equals = line.IndexOf('=');

                    if (equals > 0) {
                        values[line[..equals].Trim()] = line[(equals + 1)..].Trim();
                    }
                }
            }

            return values;
        }

        // False when the file already said so.
        public static bool Set(string file, string key, string value) {
            var lines = File.Exists(file) ? File.ReadAllLines(file).ToList() : new List<string>();
            int at = lines.FindIndex(l => l.StartsWith(key + "=", StringComparison.Ordinal));
            var line = key + "=" + value;

            if (at >= 0 && lines[at] == line) {
                return false;
            }

            if (at >= 0) {
                lines[at] = line;
            } else {
                lines.Add(line);
            }

            File.WriteAllText(file, string.Join("\n", lines) + "\n");
            return true;
        }
    }

    // Export Config and Import Config: the mod's UEVR profile as a ZIP.
    static class ProfileArchive {
        static readonly string[] LeftOut = { "plugins", "sdkdump" };

        // `always` names files that go in whatever folder they are in, and that the export fails without.
        public static void Export(string profile, string zip, IEnumerable<string>? always = null) {
            var wanted = new HashSet<string>(always ?? Array.Empty<string>(), StringComparer.OrdinalIgnoreCase);
            Directory.CreateDirectory(Path.GetDirectoryName(zip)!);
            using var archive = new ZipArchive(new FileStream(zip, FileMode.Create), ZipArchiveMode.Create);

            foreach (var file in Directory.EnumerateFiles(profile, "*", SearchOption.AllDirectories)) {
                var rel = Path.GetRelativePath(profile, file);

                if (!wanted.Contains(rel) && rel.Split('\\')[..^1].Any(part => LeftOut.Contains(part, StringComparer.OrdinalIgnoreCase))) {
                    continue;
                }

                try {
                    using var input = new FileStream(file, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
                    var entry = archive.CreateEntry(rel.Replace('\\', '/'));
                    entry.LastWriteTime = File.GetLastWriteTime(file);
                    using var output = entry.Open();
                    input.CopyTo(output);
                } catch (IOException) when (!wanted.Contains(rel)) {
                    // a file the running game holds (its log)
                }
            }
        }

        // The files an import would write, as profile-relative paths, and whether any of them is code. Throws when the ZIP
        // is not a config or names a path outside the profile.
        public static (List<(string Entry, string Rel)> Files, bool HasDll) Inspect(string zip) {
            using var archive = OpenZip(zip);
            var files = new List<(string Entry, string Rel)>();

            foreach (var entry in archive.Entries.Where(e => !e.FullName.EndsWith('/') && !e.FullName.EndsWith('\\'))) {
                files.Add((entry.FullName, SafePath.Normalise(entry.FullName) ?? throw new LauncherException("The ZIP holds an unsafe file name: " + entry.FullName)));
            }

            // A profile zipped together with its folder.
            const string top = "HaloCampaignEvolved\\";

            if (files.Count > 0 && files.All(f => f.Rel.StartsWith(top, StringComparison.OrdinalIgnoreCase))) {
                files = files.Select(f => (f.Entry, f.Rel[top.Length..])).ToList();
            }

            if (files.Count == 0 || (files.Count == 1 && files[0].Rel.EndsWith(".zip", StringComparison.OrdinalIgnoreCase))) {
                throw new LauncherException(files.Count == 0 ? "The ZIP is empty." : "The ZIP holds another ZIP. Unzip it once, then import the one inside.");
            }

            return (files, files.Any(f => f.Rel.EndsWith(".dll", StringComparison.OrdinalIgnoreCase)));
        }

        // What is there now is exported to `backup` first, because an import overwrites files of the same name: also
        // the plugins among them, which an export otherwise leaves out.
        public static void Import(string zip, string profile, string backup) {
            var files = Inspect(zip).Files;

            if (Directory.Exists(profile)) {
                Export(profile, backup, files.Select(f => f.Rel));
            }

            using var archive = OpenZip(zip);

            foreach (var (entry, rel) in files) {
                var to = Path.Combine(profile, rel);
                Directory.CreateDirectory(Path.GetDirectoryName(to)!);
                archive.GetEntry(entry)!.ExtractToFile(to, true);
            }
        }

        static ZipArchive OpenZip(string zip) {
            try {
                return ZipFile.OpenRead(zip);
            } catch (InvalidDataException ex) {
                throw new LauncherException("This file is not a ZIP, or it is damaged.", false, ex);
            }
        }
    }
}
