using System;

namespace HaloCEVR {
    // The times the status line shows while the launcher waits.
    static class Clock {
        // m:ss, whole seconds, never below zero.
        public static string Show(TimeSpan time) {
            int seconds = (int)Math.Max(0, Math.Floor(time.TotalSeconds));
            return $"{seconds / 60}:{seconds % 60:00}";
        }

        // " (1:23)", or " (1:23 of 4:00)" against a limit.
        public static string Elapsed(TimeSpan elapsed, TimeSpan? limit = null) =>
            " (" + Show(elapsed) + (limit is { } most ? " of " + Show(most) : "") + ")";

        // Whole seconds left of `total`, rounded up so a countdown reads 40 at its start and 0 only at its end.
        public static int SecondsLeft(TimeSpan total, TimeSpan elapsed) => Math.Max(0, (int)Math.Ceiling((total - elapsed).TotalSeconds - 1e-9));
    }
}
