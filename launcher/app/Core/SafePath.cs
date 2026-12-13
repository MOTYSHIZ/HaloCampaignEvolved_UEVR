using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;

namespace HaloCEVR {
    // Every relative path the launcher reads from a file it did not write itself (a checksum list, a ZIP) goes through
    // here before it is joined to a folder, so nothing can point outside that folder.
    static class SafePath {
        static readonly HashSet<string> Reserved = new(StringComparer.OrdinalIgnoreCase) {
            "CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$",
            "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
            "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9",
        };

        // Backslash-separated and safe to join, or null.
        public static string? Normalise(string relative) {
            if (string.IsNullOrWhiteSpace(relative) || relative.Length > 200) {
                return null;
            }

            var parts = relative.Replace('/', '\\').Split('\\');

            foreach (var part in parts) {
                // An empty part covers a leading, doubled or trailing separator; ':' covers drives and streams.
                if (part.Length == 0 || part == "." || part == ".." || part.EndsWith('.') || part.EndsWith(' ') ||
                    part.Any(c => c < 32 || "<>:\"|?*".IndexOf(c) >= 0) || Reserved.Contains(part.Split('.')[0].TrimEnd())) {
                    return null;
                }
            }

            return string.Join('\\', parts);
        }

        public static bool IsInside(string child, string parent) {
            if (string.IsNullOrEmpty(child) || string.IsNullOrEmpty(parent)) {
                return false;
            }

            static string Canonical(string path) => Path.TrimEndingDirectorySeparator(Path.GetFullPath(path)) + "\\";
            return Canonical(child).StartsWith(Canonical(parent), StringComparison.OrdinalIgnoreCase);
        }
    }
}
