using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;

namespace HaloCEVR {
    enum ProfileState {
        Absent,    // no folder, or an empty one
        NoMod,     // a folder without the mod in it (UEVR's own files, from an injection with no profile installed)
        Ours,      // every shipped file matches this release (UEVR's own rewrites aside)
        Different, // anything else: another release, a dev build, hand edits
    }

    class ProfileCheck {
        public ProfileState State;
        public List<string> Differing = new();
        public List<string> Missing = new();
        public int PlayerFiles;          // NoMod: how many of the player's own files are there all the same
        public string InstalledFrom = ""; // the release that installed it, when the launcher did

        // What is installed, then how that compares with the copy in this launcher (`here`). Two different things: a player
        // can have any build in the profile, whatever this launcher carries.
        public (string Installed, string Compared) Describe(string here) {
            int count = Differing.Count + Missing.Count;
            var files = count == 1 ? "1 file is" : count + " files are";

            return State switch {
                ProfileState.Ours => ("Installed: " + here, "The same version as in this launcher."),
                ProfileState.Different when InstalledFrom == here => ($"Installed: {here}, changed since", $"{files} different from the {here} in this launcher."),
                ProfileState.Different => ("Installed: " + (InstalledFrom.Length > 0 ? InstalledFrom : "another build of the mod"), $"This launcher has {here}. {files} different."),
                _ => ("Installed: nothing yet", $"Launching installs {here} from this launcher."),
            };
        }
    }

    class InstallResult {
        public string? AsideFolder;          // where the previous profile went, if there was one
        public List<string> Carried = new(); // the player's files brought across
        public int ReportsMoved;             // problem reports moved across from the previous profile's reports\
        public string? Warning;              // installed, but something is worth saying
    }

    // The mod's UEVR profile: what is on disk, and the fresh install. No UI and no process work here, so the tests drive
    // all of it against temporary folders.
    static class Profile {
        public const string InstallRecord = "halo_vr_install.txt";

        public static ProfileCheck Check(string profile, Manifest manifest) {
            var check = new ProfileCheck();

            if (!Directory.Exists(profile) || !Directory.EnumerateFiles(profile, "*", SearchOption.AllDirectories).Any()) {
                check.State = ProfileState.Absent;
                return check;
            }

            var record = Path.Combine(profile, InstallRecord);

            if (File.Exists(record)) {
                check.InstalledFrom = KeyValueText.Get(File.ReadAllText(record), "release_tag");
            }

            if (!File.Exists(Path.Combine(profile, "plugins", "halo_vr.dll"))) {
                check.State = ProfileState.NoMod;
                check.PlayerFiles = ListUserOwned(profile).Count;
                return check;
            }

            foreach (var entry in manifest.Files) {
                var file = Path.Combine(profile, entry.Rel);

                if (!File.Exists(file)) {
                    check.Missing.Add(entry.Rel);
                } else if (!UserOwned.IsUevrRewrite(entry.Rel) && Manifest.HashFile(file) != entry.Sha256) {
                    check.Differing.Add(entry.Rel);
                }
            }

            check.State = check.Differing.Count == 0 && check.Missing.Count == 0 ? ProfileState.Ours : ProfileState.Different;
            return check;
        }

        public static List<string> ListUserOwned(string profile) =>
            !Directory.Exists(profile) ? new List<string>() :
            Directory.EnumerateFiles(profile, "*", SearchOption.AllDirectories)
                     .Select(f => Path.GetRelativePath(profile, f)).Where(UserOwned.Is).ToList();

