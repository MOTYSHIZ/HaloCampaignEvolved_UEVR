using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Net;
using System.Net.Http;
using System.Runtime.CompilerServices;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Threading.Tasks;

namespace HaloCEVR {
    static class LauncherTests {
        static int s_passed, s_failed;

        static void Check(bool ok, [CallerArgumentExpression("ok")] string what = "", [CallerLineNumber] int line = 0) {
            if (ok) {
                ++s_passed;
            } else {
                ++s_failed;
                Console.WriteLine($"FAIL line {line}: {what}");
            }
        }

        static string? Fails(Action action) {
            try {
                action();
                return null;
            } catch (LauncherException ex) {
                return ex.Message;
            }
        }

        static string? Fails(Func<Task> action) => Fails(() => action().GetAwaiter().GetResult());

        static void Put(string file, string text) {
            Directory.CreateDirectory(Path.GetDirectoryName(file)!);
            File.WriteAllText(file, text);
        }

        static string Sha(byte[] bytes) => Convert.ToHexString(SHA256.HashData(bytes)).ToLowerInvariant();

        static void WriteManifest(string folder, string name, params string[] leftOut) {
            var lines = Directory.EnumerateFiles(folder, "*", SearchOption.AllDirectories).Select(f => Path.GetRelativePath(folder, f))
                                 .Where(r => r != name && !leftOut.Contains(r)).Select(r => Manifest.HashFile(Path.Combine(folder, r)) + "  " + r.Replace('\\', '/'));
            File.WriteAllText(Path.Combine(folder, name), string.Join("\n", lines) + "\n");
        }

        // A whole package with made-up contents; `version` changes every file.
        static void MakePackage(string folder, string version, bool diagnostic = false) {
            Put(Path.Combine(folder, "HaloCEVRLauncher.exe"), "launcher " + version);

            foreach (var name in new[] { "HaloCEVRInject.exe", "UEVRBackend.dll", "openxr_loader.dll", "UEVRPluginNullifier.dll" }) {
                Put(Path.Combine(folder, "UEVR", name), name + version);
            }

            Put(Path.Combine(folder, "UEVR", "only-in-" + version + ".txt"), version);
            var mod = Path.Combine(folder, "ModFiles");
            Put(Path.Combine(mod, "config.txt"), "VR_RenderingMethod=0\n");
            Put(Path.Combine(mod, "halo_vr.cfg"), "calibver=" + version + "\n");
            Put(Path.Combine(mod, "plugins", "halo_vr.dll"), "plugin " + version);
            WriteManifest(mod, "INSTALL-MANIFEST.sha256");
            Put(Path.Combine(mod, "BUILD-IDENTITY.txt"), "source_commit=0123456789abcdef\nrelease_tag=" + version + "\n");

            if (diagnostic) {
                Put(Path.Combine(folder, "DIAGNOSTIC-BUILD.txt"), "build=jitter probe 3\nnote=Logs the head pose.\nnote=\nnote=Play for a minute, then send log.txt.\n");
            }

            WriteManifest(folder, Package.ManifestName);
        }

        static void Zip(string zip, params (string Name, string Text)[] entries) {
            using var archive = ZipFile.Open(zip, ZipArchiveMode.Create);

            foreach (var (name, text) in entries) {
                using var stream = archive.CreateEntry(name).Open();
                stream.Write(Encoding.UTF8.GetBytes(text));
            }
        }

