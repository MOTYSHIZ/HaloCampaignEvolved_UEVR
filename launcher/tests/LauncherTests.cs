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
                Put(Path.Combine(folder, "DIAGNOSTIC-BUILD.txt"), "build=jitter probe 3\nnote=Logs the head pose.\n");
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
            var libraries = Game.SteamLibraries(@"C:\Steam", "\"0\" { \"path\" \"C:\\\\Steam\" }\n\"1\" { \"path\"\t\t\"G:\\\\Games\" }");
            Check(libraries.SequenceEqual(new[] { @"C:\Steam", @"G:\Games" }));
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
            Check(Profile.Check(profile, package.Mod).State == ProfileState.NoMod);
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
            Check(DiagnosticBuild.Find(diagnostic) is { Name: "jitter probe 3", Note: "Logs the head pose." } && Fails(() => Package.Open(diagnostic)) == null);
        }

        static string ReleaseJson(string tag, string name, string url, string digest, long size, string extra = "\"draft\":false,\"prerelease\":false", string date = "2026-12-20T01:00:00Z") =>
            $"{{\"tag_name\":\"{tag}\",\"published_at\":\"{date}\",{extra},\"assets\":[{{\"name\":\"HaloCampaignEvolved.zip\"}},{{\"name\":\"{name}\",\"browser_download_url\":\"{url}\",\"digest\":\"{digest}\",\"size\":{size}}}]}}";

        const string Downloads = "https://github.com/MOTYSHIZ/HaloCampaignEvolved_UEVR/releases/download/";

        static List<Release> ParseAll(params string[] releases) => ReleaseFeed.Parse(Encoding.UTF8.GetBytes("[" + string.Join(",", releases) + "]"));

        static void ReleaseLists() {
            var digest = "sha256:" + new string('A', 64);
            var good = ReleaseJson("v1.0.0", "HaloCEVR-Launcher.zip", Downloads + "v1.0.0/HaloCEVR-Launcher.zip", digest, 5);
            var older = ReleaseJson("v0.9.5", "HaloCEVR-Launcher-0.9.5.zip", Downloads + "v0.9.5/HaloCEVR-Launcher-0.9.5.zip", digest, 5, "\"draft\":false,\"prerelease\":true", "2026-12-15T01:00:00Z");
            var list = ParseAll(older, good);
            Check(list.Count == 2 && list[0].Tag == "v1.0.0" && list[1].Prerelease && list[0].Sha256 == new string('a', 64) && list[0].Bytes == 5);
            Check(list[0].Published.Kind == DateTimeKind.Utc && list[0].Published.Hour == 1);

            foreach (var bad in new[] {
                ReleaseJson("v1", "HaloCampaignEvolved.zip", Downloads + "v1/a.zip", digest, 5),                                        // no launcher in it
                ReleaseJson("v1", "HaloCEVR-Launcher-diagnostic.zip", Downloads + "v1/a.zip", digest, 5),
                ReleaseJson("v1", "HaloCEVR-Launcher.zip", "https://github.com/someone/else/releases/download/v1/a.zip", digest, 5),
                ReleaseJson("v1", "HaloCEVR-Launcher.zip", Downloads + "../../../../x/y/a.zip", digest, 5),
                ReleaseJson("v1", "HaloCEVR-Launcher.zip", Downloads + "v1/a.zip", "", 5),
                ReleaseJson("v1", "HaloCEVR-Launcher.zip", Downloads + "v1/a.zip", "sha256:zz", 5),
                ReleaseJson("v1", "HaloCEVR-Launcher.zip", Downloads + "v1/a.zip", digest, 0),
                ReleaseJson("v1", "HaloCEVR-Launcher.zip", Downloads + "v1/a.zip", digest, 1L << 40),
                ReleaseJson("v1", "HaloCEVR-Launcher.zip", Downloads + "v1/a.zip", digest, 5, "\"draft\":true"),
                ReleaseJson("v/1", "HaloCEVR-Launcher.zip", Downloads + "v1/a.zip", digest, 5),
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

            protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken cancel) {
                Asked.Add(request.RequestUri!.AbsoluteUri);
                return Task.FromResult(Answers.TryGetValue(request.RequestUri.AbsoluteUri, out var answer) ? answer() : new HttpResponseMessage(HttpStatusCode.NotFound));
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
            Release Offer(string sha, long size) => new("v2", DateTime.UtcNow, false, "HaloCEVR-Launcher.zip", url, sha, size);

            string? Try(Release release, Action<FakeGitHub> setUp) {
                var web = new FakeGitHub();
                setUp(web);
                using var feed = new ReleaseFeed(web);
                return Fails(() => feed.Download(release, file, null, CancellationToken.None));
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
            Check(!File.Exists(file));
        }

        static void Unpacking(string root) {
            int n = 0;

            string? Try(params (string, string)[] entries) {
                var zip = Path.Combine(root, $"z{++n}.zip");
                Zip(zip, entries);
                return Fails(() => Updater.Unpack(zip, Path.Combine(root, "out" + n)));
            }

            Check(Try(("HaloCEVR/a.txt", "1"), ("HaloCEVR\\sub\\b.txt", "2")) == null && File.ReadAllText(Path.Combine(root, "out1", "sub", "b.txt")) == "2");
            Check(Try(("HaloCEVR/../../evil.txt", "1")) != null && Try(("HaloCEVR/C:/evil.txt", "1")) != null && Try(("/evil.txt", "1")) != null);
            Check(Try(("a.txt", "1")) != null && Try(("one/a.txt", "1"), ("two/b.txt", "2")) != null);
            Check(Try(("x/a.txt", "1"), ("x/A.TXT", "2")) != null && Try(("x/a", "1"), ("x/a/b", "2")) != null);
            Check(!File.Exists(Path.Combine(root, "evil.txt")));

            var link = Path.Combine(root, "link.zip");

            using (var archive = ZipFile.Open(link, ZipArchiveMode.Create)) {
                archive.CreateEntry("x/l").ExternalAttributes = unchecked((int)0xA1FF0000);
            }

            Check(Fails(() => Updater.Unpack(link, Path.Combine(root, "outlink")))?.Contains("link") == true);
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
            var release = new Release("v2", new DateTime(2026, 12, 20), false, "HaloCEVR-Launcher.zip", url, Sha(bytes), bytes.Length);

            string? Update(string into, Release what, byte[] served, string stamp) {
                var web = new FakeGitHub();
                web.Serve(url, served);
                using var feed = new ReleaseFeed(web);
                return Fails(() => Updater.Update(feed, what, into, stamp, null, CancellationToken.None));
            }

            Check(Update(folder, release, bytes, "1") == null);
            Check(Package.Open(folder).ReleaseTag == "v2" && File.ReadAllText(Path.Combine(folder, "HaloCEVRLauncher.exe")) == "launcher v2");
            Check(File.Exists(Path.Combine(folder, "UEVR", "only-in-v2.txt")) && !File.Exists(Path.Combine(folder, "UEVR", "only-in-v1.txt")));
            Check(File.Exists(Path.Combine(folder, "my notes.txt")) && !Directory.Exists(Path.Combine(folder, ".update")));
            Check(KeyValueText.Get(File.ReadAllText(Path.Combine(folder, Package.InstalledReleaseName)), "published") == "2026-12-20");
            var previous = Path.Combine(folder, ".previous-1");
            Check(File.ReadAllText(Path.Combine(previous, "HaloCEVRLauncher.exe")) == "launcher v1");

            Check(Updater.CleanUp(folder) == null && !Directory.Exists(previous) && Package.Open(folder).ReleaseTag == "v2");

            // A damaged package, and one with a file its list does not name: nothing changes.
            File.AppendAllText(Path.Combine(made, "UEVR", "UEVRBackend.dll"), "x");
            var damaged = Path.Combine(root, "damaged.zip");
            ZipFile.CreateFromDirectory(made, damaged, CompressionLevel.Fastest, true);
            var damagedBytes = File.ReadAllBytes(damaged);
            Check(Update(folder, release with { Sha256 = Sha(damagedBytes), Bytes = damagedBytes.Length }, damagedBytes, "2") != null && Package.Open(folder).ReleaseTag == "v2");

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

        static void SwapFailures(string root) {
            var folder = Path.Combine(root, "HaloCEVR");
            MakePackage(folder, "v1");
            var next = Path.Combine(root, "next");
            MakePackage(next, "v2");

            // A file nothing may move: everything already moved comes back.
            using (File.Open(Path.Combine(folder, "UEVR", "UEVRBackend.dll"), FileMode.Open, FileAccess.Read, FileShare.Read)) {
                bool threw = false;

                try {
                    Updater.Swap(folder, next, "1");
                } catch (IOException) {
                    threw = true;
                }

                Check(threw);
            }

            Check(Package.Open(folder).ReleaseTag == "v1" && Package.Open(next).ReleaseTag == "v2");
            Updater.CleanUp(folder);
            Check(!Directory.Exists(Path.Combine(folder, ".previous-1")));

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
            Updater.Swap(folder, next, "3");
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
            Put(Path.Combine(root, "not.zip"), "hello");
            Check(Fails(() => { ProfileArchive.Inspect(Path.Combine(root, "not.zip")); })?.Contains("not a ZIP") == true);

            var settings = new LauncherSettings { Edition = "store", WaitForMenu = true, KeepProfileFor = "abc" };
            settings.Save(root);
            Check(LauncherSettings.Load(root) is { Edition: "store", WaitForMenu: true, KeepProfileFor: "abc" } && LauncherSettings.Load(Path.Combine(root, "none")).Edition == "");
        }

        static int Main() {
            var root = Path.Combine(Path.GetTempPath(), "halocevr-launcher-tests-" + Guid.NewGuid().ToString("N"));

            try {
                Paths();
                Lists();
                ReleaseLists();

                foreach (var test in new Action<string>[] { Profiles, Packages, DownloadsAreChecked, Unpacking, Updates, SwapFailures, Config }) {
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
