using System;
using System.Linq;

namespace HaloCEVR {
    // THE list of the player's own files in the UEVR profile: written by the plugin or by the player, never shipped,
    // never overwritten, never deleted by the launcher. scripts\package.ps1 refuses to ship any of them, and
    // scripts\check-launcher-user-owned.ps1 fails the package if its list and this one disagree.
    //
    // Paths are relative to the profile folder, lower case, backslash-separated.
    static class UserOwned {
        public static readonly string[] Files = {
            "halo_vr_user.cfg",
            "halo_vr_calib.cfg",
            "halo_vr_calib_left.cfg",
            "halo_vr_weapons.cfg",
            "halo_vr_handposes.json",
            "halo_vr_palette_calib.cfg",
            "halo_vr_vehcams.json",
            "halo_vr_vehcams_last.txt",
            "halo_vr_reloads.json",
            "halo_vr_restposes.txt",
        };

        // Folders whose whole contents are the player's.
        static readonly string[] Folders = { "data\\controls presets\\" };

        // Shipped files that UEVR itself rewrites when the player changes a setting in its overlay. A difference in
        // these does not make a profile "not ours".
        static readonly string[] UevrRewrites = { "config.txt", "cvars_data.txt" };

        static string Lower(string relative) => relative.Replace('/', '\\').ToLowerInvariant();

        public static bool Is(string relative) {
            var rel = Lower(relative);

            if (Files.Contains(rel) || Folders.Any(f => rel.StartsWith(f, StringComparison.Ordinal))) {
                return true;
            }

            // halo_vr_calib_<anything>.cfg: per-hand and per-player calibration files, at the profile root only.
            return rel.StartsWith("halo_vr_calib_", StringComparison.Ordinal) && rel.EndsWith(".cfg", StringComparison.Ordinal) &&
                   !rel.Contains('\\');
        }

        public static bool IsUevrRewrite(string relative) => UevrRewrites.Contains(Lower(relative));
    }
}