        static void Paths() {
            Check(SafePath.Normalise("plugins/halo_vr.dll") == "plugins\\halo_vr.dll");

            foreach (var bad in new[] { "", " ", "../x", "a/../../x", "C:\\x", "\\x", "/x", "\\\\server\\share", "a//b", "a/", "x:y", "a/.", "nul", "a\\CON.txt", "x.", "x ", "a\nb", "a*b", new string('a', 201) }) {
                Check(SafePath.Normalise(bad) == null, "refused: " + bad);
            }

            Check(SafePath.IsInside(@"C:\a\b\", @"C:\A") && SafePath.IsInside(@"C:\a\x\..\b", @"C:\a\b") && !SafePath.IsInside(@"C:\ab", @"C:\a"));
            Check(Game.IsGameImage(@"D:\Steam\steamapps\common\Halo\Meteorite\Binaries\Win64\HaloCampaignEvolved.exe"));
            Check(Game.IsGameImage(@"C:\Program Files\WindowsApps\x\meteorite\binaries\wingdk\halocampaignevolved.exe"));
            Check(!Game.IsGameImage(@"D:\Steam\steamapps\common\Halo\HaloCampaignEvolved.exe"));
            Check(Game.SameFolder(@"C:\Games\Halo\", @"c:\games\halo") && !Game.SameFolder(@"C:\Games\Halo", @"C:\Games\Halo 2"));
            var libraries = Game.SteamLibraries(@"C:\Steam", "\"0\" { \"path\" \"C:\\\\Steam\" }\n\"1\" { \"path\"\t\t\"G:\\\\Games\" }");
            Check(libraries.SequenceEqual(new[] { @"C:\Steam", @"G:\Games" }));
        }

        static void Games(string root) {
            var steam = Path.Combine(root, "Halo CE");
            var exe = Path.Combine(steam, "Meteorite", "Binaries", "Win64", "HaloCampaignEvolved.exe");
            Put(exe, "x");
            Check(Game.Find(steam) is { Route: Route.Direct, Aumid: null } found && found.Folder == steam && found.Exe == exe);
            Check(Game.Find(steam + "\\")?.Folder == steam && Game.Find(Path.GetDirectoryName(exe)!)?.Folder == steam && Game.Find(exe)?.Folder == steam);

            var xbox = Path.Combine(root, "XboxGames", "Halo");
            Put(Path.Combine(xbox, "Content", "Meteorite", "Binaries", "WinGDK", "HaloCampaignEvolved.exe"), "x");
            Check(Game.Find(xbox)?.Folder == Path.Combine(xbox, "Content") && Game.Find(Path.Combine(xbox, "Content"))?.Folder == Path.Combine(xbox, "Content"));

            Directory.CreateDirectory(Path.Combine(root, "empty"));
            Check(Game.Find(Path.Combine(root, "empty")) == null && Game.Find(Path.Combine(root, "missing")) == null && Game.Find("") == null);

            // Added folders are listed once, and a missing one is passed over.
            var listed = Game.Detect(new[] { steam, steam.ToUpperInvariant(), Path.Combine(root, "missing") }).Where(g => g.Route == Route.Direct).ToList();
            Check(listed.Count == 1 && listed[0].Label == "Other" && listed[0].Folder == steam);
        }

        static void Lists() {
            var h = new string('a', 64);
            Check(UserOwned.Is("HALO_VR_USER.CFG") && UserOwned.Is("halo_vr_calib_player2.cfg") && UserOwned.Is("data/Controls Presets/User Preset 1.cfg"));
            Check(!UserOwned.Is("halo_vr.cfg") && !UserOwned.Is("halo_vr_dev.cfg") && !UserOwned.Is("plugins\\halo_vr_calib_x.cfg"));
            Check(Manifest.Parse(h + "  plugins/halo_vr.dll\r\n", "m", true).Files[0].Rel == "plugins\\halo_vr.dll");

            foreach (var bad in new[] { "", h + " x", "zz  x", h + "  ../x\n", h + "  halo_vr_user.cfg\n", h + "  a.txt\n" + h + "  A.TXT\n" }) {
                Check(Fails(() => Manifest.Parse(bad, "m", true)) != null, "refused: " + bad);
            }

            Check(Fails(() => Manifest.Parse(h + "  halo_vr_user.cfg\n", "m", false)) == null);
            Check(KeyValueText.Get("a=1\r\nrelease_tag=v1\r\n", "release_tag") == "v1" && KeyValueText.Get("xa=1", "a") == "");
        }

        static void Profiles(string root) {
            var pack = Path.Combine(root, "pack");
            MakePackage(pack, "v1");
            var package = Package.Open(pack);
            var profile = Path.Combine(root, "UnrealVRMod", "HaloCampaignEvolved");
            Check(package.ReleaseTag == "v1" && Profile.Check(profile, package.Mod).State == ProfileState.Absent);

            var result = Profile.InstallFresh(package.ModFiles, package.Mod, profile, false, "1", package.Identity);
            var check = Profile.Check(profile, package.Mod);
            Check(result.AsideFolder == null && check.State == ProfileState.Ours && check.InstalledFrom == "v1");
            Check(check.Describe("v1").Installed == "Installed: v1" && new ProfileCheck { State = ProfileState.NoMod }.Describe("v1").Installed == "Installed: nothing yet");

            // Never this launcher's own version for something else in the profile.
            ProfileCheck Other(string from) => new() { State = ProfileState.Different, InstalledFrom = from, Differing = { "a" } };
            Check(Other("").Describe("v1") == ("Installed: another build of the mod", "This launcher has v1. 1 file is different."));
            Check(Other("v0").Describe("v1").Installed == "Installed: v0" && Other("v1").Describe("v1").Installed == "Installed: v1, changed since");

            Put(Path.Combine(profile, "config.txt"), "VR_RenderingMethod=1\n"); // UEVR rewrites this one itself
            Put(Path.Combine(profile, "halo_vr_user.cfg"), "turnspeed=2\n");
            Put(Path.Combine(profile, "data", "Controls Presets", "Mine.cfg"), "mine");
            Check(Profile.Check(profile, package.Mod).State == ProfileState.Ours);
            Put(Path.Combine(profile, "plugins", "halo_vr.dll"), "a dev build");
            check = Profile.Check(profile, package.Mod);
            Check(check.State == ProfileState.Different && check.Differing.Single() == "plugins\\halo_vr.dll");

            result = Profile.InstallFresh(package.ModFiles, package.Mod, profile, false, "2", package.Identity);
            Check(result.Carried.Count == 0 && !File.Exists(Path.Combine(profile, "halo_vr_user.cfg")));
            Check(File.ReadAllText(Path.Combine(result.AsideFolder!, "halo_vr_user.cfg")) == "turnspeed=2\n");

            Put(Path.Combine(profile, "halo_vr_user.cfg"), "turnspeed=3\n");
            Put(Path.Combine(profile, "data", "Controls Presets", "Mine.cfg"), "mine");
            result = Profile.InstallFresh(package.ModFiles, package.Mod, profile, true, "3", package.Identity);
            Check(result.Carried.Count == 2 && File.ReadAllText(Path.Combine(profile, "halo_vr_user.cfg")) == "turnspeed=3\n" && result.Warning == null);

            // A file held open inside the profile: nothing changes, nothing is left behind.
            using (File.Open(Path.Combine(profile, "halo_vr.cfg"), FileMode.Open, FileAccess.Read, FileShare.None)) {
                Check(Fails(() => Profile.InstallFresh(package.ModFiles, package.Mod, profile, false, "4", package.Identity))?.Contains("Nothing was changed") == true);
            }

            Check(Profile.Check(profile, package.Mod).State == ProfileState.Ours && !Directory.Exists(profile + ".installing-4") && !Directory.Exists(profile + ".replaced-4"));

            File.Delete(Path.Combine(profile, "plugins", "halo_vr.dll"));
            Check(Profile.Check(profile, package.Mod) is { State: ProfileState.NoMod, PlayerFiles: > 0 });
        }

        // Problem reports come across on every install and update, kept settings or not, and are moved, not copied.
        static void ReportsSurviveInstalls(string root) {
            var pack = Path.Combine(root, "pack");
            MakePackage(pack, "v1");
            var package = Package.Open(pack);
            var profile = Path.Combine(root, "UnrealVRMod", "HaloCampaignEvolved");
            string Report(string folder, string name) => Path.Combine(folder, ProblemReport.FolderName, name);

            // Made from the launcher before the mod was ever installed: the profile holds nothing but the report.
            Put(Report(profile, "HaloVR-report-20261215-100000.zip"), "before install");
            var result = Profile.InstallFresh(package.ModFiles, package.Mod, profile, false, "1", package.Identity);
            Check(result.AsideFolder != null && result.ReportsMoved == 1 && result.Warning == null);
            Check(File.ReadAllText(Report(profile, "HaloVR-report-20261215-100000.zip")) == "before install");
            Check(!Directory.Exists(Path.Combine(result.AsideFolder!, ProblemReport.FolderName)));
            Check(Profile.Check(profile, package.Mod).State == ProfileState.Ours);

            // Made in game under an older install, then an update without keeping settings: both reports come across.
            Put(Report(profile, "HaloVR-report-20261215-110000.zip"), "in game");
            Put(Path.Combine(profile, "halo_vr_user.cfg"), "turnspeed=2\n");
            var pack2 = Path.Combine(root, "pack2");
            MakePackage(pack2, "v2");
            package = Package.Open(pack2);
            result = Profile.InstallFresh(package.ModFiles, package.Mod, profile, false, "2", package.Identity);
            Check(result.ReportsMoved == 2 && result.Carried.Count == 0 && !File.Exists(Path.Combine(profile, "halo_vr_user.cfg")));
            Check(File.ReadAllText(Report(profile, "HaloVR-report-20261215-100000.zip")) == "before install");
            Check(File.ReadAllText(Report(profile, "HaloVR-report-20261215-110000.zip")) == "in game");
            Check(!Directory.Exists(Path.Combine(result.AsideFolder!, ProblemReport.FolderName)));

            // An install with nothing set aside, and one with no reports, change nothing about reports.
            result = Profile.InstallFresh(package.ModFiles, package.Mod, Path.Combine(root, "fresh"), false, "3", package.Identity);
            Check(result.ReportsMoved == 0 && !Directory.Exists(Report(Path.Combine(root, "fresh"), "")));
        }

        static void Packages(string root) {
            var pack = Path.Combine(root, "pack");
            MakePackage(pack, "v1");
            Check(Fails(() => Package.Open(pack)) == null && DiagnosticBuild.Find(pack) == null);
            Put(Path.Combine(pack, "UEVR", "UEVRBackend.dll"), "changed");
            Check(Fails(() => Package.Open(pack))?.Contains("UEVRBackend.dll") == true);
            File.Delete(Path.Combine(pack, "UEVR", "UEVRBackend.dll"));
            Check(Fails(() => Package.Open(pack))?.Contains("UEVRBackend.dll") == true);
            WriteManifest(pack, Package.ManifestName);
            Check(Fails(() => Package.Open(pack))?.Contains("does not list") == true);

            var diagnostic = Path.Combine(root, "diagnostic");
            MakePackage(diagnostic, "v1", true);
            Check(DiagnosticBuild.Find(diagnostic) is { Name: "jitter probe 3", Note: "Logs the head pose.\n\nPlay for a minute, then send log.txt." } && Fails(() => Package.Open(diagnostic)) == null);
        }

        static string AssetJson(string name, string url, string digest, long size) => $"{{\"name\":\"{name}\",\"browser_download_url\":\"{url}\",\"digest\":\"{digest}\",\"size\":{size}}}";

        static string ReleaseJson(string tag, string assets, string extra = "\"draft\":false,\"prerelease\":false", string date = "2026-12-20T01:00:00Z") =>
            $"{{\"tag_name\":\"{tag}\",\"published_at\":\"{date}\",{extra},\"assets\":[{{\"name\":\"HaloCampaignEvolved.zip.sha256\"}},{assets}]}}";

        const string Downloads = "https://github.com/MOTYSHIZ/HaloCampaignEvolved_UEVR/releases/download/";

        static List<Release> ParseAll(params string[] releases) => ReleaseFeed.Parse(Encoding.UTF8.GetBytes("[" + string.Join(",", releases) + "]"));

        static void ReleaseLists() {
            var digest = "sha256:" + new string('A', 64);
            string At(string name) => AssetJson(name, Downloads + "v1/" + name, digest, 5);
            string Launcher(string url, string sha, long size) => AssetJson("HaloCEVR-Launcher.zip", url, sha, size);
            var all = At("HaloCampaignEvolved.zip") + "," + At("UEVR-HaloVR-AFW-01139.zip") + ",";

            var list = ParseAll(
                ReleaseJson("v0.4.6", At("HaloCampaignEvolved.zip") + "," + At("UEVR-monofix-01139.zip"), date: "2026-09-16T01:00:00Z"),
                ReleaseJson("v0.9.5", all + At("HaloCEVR-Launcher-0.9.5.zip"), "\"draft\":false,\"prerelease\":true", "2026-12-15T01:00:00Z"),
                ReleaseJson("v1.0.0", all + At("HaloCEVR-Launcher.zip")),
                ReleaseJson("v0.9.0", all.TrimEnd(','), date: "2026-12-06T01:00:00Z"));
            Check(string.Join(" ", list.Select(r => r.Tag)) == "v1.0.0 v0.9.5 v0.9.0 v0.4.6" && list[1].Prerelease && list[0].Published is { Kind: DateTimeKind.Utc, Hour: 1 });
            Check(list[0].Launcher is { Bytes: 5 } package && package.Sha256 == new string('a', 64) && list[0].Needed.Single() == package);
            Check(list[2].Launcher == null && string.Join(" ", list[2].Needed.Select(a => a.Name)) == "HaloCampaignEvolved.zip UEVR-HaloVR-AFW-01139.zip");
            Check(list[3].Uevr == null && list[3].Needed.Single().Name == "HaloCampaignEvolved.zip" && list[3].Page.EndsWith("/releases/tag/v0.4.6"));

            // By version, not date: a hotfix to the older line published later stays below the newer line, and a full
            // release beats a pre-release of the same numbers.
            var lines = ParseAll(
                ReleaseJson("v0.9.1", all.TrimEnd(','), date: "2026-12-20T01:00:00Z"),
                ReleaseJson("v0.95.0", all + At("HaloCEVR-Launcher-0.95.0.zip"), date: "2026-12-15T01:00:00Z"),
                ReleaseJson("v0.95.0-rc1", all.TrimEnd(','), "\"draft\":false,\"prerelease\":true", "2026-12-16T01:00:00Z"),
                ReleaseJson("v1.0", all.TrimEnd(','), date: "2026-12-01T01:00:00Z"),
                ReleaseJson("nightly", all.TrimEnd(','), date: "2026-12-30T01:00:00Z"));
            Check(string.Join(" ", lines.Select(r => r.Tag)) == "v1.0 v0.95.0 v0.95.0-rc1 v0.9.1 nightly");
            Check(ReleaseFeed.VersionOf("v0.95.0") is { Suffix: false } v && v.Numbers.SequenceEqual(new[] { 0, 95, 0 }) && ReleaseFeed.VersionOf("v.1") == null);

            foreach (var bad in new[] {
                ReleaseJson("v1", At("Something.zip")),
                ReleaseJson("v1", At("UEVR-HaloVR-01139.zip")),
                ReleaseJson("v1", At("HaloCEVR-Launcher-diagnostic.zip")),
                ReleaseJson("v1", Launcher("https://github.com/someone/else/releases/download/v1/a.zip", digest, 5)),
                ReleaseJson("v1", Launcher(Downloads + "../../../../x/y/a.zip", digest, 5)),
                ReleaseJson("v1", Launcher(Downloads + "v1/a.zip", "", 5)),
                ReleaseJson("v1", Launcher(Downloads + "v1/a.zip", "sha256:zz", 5)),
                ReleaseJson("v1", Launcher(Downloads + "v1/a.zip", digest, 0)),
                ReleaseJson("v1", Launcher(Downloads + "v1/a.zip", digest, 1L << 40)),
                ReleaseJson("v1", At("HaloCEVR-Launcher.zip"), "\"draft\":true"),
                ReleaseJson("v/1", At("HaloCEVR-Launcher.zip")),
                "{}",
            }) {
                Check(ParseAll(bad).Count == 0, "passed over: " + bad);
            }

            Check(Fails(() => ReleaseFeed.Parse(Encoding.UTF8.GetBytes("{\"message\":\"no\"}"))) != null && Fails(() => ReleaseFeed.Parse(Encoding.UTF8.GetBytes("<html>"))) != null);
        }

        // GitHub, played by this test: address -> answer.
        class FakeGitHub : HttpMessageHandler {
            public readonly Dictionary<string, Func<HttpResponseMessage>> Answers = new();
            public readonly List<string> Asked = new();

            public bool Silent; // never answers

            protected override async Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken cancel) {
                Asked.Add(request.RequestUri!.AbsoluteUri);

                if (Silent) {
                    await Task.Delay(Timeout.Infinite, cancel);
                }

                return (Answers.TryGetValue(request.RequestUri.AbsoluteUri, out var answer) ? answer() : new HttpResponseMessage(HttpStatusCode.NotFound));
            }

            public void Redirect(string from, string to) => Answers[from] = () => {
                var response = new HttpResponseMessage(HttpStatusCode.Found);
                response.Headers.Location = new Uri(to);
                return response;
            };

            public void Serve(string at, byte[] bytes) => Answers[at] = () => new HttpResponseMessage(HttpStatusCode.OK) { Content = new ByteArrayContent(bytes) };
        }

        static void DownloadsAreChecked(string root) {
            var bytes = Encoding.UTF8.GetBytes("a package");
            var url = Downloads + "v2/HaloCEVR-Launcher.zip";
            const string storage = "https://release-assets.githubusercontent.com/x?sig=1";
            var file = Path.Combine(root, "d", "download.zip");
            Asset Offer(string sha, long size) => new("HaloCEVR-Launcher.zip", url, sha, size);

            string? Try(Asset asset, Action<FakeGitHub> setUp) {
                var web = new FakeGitHub();
                setUp(web);
                using var feed = new ReleaseFeed(web);
                return Fails(() => feed.Download(asset, file, null, CancellationToken.None));
            }

            Check(Try(Offer(Sha(bytes), bytes.Length), w => { w.Redirect(url, storage); w.Serve(storage, bytes); }) == null && File.ReadAllText(file) == "a package");
            File.Delete(file);
            Check(Try(Offer(new string('0', 64), bytes.Length), w => w.Serve(url, bytes))?.Contains("checksum") == true && !File.Exists(file));
            Check(Try(Offer(Sha(bytes), bytes.Length + 1), w => w.Serve(url, bytes))?.Contains("checksum") == true);
            Check(Try(Offer(Sha(bytes), bytes.Length - 1), w => w.Serve(url, bytes))?.Contains("larger") == true);
            Check(Try(Offer(Sha(bytes), bytes.Length), w => { w.Redirect(url, "https://example.com/x"); w.Serve("https://example.com/x", bytes); })?.Contains("not GitHub") == true);
            Check(Try(Offer(Sha(bytes), bytes.Length), w => { w.Redirect(url, "http://github.com/x"); w.Serve("http://github.com/x", bytes); })?.Contains("not GitHub") == true);
            Check(Try(Offer(Sha(bytes), bytes.Length), w => w.Redirect(url, url))?.Contains("too many") == true);
            Check(Try(Offer(Sha(bytes), bytes.Length), w => w.Answers[url] = () => new HttpResponseMessage(HttpStatusCode.Forbidden))?.Contains("limiting") == true);
            var silent = new FakeGitHub { Silent = true };
            using (var feed = new ReleaseFeed(silent) { AnswerLimit = TimeSpan.FromMilliseconds(50) }) {
                Check(Fails(() => feed.Download(Offer(Sha(bytes), bytes.Length), file, null, CancellationToken.None))?.Contains("in time") == true);
            }

            Check(!File.Exists(file));
        }

        static void Unpacking(string root) {
            int n = 0;

            string? Try(params (string, string)[] entries) {
                var zip = Path.Combine(root, $"z{++n}.zip");
                Zip(zip, entries);
                return Fails(() => Updater.Unpack(zip, Path.Combine(root, "out" + n), true));
            }

            Check(Try(("HaloCEVR/a.txt", "1"), ("HaloCEVR\\sub\\b.txt", "2")) == null && File.ReadAllText(Path.Combine(root, "out1", "sub", "b.txt")) == "2");
            Check(Try(("HaloCEVR/../../evil.txt", "1")) != null && Try(("HaloCEVR/C:/evil.txt", "1")) != null && Try(("/evil.txt", "1")) != null);
            Check(Try(("a.txt", "1")) != null && Try(("one/a.txt", "1"), ("two/b.txt", "2")) != null);
            Check(Try(("x/a.txt", "1"), ("x/A.TXT", "2")) != null && Try(("x/a", "1"), ("x/a/b", "2")) != null);
            Check(!File.Exists(Path.Combine(root, "evil.txt")));

            // Without a top folder: a file beside a folder is as it should be, and the names are checked the same.
            var flat = Path.Combine(root, "flat.zip");
            Zip(flat, ("config.txt", "1"), ("plugins/p.dll", "2"));
            Check(Fails(() => Updater.Unpack(flat, Path.Combine(root, "outflat"), false)) == null && File.Exists(Path.Combine(root, "outflat", "plugins", "p.dll")));
            var evil = Path.Combine(root, "evil.zip");
            Zip(evil, ("../evil.txt", "1"));
            Check(Fails(() => Updater.Unpack(evil, Path.Combine(root, "outevil"), false)) != null);

            var link = Path.Combine(root, "link.zip");

            using (var archive = ZipFile.Open(link, ZipArchiveMode.Create)) {
                archive.CreateEntry("x/l").ExternalAttributes = unchecked((int)0xA1FF0000);
            }

            Check(Fails(() => Updater.Unpack(link, Path.Combine(root, "outlink"), true))?.Contains("link") == true);
        }

        // The whole update against a served ZIP, then the next start's clean-up.
        static void Updates(string root) {
            var folder = Path.Combine(root, "HaloCEVR");
            MakePackage(folder, "v1");
            Put(Path.Combine(folder, "my notes.txt"), "the player's");

            var made = Path.Combine(root, "made", "HaloCEVR");
            MakePackage(made, "v2");
            var zip = Path.Combine(root, "v2.zip");
            ZipFile.CreateFromDirectory(made, zip, CompressionLevel.Fastest, true);
            var bytes = File.ReadAllBytes(zip);
            var url = Downloads + "v2/HaloCEVR-Launcher.zip";
            Release Offer(byte[] file) => new("v2", new DateTime(2026, 12, 20), false, new Asset("HaloCEVR-Launcher.zip", url, Sha(file), file.Length), null, null);
            var release = Offer(bytes);

            string? Update(string into, Release what, byte[] served, string stamp, bool replaceLauncher = true) {
                var web = new FakeGitHub();
                web.Serve(url, served);
                using var feed = new ReleaseFeed(web);
                return Fails(() => Updater.Update(feed, what, into, stamp, replaceLauncher, null, CancellationToken.None));
            }

            Check(Update(folder, release, bytes, "1") == null);
            Check(Package.Open(folder).ReleaseTag == "v2" && File.ReadAllText(Path.Combine(folder, "HaloCEVRLauncher.exe")) == "launcher v2");
            Check(File.Exists(Path.Combine(folder, "UEVR", "only-in-v2.txt")) && !File.Exists(Path.Combine(folder, "UEVR", "only-in-v1.txt")));
            Check(File.Exists(Path.Combine(folder, "my notes.txt")) && !Directory.Exists(Path.Combine(folder, ".update")));
            Check(KeyValueText.Get(File.ReadAllText(Path.Combine(folder, Package.InstalledReleaseName)), "published") == "2026-12-20");
            var previous = Path.Combine(folder, ".previous-1");
            Check(File.ReadAllText(Path.Combine(previous, "HaloCEVRLauncher.exe")) == "launcher v1");

            Check(Updater.CleanUp(folder) == null && !Directory.Exists(previous) && Package.Open(folder).ReleaseTag == "v2");

            // The same package with the launcher left out of it: everything changes but the launcher and its helper.
            var kept = Path.Combine(root, "kept");
            MakePackage(kept, "v1");
            Check(Update(kept, release, bytes, "1", false) == null);
            var after = Package.Open(kept);
            Check(after.ReleaseTag == "v2" && after.LauncherTag == "v1" && after.Published == "2026-12-20" && Package.Open(folder).LauncherTag == "v2");
            Check(File.ReadAllText(Path.Combine(kept, "HaloCEVRLauncher.exe")) == "launcher v1" && File.ReadAllText(after.Helper) == "HaloCEVRInject.exev1");
            Check(File.ReadAllText(Path.Combine(kept, "UEVR", "UEVRBackend.dll")) == "UEVRBackend.dllv2" && !File.Exists(Path.Combine(kept, ".previous-1", "HaloCEVRLauncher.exe")));
            Check(Updater.CleanUp(kept) == null && !Directory.Exists(Path.Combine(kept, ".previous-1")) && Fails(() => Package.Open(kept)) == null);

            // A damaged package, and one with a file its list does not name: nothing changes.
            File.AppendAllText(Path.Combine(made, "UEVR", "UEVRBackend.dll"), "x");
            var damaged = Path.Combine(root, "damaged.zip");
            ZipFile.CreateFromDirectory(made, damaged, CompressionLevel.Fastest, true);
            var damagedBytes = File.ReadAllBytes(damaged);
            Check(Update(folder, Offer(damagedBytes), damagedBytes, "2") != null && Package.Open(folder).ReleaseTag == "v2");

            var withExtra = Path.Combine(root, "extra");
            MakePackage(withExtra, "v3");
            Check(Fails(() => Updater.CheckUnpacked(withExtra)) == null);
            Put(Path.Combine(withExtra, "extra.dll"), "x");
            Check(Fails(() => Updater.CheckUnpacked(withExtra))?.Contains("extra.dll") == true);

            // A diagnostic build is never updated, and never arrives as an update.
            var diagnostic = Path.Combine(root, "diagnostic");
            MakePackage(diagnostic, "v1", true);
            Check(Update(diagnostic, release, bytes, "3")?.Contains("diagnostic") == true && Package.Open(diagnostic).ReleaseTag == "v1");
            Check(Fails(() => Updater.CheckUnpacked(diagnostic))?.Contains("diagnostic") == true);
        }

        // Releases from before the launcher: the mod's ZIP, with or without a UEVR build beside it.
        static void UpdatesWithoutALauncher(string root) {
            var folder = Path.Combine(root, "HaloCEVR");
            MakePackage(folder, "v1");
            var modZip = Path.Combine(root, "mod.zip");
            Zip(modZip, ("config.txt", "1"), ("halo_vr.cfg", "old"), ("plugins/halo_vr.dll", "plugin v0.7"));
            var uevrZip = Path.Combine(root, "uevr.zip");
            var h = new string('a', 64);
            Zip(uevrZip, ("U/UEVRBackend.dll", "backend v0.7"), ("U/openxr_loader.dll", "l"), ("U/UEVRPluginNullifier.dll", "n"), ("U/UEVRInjector.exe", "window"),
                         ("U/SHA256SUMS.txt", h + "  UEVRBackend.dll\n" + h + "  UEVRInjector.exe\n"));
            var reports = new List<double>();

            string? Update(string mod, string? uevr, string stamp, bool replaceLauncher = false) {
                var web = new FakeGitHub();

                Asset Serve(string file) {
                    var bytes = File.ReadAllBytes(file);
                    var url = Downloads + "v0.7/" + Path.GetFileName(file);
                    web.Serve(url, bytes);
                    return new Asset(Path.GetFileName(file), url, Sha(bytes), bytes.Length);
                }

                var release = new Release("v0.7", new DateTime(2026, 10, 6), false, null, Serve(mod), uevr == null ? null : Serve(uevr));
                using var feed = new ReleaseFeed(web);
                return Fails(() => Updater.Update(feed, release, folder, stamp, replaceLauncher, new Now(reports), CancellationToken.None));
            }

            string Uevr(string name) => File.ReadAllText(Path.Combine(folder, "UEVR", name));

            Check(Update(modZip, uevrZip, "0", true)?.Contains("without a launcher") == true && Package.Open(folder).ReleaseTag == "v1");
            Check(Update(modZip, uevrZip, "1") == null);
            var package = Package.Open(folder);
            Check(package.ReleaseTag == "v0.7" && package.LauncherTag == "v1" && package.Published == "2026-10-06" && package.Mod.Files.Count == 3);
            Check(Uevr("UEVRBackend.dll") == "backend v0.7" && Uevr("HaloCEVRInject.exe") == "HaloCEVRInject.exev1" && File.ReadAllText(Path.Combine(folder, "HaloCEVRLauncher.exe")) == "launcher v1");
            Check(!File.Exists(Path.Combine(folder, "UEVR", "UEVRInjector.exe")) && Uevr("SHA256SUMS.txt").Trim() == h + "  UEVRBackend.dll" && !File.Exists(Path.Combine(folder, "UEVR", "only-in-v1.txt")));
            Check(reports.Count > 1 && reports[^1] == 1 && reports.SequenceEqual(reports.OrderBy(r => r)));
            Check(Updater.CleanUp(folder) == null);

            var profile = Path.Combine(root, "profile");
            Check(Profile.InstallFresh(package.ModFiles, package.Mod, profile, false, "1", package.Identity).Warning == null && Profile.Check(profile, package.Mod) is { State: ProfileState.Ours, InstalledFrom: "v0.7" });

            // No UEVR of its own: the one here stays.
            Check(Update(modZip, null, "2") == null && Uevr("UEVRBackend.dll") == "backend v0.7" && Fails(() => Package.Open(folder)) == null);

            // A mod ZIP holding one of the player's own files, and a damaged launcher to keep: nothing changes.
            var bad = Path.Combine(root, "bad.zip");
            Zip(bad, ("halo_vr_user.cfg", "1"), ("plugins/halo_vr.dll", "bad"));
            Check(Update(bad, uevrZip, "3")?.Contains("halo_vr_user.cfg") == true && Package.Open(folder).Mod.Files.Count == 3);
            Put(Path.Combine(folder, "UEVR", "HaloCEVRInject.exe"), "changed");
            Check(Update(modZip, uevrZip, "4")?.Contains("damaged") == true && !Directory.Exists(Path.Combine(folder, ".previous-4")));
        }

        class Now : IProgress<double> {
            readonly List<double> m_reports;
            public Now(List<double> reports) => m_reports = reports;
            public void Report(double value) => m_reports.Add(value);
        }

        static void SwapFailures(string root) {
            var folder = Path.Combine(root, "HaloCEVR");
            MakePackage(folder, "v1");
            var next = Path.Combine(root, "next");
            MakePackage(next, "v2");

            // A file nothing may move: everything already moved comes back.
            using (File.Open(Path.Combine(folder, "UEVR", "UEVRBackend.dll"), FileMode.Open, FileAccess.Read, FileShare.Read)) {
                bool threw = false;

                try {
                    Updater.Swap(folder, next, "1", true);
                } catch (IOException) {
                    threw = true;
                }

                Check(threw);
            }

            Check(Package.Open(folder).ReleaseTag == "v1" && Package.Open(next).ReleaseTag == "v2");
            Updater.CleanUp(folder);
            Check(!Directory.Exists(Path.Combine(folder, ".previous-1")));

            // The same, and one file will not go back either: the others do, and the next start does the rest.
            string backend = Path.Combine(folder, "UEVR", "UEVRBackend.dll"), nullifier = Path.Combine(folder, "UEVR", "UEVRPluginNullifier.dll");
            string? stuck = null;

            try {
                Updater.Swap(folder, next, "1b", true, (from, to) => {
                    if (from == nullifier || to == backend) {
                        throw new IOException("held");
                    }

                    File.Move(from, to);
                });
            } catch (UnfinishedSwapException ex) {
                stuck = ex.Message;
            }

            Check(stuck?.Contains("1 file(s)") == true && !File.Exists(backend) && File.Exists(nullifier) && File.Exists(Path.Combine(folder, "HaloCEVRLauncher.exe")));
            Check(Updater.CleanUp(folder)?.Contains("put back") == true && Package.Open(folder).ReleaseTag == "v1" && Package.Open(next).ReleaseTag == "v2");
            Check(!Directory.Exists(Path.Combine(folder, ".previous-1b")));

            // The program dies half way: the next start puts the old files back.
            var previous = Path.Combine(folder, ".previous-2");
            Put(Path.Combine(previous, "SWAP-NOT-FINISHED"), "");
            File.Copy(Path.Combine(folder, Package.ManifestName), Path.Combine(previous, "PREVIOUS-MANIFEST.sha256"));
            Directory.CreateDirectory(Path.Combine(previous, "UEVR"));
            File.Move(Path.Combine(folder, "UEVR", "UEVRBackend.dll"), Path.Combine(previous, "UEVR", "UEVRBackend.dll"));
            Put(Path.Combine(folder, "UEVR", "UEVRBackend.dll"), "half of v2");
            File.Move(Path.Combine(folder, "UEVR", "openxr_loader.dll"), Path.Combine(previous, "UEVR", "openxr_loader.dll"));
            Check(Updater.CleanUp(folder)?.Contains("put back") == true && Fails(() => Package.Open(folder)) == null && !Directory.Exists(previous));

            // Something of the player's inside the old folder survives the clean-up.
            Updater.Swap(folder, next, "3", true);
            Put(Path.Combine(folder, ".previous-3", "UEVR", "mine.txt"), "x");
            Updater.CleanUp(folder);
            Check(File.Exists(Path.Combine(folder, ".previous-3", "UEVR", "mine.txt")) && !File.Exists(Path.Combine(folder, ".previous-3", "HaloCEVRLauncher.exe")));
        }

        static void Config(string root) {
            var file = Path.Combine(root, "config.txt");
            Put(file, "B=1\nVR_X=true\n\nA=x=y\n");
            Check(ConfigFile.Read(file).Count == 3 && ConfigFile.Read(file)["A"] == "x=y" && ConfigFile.Read(Path.Combine(root, "none")).Count == 0);
            Check(ConfigFile.Set(file, "VR_X", "false") && !ConfigFile.Set(file, "VR_X", "false") && File.ReadAllText(file) == "B=1\nVR_X=false\n\nA=x=y\n");
            Check(ConfigFile.Set(file, "New", "2") && File.ReadAllText(file).EndsWith("A=x=y\nNew=2\n"));

            var profile = Path.Combine(root, "HaloCampaignEvolved");
            Put(Path.Combine(profile, "halo_vr_user.cfg"), "mine=1");
            Put(Path.Combine(profile, "plugins", "halo_vr.dll"), "x");
            Put(Path.Combine(profile, "data", "a.txt"), "a");
            var zip = Path.Combine(root, "e", "out.zip");
            ProfileArchive.Export(profile, zip);
            Check(ProfileArchive.Inspect(zip) is { HasDll: false, Files.Count: 2 });

            Put(Path.Combine(profile, "halo_vr_user.cfg"), "mine=2");
            var backup = Path.Combine(root, "e", "backup.zip");
            ProfileArchive.Import(zip, profile, backup);
            Check(File.ReadAllText(Path.Combine(profile, "halo_vr_user.cfg")) == "mine=1" && File.ReadAllText(Path.Combine(profile, "plugins", "halo_vr.dll")) == "x");
            ProfileArchive.Import(backup, profile, Path.Combine(root, "e", "backup2.zip"));
            Check(File.ReadAllText(Path.Combine(profile, "halo_vr_user.cfg")) == "mine=2");

            var wrapped = Path.Combine(root, "wrapped.zip");
            Zip(wrapped, ("HaloCampaignEvolved/config.txt", "1"), ("HaloCampaignEvolved/plugins/p.dll", "1"));
            Check(ProfileArchive.Inspect(wrapped) is { HasDll: true } inside && inside.Files[0].Rel == "config.txt");
            var evil = Path.Combine(root, "evil.zip");
            Zip(evil, ("../evil.txt", "1"));
            Check(Fails(() => { ProfileArchive.Inspect(evil); }) != null);

            // A plugin the import overwrites is in the backup, others are not.
            Put(Path.Combine(profile, "plugins", "p.dll"), "old");
            var withPlugin = Path.Combine(root, "e", "backup3.zip");
            ProfileArchive.Import(wrapped, profile, withPlugin);
            var saved = ProfileArchive.Inspect(withPlugin).Files.Select(f => f.Rel).ToList();
            Check(File.ReadAllText(Path.Combine(profile, "plugins", "p.dll")) == "1" && saved.Contains("plugins\\p.dll") && !saved.Contains("plugins\\halo_vr.dll"));
            Put(Path.Combine(root, "not.zip"), "hello");
            Check(Fails(() => { ProfileArchive.Inspect(Path.Combine(root, "not.zip")); })?.Contains("not a ZIP") == true);

            var settings = new LauncherSettings { Game = @"C:\Halo", GameFolders = new[] { @"C:\Halo" }, WaitForMenu = true, KeepProfileFor = "abc" };
            settings.Save(root);
            Check(LauncherSettings.Load(root) is { Game: @"C:\Halo", GameFolders: { Length: 1 }, WaitForMenu: true, KeepProfileFor: "abc" } && LauncherSettings.Load(Path.Combine(root, "none")).Game == "");
            Put(Path.Combine(root, "HaloCEVRLauncher.settings.json"), "{\"Game\":null,\"GameFolders\":null,\"KeepProfileFor\":null}");
            Check(LauncherSettings.Load(root) is { Game: "", GameFolders.Length: 0, KeepProfileFor: "" });
            Put(Path.Combine(root, "HaloCEVRLauncher.settings.json"), "{\"GameFolders\":[null,\"C:\\\\Halo\",\" \"]}");
            Check(LauncherSettings.Load(root).GameFolders.SequenceEqual(new[] { @"C:\Halo" }));

            // The two-start notice shows until the player hides it, and stays hidden across a restart.
            Check(!LauncherSettings.Load(root).HideStoreTwoStarts && !new LauncherSettings().HideStoreTwoStarts);
            new LauncherSettings { HideStoreTwoStarts = true }.Save(root);
            Check(LauncherSettings.Load(root).HideStoreTwoStarts);
            new LauncherSettings { HideStoreTwoStarts = false }.Save(root);
            Check(!LauncherSettings.Load(root).HideStoreTwoStarts);
        }

        static (int Code, string Error) PowerShellRun(string script) {
            var info = new System.Diagnostics.ProcessStartInfo(Path.Combine(Environment.SystemDirectory, "WindowsPowerShell", "v1.0", "powershell.exe")) {
                UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true, StandardErrorEncoding = new UTF8Encoding(false),
            };
            info.ArgumentList.Add("-NoProfile");
            info.ArgumentList.Add("-NonInteractive");
            info.ArgumentList.Add("-EncodedCommand");
            info.ArgumentList.Add(Convert.ToBase64String(Encoding.Unicode.GetBytes(script)));
            using var process = System.Diagnostics.Process.Start(info)!;
            _ = process.StandardOutput.ReadToEndAsync();
            var error = process.StandardError.ReadToEnd();
            process.WaitForExit();
            return (process.ExitCode, error);
        }

        static string PowerShellEcho(string literal) {
            var script = "[Console]::OutputEncoding = [System.Text.Encoding]::UTF8\n[Console]::Out.Write(" + literal + ")\n";
            var info = new System.Diagnostics.ProcessStartInfo(Path.Combine(Environment.SystemDirectory, "WindowsPowerShell", "v1.0", "powershell.exe")) {
                UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, StandardOutputEncoding = new UTF8Encoding(false),
            };
            info.ArgumentList.Add("-NoProfile");
            info.ArgumentList.Add("-NonInteractive");
            info.ArgumentList.Add("-EncodedCommand");
            info.ArgumentList.Add(Convert.ToBase64String(Encoding.Unicode.GetBytes(script)));
            using var process = System.Diagnostics.Process.Start(info)!;
            var output = process.StandardOutput.ReadToEnd();
            process.WaitForExit();
            return output;
        }

        static void StoreStarts() {
            static string Event(int id, string time, string name, string package) =>
                $"<Event xmlns='http://schemas.microsoft.com/win/2004/08/events/event'><System><EventID>{id}</EventID><TimeCreated SystemTime='{time}'/></System>" +
                $"<EventData><Data Name='{name}'>{package}</Data><Data Name='UserId'>NULL</Data></EventData></Event>\r\n";
            var events = Event(117, "2026-12-20T20:45:42.9527707Z", "PackageName", Game.StoreFamily) +
                         Event(116, "2026-12-20T20:45:42.2833844Z", "PackageName", Game.StoreFamily.ToLowerInvariant()) +
                         Event(117, "2026-12-20T21:00:00Z", "PackageName", "Some.OtherGame_8wekyb3d8bbwe");
            var times = StoreStart.LicenceTimes(events, Game.StoreFamily);
            Check(times.Count == 2 && times.Max() == new DateTime(2026, 12, 20, 20, 45, 42, DateTimeKind.Utc).AddTicks(9527707) && times.All(t => t.Kind == DateTimeKind.Utc));
            Check(StoreStart.LicenceTimes("not xml <", Game.StoreFamily).Count == 0 && StoreStart.LicenceTimes("", Game.StoreFamily).Count == 0);

            var now = new DateTime(2026, 12, 20, 21, 0, 0, DateTimeKind.Utc);
            Check(StoreStart.LicenceFresh(now.AddSeconds(-30), now) && !StoreStart.LicenceFresh(now.AddSeconds(-60), now) && !StoreStart.LicenceFresh(null, now));
            Check(!StoreStart.LicenceFresh(now.AddMinutes(5), now)); // a clock that disagrees is not a fresh licence
            Check(StoreStart.LicenceUsableForStepTwo(now.AddSeconds(-20), now) && !StoreStart.LicenceUsableForStepTwo(now.AddSeconds(-90), now));

            var script = StoreStart.PackageScript(Game.StoreFamily, "AppHaloCampaignEvolvedShipping", @"D:\Games\Bob's Halo\Meteorite\Binaries\WinGDK\HaloCampaignEvolved.exe");
            Check(script.Contains(@"-Command 'D:\Games\Bob''s Halo\Meteorite\Binaries\WinGDK\HaloCampaignEvolved.exe'") && script.Contains("-Args '-noeac'") &&
                  script.Contains("-PackageFamilyName 'Microsoft.198377053870B_8wekyb3d8bbwe'") && script.Contains("exit 1"));
            Check(StoreStart.PackageFailure("The term 'Invoke-CommandInDesktopPackage' is not recognized as the name of a cmdlet").Contains("1809") &&
                  StoreStart.PackageFailure("Access is denied.").EndsWith("Access is denied."));
            // The error id line decides, in any Windows language; the message is what the player is shown.
            Check(StoreStart.PackageFailure("CommandNotFoundException\r\nLe terme n'est pas reconnu").Contains("1809") &&
                  StoreStart.PackageFailure("UnauthorizedAccess,Microsoft.Windows.Appx\r\nZugriff verweigert").EndsWith(": Zugriff verweigert"));

            // Every kind of single quote PowerShell ends a literal at comes back unchanged through real PowerShell.
            var quotes = "Bob's \u2018Halo\u2019 \u201Ax\u201B";
            Check(StoreStart.Literal(quotes) == "'Bob''s \u2018\u2018Halo\u2019\u2019 \u201A\u201Ax\u201B\u201B'");
            Check(PowerShellEcho(StoreStart.Literal(quotes)) == quotes, "PowerShell read back: " + PowerShellEcho(StoreStart.Literal(quotes)));

            // The real script, for a package that does not exist: it fails, and says so as an id line, then the message.
            var (code, error) = PowerShellRun(StoreStart.PackageScript("NoSuch.Package_0000000000000", "App", @"C:\no-such-folder\x.exe"));
            var errorLines = error.Replace("\r", "").Split('\n', StringSplitOptions.RemoveEmptyEntries);
            Check(code == 1 && errorLines.Length >= 2 && errorLines[0].Length > 0 && !errorLines[0].Contains(' '), "exit " + code + ", said: " + error);
            Check(!StoreStart.PackageFailure(error).Contains("<Objs") && !StoreStart.PackageFailure(error).Contains("CLIXML") && StoreStart.PackageFailure(error).Contains("NoSuch.Package"), StoreStart.PackageFailure(error));
            Check(StoreStart.PackageFailure("#< CLIXML\r\nCommandNotFoundException\r\nnot found\r\n<Objs Version=\"1\"></Objs>").Contains("1809"));

            Check(Game.CanLoadInto(Environment.ProcessId) == Game.Access.Open && Game.CanLoadInto(int.MaxValue - 1) == Game.Access.Unknown);
            Check(Game.IsRunning(Environment.ProcessId) && !Game.IsRunning(int.MaxValue - 1));
            // The anti-cheat starter is matched by package folder name: Windows shows the same package under two paths.
            Check(Game.IsStarterOf(@"C:\Program Files\WindowsApps\Microsoft.198377053870B_1.117.4353.0_x64__8wekyb3d8bbwe\start_protected_game.exe", @"N:\WindowsApps\Microsoft.198377053870B_1.117.4353.0_x64__8wekyb3d8bbwe\"));
            Check(!Game.IsStarterOf(@"C:\Program Files\WindowsApps\Some.OtherGame_1.0_x64__abc\start_protected_game.exe", @"N:\WindowsApps\Microsoft.198377053870B_1.117.4353.0_x64__8wekyb3d8bbwe"));
            Check(!Game.IsStarterOf(@"N:\WindowsApps\Microsoft.198377053870B_1.117.4353.0_x64__8wekyb3d8bbwe\HaloCampaignEvolved.exe", @"N:\WindowsApps\Microsoft.198377053870B_1.117.4353.0_x64__8wekyb3d8bbwe"));
            // An XboxGames install: its folder's last name is "Content", which another game's Content folder must not match.
            Check(Game.IsStarterOf(@"E:\XboxGames\Halo- Campaign Evolved\Content\start_protected_game.exe", @"E:\XboxGames\Halo- Campaign Evolved\Content"));
            Check(!Game.IsStarterOf(@"E:\XboxGames\Other Game\Content\start_protected_game.exe", @"E:\XboxGames\Halo- Campaign Evolved\Content"));
            Check(Game.IsStarterOf(@"C:\Program Files\WindowsApps\Microsoft.198377053870B_1.117.4353.0_x64__8wekyb3d8bbwe\start_protected_game.exe", @"E:\XboxGames\Halo- Campaign Evolved\Content"));
            // The Xbox copy's own exe only: never Steam's, never another package's.
            const string store = @"N:\WindowsApps\Microsoft.198377053870B_1.117.4353.0_x64__8wekyb3d8bbwe";
            Check(Game.IsStoreGameOf(@"C:\Program Files\WindowsApps\Microsoft.198377053870B_1.117.4353.0_x64__8wekyb3d8bbwe\Meteorite\Binaries\WinGDK\HaloCampaignEvolved.exe", store));
            Check(!Game.IsStoreGameOf(@"D:\Steam\steamapps\common\Halo Campaign Evolved\Meteorite\Binaries\Win64\HaloCampaignEvolved.exe", store));
            Check(!Game.IsStoreGameOf(@"C:\Program Files\WindowsApps\Some.OtherGame_1.0_x64__abc\Meteorite\Binaries\WinGDK\HaloCampaignEvolved.exe", store));
            // The package folder a junction to XboxGames\<game>\Content: the running game reports the junction's target.
            {
                var junctionRoot = Path.Combine(Path.GetTempPath(), "hcevr-junction-" + Guid.NewGuid().ToString("N"));
                var content = Path.Combine(junctionRoot, "XboxGames", "Halo- Campaign Evolved", "Content");
                var package = Path.Combine(junctionRoot, "WindowsApps", "Some.Package_1.0_x64__abc");
                Directory.CreateDirectory(content);
                Directory.CreateDirectory(Path.GetDirectoryName(package)!);
                using (var mklink = System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo("cmd.exe", $"/c mklink /J \"{package}\" \"{content}\"") { CreateNoWindow = true, UseShellExecute = false })) {
                    mklink!.WaitForExit();
                }

                try {
                    Check(Directory.Exists(package));
                    Check(Game.IsStoreGameOf(content + @"\Meteorite\Binaries\WinGDK\HaloCampaignEvolved.exe", package));
                    Check(!Game.IsStoreGameOf(Path.Combine(junctionRoot, "XboxGames", "Other Game", "Content") + @"\Meteorite\Binaries\WinGDK\HaloCampaignEvolved.exe", package));
                } finally {
                    Directory.Delete(package);
                    Directory.Delete(junctionRoot, true);
                }
            }
            // -noeac in a command line, as its own argument only.
            Check(Game.AsksNoAntiCheat("\"C:\\x\\HaloCampaignEvolved.exe\" -noeac") && Game.AsksNoAntiCheat("x.exe -NoEAC -log") && !Game.AsksNoAntiCheat("x.exe -noeacx") && !Game.AsksNoAntiCheat("x.exe"));
            Check(Game.CommandLine(Environment.ProcessId) is { } own && own.Contains("LauncherTests", StringComparison.OrdinalIgnoreCase) && Game.CommandLine(int.MaxValue - 1) == null);
        }

        // Closing step 1's game without a handle to it: the process list decides, and a refused end is watched past.
        static void Closes() {
            var quick = TimeSpan.FromMilliseconds(60);
            var poll = TimeSpan.FromMilliseconds(5);
            bool Close(Func<bool> ask, Func<bool> gone, Func<bool> end) =>
                Game.CloseWith(ask, gone, end, quick, quick, poll, CancellationToken.None).GetAwaiter().GetResult();

            // It closes when asked: never ended.
            bool closed = false, ended = false;
            Check(Close(() => closed = true, () => closed, () => ended = true) && !ended);

            // It ignores the close request, and ending it works.
            closed = ended = false;
            Check(Close(() => false, () => ended, () => ended = true) && ended);

            // It ignores the close request and ending it is refused: it stays, and Close says so.
            int ends = 0;
            Check(!Close(() => false, () => false, () => { ends++; return false; }) && ends == 1);

            // Ending it is refused, but it goes a moment later anyway (the player closed it): that counts.
            var refusedAt = System.Diagnostics.Stopwatch.StartNew();
            bool refused = false;
            Check(Close(() => false, () => refused && refusedAt.ElapsedMilliseconds > 20, () => { refused = true; refusedAt.Restart(); return false; }));

            // Cancel stops the wait.
            using var cancel = new CancellationTokenSource();
            cancel.Cancel();
            bool stopped = false;

            try {
                Game.CloseWith(() => false, () => false, () => false, TimeSpan.FromSeconds(5), TimeSpan.FromSeconds(5), poll, cancel.Token).GetAwaiter().GetResult();
            } catch (OperationCanceledException) {
                stopped = true;
            }

            Check(stopped);

            // The real thing, on a throwaway process with no window: the close request does nothing, ending it works.
            Check(Game.InProcessList(Environment.ProcessId) && !Game.InProcessList(int.MaxValue - 1));
            using var ping = System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo("ping", "-n 60 127.0.0.1") { CreateNoWindow = true, UseShellExecute = false, RedirectStandardOutput = true })!;
            Check(Game.Close(ping.Id, TimeSpan.FromMilliseconds(300)).GetAwaiter().GetResult() && !Game.InProcessList(ping.Id));
            Check(Game.WaitGone(ping.Id, TimeSpan.FromSeconds(1), CancellationToken.None).GetAwaiter().GetResult());
        }

        static void Keepers() {
            var second = TimeSpan.FromSeconds(1);
            var poll = TimeSpan.FromMilliseconds(5);
            int polls = 0;
            bool Never(TimeSpan wait) { Thread.Sleep(wait); ++polls; return false; }

            // Told to end, at once or later; its launcher gone; its time up. Whichever comes first.
            Check(Keeper.Wait(_ => true, () => true, second, poll) == Keeper.End.Told);
            Check(Keeper.Wait(wait => { Never(wait); return polls >= 3; }, () => true, second, poll) == Keeper.End.Told && polls == 3);
            Check(Keeper.Wait(Never, () => polls < 6, second, poll) == Keeper.End.LauncherGone && polls == 6);
            var clock = System.Diagnostics.Stopwatch.StartNew();
            Check(Keeper.Wait(Never, () => true, TimeSpan.FromMilliseconds(80), poll) == Keeper.End.TimeUp && clock.ElapsedMilliseconds is >= 80 and < 1000);
            Check(Keeper.Limit <= TimeSpan.FromMinutes(5) && StoreStart.PastItsStart >= TimeSpan.FromSeconds(30));

            // Only its own argument makes the launcher a keeper, and one with nothing to wait for ends at once.
            var token = new string('a', 32);
            Check(Keeper.Asked(new[] { "--keep-package", token, "1" }) && !Keeper.Asked(new[] { "--check" }) && !Keeper.Asked(Array.Empty<string>()));
            clock.Restart();

            foreach (var args in new[] { new[] { "--keep-package" }, new[] { "--keep-package", "x", "1" }, new[] { "--keep-package", token, "x" }, new[] { "--keep-package", token, Environment.ProcessId.ToString() } }) {
                Keeper.Run(args);
            }

            Check(clock.ElapsedMilliseconds < 900);

            // It goes into the package by the same route as the game.
            var script = StoreStart.PackageScript(Game.StoreFamily, "App", @"D:\Bob's\HaloCEVRLauncher.exe", "--keep-package " + token + " 12");
            Check(script.Contains(@"-Command 'D:\Bob''s\HaloCEVRLauncher.exe'") && script.Contains($"-Args '--keep-package {token} 12'"));
            Check(Game.PackageFamily(Environment.ProcessId) == null && Game.PackageFamily(int.MaxValue - 1) == null);
        }

        static void StoreSessions() {
            // One start only with a fresh licence and the starter of a normal start still there.
            var now = new DateTime(2026, 12, 20, 21, 0, 0, DateTimeKind.Utc);
            Check(StoreStart.OneStartIsEnough(now.AddSeconds(-30), now, true) && !StoreStart.OneStartIsEnough(now.AddSeconds(-30), now, false));
            Check(!StoreStart.OneStartIsEnough(now.AddSeconds(-60), now, true) && !StoreStart.OneStartIsEnough(null, now, true));

            const string copy = @"E:\XboxGames\Halo- Campaign Evolved\Content", package = @"C:\Program Files\WindowsApps\Microsoft.198377053870B_1.117.4353.0_x64__8wekyb3d8bbwe";
            const string exe = @"\Meteorite\Binaries\WinGDK\HaloCampaignEvolved.exe", starter = @"\start_protected_game.exe", reporter = @"\Engine\Binaries\Win64\CrashReportClient.exe";
            const string steam = @"D:\Steam\steamapps\common\Halo Campaign Evolved", other = @"E:\XboxGames\Other Game\Content";

            // Files stay out while this copy's game or starter runs, whoever started it; another game's does not matter.
            Check(Game.HoldsModsBack(copy + exe, copy) && Game.HoldsModsBack(package + exe, copy) && Game.HoldsModsBack(copy + starter, copy) && Game.HoldsModsBack(package + starter, copy));
            Check(!Game.HoldsModsBack(steam + @"\Meteorite\Binaries\Win64\HaloCampaignEvolved.exe", copy) && !Game.HoldsModsBack(steam + starter, copy) && !Game.HoldsModsBack(other + starter, copy));
            Check(Game.HoldsModsBack(null, copy)); // cannot tell: may be ours

            // What may be closed: this copy's, from this start or later, and never one started without the anti-cheat.
            var since = new DateTime(2026, 12, 25, 1, 0, 0);
            Check(Game.IsOfNormalStart(copy + starter, "start_protected_game.exe", since.AddSeconds(4), since, copy) && Game.IsOfNormalStart(package + exe, null, since, since, copy));
            Check(!Game.IsOfNormalStart(copy + starter, "", since.AddSeconds(-1), since, copy) && !Game.IsOfNormalStart(copy + starter, "", null, since, copy));
            Check(!Game.IsOfNormalStart(copy + exe, "HaloCampaignEvolved.exe -noeac", since.AddSeconds(4), since, copy));
            Check(!Game.IsOfNormalStart(null, null, since.AddSeconds(4), since, copy) && !Game.IsOfNormalStart(other + starter, "", since.AddSeconds(4), since, copy) &&
                  !Game.IsOfNormalStart(steam + starter, "", since.AddSeconds(4), since, copy));

            // The crash reporter of this package only: Steam's copy and every other Unreal game have one too.
            Check(Game.IsCrashReporterOf(copy + reporter, copy) && Game.IsCrashReporterOf(package + reporter, copy));
            Check(!Game.IsCrashReporterOf(steam + reporter, copy) && !Game.IsCrashReporterOf(other + reporter, copy) && !Game.IsCrashReporterOf(copy + exe, copy));
        }

        // A made-up Xbox app copy: the game's own files, and with `mods` MJOLNIR's as it installs them.
        static string StoreCopy(string root, bool mods, int paks = 40) {
            var content = Path.Combine(root, "XboxGames", "Halo- Campaign Evolved", "Content");
            var bin = Path.Combine(content, "Meteorite", "Binaries", "WinGDK");
            Put(Path.Combine(bin, "HaloCampaignEvolved.exe"), "game");
            Put(Path.Combine(bin, "D3D12", "D3D12Core.dll"), "game");
            Put(Path.Combine(content, "Meteorite", "Content", "Paks", "pakchunk0-WinGDK.pak"), "game");

            if (mods) {
                Put(Path.Combine(bin, "dwmapi.dll"), "proxy");
                Put(Path.Combine(bin, "ue4ss", "UE4SS.dll"), "ue4ss");
                Put(Path.Combine(bin, "ue4ss", "Mods", "Mjolnir", "main.lua"), "lua");

                for (int i = 0; i < paks; ++i) {
                    Put(Path.Combine(content, "Meteorite", "Content", "Paks", $"pakchunk{10000 + i}-MJOLNIRHUB-runtime-{i}_P.pak"), "pak " + i);
                }
            }

            return content;
        }

        // Every file under a folder with its text, to compare a copy before and after.
        static string Snapshot(string folder) => string.Join("\n", Directory.EnumerateFiles(folder, "*", SearchOption.AllDirectories)
            .Select(f => Path.GetRelativePath(folder, f) + "=" + File.ReadAllText(f)).OrderBy(line => line, StringComparer.Ordinal));

        static string[] AsideFolders(string content) => Directory.GetDirectories(Path.GetFullPath(Path.Combine(content, "..", "..")), "HaloCEVR*");

        static void OtherModsAside(string root) {
            const string bin = @"Meteorite\Binaries\WinGDK\", paks = @"Meteorite\Content\Paks\";
            var said = new List<string>();
            bool running = false, up = false; // the game or its starter; and whether it is of the start that was asked for
            bool asks = false; // an Xbox message

            // Puts them back at a time when no start can still be coming.
            static bool Back(ModsAside aside) => aside.PutBack(DateTime.UtcNow.AddMinutes(5)) == ModsAside.Back.Done;

            (string Content, string Data, ModsAside Aside) Make(string name, bool mods = true) {
                var data = Path.Combine(root, name, "launcher");
                Directory.CreateDirectory(data);
                return (StoreCopy(Path.Combine(root, name), mods), data, new ModsAside(data, said.Add, _ => running, (_, _) => up, () => asks));
            }

            // Nothing to do: nothing is found, moved, written or said.
            var (content, data, aside) = Make("none", false);
            ModsAside Again() => new(data, said.Add, _ => running, (_, _) => up, () => asks); // the next launcher in the same folder
            var before = Snapshot(content);
            Check(ModsAside.Find(content).Count == 0 && aside.SetAside(content, DateTime.UtcNow) == 0 && !aside.Pending && aside.Where == null && Back(aside));
            Check(Snapshot(content) == before && AsideFolders(content).Length == 0 && Directory.GetFiles(data).Length == 0 && said.Count == 0);
            Check(ModsAside.Find(Path.Combine(root, "no such copy")).Count == 0);

            // Detection: the loader, the ue4ss folder and MJOLNIR's paks, and none of the game's own files.
            (content, data, aside) = Make("whole");
            var found = ModsAside.Find(content);
            Check(found.Count == 42 && found[0] == bin + "dwmapi.dll" && found[1] == bin + "ue4ss" && found.Skip(2).All(f => f.StartsWith(paks) && f.Contains("MJOLNIR")));
            Check(ModsAside.NameOf(found) == "MJOLNIR" && ModsAside.NameOf(found.Take(2)) == ModsAside.OtherMod);

            // Out: the game as it was installed, and everything in one folder beside the game's own. Back: as before.
            before = Snapshot(content);
            Check(aside.SetAside(content, DateTime.UtcNow) == 42 && aside.Pending && ModsAside.Find(content).Count == 0);
            Check(Snapshot(content) == Snapshot(StoreCopy(Path.Combine(root, "plain"), false)) && AsideFolders(content).Length == 1);
            Check(aside.Where is { Name: "MJOLNIR" } where && (DateTime.Now - where.Since).TotalSeconds is >= 0 and < 60 && where.Content == content && where.Aside == AsideFolders(content)[0] && !SafePath.IsInside(where.Aside, Path.GetDirectoryName(content)!));
            Check(Back(aside) && Snapshot(content) == before && !aside.Pending && AsideFolders(content).Length == 0 && Directory.GetFiles(data).Length == 0);
            Check(Back(aside) && Snapshot(content) == before); // twice does nothing

            // The launcher ended while they were out: the next one reads the ledger and puts them back.
            aside.SetAside(content, DateTime.UtcNow);
            Check(Again() is { Pending: true } next && Back(next) && !next.Pending && Snapshot(content) == before);

            // Cut short halfway through moving them out: only some are out.
            aside.SetAside(content, DateTime.UtcNow);
            var half = aside.Where!.Value.Aside;
            Directory.Move(Path.Combine(half, bin, "ue4ss"), Path.Combine(content, bin, "ue4ss"));
            File.Move(Path.Combine(half, found[5]), Path.Combine(content, found[5]));
            Check(Back(Again()) && Snapshot(content) == before && !aside.Pending && AsideFolders(content).Length == 0);

            // Setting aside again with the first ones still out: what is new joins them, and nothing is lost.
            aside.SetAside(content, DateTime.UtcNow);
            Put(Path.Combine(content, paks, "pakchunk1-MJOLNIR-new.pak"), "new");
            Check(aside.SetAside(content, DateTime.UtcNow) == 43 && AsideFolders(content).Length == 1 && Back(aside) && Snapshot(content).Contains("MJOLNIR-new.pak=new"));

            // The other mod's launcher installed some again meanwhile: those stay, ours stay aside, and the log says where.
            (content, data, aside) = Make("again");
            aside.SetAside(content, DateTime.UtcNow);
            Put(Path.Combine(content, bin, "dwmapi.dll"), "newer proxy");
            Put(Path.Combine(content, bin, "ue4ss", "UE4SS.dll"), "newer ue4ss");
            Put(Path.Combine(content, found[2]), "newer pak");
            said.Clear();
            Check(Back(aside) && !aside.Pending && AsideFolders(content).Length == 1);
            var kept = AsideFolders(content)[0];
            Check(File.ReadAllText(Path.Combine(content, bin, "dwmapi.dll")) == "newer proxy" && File.ReadAllText(Path.Combine(content, bin, "ue4ss", "UE4SS.dll")) == "newer ue4ss" &&
                  File.ReadAllText(Path.Combine(content, found[2])) == "newer pak" && File.Exists(Path.Combine(content, found[3])));
            Check(File.ReadAllText(Path.Combine(kept, bin, "dwmapi.dll")) == "proxy" && File.ReadAllText(Path.Combine(kept, bin, "ue4ss", "UE4SS.dll")) == "ue4ss" &&
                  Directory.GetFiles(kept, "*", SearchOption.AllDirectories).Length == 4);
            Check(said.Any(line => line.StartsWith("3 were in the game's folder again") && line.Contains(kept)), string.Join(" | ", said));
            Check(aside.TakeNote() is { } note && note.Contains("MJOLNIR") && note.Contains(kept) && aside.TakeNote() == null); // the player is told where, once
            before = Snapshot(content);
            Check(Back(aside) && Snapshot(content) == before);

            // A ue4ss folder with no UE4SS.dll in it is not an install: it makes way for the real one, and is kept.
            (content, data, aside) = Make("leftover");
            before = Snapshot(content);
            aside.SetAside(content, DateTime.UtcNow);
            Put(Path.Combine(content, bin, "ue4ss", "UE4SS.log"), "a line");
            Check(Back(aside) && !aside.Pending && Snapshot(content) == before && aside.TakeNote() == null);
            Check(AsideFolders(content).Length == 1 && Snapshot(AsideFolders(content)[0]) == "UE4SS.log=a line", string.Join(" | ", AsideFolders(content)));

            // While the real one is still held, neither is lost, and the loader stays out.
            aside.SetAside(content, DateTime.UtcNow);
            Put(Path.Combine(content, bin, "ue4ss", "UE4SS.log"), "another line");

            using (new FileStream(Path.Combine(aside.Where!.Value.Aside, bin, "ue4ss", "UE4SS.dll"), FileMode.Open, FileAccess.Read, FileShare.Read)) {
                Check(!Back(aside) && aside.Pending && !File.Exists(Path.Combine(content, bin, "dwmapi.dll")));
            }

            Check(Back(aside) && Snapshot(content) == before && AsideFolders(content).Length == 2 && AsideFolders(content).Any(f => Snapshot(f) == "UE4SS.log=another line"));

            // A name the ledger would not be believed with: refused before anything moves.
            (content, data, aside) = Make("long");
            Put(Path.Combine(content, paks, "pakchunk1-MJOLNIR-" + new string('x', 180) + ".pak"), "long");
            before = Snapshot(content);
            var refused = Fails(() => { aside.SetAside(content, DateTime.UtcNow); });
            Check(refused != null && refused.Contains("nothing was moved") && refused.Contains("pakchunk1-MJOLNIR-xxx"), refused ?? "");
            Check(Snapshot(content) == before && !aside.Pending && AsideFolders(content).Length == 0 && Directory.GetFiles(data).Length == 0);

            // One file will not move out: those that did are put back, and the player is told in plain words.
            (content, data, aside) = Make("part");
            before = Snapshot(content);

            using (new FileStream(Path.Combine(content, found[20]), FileMode.Open, FileAccess.Read, FileShare.Read)) {
                var why = Fails(() => { aside.SetAside(content, DateTime.UtcNow); });
                Check(why != null && why.Contains("could not move MJOLNIR out of the game's folder") && why.Contains("press Launch again") && !why.Contains("still out"), why ?? "");
                Check(ModsAside.Find(content).Count == 42 && !aside.Pending && AsideFolders(content).Length == 0);
            }

            Check(Snapshot(content) == before);

            // A file in use on the way back: the ledger stays, and the next try finishes.
            aside.SetAside(content, DateTime.UtcNow);
            Check(aside.StillAside().Contains(AsideFolders(content)[0]));

            using (new FileStream(Path.Combine(aside.Where!.Value.Aside, found[20]), FileMode.Open, FileAccess.Read, FileShare.Read)) {
                // The loader waits with it: UE4SS never comes up without the rest.
                Check(!Back(aside) && aside.Pending && ModsAside.Find(content).Count == 40 && !File.Exists(Path.Combine(content, bin, "dwmapi.dll")));
            }

            Check(Back(aside) && !aside.Pending && Snapshot(content) == before && AsideFolders(content).Length == 0);

            // No ledger, no move.
            var noData = new ModsAside(Path.Combine(root, "part", "no such folder"), said.Add, _ => running, (_, _) => up, () => asks);
            Check(Fails(() => { noData.SetAside(content, DateTime.UtcNow); }) != null && Snapshot(content) == before && AsideFolders(content).Length == 0);

            // The game was uninstalled meanwhile: the files stay where they are, and nothing is pending any more.
            aside.SetAside(content, DateTime.UtcNow);
            Directory.Move(content, content + "-gone");
            Check(Back(aside) && !aside.Pending && Directory.GetFiles(AsideFolders(content)[0], "*", SearchOption.AllDirectories).Length == 43);
            Check(aside.TakeNote()?.Contains(AsideFolders(content)[0]) == true);

            // A ledger that is damaged, or names anything but these files, moves nothing.
            (content, data, aside) = Make("damaged");
            before = Snapshot(content);
            var ledger = Path.Combine(data, "HaloCEVRLauncher.set-aside.json");
            var elsewhere = Path.Combine(root, "damaged", "elsewhere");
            Put(Path.Combine(elsewhere, "evil.dll"), "evil");

            foreach (var text in new[] { "{", "null", "{\"Content\":null}", System.Text.Json.JsonSerializer.Serialize(new { Content = content, Aside = elsewhere, Items = new[] { "evil.dll" } }),
                                         System.Text.Json.JsonSerializer.Serialize(new { Content = content, Aside = elsewhere, Items = new[] { paks + @"..\MJOLNIR.pak" } }) }) {
                File.WriteAllText(ledger, text);
                Check(Back(aside) && !aside.Pending && Snapshot(content) == before && File.Exists(Path.Combine(elsewhere, "evil.dll")), text);
            }

            // A ledger without the times, as an earlier launcher wrote it: its own age counts.
            (content, data, aside) = Make("old ledger");
            before = Snapshot(content);
            aside.SetAside(content, DateTime.UtcNow);
            ledger = Path.Combine(data, "HaloCEVRLauncher.set-aside.json");
            var old = System.Text.Json.Nodes.JsonNode.Parse(File.ReadAllText(ledger))!.AsObject();
            Check(old.Remove("Out") && old.Remove("Start"));
            File.WriteAllText(ledger, old.ToJsonString());
            Check(Again().PutBack(DateTime.UtcNow) == ModsAside.Back.StartComing);
            File.SetLastWriteTimeUtc(ledger, DateTime.UtcNow.AddMinutes(-5));
            Check(Again().PutBack(DateTime.UtcNow) == ModsAside.Back.Done && Snapshot(content) == before);

            // The launcher's own folder is gone, and with it its ledger: one unzipped somewhere else finds the copy in the
            // set-aside folder, and with it the start that may still come up.
            (content, data, aside) = Make("elsewhere");
            before = Snapshot(content);
            const string ledgerName = "HaloCEVRLauncher.set-aside.json";

            ModsAside Elsewhere(string name) {
                Directory.CreateDirectory(Path.Combine(root, "elsewhere", name));
                var made = new ModsAside(Path.Combine(root, "elsewhere", name), said.Add, _ => running, (_, _) => up, () => asks);
                made.LookFor(new[] { content });
                return made;
            }

            aside.SetAside(content, DateTime.UtcNow);
            var folder = aside.Where!.Value.Aside;
            Check(File.ReadAllText(Path.Combine(folder, ledgerName)) == File.ReadAllText(Path.Combine(data, ledgerName)));
            Directory.Delete(data, true);
            var other = Elsewhere("b");
            Check(other.Pending && other.Where!.Value.Aside == folder && other.PutBack(DateTime.UtcNow) == ModsAside.Back.StartComing && ModsAside.Find(content).Count == 0);
            Check(Back(other) && !other.Pending && Snapshot(content) == before && AsideFolders(content).Length == 0);

            // A damaged ledger beside the launcher: the copy is used instead.
            other.SetAside(content, DateTime.UtcNow);
            File.WriteAllText(Path.Combine(root, "elsewhere", "b", ledgerName), "{");
            Check(Back(Elsewhere("b")) && Snapshot(content) == before && AsideFolders(content).Length == 0);

            // More than one folder left behind: all of them go back.
            other = Elsewhere("c");
            other.SetAside(content, DateTime.UtcNow);
            Put(Path.Combine(content, paks, "pakchunk4-MJOLNIR.pak"), "four");
            new ModsAside(Path.Combine(root, "elsewhere", "b"), said.Add, _ => running, (_, _) => up, () => asks).SetAside(content, DateTime.UtcNow);
            Check(AsideFolders(content).Length == 2);
            File.Delete(Path.Combine(root, "elsewhere", "b", ledgerName));
            File.Delete(Path.Combine(root, "elsewhere", "c", ledgerName));
            Check(Back(Elsewhere("d")) && ModsAside.Find(content).Count == 43 && AsideFolders(content).Length == 0);
            File.Delete(Path.Combine(content, paks, "pakchunk4-MJOLNIR.pak"));

            // It is believed only about its own folder, this copy and these files.
            other.SetAside(content, DateTime.UtcNow);
            folder = other.Where!.Value.Aside;
            File.Delete(Path.Combine(root, "elsewhere", "c", ledgerName));
            var whole = File.ReadAllText(Path.Combine(folder, ledgerName));

            void Rewrite(string name, System.Text.Json.Nodes.JsonNode? value) {
                var node = System.Text.Json.Nodes.JsonNode.Parse(whole)!;
                node[name] = value;
                File.WriteAllText(Path.Combine(folder, ledgerName), node.ToJsonString());
            }

            Put(Path.Combine(root, "elsewhere", "evil", "evil.dll"), "evil");

            foreach (var (name, value) in new (string, System.Text.Json.Nodes.JsonNode?)[] {
                         ("Aside", Path.Combine(root, "elsewhere", "evil")), ("Content", Path.Combine(root, "elsewhere", "evil")), ("Items", new System.Text.Json.Nodes.JsonArray("evil.dll")), ("Items", null) }) {
                Rewrite(name, value);
                Check(Elsewhere("e") is { Pending: false } none && Back(none) && ModsAside.Find(content).Count == 0 && File.Exists(Path.Combine(folder, ledgerName)), name);
            }

            // Never a folder that another launcher, still running, has files in. Once that one is gone, it is taken over.
            using (var ping = System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo("ping", "-n 60 127.0.0.1") { CreateNoWindow = true, UseShellExecute = false, RedirectStandardOutput = true })!) {
                var began = ping.StartTime.ToUniversalTime();
                Check(Game.IsSameProcess(ping.Id, began) && !Game.IsSameProcess(ping.Id, began.AddMinutes(-1)) && !Game.IsSameProcess(int.MaxValue - 1, began));
                var node = System.Text.Json.Nodes.JsonNode.Parse(whole)!;
                (node["Launcher"], node["LauncherStarted"]) = (ping.Id, began);
                File.WriteAllText(Path.Combine(folder, ledgerName), node.ToJsonString());
                Check(Elsewhere("f") is { Pending: false } busy && Back(busy) && Fails(() => { busy.SetAside(content, DateTime.UtcNow); }) == ModsAside.OtherLauncher && ModsAside.Find(content).Count == 0);
                File.WriteAllText(Path.Combine(root, "elsewhere", "f", ledgerName), node.ToJsonString()); // the same launcher folder, opened by another Windows user
                Check(Elsewhere("f").PutBack(DateTime.UtcNow.AddMinutes(5)) == ModsAside.Back.InUse && ModsAside.Find(content).Count == 0);
                ping.Kill();
                ping.WaitForExit();
            }

            Check(Back(Elsewhere("f")) && Snapshot(content) == before && AsideFolders(content).Length == 0, string.Join(" | ", said.TakeLast(5)));

            // From here on, when they may go back. T is when Windows was asked for the anti-cheat's start.
            (content, data, aside) = Make("rule");
            before = Snapshot(content);
            var clean = Snapshot(StoreCopy(Path.Combine(root, "plain"), false));
            var t = DateTime.UtcNow;
            DateTime At(double seconds) => t.AddSeconds(seconds);
            ModsAside.Back Try(double seconds) => aside.PutBack(At(seconds));

            // Nothing runs, and that proves nothing: the start may still come. 4 minutes after T it does not.
            aside.SetAside(content, At(-2));
            Check(Try(-1) == ModsAside.Back.StartComing); // from the moment they are out
            aside.Start = NormalStart.At(t);
            Check(Try(1) == ModsAside.Back.StartComing && Try(239) == ModsAside.Back.StartComing && Snapshot(content) == clean);
            aside = Again(); // the launcher was closed, or went down: the next one keeps to it
            Check(aside.StartMayCome(At(200)) && Try(200) == ModsAside.Back.StartComing && Snapshot(content) == clean);
            Check(Try(241) == ModsAside.Back.Done && Snapshot(content) == before);

            // Its game comes up, and is closed: they go back at once, also when another launcher sees it go.
            foreach (var another in new[] { false, true }) {
                aside.SetAside(content, t);
                aside.Start = NormalStart.At(t);
                running = up = true;
                Check(Try(30) == ModsAside.Back.GameUp && Snapshot(content) == clean);
                running = up = false;
                aside = another ? Again() : aside;
                Check(Try(40) == ModsAside.Back.Done && Snapshot(content) == before && aside.Start == null);
            }

            // A game that is not of that start (an earlier one's, or the player's) says nothing about it.
            aside.SetAside(content, t);
            aside.Start = NormalStart.At(t);
            running = true;
            Check(Try(30) == ModsAside.Back.GameUp);
            running = false;
            Check(Try(40) == ModsAside.Back.StartComing);

            // Launch again meanwhile: they stay out, one folder holds them all, and the time counts from the newer start.
            Put(Path.Combine(content, paks, "pakchunk2-MJOLNIR-new.pak"), "new");
            var since = aside.Where!.Value.Since;
            Check(aside.SetAside(content, At(100)) == 43 && Snapshot(content) == clean && AsideFolders(content).Length == 1 && aside.Where!.Value.Since == since);
            aside.Start = NormalStart.At(At(101));
            aside.Look(t, true); // the older start: no longer the one that counts
            aside.Look(t, false);
            Check(Try(300) == ModsAside.Back.StartComing);

            // An Xbox message waits for the player: the start can come as late as the answer does, and the next launcher
            // hears of it too.
            aside.Start = NormalStart.At(t);
            asks = true;
            Check(Enumerable.Range(1, 5).All(i => Try(i * 200) == ModsAside.Back.StartComing));
            asks = false;
            Check(Again().PutBack(At(1239)) == ModsAside.Back.StartComing && Snapshot(content) == clean);

            // That start was not made after all: the one before it counts again, until its own time is up.
            aside.Start = NormalStart.At(t);
            Check(Try(200) == ModsAside.Back.StartComing);

            // MJOLNIR's own files installed again meanwhile: no start with them there, and nothing is touched.
            Put(Path.Combine(content, found[3]), "newer");
            var both = Snapshot(content);
            Check(Fails(() => { aside.SetAside(content, At(210)); })?.Contains("installed again") == true && Snapshot(content) == both && aside.Where!.Value.Since == since);
            File.Delete(Path.Combine(content, found[3]));

            // A leftover ue4ss folder makes way.
            Put(Path.Combine(content, bin, "ue4ss", "UE4SS.log"), "a line");
            Check(aside.SetAside(content, At(220)) == 43 && Snapshot(content) == clean && AsideFolders(content).Length == 2);

            // One that will not move out while an earlier start may still come: the rest stay out too.
            Put(Path.Combine(content, paks, "pakchunk3-MJOLNIR-new.pak"), "new");

            using (new FileStream(Path.Combine(content, paks, "pakchunk3-MJOLNIR-new.pak"), FileMode.Open, FileAccess.Read, FileShare.Read)) {
                Check(Fails(() => { aside.SetAside(content, At(230)); })?.Contains(aside.Where!.Value.Aside) == true && ModsAside.Find(content).Count == 1);
            }

            // Windows refused the start, or it is over: nothing left to wait for.
            aside.Start = null;
            Check(Try(231) == ModsAside.Back.Done && ModsAside.Find(content).Count == 44 && !aside.Pending);

            // Windows' package folder: a junction to a junction to the game's folder.
            before = Snapshot(content);
            var links = new[] { Path.Combine(root, "link2"), Path.Combine(root, "link1") };

            foreach (var (link, target) in new[] { (links[0], content), (links[1], links[0]) }) {
                using var mklink = System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo("cmd.exe", $"/c mklink /J \"{link}\" \"{target}\"") { CreateNoWindow = true, UseShellExecute = false, RedirectStandardOutput = true })!;
                mklink.WaitForExit();
            }

            Check(ModsAside.RealContent(links[1]) == content && ModsAside.RealContent(content) == content, ModsAside.RealContent(links[1]));

            foreach (var link in links) {
                Directory.Delete(link); // the junction only
            }

            Check(Snapshot(content) == before);
        }

        static void LeftoverStarters() {
            var t = new DateTime(2026, 12, 25, 1, 0, 0, DateTimeKind.Utc);

            // Its game has come and gone: left behind after 10 seconds, and not while a game is up.
            var left = new LeftoverStarter();
            Check(!left.Look(new[] { 7 }, false, t) && !left.Look(new[] { 7 }, true, t.AddSeconds(3)) && !left.Look(new[] { 7 }, true, t.AddMinutes(9)));
            Check(!left.Look(new[] { 7 }, false, t.AddMinutes(9).AddSeconds(9)) && left.Look(new[] { 7 }, false, t.AddMinutes(9).AddSeconds(10)));

            // No game seen: it may still bring one up, for as long as a start may take.
            left = new LeftoverStarter();
            Check(!left.Look(new[] { 7 }, false, t) && !left.Look(new[] { 7 }, false, t.AddSeconds(239)) && left.Look(new[] { 7 }, false, t.AddMinutes(4)));

            // The first look at it is as its game closes: the same, but not for a starter that came after it.
            left = new LeftoverStarter();
            Check(!left.Look(new[] { 7 }, true, t) && !left.Look(new[] { 7 }, false, t.AddSeconds(9)) && left.Look(new[] { 7 }, false, t.AddSeconds(10)));
            Check(!left.Look(new[] { 7 }, true, t.AddSeconds(14)) && !left.Look(new[] { 8 }, false, t.AddSeconds(15)) && !left.Look(new[] { 8 }, false, t.AddSeconds(200)));

            // Another starter is a new start, whatever the last one did; none at all is nothing to close.
            left = new LeftoverStarter();
            Check(!left.Look(new[] { 7 }, true, t) && !left.Look(new[] { 8 }, false, t.AddSeconds(1)) && !left.Look(new[] { 8 }, false, t.AddSeconds(60)));
            Check(!left.Look(Array.Empty<int>(), false, t.AddMinutes(2)) && !left.Look(Array.Empty<int>(), false, t.AddMinutes(20)));

            // The clock was set back: counted again from there.
            Check(!left.Look(new[] { 9 }, false, t) && !left.Look(new[] { 9 }, false, t.AddHours(-1)) && !left.Look(new[] { 9 }, false, t.AddHours(-1).AddSeconds(30)));
        }

        static void NormalStarts() {
            var t = new DateTime(2026, 12, 25, 1, 0, 0, DateTimeKind.Utc);
            var start = NormalStart.At(t);
            Check(start.MayStillCome(t) && start.MayStillCome(t.AddSeconds(239)) && !start.MayStillCome(t.AddMinutes(4)));
            Check(!start.MayStillCome(t.AddHours(-1))); // the clock was set back

            // Nothing up says nothing until something of it has been.
            Check(start.Look(false) == start && start.Look(true) is { Seen: true } seen && seen.Look(true) == seen && seen.Look(false) == null);

            // An Xbox message holds it up: the time starts again with each look, for 20 minutes at most, not once it is up,
            // and not for one that is no longer expected.
            var held = start.WaitsForAnswer(t.AddMinutes(3)).WaitsForAnswer(t.AddMinutes(6));
            Check(held.Asked == t && held.MayStillCome(t.AddMinutes(9)) && !held.MayStillCome(t.AddMinutes(10)) && held.WaitsForAnswer(t.AddMinutes(11)) == held);
            Check(start.Look(true)!.WaitsForAnswer(t.AddMinutes(3)) == start.Look(true));

            for (int minute = 0; minute < 60; ++minute) {
                held = held.WaitsForAnswer(t.AddMinutes(6 + minute));
            }

            Check(held.From == t.AddMinutes(19) && !held.MayStillCome(t.AddMinutes(23)));

            // The licence: 4 minutes without a message.
            static TimeSpan Seconds(double s) => TimeSpan.FromSeconds(s);

            // When the wait is over, with a message up from one second to another.
            static int OverAt(int from, int to) {
                var clock = new LicenceClock();
                int now = 0;

                while (!clock.Over(Seconds(now), now >= from && now < to)) {
                    ++now;
                }

                return now;
            }

            Check(OverAt(0, 0) == 240);
            Check(OverAt(10, 600) == 599 + 240 && OverAt(235, 500) == 499 + 240); // answered late: the whole wait again
            Check(OverAt(10, 9999) == 9 + 20 * 60); // never answered
            var shown = new LicenceClock();
            shown.Over(Seconds(100), true);
            Check(shown.Waited(Seconds(130)) == Seconds(30)); // what the status line counts

            // Which late game is a stopped launch's: any after Cancel; after a failure only the kind still expected.
            const string first = "HaloCampaignEvolved.exe", second = "HaloCampaignEvolved.exe -noeac";
            Check(Game.IsLateGame(first, true, false, true) && Game.IsLateGame(second, true, true, false) && Game.IsLateGame(null, true, false, true));
            Check(Game.IsLateGame(first, false, true, false) && Game.IsLateGame(null, false, true, false) && !Game.IsLateGame(second, false, true, false));
            Check(Game.IsLateGame(second, false, false, true) && !Game.IsLateGame(first, false, false, true) && !Game.IsLateGame(null, false, false, true));
        }

        static void Clocks() {
            Check(Clock.Show(TimeSpan.Zero) == "0:00" && Clock.Show(TimeSpan.FromSeconds(83.9)) == "1:23" && Clock.Show(TimeSpan.FromSeconds(-3)) == "0:00");
            Check(Clock.Elapsed(TimeSpan.FromSeconds(83)) == " (1:23)" && Clock.Elapsed(TimeSpan.FromSeconds(83), TimeSpan.FromMinutes(4)) == " (1:23 of 4:00)");
            var forty = TimeSpan.FromSeconds(40);
            Check(Clock.SecondsLeft(forty, TimeSpan.Zero) == 40 && Clock.SecondsLeft(forty, TimeSpan.FromSeconds(0.4)) == 40 &&
                  Clock.SecondsLeft(forty, TimeSpan.FromSeconds(39.5)) == 1 && Clock.SecondsLeft(forty, forty) == 0 && Clock.SecondsLeft(forty, TimeSpan.FromSeconds(55)) == 0);
        }

        static void BigButton() {
            (string, MainAction) In(double seconds, string busy = "", bool restart = false) => MainButton.State(busy, restart, true, TimeSpan.FromSeconds(seconds), !restart && busy == "", true);
            Check(MainButton.State("", false, false, null, true, true) == ("Launch", MainAction.Launch));
            Check(MainButton.State("", false, false, null, true, false).Action == MainAction.None && MainButton.State("", false, false, null, false, true).Action == MainAction.None);
            Check(MainButton.State("", false, true, null, true, true) == ("Enter VR", MainAction.EnterVr));
            Check(MainButton.State("", true, false, null, false, true) == ("Close launcher", MainAction.CloseLauncher));
            Check(MainButton.State("Starting...", false, false, null, false, true) == ("Starting...", MainAction.None));
            Check(In(0).Item2 == MainAction.None && In(2.9).Item2 == MainAction.None && In(-5).Item2 == MainAction.None);
            Check(In(3) == ("Quit game", MainAction.QuitGame) && In(60, restart: true).Item2 == MainAction.QuitGame && In(60, "Closing...").Item2 == MainAction.None);
        }

        static void VrStart(string root) {
            var log = Path.Combine(root, "log.txt");
            var steam = Path.Combine(root, "vrserver.txt");
            var start = new DateTime(2026, 12, 3, 17, 15, 50);
            VrLog New(int pid = 50384) => new(log, start, pid, new[] { Path.Combine(root, "none.txt"), steam });
            string Line(string text, string time = "2026-12-03 17:16:05.223") => $"[{time}] [UnrealVR] [info] {text}\r\n";
            const string refused = "Could not create openxr instance: -2";
            var failed = Line("UnrealVR entry") + Line("[VR] Background OpenXR instance: not created after 5523 ms") + Line("[VR] Initializing OpenXR") + Line("[VR] " + refused);
            void Steam(string time, int pid, string why) => Put(steam, $"{time} [Info] - New Connect message\n{time} [Info] - Refusing connect from {pid}: HaloCampaignEvolved because {why}\n");

            Check(New().Read() == VrState.Starting); // no log yet
            Put(log, failed.Replace("2026-12-03 17:16", "2026-12-03 16:47"));
            Check(New().Read() == VrState.Starting); // an older session's

            var vr = New();
            Put(log, Line("UnrealVR entry") + Line("[VR] Background OpenXR instance: not created after 5523 ms"));
            Check(vr.Read() == VrState.Starting); // UEVR tries once more after that
            File.AppendAllText(log, Line("[VR] Initializing OpenXR") + Line("[VR] " + refused).TrimEnd());
            Check(vr.Read() == VrState.Starting); // half a line
            File.AppendAllText(log, "\r\n");
            Check(vr.Read() == VrState.Failed && vr.Reason == "[VR] " + refused);
            File.AppendAllText(log, Line("[VR] Initializing OpenXR"));
            Check(vr.Read() == VrState.Starting && vr.Reason == "");
            File.AppendAllText(log, Line("[VR] Creating OpenXR swapchain") + Line("[VR] Creating OpenXR swapchains for D3D12"));
            Check(vr.Read() == VrState.Started);
            File.AppendAllText(log, Line("[D3D12Component.cpp:30] [D3D12 VR] Could not set up, trying again next frame"));
            Check(vr.Read() == VrState.Started);

            Put(log, failed);
            Steam("Thu Dec  3 2026 17:16:05.746", 50384, "VRInitError_Driver_WirelessHmdNotConnected");
            vr = New();
            Check(vr.Read() == VrState.NoHeadset && vr.Reason.EndsWith("; SteamVR: VRInitError_Driver_WirelessHmdNotConnected"));
            Check(New(50385).Read() == VrState.Failed); // another program's refusal
            Steam("Thu Dec 03 2026 14:40:46.511", 50384, "VRInitError_Driver_WirelessHmdNotConnected");
            Check(New().Read() == VrState.Failed); // the same number, earlier
            Steam("Thu Dec 03 2026 17:16:05.746", 50384, "VRInitError_Init_VRServiceStartupFailed");
            Check(New().Read() == VrState.Failed);
            Put(log, Line("UnrealVR entry") + Line("[VR] Could not create openxr system: XR_ERROR_FORM_FACTOR_UNAVAILABLE"));
            Check(New().Read() == VrState.NoHeadset);

            using var held = new FileStream(log, FileMode.Open, FileAccess.Write, FileShare.Read); // as UEVR holds it
            Check(New().Read() == VrState.NoHeadset);
        }

        // The clean-up rules of the problem report, against made-up names. Strings hold one char per byte, as the report
        // reads files.
        static string Cleaned(Redactor red, string text) => Encoding.Latin1.GetString(red.Clean(Encoding.Latin1.GetBytes(text)));

        static void ReportCleanUp() {
            var red = new Redactor(@"C:\Users\Zorblax", "kzorb99", "ZORB-RIG-77", new[] { "2533274812345678x", "abc" }); // a sign-in name unlike the folder's

            // The user folder, in each spelling a log or settings file writes it, any case.
            Check(Cleaned(red, @"log at C:\Users\Zorblax\AppData\Roaming\x.txt") == @"log at %USERPROFILE%\AppData\Roaming\x.txt");
            Check(Cleaned(red, "path: c:/users/zorblax/Documents") == "path: %USERPROFILE%/Documents");
            Check(Cleaned(red, "{\"p\":\"C:\\\\Users\\\\Zorblax\\\\a\"}") == "{\"p\":\"%USERPROFILE%\\\\a\"}");
            // Another user folder's name, but not the shared ones or a sentence about the folder.
            Check(Cleaned(red, @"D:\Users\SomeoneElse\file") == @"D:\Users\%USER%\file");
            Check(Cleaned(red, @"C:\Users\Public\Desktop and C:\Users\Default\x") == @"C:\Users\Public\Desktop and C:\Users\Default\x");
            Check(Cleaned(red, @"look in C:\Users for it") == @"look in C:\Users for it");
            // The user name and the computer name as whole words only.
            Check(Cleaned(red, "signed in as Zorblax.") == "signed in as %USERNAME%.");
            Check(Cleaned(red, "user KZORB99 here") == "user %USERNAME% here");
            Check(Cleaned(red, "Zorblaxian stays") == "Zorblaxian stays");
            Check(Cleaned(red, "host=zorb-rig-77;") == "host=%COMPUTERNAME%;");
            // An everyday word is never treated as a name.
            Check(!Redactor.Distinctive("Admin") && !Redactor.Distinctive("Steam") && !Redactor.Distinctive("Bob") && Redactor.Distinctive("Zorblax"));
            var common = new Redactor(@"C:\Users\Admin", "Admin", "DESKTOP", Array.Empty<string>());
            Check(Cleaned(common, "Admin opened the DESKTOP") == "Admin opened the DESKTOP");
            // Steam and Xbox account numbers: the exact length and prefix, with no digit either side.
            Check(Cleaned(red, "steam 76561198012345678 ok") == "steam %STEAMID% ok");
            Check(Cleaned(red, "x765611980123456789") == "x765611980123456789"); // 18 digits
            Check(Cleaned(red, "xbox 2533274800000001, 2535411100000002") == "xbox %XBOXID%, %XBOXID%");
            Check(Cleaned(red, "92533274800000001") == "92533274800000001");
            // The game's per-account settings folders; a short or digit-free name is not one.
            Check(Cleaned(red, @"Config\2533274812345678x\GameUserSettings.ini abc") == @"Config\%ACCOUNT%\GameUserSettings.ini abc");
            // A name outside ASCII, in UTF-8 and in the code page.
            var cp = CodePagesEncodingProvider.Instance.GetEncoding(1252)!;
            var accented = new Redactor(@"C:\Users\Zoë Ångström", "Zoë Ångström", "PC-ÅNG", Array.Empty<string>(), cp);
            Check(Encoding.UTF8.GetString(accented.Clean(Encoding.UTF8.GetBytes(@"C:\Users\Zoë Ångström\x"))) == @"%USERPROFILE%\x");
            Check(cp.GetString(accented.Clean(cp.GetBytes("by Zoë Ångström on PC-ÅNG"))) == "by %USERNAME% on %COMPUTERNAME%");
            // Bytes that are not text come back as they were.
            var binary = Enumerable.Range(0, 256).Select(b => (byte)b).ToArray();
            Check(red.Clean(binary).SequenceEqual(binary));
        }

        static List<string> ZipNames(string zip) {
            using var archive = ZipFile.OpenRead(zip);
            return archive.Entries.Select(e => e.FullName).ToList();
        }

        static string ZipText(string zip, string name) {
            using var archive = ZipFile.OpenRead(zip);
            using var reader = new StreamReader(archive.GetEntry(name)!.Open());
            return reader.ReadToEnd();
        }

        static void Reports(string root) {
            var red = new Redactor(@"C:\Users\Zorblax", "Zorblax", "ZORB-RIG-77", Array.Empty<string>());
            var profile = Path.Combine(root, "profile");
            var launcher = Path.Combine(root, "launcher");
            var account = Path.Combine(root, "Meteorite", "2533274812345678");

            Put(Path.Combine(profile, "log.txt"), @"[info] loaded from C:\Users\Zorblax\AppData\Roaming\UnrealVRMod" + "\n");
            Put(Path.Combine(profile, "log.prev.txt"), "older session\n");
            Put(Path.Combine(profile, "apilayer", "halo_vr_layer.log"), "layer\n");
            Put(Path.Combine(profile, "config.txt"), "VR_RenderingMethod=3\nVR_WorldScale=1.312\n");
            Put(Path.Combine(profile, "halo_vr.cfg"), "calibration\n");
            Put(Path.Combine(profile, "halo_vr_user.cfg"), "turnspeed=2\n");
            Put(Path.Combine(profile, "halo_vr_install.txt"), "release_tag=v0.95.0\n");
            Put(Path.Combine(profile, "halo_vr_user_reference.txt"), "the catalog\n");           // shipped, the same for everyone
            Put(Path.Combine(profile, "halo_vr_vehicle_mesh_reference.txt"), "the catalog\n");
            Put(Path.Combine(profile, "halo_vr_handposes.json"), new string('x', 300 * 1024));  // too large for a settings file
            Put(Path.Combine(profile, "notes.md"), "not a settings file\n");
            Put(Path.Combine(profile, "plugins", "halo_vr.dll"), "dll");
            Put(Path.Combine(profile, "data", "halo_vr_menu_state.json"), "{}");
            Put(Path.Combine(profile, "data", "halo_vr_report_text.txt"), "typed in the game\n");  // the in-game menu's own files
            Put(Path.Combine(profile, "data", "halo_vr_report_status.txt"), "state=done\n");
            Put(Path.Combine(profile, "data", "halo_vr_menu_set.txt"), "x=1\n");
            Put(Path.Combine(profile, "data", "halo_vr_user_reference.txt"), "mirror\n");
            Put(Path.Combine(profile, "reports", "HaloVR-report-20261201-000000.zip"), "an older report");
            Put(Path.Combine(profile, "crash.dmp"), "MDMP Zorblax");
            Put(Path.Combine(account, "HaloGlobalGameUserSettings.ini"), "[HaloUserSettings]\nbControllerHoldToCrouch=False\n");
            Put(Path.Combine(launcher, "HaloCEVRLauncher.log"), @"launcher in C:\Users\Zorblax\Downloads" + "\n");
            Put(Path.Combine(launcher, "HaloCEVRLauncher.previous.log"), "before\n");
            Put(Path.Combine(launcher, "HaloCEVRLauncher.settings.json"), "{\"Game\":\"D:\\\\Steam\"}");
            Put(Path.Combine(launcher, "ModFiles", "BUILD-IDENTITY.txt"), "release_tag=v0.95.0\n");

            ReportRequest Request(bool dump) => new() {
                Profile = profile, Description = "Hangs at start. My PC is ZORB-RIG-77.", WithDump = dump, LauncherFolder = launcher,
                LauncherFacts = "Launcher: test", Redactor = red, DescribePc = false, GameSettings = new[] { account },
                Now = dump ? new DateTime(2026, 12, 15, 10, 20, 31) : new DateTime(2026, 12, 15, 10, 20, 30),
            };

            var made = ProblemReport.Create(Request(false));
            var inGame = new[] { "log.txt", "log.prev.txt", "apilayer/halo_vr_layer.log", "config.txt", "halo_vr.cfg", "halo_vr_install.txt",
                                 "halo_vr_user.cfg", "data/halo_vr_menu_state.json", "game/HaloGlobalGameUserSettings.ini", "modules.txt" };
            var launcherFiles = new[] { "launcher/HaloCEVRLauncher.log", "launcher/HaloCEVRLauncher.previous.log", "launcher/HaloCEVRLauncher.settings.json",
                                        "launcher/BUILD-IDENTITY.txt" };
            var names = ZipNames(made.FilePath);
            Check(made.FileName == "HaloVR-report-20261215-102030.zip" && made.FilePath == Path.Combine(profile, "reports", made.FileName));
            Check(names.SequenceEqual(inGame.Concat(launcherFiles).Append("report.txt")), "zip list: " + string.Join(", ", names));
            Check(names.SequenceEqual(made.Entries) && made.Size == new FileInfo(made.FilePath).Length && !made.DumpIncluded);

            var report = ZipText(made.FilePath, "report.txt");
            Check(report.Contains("Hangs at start. My PC is %COMPUTERNAME%.") && !report.Contains("ZORB") && !report.Contains("Zorblax"));
            Check(report.Contains("Mod release: v0.95.0") && report.Contains("UEVR VR_RenderingMethod = 3 (config.txt)"));
            Check(report.Contains("halo_vr_handposes.json: left out") && report.Contains("crash.dmp: NOT included") && report.Contains("Launcher: test"));
            Check(ZipText(made.FilePath, "log.txt").Contains(@"%USERPROFILE%\AppData\Roaming\UnrealVRMod"));
            Check(ZipText(made.FilePath, "launcher/HaloCEVRLauncher.log").Contains(@"%USERPROFILE%\Downloads"));

            // Ticked, crash.dmp goes in as it is: a memory snapshot is not cleaned.
            made = ProblemReport.Create(Request(true));
            names = ZipNames(made.FilePath);
            Check(made.DumpIncluded && names.Contains("crash.dmp") && names.IndexOf("crash.dmp") < names.IndexOf("modules.txt"));
            Check(ZipText(made.FilePath, "crash.dmp") == "MDMP Zorblax");

            // No profile yet: what exists is still packed, into the folder the mod will use.
            var none = Path.Combine(root, "no-profile");
            made = ProblemReport.Create(new ReportRequest { Profile = none, LauncherFolder = launcher, Redactor = red, DescribePc = false,
                                                            GameSettings = Array.Empty<string>() });
            names = ZipNames(made.FilePath);
            Check(names.SequenceEqual(new[] { "modules.txt" }.Concat(launcherFiles).Append("report.txt")), "zip list: " + string.Join(", ", names));
            Check(ZipText(made.FilePath, "report.txt").Contains("profile folder does not exist yet") && ZipText(made.FilePath, "report.txt").Contains("(nothing)"));
        }

        static int Main() {
            var root = Path.Combine(Path.GetTempPath(), "halocevr-launcher-tests-" + Guid.NewGuid().ToString("N"));

            try {
                Paths();
                Lists();
                ReleaseLists();
                StoreStarts();
                Closes();
                Keepers();
                StoreSessions();
                NormalStarts();
                LeftoverStarters();
                Clocks();
                BigButton();
                ReportCleanUp();

                foreach (var test in new Action<string>[] { Games, OtherModsAside, Profiles, Packages, DownloadsAreChecked, Unpacking, Updates, UpdatesWithoutALauncher, SwapFailures, Config, VrStart, Reports, ReportsSurviveInstalls }) {
                    var folder = Path.Combine(root, test.Method.Name);
                    Directory.CreateDirectory(folder);
                    test(folder);
                }
            } finally {
                Directory.Delete(root, true);
            }

            Console.WriteLine($"{s_passed} passed, {s_failed} failed");
            return s_failed;
        }
    }
}
