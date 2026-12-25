using System;
using System.Diagnostics;
using System.Linq;
using System.Runtime.InteropServices;
using System.Threading;
using System.Windows;
using System.Windows.Threading;

[assembly: ThemeInfo(ResourceDictionaryLocation.None, ResourceDictionaryLocation.SourceAssembly)]

namespace HaloCEVR {
    public partial class App : Application {
        static Mutex? s_single;

        void App_Startup(object sender, StartupEventArgs e) {
            // Not the launcher but its keeper: before the log and the one-launcher check, which belong to the real one.
            if (Keeper.Asked(e.Args)) {
                ShutdownMode = ShutdownMode.OnExplicitShutdown;
                System.Threading.Tasks.Task.Run(() => {
                    try {
                        Keeper.Run(e.Args);
                    } finally {
                        Environment.Exit(0);
                    }
                });
                return;
            }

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

            DispatcherUnhandledException += App_DispatcherUnhandledException;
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

        bool m_reporting;

        // Anything the window's own handlers did not catch: logged and said, instead of the launcher vanishing.
        void App_DispatcherUnhandledException(object sender, DispatcherUnhandledExceptionEventArgs e) {
            e.Handled = true;
            (MainWindow as MainWindow)?.Log?.Write("ERROR: unhandled | " + e.Exception);

            if (m_reporting) {
                return;
            }

            m_reporting = true;
            const string heading = "Something went wrong in the launcher";
            var text = e.Exception.Message + "\n\nThe details are in HaloCEVRLauncher.log in the launcher's folder. If the launcher misbehaves now, close it and start it again.";

            try {
                if (MainWindow is { IsVisible: true } owner) {
                    PromptDialog.Show(owner, heading, text);
                } else {
                    MessageBox.Show(text, heading, MessageBoxButton.OK, MessageBoxImage.Error);
                }
            } catch (Exception) {
                MessageBox.Show(text, heading, MessageBoxButton.OK, MessageBoxImage.Error);
            } finally {
                m_reporting = false;
            }
        }

        [DllImport("user32.dll")]
        static extern bool ShowWindow(IntPtr window, int command);

        [DllImport("user32.dll")]
        static extern bool SetForegroundWindow(IntPtr window);
    }
}
