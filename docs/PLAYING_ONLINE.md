# Playing Online

*Last updated: 25 December 2026: the HaloCEVR launcher can start the Xbox app copy with MJOLNIR Core installed. This page changes as we learn more, so check back before a session with friends.*

## Why VR means no anti-cheat

The game's Firefight update (15 December 2026) added **Easy Anti-Cheat**. A VR mod works by loading its own code into the game, and anti-cheat exists to stop exactly that. So the mod never runs alongside the anti-cheat, and it never tries to get around it.

The game has its own way to start without anti-cheat: the `-noeac` option. The HaloCEVR launcher always starts the game with it.

## What works without anti-cheat

| Mode | Without anti-cheat |
|---|---|
| Campaign, alone or in co-op | Works |
| Serverless Firefight (custom games) | Works |
| Matchmaking, such as Firefight Quick Play | Refused by the game |
| MJOLNIR Core multiplayer matches, hosting or joining | Works on Steam, from v0.97, and on the Xbox app copy with a launcher newer than v0.97.0. On the Xbox app copy we have only tried matches on our own, with no other players |

## Multiplayer matches with MJOLNIR Core

[MJOLNIR Core](https://mjolnircore.com) is a separate mod, by devnull9090, that adds multiplayer to the game: its own lobbies, game modes and maps. Its players start the game without anti-cheat too, and its lobbies are made for that, so here a VR player can **join as well as host**.

On Steam (the Xbox app's copy has [its own steps](#mjolnir-core-with-the-xbox-app--game-pass-copy)):

1. Install MJOLNIR Core with [its own launcher](https://mjolnircore.com/download). Everyone in the match needs it, in VR or not.
2. Start the game with the HaloCEVR launcher, as always. MJOLNIR comes up by itself.
3. Host or join a match from MJOLNIR's lobby.

Good to know:

- **Use v0.97 or newer.** With older versions the controls, head-relative movement and aim can break in these matches.
- **Scoreboard:** hold left Y with your left hand near your head. **Voice chat:** press left X there to start talking, and again to stop. The game's voice chat must be set to push to talk.
- **If MJOLNIR offers an update at the main menu,** its **Update and restart** starts the game again without VR. Choose not now, update from MJOLNIR's own launcher, then press **Launch** in ours.
- **If the next campaign level puts you in the wrong place** after a MJOLNIR match, load it again.
- Several VR players in one match have not been tried yet.

### MJOLNIR Core with the Xbox app / Game Pass copy

MJOLNIR Core supports this copy, and its players can play with Steam players. The game starts with MJOLNIR from our launcher, and vehicles and their cameras work in its matches. **We have only tried this on our own, with no other players in the match**, so please tell us how yours goes.

**Start the game from the HaloCEVR launcher, not from MJOLNIR's.** You need a HaloCEVR launcher newer than v0.97.0.

1. In MJOLNIR's launcher, check that it points at the Xbox copy (its folder ends in `Halo- Campaign Evolved\Content`), then install its mods and multiplayer from there. Each copy of the game needs its own install: having MJOLNIR in your Steam copy doesn't count.
2. Close MJOLNIR's launcher, then press **Launch** in the HaloCEVR launcher. The game starts twice, as always with this copy.

The first of the two starts runs the anti-cheat, so our launcher moves MJOLNIR's files out of the game's folder for it, then closes that start and the anti-cheat's window and puts the files back before the second. Nothing is deleted. If the launcher or the PC goes down in between, open the launcher again and it puts them back, within a few minutes.

**The game crashes as it starts (*Fatal Error! Crashdump written to...*)?** Check that you started it from the HaloCEVR launcher. If you did, please send us that crash file.

## The game's own co-op and Firefight, with friends who are not in VR

*This part is about the game's own modes, not MJOLNIR's matches.*

**The VR player hosts.** A friend who starts the game normally, with anti-cheat, can join a game hosted by a player without anti-cheat. It does not work the other way round: the game sends a player who started without anti-cheat back to the main menu when they join anyone else's game, whether or not the host has anti-cheat. This goes for campaign co-op and Firefight alike: your friends start the game as they always do, and you host.

**Two VR players cannot play together in these modes.** One of them would have to join the other's game, and the game sends them back to the main menu as above. Only one player in such a game can be in VR, and that player hosts.

### Campaign co-op

Start the campaign co-op game from VR and invite your friends to it.

### Firefight

1. From the main menu, open **Firefight**, then **Custom Games**.
2. Under **Hosting**, choose **Serverless**.

   ![Firefight Custom Games with Serverless chosen under Hosting](images/firefight-hosting-serverless.jpg)

3. Invite your friends to your fireteam with **Invite +**, then press **Play**.

The game says challenge progress cannot be made in Serverless mode.

### When a friend has the better connection

The VR player still has to host. A friend hosting would mean the VR player joins, and the game does not let a player without anti-cheat join anyone's game. This is how the game treats `-noeac`, not something the mod can change.

## Microsoft Store / Game Pass

The launcher starts this copy twice, and VR comes on a few minutes after **Launch**: see [Known issues](../README.md#known-issues). Playing online from it in VR has not been tested yet.

## Tell us what you find

If you try any of this with friends, especially mixing VR and non-VR players, tell us what worked in the [Flat2VR Discord thread](https://discord.com/channels/747967102895390741/1513840962546434158).
