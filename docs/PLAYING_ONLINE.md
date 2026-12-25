# Playing Online

*Last updated: 16 December 2026: the VR player always has to host, and two VR players cannot play together. This page changes as we learn more, so check back before a session with friends.*

## Why VR means no anti-cheat

The game's Firefight update (15 December 2026) added **Easy Anti-Cheat**. A VR mod works by loading its own code into the game, and anti-cheat exists to stop exactly that. So the mod never runs alongside the anti-cheat, and it never tries to get around it.

The game has its own way to start without anti-cheat: the `-noeac` option. The HaloCEVR launcher always starts the game with it.

## What works without anti-cheat

| Mode | Without anti-cheat |
|---|---|
| Campaign, alone or in co-op | Works |
| Serverless Firefight (custom games) | Works |
| Matchmaking, such as Firefight Quick Play | Refused by the game |

## Playing with friends who are not in VR

**The VR player hosts.** A friend who starts the game normally, with anti-cheat, can join a game hosted by a player without anti-cheat. It does not work the other way round: the game sends a player who started without anti-cheat back to the main menu when they join anyone else's game, whether or not the host has anti-cheat. This goes for campaign co-op and Firefight alike: your friends start the game as they always do, and you host.

**Two VR players cannot play together.** One of them would have to join the other's game, and the game sends them back to the main menu as above. Only one player in a game can be in VR, and that player hosts.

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

Starting the Store version without anti-cheat has not been tested yet.

## Tell us what you find

If you try any of this with friends, especially mixing VR and non-VR players, tell us what worked in the [Flat2VR Discord thread](https://discord.com/channels/747967102895390741/1513840962546434158).
