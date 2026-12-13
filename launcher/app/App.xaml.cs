using System;
using System.Diagnostics;
using System.Linq;
using System.Runtime.InteropServices;
using System.Threading;
using System.Windows;

[assembly: ThemeInfo(ResourceDictionaryLocation.None, ResourceDictionaryLocation.SourceAssembly)]

namespace HaloCEVR {
    public partial class App : Application {
        static Mutex? s_single;

        void App_Startup(object sender, StartupEventArgs e) {
            // HaloCEVRLauncher.exe --check: verifies this copy, says so in the log, and exits 0 or 1. No window.
            if (e.Args.Contains("--check")) {
                var log = new LauncherLog(AppContext.BaseDirectory);

                try {
                    log.Write("check: this copy is complete, " + Package.Open(AppContext.BaseDirectory).ReleaseTag);
                    Shutdown(0);
                } catch (LauncherException ex) {
                    log.Write("check: " + ex.Message);
                    Shutdown(1);
                }

                return;
            }

#if HALOCEVR_DEV
            if (DevTools.Run(e.Args)) {
                return;
            }
#endif

            s_single = new Mutex(true, "HaloCEVRLauncher", out bool first);

            if (!first) {
                using var self = Process.GetCurrentProcess();
                var other = Process.GetProcessesByName(self.ProcessName).FirstOrDefault(p => p.Id != self.Id && p.MainWindowHandle != IntPtr.Zero);

                if (other != null) {
                    ShowWindow(other.MainWindowHandle, 9 /* SW_RESTORE */);
                    SetForegroundWindow(other.MainWindowHandle);
                }

                Shutdown(0);
                return;
            }

            new MainWindow().Show();
        }

        [DllImport("user32.dll")]
        static extern bool ShowWindow(IntPtr window, int command);

        [DllImport("user32.dll")]
        static extern bool SetForegroundWindow(IntPtr window);
    }
}
