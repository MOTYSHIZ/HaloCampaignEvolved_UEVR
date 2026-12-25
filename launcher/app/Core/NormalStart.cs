using System;
using System.Collections.Generic;
using System.Linq;

namespace HaloCEVR {
    // A normal start of the Xbox app's copy that the launcher asked Windows for, which is the one that runs the anti-cheat.
    // Windows can take minutes over it, and until something of it is up no process tells that it is coming, so the launcher
    // remembers that it asked. Asked: when. From: what its time counts from, later than Asked when an Xbox message held it
    // up. Seen: its starter or its game has been up. Times are UTC, and "now" is always the caller's.
    sealed record NormalStart(DateTime Asked, DateTime From, bool Seen) {
        // One that has brought nothing up by then is not coming.
        public static readonly TimeSpan ComesWithin = TimeSpan.FromMinutes(4);

        // How long an Xbox message about the game may wait for the player's answer.
        public static readonly TimeSpan AnswerWithin = TimeSpan.FromMinutes(20);

        public static NormalStart At(DateTime now) => new(now, now, false);

        // Either way round, so a PC clock that was set back does not make this last for hours.
        public bool MayStillCome(DateTime now) => (now - From).Duration() < ComesWithin;

        // `up`: whether anything of it runs now. Null once it has come and gone: then it is over.
        public NormalStart? Look(bool up) => up ? this with { Seen = true } : Seen ? null : this;

        // An Xbox message is up and nothing of this start is: it comes, if at all, only after the answer.
        public NormalStart WaitsForAnswer(DateTime now) => Seen || !MayStillCome(now) || now - Asked >= AnswerWithin ? this : this with { From = now };
    }

    // The anti-cheat starter can stay behind with a window of its own after its game is gone, and another mod's files stay
    // out of the game's folder for as long as it runs. Tells when it is only that: its game has come and gone, or none
    // came. A starter seen for the first time is a new start, which gets the time a start may take. `gameUp`: a game is up, or
    // has just closed.
    sealed class LeftoverStarter {
        static readonly TimeSpan Settle = TimeSpan.FromSeconds(10);

        string m_starters = "";
        bool m_hadGame;
        DateTime m_since;

        public bool Look(IEnumerable<int> starters, bool gameUp, DateTime now) {
            var seen = string.Join(",", starters.OrderBy(pid => pid));

            if (seen != m_starters || gameUp || now < m_since) {
                m_hadGame = gameUp || m_hadGame && seen == m_starters;
                (m_starters, m_since) = (seen, now);
                return false;
            }

            return seen.Length > 0 && now - m_since >= (m_hadGame ? Settle : NormalStart.ComesWithin);
        }
    }
}
