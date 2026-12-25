using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using System.Xml.Linq;

namespace HaloCEVR {
    // How long step 1 waits for the licence. While an Xbox message waits for the player's answer nothing can come, so that
    // time is not counted, up to a limit, and the answer starts the wait again from the beginning.
    sealed class LicenceClock {
        // The packaged start itself is slow: the licence arrived 2 min 7 s after it on a test PC, so 2 minutes was too tight.
        public static readonly TimeSpan Limit = TimeSpan.FromMinutes(4);

        TimeSpan m_last, m_from, m_asked;

        // `now`: since the wait began. Called again and again, about once a second.
        public bool Over(TimeSpan now, bool asking) {
            if (asking) {
                m_asked += now - m_last;
                m_from = now;
            }

            m_last = now;
            return asking ? m_asked >= NormalStart.AnswerWithin : now - m_from >= Limit;
        }

        // How much of the limit is used.
        public TimeSpan Waited(TimeSpan now) => now - m_from;
    }

    // Starting the Xbox app's copy without the anti-cheat. Its packaged start only reaches the anti-cheat's starter, which
    // ignores -noeac, so the game's own exe is started with -noeac inside its package instead. That start finds a licence
    // only for a few minutes after a normal packaged start has put one on the PC (about 3 minutes worked; 7 and 28 did
    // not, "no applicable licenses", and the game quit about 20 seconds in). So a normal start goes first unless one did
    // just now. It also works only while something of that normal start is still alive in the package: see Keeper.
    // Nothing here touches the anti-cheat or any game file.
    static class StoreStart {
        // How old a licence may be for step 1 to be skipped. The start without the anti-cheat takes about 2 more minutes
        // before the game checks it, and a licence about 3 minutes old has worked while 7 did not.
        public static readonly TimeSpan LicenceFreshFor = TimeSpan.FromSeconds(45);

        // Step 1 is skipped only when its licence is fresh AND its anti-cheat starter is still running: without a process of
        // a normal start in the package, the game quits as it starts.
        public static bool OneStartIsEnough(DateTime? licensedUtc, DateTime nowUtc, bool starterAlive) => starterAlive && LicenceFresh(licensedUtc, nowUtc);

        // How long step 2's game needs something of the normal start alive beside it. Until then the keeper stays, and the
        // starter's window is left alone. The game quits within about 5 seconds when nothing is.
        public static readonly TimeSpan PastItsStart = TimeSpan.FromSeconds(30);

        const string LicensingLog = "Microsoft-Client-Licensing-Platform/Admin";

        // How old the licence may be when step 2 starts. Step 2's game checks it about 2 to 2.5 minutes later, and a licence
        // about 3 minutes old by then has worked while 7 did not. Normally step 2 starts within about 20 s of the licence.
        public static readonly TimeSpan LicenceUsableFor = TimeSpan.FromSeconds(60);

        public static bool LicenceUsableForStepTwo(DateTime licensedUtc, DateTime nowUtc) => nowUtc - licensedUtc < LicenceUsableFor;

        public static bool LicenceFresh(DateTime? licensedUtc, DateTime nowUtc) =>
            licensedUtc is { } at && nowUtc - at >= TimeSpan.FromSeconds(-5) && nowUtc - at < LicenceFreshFor;

        // The newest "Application license successfully installed" (116) or "Lease successfully installed" (117) for this
        // package in the last hour, from Windows' licensing log. Null when there is none or the log cannot be read.
        public static DateTime? LastLicenceUtc() {
            var query = "*[System[(EventID=116 or EventID=117) and TimeCreated[timediff(@SystemTime) <= 3600000]]]";
            // The query covers every package, and a licence sync can write events for many apps at once, so it reads far
            // more than the handful this game writes.
            var text = RunWevtutil("qe", LicensingLog, "/q:" + query, "/c:500", "/rd:true", "/f:xml");
            return text == null ? null : LicenceTimes(text, Game.StoreFamily).Cast<DateTime?>().Max();
        }

