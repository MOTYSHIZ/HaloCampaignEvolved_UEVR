using System;
using System.IO;
using System.Linq;

namespace HaloCEVR {
    // The folder the launcher runs from, as unzipped:
    //   HaloCEVRLauncher.exe
    //   PACKAGE-MANIFEST.sha256   every file of the package except itself
    //   ModFiles\                 the mod's profile, INSTALL-MANIFEST.sha256, BUILD-IDENTITY.txt
    //   UEVR\                     our UEVR build and HaloCEVRInject.exe
    //   DIAGNOSTIC-BUILD.txt      only in a diagnostic build
    class Package {
        public const string ManifestName = "PACKAGE-MANIFEST.sha256";
        public const string DiagnosticName = "DIAGNOSTIC-BUILD.txt";
        public const string InstalledReleaseName = "INSTALLED-RELEASE.txt";

        public string Folder { get; }
        public string ModFiles => Path.Combine(Folder, "ModFiles");
        public string Uevr => Path.Combine(Folder, "UEVR");
        public string Helper => Path.Combine(Uevr, "HaloCEVRInject.exe");

        public Manifest Files { get; private set; } = new();
        public Manifest Mod { get; private set; } = new();
        public string Identity { get; private set; } = "";
        public string ReleaseTag { get; private set; } = "";

        Package(string folder) => Folder = folder;

        // Reads and checks the whole package. Throws with the reason when a file is missing, changed or blocked.
        public static Package Open(string folder) {
            var package = new Package(folder);
            package.Files = Manifest.Read(Path.Combine(folder, ManifestName), false);
            package.Files.Verify(folder);

            foreach (var needed in new[] { "UEVR\\HaloCEVRInject.exe", "UEVR\\UEVRBackend.dll", "UEVR\\openxr_loader.dll",
                                           "UEVR\\UEVRPluginNullifier.dll", "ModFiles\\INSTALL-MANIFEST.sha256", "ModFiles\\BUILD-IDENTITY.txt" }) {
                if (!package.Files.Files.Any(f => f.Rel.Equals(needed, StringComparison.OrdinalIgnoreCase))) {
                    throw new LauncherException(ManifestName + " does not list " + needed);
                }
            }

            package.Mod = Manifest.Read(Path.Combine(package.ModFiles, "INSTALL-MANIFEST.sha256"), true);
            package.Mod.Verify(package.ModFiles);
            package.Identity = File.ReadAllText(Path.Combine(package.ModFiles, "BUILD-IDENTITY.txt"));
            package.ReleaseTag = KeyValueText.Get(package.Identity, "release_tag");

            if (package.ReleaseTag.Length == 0) {
                var commit = KeyValueText.Get(package.Identity, "source_commit");
                package.ReleaseTag = commit.Length == 0 ? "unnamed build" : "build " + commit[..Math.Min(8, commit.Length)];
            }

            return package;
        }
    }

    // A diagnostic build is the same package plus DIAGNOSTIC-BUILD.txt: "build=" and "note=" lines. It runs exactly the
    // files it came with, so nothing in it may be replaced from GitHub: both the window and Updater check this.
    class DiagnosticBuild {
        public string Name { get; private init; } = "";
        public string Note { get; private init; } = "";

        public static DiagnosticBuild? Find(string folder) {
            var file = Path.Combine(folder, Package.DiagnosticName);

            if (!File.Exists(file)) {
                return null;
            }

            string text = "";

            try {
                text = File.ReadAllText(file);
            } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                // Unreadable still means diagnostic: the safe side is "no updates".
            }

            return new DiagnosticBuild { Name = KeyValueText.Get(text, "build"), Note = KeyValueText.Get(text, "note") };
        }
    }
}
