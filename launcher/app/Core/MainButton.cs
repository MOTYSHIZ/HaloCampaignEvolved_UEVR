using System;

namespace HaloCEVR {
    enum MainAction { None, Launch, EnterVr, QuitGame, CloseLauncher }

    // What the big button says and does. In VR it quits the game, but only once the game has had time to start: the same
    // button launched it moments before, and a second click must not end it again.
    static class MainButton {
        public static readonly TimeSpan QuitDelay = TimeSpan.FromSeconds(3);

        // `busy` is the label of what is under way, or empty. `canStart` says whether this copy can put a game into VR,
        // `inVrFor` is null outside VR. `restart`: an update replaced this program.
        public static (string Text, MainAction Action) State(string busy, bool restart, bool running, TimeSpan? inVrFor, bool canStart, bool gameChosen) {
            if (busy.Length > 0) {
                return (busy, MainAction.None);
            }

            if (running && inVrFor is { } time) {
                return time < QuitDelay ? ("Entering VR...", MainAction.None) : ("Quit game", MainAction.QuitGame);
            }

            if (restart) {
                return ("Close launcher", MainAction.CloseLauncher);
            }

            return running ? ("Enter VR", canStart ? MainAction.EnterVr : MainAction.None) : ("Launch", canStart && gameChosen ? MainAction.Launch : MainAction.None);
        }
    }
}