        // Copies ModFiles into a staging folder beside the profile, verifies every hash, renames an existing profile to
        // "<profile>.replaced-<stamp>" (nothing is ever deleted), moves the staging folder into place, then, only when
        // asked, copies the player's own files across. `identity` is BUILD-IDENTITY.txt, kept as the install record.
        public static InstallResult InstallFresh(string modFiles, Manifest manifest, string profile, bool keepUserFiles, string stamp, string identity) {
            var staging = profile + ".installing-" + stamp;
            var aside = profile + ".replaced-" + stamp;

            if (Directory.Exists(staging) || Directory.Exists(aside)) {
                throw new LauncherException("A folder from an install a moment ago is in the way: " + staging + ". Try again in a second.");
            }

            var result = new InstallResult();

            try {
                foreach (var entry in manifest.Files) {
                    var to = Path.Combine(staging, entry.Rel);
                    Directory.CreateDirectory(Path.GetDirectoryName(to)!);
                    File.Copy(Path.Combine(modFiles, entry.Rel), to);
                }

                manifest.Verify(staging);
                File.WriteAllText(Path.Combine(staging, InstallRecord), identity.TrimEnd() + "\nmanifest_sha256=" + manifest.SelfSha256 + "\n");

                if (Directory.Exists(profile)) {
                    try {
                        Directory.Move(profile, aside);
                    } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                        throw new LauncherException("Your current profile could not be set aside (" + ex.Message.Trim() + "). Close the game, and any window or " +
                                                    "program showing that folder, then try again. Nothing was changed.", false, ex);
                    }

                    result.AsideFolder = aside;
                }

                try {
                    Directory.Move(staging, profile);
                } catch {
                    if (result.AsideFolder != null) {
                        Directory.Move(aside, profile); // put the old one back under its name
                    }

                    throw;
                }
            } catch (Exception ex) {
                // The staging folder is the launcher's own, made a moment ago: removing it deletes nothing of the player's.
                try {
                    if (Directory.Exists(staging)) {
                        Directory.Delete(staging, true);
                    }
                } catch (Exception cleanup) when (cleanup is IOException or UnauthorizedAccessException) {
                }

                if (ex is LauncherException || ex is not (IOException or UnauthorizedAccessException)) {
                    throw;
                }

                bool antivirus = LauncherException.IsAntivirus(ex);
                throw new LauncherException((antivirus ? "Windows Security (or your antivirus) blocked a file of the mod: " : "") + ex.Message, antivirus, ex);
            }

            if (keepUserFiles && result.AsideFolder != null) {
                foreach (var rel in ListUserOwned(aside)) {
                    try {
                        var to = Path.Combine(profile, rel);
                        Directory.CreateDirectory(Path.GetDirectoryName(to)!);
                        File.Copy(Path.Combine(aside, rel), to);
                        result.Carried.Add(rel);
                    } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                        result.Warning = "Not every file of yours came across: " + ex.Message.Trim() + " The rest of your old profile is in " + aside + ".";
                    }
                }
            }

            if (result.AsideFolder != null) {
                CarryReports(result.AsideFolder, profile, result);
            }

            return result;
        }

        // Problem reports (<profile>\reports\) are not settings, so they come across on every install and update, kept
        // settings or not: a report made before installing is the one the player is about to attach. Moved, not copied,
        // so there is one copy of each. A name already in the new folder stays where it was.
        static void CarryReports(string aside, string profile, InstallResult result) {
            var from = Path.Combine(aside, ProblemReport.FolderName);
            var to = Path.Combine(profile, ProblemReport.FolderName);

            if (!Directory.Exists(from)) {
                return;
            }

            try {
                if (!Directory.Exists(to)) {
                    result.ReportsMoved = Directory.GetFiles(from, "*", SearchOption.AllDirectories).Length;
                    Directory.Move(from, to);
                    return;
                }

                foreach (var file in Directory.GetFiles(from)) {
                    var target = Path.Combine(to, Path.GetFileName(file));

                    if (!File.Exists(target)) {
                        File.Move(file, target);
                        ++result.ReportsMoved;
                    }
                }
            } catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) {
                var said = "Your problem reports could not all be moved (" + ex.Message.Trim() + "). They are in " + from + ".";
                result.Warning = result.Warning == null ? said : result.Warning + "\n\n" + said;
            }
        }
    }
}
