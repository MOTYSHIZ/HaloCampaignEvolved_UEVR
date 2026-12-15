using System;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Text;
using System.Threading.Tasks;

namespace HaloCEVR {
    // Putting UEVR into the running game. Always through HaloCEVRInject.exe: this program downloads and installs files, and
    // antivirus scores one program that also writes into another process as a trojan. build-launcher.ps1 fails the build if
    // this exe ever names a process-writing API.
    static class Injection {
        // In order: stop the game loading VR plugins of its own, UEVR's OpenXR loader, then UEVR.
        // UEVR looks for its VR runtime beside the GAME's exe, so the loader has to be in the process first.
        public static async Task Run(Package package, int pid, Action<string> log) {
            try {
                await RunHelper(package, pid, "UEVRPluginNullifier.dll", log);
            } catch (LauncherException ex) {
                log("continuing without the VR plugin nullifier: " + ex.Message);
            }

            await RunHelper(package, pid, "openxr_loader.dll", log);
            await RunHelper(package, pid, "UEVRBackend.dll", log);
        }

        static async Task RunHelper(Package package, int pid, string dll, Action<string> log) {
            var info = new ProcessStartInfo(package.Helper) {
                UseShellExecute = false, CreateNoWindow = true, RedirectStandardError = true,
                StandardErrorEncoding = Encoding.UTF8, WorkingDirectory = package.Uevr,
            };
            info.ArgumentList.Add(pid.ToString());
            info.ArgumentList.Add(Path.Combine(package.Uevr, dll));

            Process process;

            try {
                process = Process.Start(info)!;
            } catch (Win32Exception ex) {
                bool antivirus = ex.NativeErrorCode is 225 or 226 or 5;
                throw new LauncherException("Cannot start HaloCEVRInject.exe: " + ex.Message, antivirus, ex);
            }

            using (process) {
                var said = (await process.StandardError.ReadToEndAsync()).Trim();
                await process.WaitForExitAsync();
                log($"helper {dll}: exit {process.ExitCode}{(said.Length == 0 ? "" : " | " + said)}");

                if (process.ExitCode != 0) {
                    throw new LauncherException(said.Length == 0 ? $"The inject helper failed (exit {process.ExitCode})." : said);
                }
            }
        }
    }
}