        // Times of the licence events for `family` in wevtutil's output: <Event> elements one after another, with no root.
        public static List<DateTime> LicenceTimes(string events, string family) {
            var found = new List<DateTime>();

            try {
                var root = XElement.Parse("<Events>" + events + "</Events>");

                foreach (var each in root.Elements()) {
                    var data = each.Descendants().Where(e => e.Name.LocalName == "Data").ToList();
                    var package = data.FirstOrDefault(d => (string?)d.Attribute("Name") is "PackageName" or "Package")?.Value ?? "";
                    var created = each.Descendants().FirstOrDefault(e => e.Name.LocalName == "TimeCreated")?.Attribute("SystemTime")?.Value;

                    if (package.Equals(family, StringComparison.OrdinalIgnoreCase) && created != null &&
                        DateTime.TryParse(created, CultureInfo.InvariantCulture, DateTimeStyles.AdjustToUniversal | DateTimeStyles.AssumeUniversal, out var at)) {
                        found.Add(at);
                    }
                }
            } catch (System.Xml.XmlException) {
                // an answer that is not events: no licence known
            }

            return found;
        }

        static string? RunWevtutil(params string[] arguments) {
            var info = new ProcessStartInfo(Path.Combine(Environment.SystemDirectory, "wevtutil.exe")) {
                UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true,
                StandardOutputEncoding = Encoding.UTF8,
            };

            foreach (var argument in arguments) {
                info.ArgumentList.Add(argument);
            }

            try {
                using var process = Process.Start(info)!;
                var output = process.StandardOutput.ReadToEndAsync();
                _ = process.StandardError.ReadToEndAsync();

                if (!process.WaitForExit(10000)) {
                    process.Kill();
                    return null;
                }

                return process.ExitCode == 0 ? output.Result : null;
            } catch (Exception ex) when (ex is Win32Exception or InvalidOperationException) {
                return null;
            }
        }

        // The PowerShell that starts a program inside the game's package: the game's exe with -noeac, or the keeper. Invoke-CommandInDesktopPackage is
        // Windows' own cmdlet (Appx module, Windows 10 1809 and later). Every value goes in as a single-quoted literal.
        // A failure writes two lines to standard error, in UTF-8: the error's id (the same in every Windows language),
        // then its message.
        public static string PackageScript(string family, string appId, string exe, string arguments = Game.NoAntiCheat) {
            // UTF-8 through a writer of its own: setting [Console]::OutputEncoding does not change a redirected standard
            // error in Windows PowerShell. Made inside the try, so a failure there is reported like any other. Progress is
            // off: with standard error redirected, PowerShell writes progress records there as CLIXML ("Preparing modules
            // for first use"), ahead of anything the script says.
            return "$ErrorActionPreference = 'Stop'\n" +
                   "$ProgressPreference = 'SilentlyContinue'\n" +
                   "$said = $null\n" +
                   "try {\n" +
                   "    $said = New-Object System.IO.StreamWriter([Console]::OpenStandardError(), (New-Object System.Text.UTF8Encoding $false))\n" +
                   "    $said.AutoFlush = $true\n" +
                   $"    Invoke-CommandInDesktopPackage -PackageFamilyName {Literal(family)} -AppId {Literal(appId)} -Command {Literal(exe)} -Args {Literal(arguments)}\n" +
                   "} catch {\n" +
                   "    if ($said -eq $null) { $said = [Console]::Error }\n" +
                   "    $said.WriteLine($_.FullyQualifiedErrorId)\n" +
                   "    $said.WriteLine($_.Exception.Message)\n" +
                   "    $said.Flush()\n" +
                   "    exit 1\n" +
                   "}\n";
        }

