using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.Json;

namespace HaloCEVR {
    enum VrState {
        Starting,  // nothing decided yet, or no log of this session
        Started,
        NoHeadset, // VR failed because no headset was connected; the game runs flat
        Failed,    // VR failed for another reason; the game runs flat
    }

    // Whether VR really started in a game UEVR was loaded into. UEVR loads either way, and the game runs flat when OpenXR
    // refuses; only UEVR's log.txt says so. A log begun before this game did is an older session's and is not read.
    class VrLog {
        const int MostPerRead = 4 * 1024 * 1024; // the log can be large when the launcher opens after the game

        static readonly string[] Failures = {
            "[VR] Could not create openxr ", "[VR] Could not load openxr_loader.dll", "[VR] Could not get system properties", "[VR] No view configurations found",
            "[VR] Failed to create swapchain.", "[VR] Failed to get back buffer.", "Exception occurred in VR::on_initialize",
        };

        readonly string m_file;
        readonly DateTime m_gameStart;
        readonly int m_pid;
        readonly IReadOnlyList<string> m_steamVrLogs;
        long m_read;

        public VrState State { get; private set; } = VrState.Starting;
        public string Reason { get; private set; } = ""; // UEVR's words for a failure, with SteamVR's if it gave any

        public VrLog(string file, DateTime gameStart, int pid, IReadOnlyList<string> steamVrLogs) {
            (m_file, m_gameStart, m_pid, m_steamVrLogs) = (file, gameStart.AddSeconds(-1), pid, steamVrLogs);
        }

        // Takes in what the log gained since the last call. A failure is not final: VR can be started again from UEVR's menu.
        public VrState Read() {
            try {
                using var file = new FileStream(m_file, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);

                if (file.Length < m_read) {
                    m_read = 0; // a new file
                }

                if (m_read == 0) {
                    var head = new byte[64];
                    int got = file.Read(head, 0, head.Length);

                    if (!(UevrTime(Encoding.UTF8.GetString(head, 0, got)) >= m_gameStart)) {
                        return State;
                    }
                }

                file.Position = m_read;
                var bytes = new byte[Math.Min(file.Length - m_read, MostPerRead)];
                int count = file.Read(bytes, 0, bytes.Length);
                int whole = Array.LastIndexOf(bytes, (byte)'\n', Math.Max(count - 1, 0), count) + 1; // the last line may still be being written

                if (whole == 0 && count == MostPerRead) {
                    whole = count;
                }

                m_read += whole;

                foreach (var line in Encoding.UTF8.GetString(bytes, 0, whole).Split('\n')) {
                    Take(line.TrimEnd('\r'));
                }
            } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                // no log yet
            }

            return State;
        }

        void Take(string line) {
            if (line.Contains("[VR] Initializing OpenXR")) {
                (State, Reason) = (VrState.Starting, "");
            } else if (line.EndsWith("[VR] Creating OpenXR swapchain")) { // the headset and the session are there by then
                (State, Reason) = (VrState.Started, "");
            } else if (Failures.FirstOrDefault(line.Contains) is string failure) {
                var steamVr = SteamVrRefusal();
                Reason = line[line.IndexOf(failure, StringComparison.Ordinal)..] + (steamVr.Length > 0 ? "; SteamVR: " + steamVr : "");
                State = line.Contains("XR_ERROR_FORM_FACTOR_UNAVAILABLE") || steamVr.Contains("HmdNotFound") || steamVr.Contains("HmdNotConnected") ? VrState.NoHeadset : VrState.Failed;
            }
        }

        // Why SteamVR turned this game away. To UEVR it only says "runtime failure", whatever the cause.
        string SteamVrRefusal() {
            var refusal = $"Refusing connect from {m_pid}:";

            foreach (var path in m_steamVrLogs) {
                try {
                    using var file = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
                    file.Position = Math.Max(0, file.Length - MostPerRead);
                    var line = new StreamReader(file).ReadToEnd().Split('\n').LastOrDefault(l => l.Contains(refusal) && SteamVrTime(l) >= m_gameStart); // numbers get reused

                    if (line != null && line.LastIndexOf(" because ", StringComparison.Ordinal) is >= 0 and var at) {
                        return line[(at + " because ".Length)..].Trim();
                    }
                } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                }
            }

            return "";
        }

        // [2026-12-13 17:16:10.772] [UnrealVR] ...
        static DateTime? UevrTime(string line) =>
            line.Length > 24 && DateTime.TryParseExact(line[1..24], "yyyy-MM-dd HH:mm:ss.fff", CultureInfo.InvariantCulture, DateTimeStyles.None, out var time) ? time : null;

        // Sun Dec 13 2026 17:16:05.746 [Info] - ...
        static DateTime? SteamVrTime(string line) =>
            line.IndexOf('[') is > 4 and var end && DateTime.TryParseExact(line[4..end], "MMM d yyyy HH:mm:ss.fff", CultureInfo.InvariantCulture, DateTimeStyles.AllowWhiteSpaces, out var time) ? time : null;

        public static List<string> FindSteamVrLogs() {
            try {
                var paths = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "openvr", "openvrpaths.vrpath");
                using var document = JsonDocument.Parse(File.ReadAllText(paths));
                return document.RootElement.GetProperty("log").EnumerateArray().Select(folder => Path.Combine(folder.GetString() ?? "", "vrserver.txt")).ToList();
            } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or JsonException or KeyNotFoundException or InvalidOperationException or ArgumentException) {
                return new List<string>(); // no SteamVR
            }
        }
    }
}
