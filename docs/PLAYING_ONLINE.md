# Playing Online

*Last updated: 15 December 2026 (evening): co-op added. This page changes as we learn more, so check back before a session with friends.*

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

**The VR player hosts.** In our tests so far, a friend who starts the game normally, with anti-cheat, can join a game hosted by a player without anti-cheat. It does not work the other way round: a player without anti-cheat cannot join a host who has it. This goes for campaign co-op and Firefight alike: your friends start the game as they always do, and you host.

### Campaign co-op

Start the campaign co-op game from VR and invite your friends to it.

### Firefight

1. From the main menu, open **Firefight**, then **Custom Games**.
2. Under **Hosting**, choose **Serverless**.

   ![Firefight Custom Games with Serverless chosen under Hosting](images/firefight-custom-games-serverless.jpg)

3. Invite your friends to your fireteam with **Invite +**, then press **Play**.

The game says challenge progress cannot be made in Serverless mode.

### When a friend should host

Sometimes the friend who is not in VR has the better connection and should host. They would then have to start the game without anti-cheat too, and how to do that is still being worked out:

- **Adding `-noeac` to the game's Launch Options in Steam does not seem to work.** Steam starts the anti-cheat's own starter program rather than the game itself, and that starter is what receives the launch options.
- Step-by-step instructions, with screenshots, will be added here once they are tested.

## Microsoft Store / Game Pass

Starting the Store version without anti-cheat has not been tested yet.

## Tell us what you find

If you try any of this with friends, especially mixing VR and non-VR players, tell us what worked in the [Flat2VR Discord thread](https://discord.com/channels/747967102895390741/1513840962546434158).
