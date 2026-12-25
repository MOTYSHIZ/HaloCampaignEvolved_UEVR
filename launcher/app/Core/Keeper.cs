using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;

namespace HaloCEVR {
    // Step 2 of the Xbox app copy's two starts works only while some process of a normal start is still alive in the
    // game's package; with none left the game quits after about 5 seconds, whatever its licence says. So during step 1 the
    // launcher starts its own exe a second time, inside the package, and that copy does nothing but stay: the keeper. Then
    // step 1's game and its anti-cheat starter can both be closed.
    // A keeper that stayed too long would make Windows refuse the player's next normal start ("This game is already
    // running"), so it has four ways to end: told to, its launcher gone, its time up, and ended by the launcher.
    sealed class Keeper : IDisposable {
        const string Argument = "--keep-package"; // then a token, and the launcher's process id

        public static readonly TimeSpan Limit = TimeSpan.FromMinutes(5);

        public enum End { Told, LauncherGone, TimeUp }

        // ---------------------------------------------------------------------------------------- in the keeper itself

        public static bool Asked(string[] args) => args.Contains(Argument);

        // No window, no log, no files.
        public static void Run(string[] args) {
            if (args.Length != 3 || args[0] != Argument || !Regex.IsMatch(args[1], "^[0-9a-f]{32}$") || !int.TryParse(args[2], out int launcher)) {
                return;
            }

            EventWaitHandle told;

            try {
                told = EventWaitHandle.OpenExisting(EventName(args[1]));
            } catch (Exception ex) when (ex is WaitHandleCannotBeOpenedException or UnauthorizedAccessException or IOException) {
                return; // the launch is over already
            }

            using (told) {
                Wait(poll => told.WaitOne(poll), () => IsLauncher(launcher), Limit, TimeSpan.FromSeconds(1));
            }
        }

        // `told` waits up to the time it is given for the word to stop.
        public static End Wait(Func<TimeSpan, bool> told, Func<bool> launcherAlive, TimeSpan limit, TimeSpan poll) {
            var waited = Stopwatch.StartNew();

            while (true) {
                if (told(poll)) {
                    return End.Told;
                }

                if (!launcherAlive()) {
                    return End.LauncherGone;
                }

                if (waited.Elapsed >= limit) {
                    return End.TimeUp;
                }
            }
        }

        static bool IsLauncher(int pid) {
            try {
                using var self = Process.GetCurrentProcess();
                using var launcher = Process.GetProcessById(pid);
                return launcher.ProcessName == self.ProcessName;
            } catch (Exception ex) when (ex is ArgumentException or InvalidOperationException) {
                return false;
            }
        }

        static string EventName(string token) => @"Local\HaloCEVRKeeper-" + token;

        // --------------------------------------------------------------------------------------------- in the launcher

        readonly string m_token = Guid.NewGuid().ToString("N");
        readonly string m_exe = Environment.ProcessPath!;
        readonly Action<string> m_log;
        readonly EventWaitHandle m_told;
        readonly Process m_shell;
        readonly Task<string> m_said;
        readonly Stopwatch m_age = Stopwatch.StartNew();
        int m_pid;
        bool m_ended;

        // Asks Windows for one. Only while step 1's game or its starter is up: a keeper started later holds nothing.
        public Keeper(GameInstall game, Action<string> log) {
            m_log = log;
            m_told = new EventWaitHandle(false, EventResetMode.ManualReset, EventName(m_token));

            try {
                m_shell = StoreStart.StartInPackage(game, m_exe, $"{Argument} {m_token} {Environment.ProcessId}");
            } catch {
                m_told.Dispose();
                throw;
            }

            m_said = m_shell.StandardError.ReadToEndAsync();
            _ = m_shell.StandardOutput.ReadToEndAsync();
        }

        // Too far into its time to last through a slow second start, which can take over 2 minutes.
        public bool Old => m_age.Elapsed > TimeSpan.FromSeconds(90);

        public bool Alive => m_pid != 0 && Game.IsRunning(m_pid);

        // Until it runs in the game's package. False when Windows would not start it, or it did not turn up in time.
        public async Task<bool> WaitUp(TimeSpan limit, CancellationToken cancel) {
            var waited = Stopwatch.StartNew();

            while (waited.Elapsed < limit) {
                cancel.ThrowIfCancellationRequested();

                if (await Task.Run(Find) is int pid) {
                    m_pid = pid;
                    m_log($"keeper {pid} is up after {waited.Elapsed.TotalSeconds:0.0} s");
                    return true;
                }

                if (m_shell.HasExited && m_shell.ExitCode != 0) {
                    m_log("no keeper: " + StoreStart.PackageFailure(await m_said));
                    return false;
                }

                await Task.Delay(200, cancel);
            }

            m_log($"no keeper within {limit.TotalSeconds:0} s");
            return false;
        }

        int? Find() {
            foreach (var process in Process.GetProcessesByName(Path.GetFileNameWithoutExtension(m_exe))) {
                using (process) {
                    if (IsOurs(process.Id) && string.Equals(Game.PackageFamily(process.Id), Game.StoreFamily, StringComparison.OrdinalIgnoreCase)) {
                        return process.Id;
                    }
                }
            }

            return null;
        }

        bool IsOurs(int pid) => Game.CommandLine(pid)?.Contains(m_token) == true;

        // Tells it to end, and ends it if it is still there 3 seconds later. One that Windows brings up after this finds
        // the word already given, or nothing to wait for, and ends at once.
        public void Dispose() {
            if (m_ended) {
                return;
            }

            m_ended = true;
            m_told.Set();

            if (m_pid != 0) {
                m_log("keeper " + m_pid + " told to end");
            }

            _ = Task.Run(async () => {
                await Task.Delay(3000);

                try {
                    if (!m_shell.HasExited) {
                        m_shell.Kill();
                    }

                    if ((m_pid != 0 ? m_pid : Find()) is int pid && IsOurs(pid)) {
                        using var process = Process.GetProcessById(pid);
                        process.Kill();
                        m_log("keeper " + pid + " did not end by itself and was ended");
                    }
                } catch (Exception ex) when (ex is ArgumentException or InvalidOperationException or System.ComponentModel.Win32Exception) {
                    // gone
                } finally {
                    m_shell.Dispose();
                    m_told.Dispose();
                }
            });
        }
    }
}
