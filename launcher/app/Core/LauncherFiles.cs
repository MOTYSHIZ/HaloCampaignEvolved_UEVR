using System;
using System.IO;
using System.Linq;
using System.Text.Json;

namespace HaloCEVR {
    // The launcher's own two files, beside its exe: what it did, and what the player chose. Neither is in the package's
    // list, so an update leaves them alone.
    class LauncherLog {
        readonly string m_file;

        public LauncherLog(string folder) {
            m_file = Path.Combine(folder, "HaloCEVRLauncher.log");

            try {
                if (File.Exists(m_file)) {
                    File.Move(m_file, Path.Combine(folder, "HaloCEVRLauncher.previous.log"), true);
                }
            } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
            }
        }

        public string FilePath => m_file;

        public void Write(string line) {
            lock (this) {
                try {
                    File.AppendAllText(m_file, $"{DateTime.Now:yyyy-MM-dd HH:mm:ss.fff} {line}\r\n");
                } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                    // a folder we cannot write to: the launcher still works, without a log
                }
            }
        }
    }

    class LauncherSettings {
        public string Game { get; set; } = "";           // the folder of the copy of the game to start
        public string[] GameFolders { get; set; } = Array.Empty<string>(); // copies the player added with Browse
        public bool WaitForMenu { get; set; }           // enter VR from the main menu instead of at launch
        public string KeepProfileFor { get; set; } = ""; // the mod manifest the player chose to keep a different profile over
        public bool HideStoreTwoStarts { get; set; }    // "Don't show this again" on the Xbox app copy's two-start notice

        public double Width { get; set; }                // the window as it was closed; 0 for none yet
        public double Height { get; set; }
        public double LeftShare { get; set; }            // the left column's part of the window, 0 to 1
        public bool Maximized { get; set; }

        static string FileIn(string folder) => Path.Combine(folder, "HaloCEVRLauncher.settings.json");

        public static LauncherSettings Load(string folder) {
            try {
                var settings = JsonSerializer.Deserialize<LauncherSettings>(File.ReadAllText(FileIn(folder))) ?? new LauncherSettings();
                // A hand-edited file can say null where the launcher expects text or a list.
                settings.Game ??= "";
                settings.KeepProfileFor ??= "";
                settings.GameFolders = settings.GameFolders?.Where(f => !string.IsNullOrWhiteSpace(f)).ToArray() ?? Array.Empty<string>();
                return settings;
            } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or JsonException) {
                return new LauncherSettings();
            }
        }

        public void Save(string folder) {
            try {
                File.WriteAllText(FileIn(folder), JsonSerializer.Serialize(this, new JsonSerializerOptions { WriteIndented = true }));
            } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
            }
        }
    }
}
