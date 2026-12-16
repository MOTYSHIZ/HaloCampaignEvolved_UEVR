# Playing Firefight Online

*Last updated: 15 December 2026. This page changes as we learn more, so check back before a session with friends.*

## Why VR means no anti-cheat

The game's Firefight update (15 December 2026) added **Easy Anti-Cheat**. A VR mod works by loading its own code into the game, and anti-cheat exists to stop exactly that. So the mod never runs alongside the anti-cheat, and it never tries to get around it.

The game has its own way to start without anti-cheat: the `-noeac` option. The HaloCEVR launcher always starts the game with it.

## What works without anti-cheat

| Mode | Without anti-cheat |
|---|---|
| Campaign | Works |
| Serverless Firefight (custom games) | Works |
| Matchmaking, such as Firefight Quick Play | Refused by the game |

## Playing with friends who are not in VR

**Not known yet:** whether a friend who starts the game normally, with anti-cheat, can join a serverless game you host in VR, or whether you can join theirs. We are testing this and will put the answer here.

If it turns out your friends also have to start the game without anti-cheat:

- **Adding `-noeac` to the game's Launch Options in Steam does not seem to work.** Steam starts the anti-cheat's own starter program rather than the game itself, and that starter is what receives the launch options.
- Step-by-step instructions for non-VR players, with screenshots, will be added here once they are tested.

## Microsoft Store / Game Pass

Starting the Store version without anti-cheat has not been tested yet.

## Tell us what you find

If you try any of this with friends, especially mixing VR and non-VR players, tell us what worked in the [Flat2VR Discord thread](https://discord.com/channels/747967102895390741/1513840962546434158).
