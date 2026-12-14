using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;

namespace HaloCEVR {
    // A failure with a sentence for the player. Antivirus is set when Windows said an antivirus blocked the file.
    class LauncherException : Exception {
        public bool Antivirus { get; }
        public LauncherException(string message, bool antivirus = false, Exception? inner = null) : base(message, inner) => Antivirus = antivirus;

        // ERROR_VIRUS_INFECTED and ERROR_VIRUS_DELETED.
        public static bool IsAntivirus(Exception ex) => ex is LauncherException { Antivirus: true } ||
            (uint)ex.HResult is 0x800700E1 or 0x800700E2;
    }

    record ManifestEntry(string Rel, string Sha256);

    // A checksum list: one "<64 hex>  <relative path>" per line.
    class Manifest {
        public List<ManifestEntry> Files { get; } = new();
        public string SelfSha256 { get; private set; } = ""; // identifies the list, and so the release, as a whole

        public static Manifest Read(string file, bool isProfile) {
            byte[] bytes;

            try {
                bytes = File.ReadAllBytes(file);
            } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                throw new LauncherException("Cannot read " + file, LauncherException.IsAntivirus(ex), ex);
            }

            return Parse(Encoding.UTF8.GetString(bytes), Path.GetFileName(file), isProfile, Hash(bytes));
        }

        // isProfile: the list describes files for the UEVR profile, which may never include one of the player's own.
        public static Manifest Parse(string text, string label, bool isProfile, string selfSha256 = "") {
            var manifest = new Manifest { SelfSha256 = selfSha256 };
            var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            int number = 0;

            foreach (var raw in text.Split('\n')) {
                ++number;
                var line = raw.TrimEnd('\r');

                if (line.Length == 0) {
                    continue;
                }

                var rel = line.Length > 66 && line[64] == ' ' && line[65] == ' ' ? SafePath.Normalise(line[66..]) : null;

                if (rel == null || !line[..64].All(Uri.IsHexDigit)) {
                    throw new LauncherException($"{label} line {number} is not \"<sha256>  <relative path>\"");
                }

                if (isProfile && UserOwned.Is(rel)) {
                    throw new LauncherException($"{label} lists a player's own file, which must never ship: {rel}");
                }

                if (!seen.Add(rel)) {
                    throw new LauncherException($"{label} lists a file twice: {rel}");
                }

                manifest.Files.Add(new ManifestEntry(rel, line[..64].ToLowerInvariant()));
            }

            if (manifest.Files.Count == 0) {
                throw new LauncherException(label + " lists no files");
            }

            return manifest;
        }

        // Lists every file under `folder` except the list itself.
        public static void Write(string folder, string name) {
            var rels = Directory.EnumerateFiles(folder, "*", SearchOption.AllDirectories).Select(f => Path.GetRelativePath(folder, f)).Where(r => r != name);
            File.WriteAllText(Path.Combine(folder, name), string.Concat(rels.OrderBy(r => r, StringComparer.OrdinalIgnoreCase)
                .Select(r => HashFile(Path.Combine(folder, r)) + "  " + r.Replace('\\', '/') + "\n").ToList()));
        }

        // Every listed file under `folder` against its checksum.
        public void Verify(string folder) {
            foreach (var entry in Files) {
                var file = Path.Combine(folder, entry.Rel);

                if (HashFile(file) != entry.Sha256) {
                    throw new LauncherException("Damaged (its checksum does not match the release): " + file);
                }
            }
        }

        public static string HashFile(string file) {
            try {
                using var stream = new FileStream(file, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete, 1 << 20);
                using var sha = SHA256.Create();
                return Convert.ToHexString(sha.ComputeHash(stream)).ToLowerInvariant();
            } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                bool antivirus = LauncherException.IsAntivirus(ex);
                throw new LauncherException((antivirus ? "Windows Security (or your antivirus) blocked " : "Missing or unreadable: ") + file, antivirus, ex);
            }
        }

        static string Hash(byte[] bytes) => Convert.ToHexString(SHA256.HashData(bytes)).ToLowerInvariant();
    }

    // "key=value" lines: BUILD-IDENTITY.txt, the install record, DIAGNOSTIC-BUILD.txt, INSTALLED-RELEASE.txt.
    static class KeyValueText {
        public static string Get(string text, string key) {
            foreach (var raw in text.Split('\n')) {
                var line = raw.TrimEnd('\r');

                if (line.StartsWith(key + "=", StringComparison.Ordinal)) {
                    return line[(key.Length + 1)..].Trim();
                }
            }

            return "";
        }

        // A key given more than once is a text of several lines.
        public static string Lines(string text, string key) =>
            string.Join("\n", text.Split('\n').Where(l => l.StartsWith(key + "=", StringComparison.Ordinal)).Select(l => l[(key.Length + 1)..].Trim())).Trim();
    }
}