        // A PowerShell single-quoted string. It ends at ' and also at the typographic single quotes U+2018, U+2019,
        // U+201A and U+201B, so each of them is doubled, which is how PowerShell writes one inside such a string.
        public static string Literal(string value) {
            var text = new StringBuilder("'");

            foreach (var c in value) {
                text.Append(c);

                if (c is '\'' or '\u2018' or '\u2019' or '\u201A' or '\u201B') {
                    text.Append(c);
                }
            }

            return text.Append('\'').ToString();
        }

        // Starts it, and returns the PowerShell process, whose exit code says whether Windows took the command. The game
        // itself takes about 2 minutes to appear after that.
        public static Process StartInPackage(GameInstall game) => StartInPackage(game, game.Exe, Game.NoAntiCheat);

        public static Process StartInPackage(GameInstall game, string exe, string arguments) {
            var parts = game.Aumid?.Split('!') ?? Array.Empty<string>();
            var appId = parts.Length == 2 ? parts[1] : "";

            if (appId.Length == 0) {
                throw new LauncherException("The Xbox app's copy of the game has no app id, so it cannot be started without the anti-cheat.");
            }

            var script = PackageScript(Game.StoreFamily, appId, exe, arguments);
            var info = new ProcessStartInfo(Path.Combine(Environment.SystemDirectory, "WindowsPowerShell", "v1.0", "powershell.exe")) {
                UseShellExecute = false, CreateNoWindow = true, RedirectStandardError = true, RedirectStandardOutput = true,
                StandardErrorEncoding = Encoding.UTF8,
            };
            info.ArgumentList.Add("-NoProfile");
            info.ArgumentList.Add("-NonInteractive");
            info.ArgumentList.Add("-EncodedCommand");
            info.ArgumentList.Add(Convert.ToBase64String(Encoding.Unicode.GetBytes(script)));

            try {
                return Process.Start(info)!;
            } catch (Win32Exception ex) {
                throw new LauncherException("Windows PowerShell could not be started, so the Xbox app's copy cannot be started without the anti-cheat: " + ex.Message, false, ex);
            }
        }

        // What a failed Invoke-CommandInDesktopPackage said, in the player's words. `said` is the script's standard error:
        // the error id on its first line (CommandNotFoundException when the cmdlet is missing, in any Windows language),
        // then the message. A missing cmdlet in English text is still recognised, for output without the id line.
        public static string PackageFailure(string said) {
            // PowerShell's own CLIXML (a "#< CLIXML" line, then <Objs ...>) is not for the player.
            said = string.Join("\n", said.Replace("\r", "").Split('\n').Where(line => !line.StartsWith("#< CLIXML") && !line.StartsWith("<Objs"))).Trim();
            var lines = said.Split('\n', 2);
            var id = lines[0].Trim();
            bool hasId = lines.Length == 2 && id.Length > 0 && !id.Contains(' ');
            var message = (hasId ? lines[1] : said).Trim();

            if ((hasId && id.StartsWith("CommandNotFoundException", StringComparison.OrdinalIgnoreCase)) ||
                (said.Contains("Invoke-CommandInDesktopPackage", StringComparison.OrdinalIgnoreCase) && said.Contains("not recognized", StringComparison.OrdinalIgnoreCase))) {
                return "This version of Windows does not have the command the launcher uses to start the Xbox app's copy without its anti-cheat (Invoke-CommandInDesktopPackage, Windows 10 version 1809 or later).";
            }

            return "Windows could not start the Xbox app's copy without its anti-cheat" + (message.Length > 0 ? ": " + message : ".");
        }

        // Waits for a licence event newer than `since`, until `over` says it took too long. True when one came.
        public static async Task<bool> WaitForLicence(DateTime sinceUtc, Func<bool> over, CancellationToken cancel) {
            while (!over()) {
                if (await Task.Run(LastLicenceUtc, cancel) is { } at && at >= sinceUtc.AddSeconds(-2)) {
                    return true;
                }

                await Task.Delay(1000, cancel);
            }

            return false;
        }
    }
}
