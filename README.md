# HaloCampaignEvolved_UEVR

> [!IMPORTANT]
> **Since the December 15, 2026 game update, the mod plays with the game's anti-cheat switched off.**
> The update added Easy Anti-Cheat, and a VR mod cannot run alongside it. From v0.95.1 the launcher
> starts the game with the game's own `-noeac` option: the campaign and serverless Firefight games
> work, and matchmaking such as Firefight Quick Play does not. For multiplayer matches there is
> [MJOLNIR Core](#multiplayer-with-mjolnir-core). To play co-op or Firefight with friends, see
> [Playing Online](https://github.com/MOTYSHIZ/HaloCampaignEvolved_UEVR/blob/main/docs/PLAYING_ONLINE.md).
> Please don't try to make the mod run with the anti-cheat on: that could put your account at risk.

**[UEVR](https://github.com/praydog/UEVR) mod for Halo: Campaign Evolved.**

[![Halo Campaign Evolved VR — VR aiming and movement test](https://img.youtube.com/vi/0A8k74tC-SY/maxresdefault.jpg)](https://www.youtube.com/watch?v=0A8k74tC-SY)

*▶ [VR Aiming and Movement Test](https://www.youtube.com/watch?v=0A8k74tC-SY) — click to watch on YouTube.*

Halo in VR in some form has been a sort of white whale for me when it comes to development, as I've
made some attempts in the past for standalone titles over the years that didn't fully pan out. So I'm
happy to finally be working on something in that direction for release.

For Halo Campaign Evolved, Unreal is essentially the presentation layer, and a lot is still dependent
on Blam. So a number of workarounds were required to get aim and movement working in VR
appropriately.

> **Status: early access.** Built for both the Steam and the Game Pass / Microsoft Store releases of
> Halo: Campaign Evolved. **[Install it with the launcher](#install)**: it installs
> the mod, starts the game and puts it into VR, with [our UEVR build](#uevr-version) built in.
> Works in campaign co-op, serverless Firefight and MJOLNIR Core multiplayer: see [Playing Online](https://github.com/MOTYSHIZ/HaloCampaignEvolved_UEVR/blob/main/docs/PLAYING_ONLINE.md).

> [!TIP]
> **Supporting the mod.** I was recently caught up in layoffs, so I'm putting a lot of my time into
> this mod right now. It will always be free, but if you're enjoying it and want to help keep the
> updates coming, every bit helps: [Patreon](https://patreon.com/cw/NitsuJack) ·
> [Ko-fi](https://ko-fi.com/nitsujack). Thanks for playing!

## Features

- **Multiplayer with MJOLNIR Core** — play its multiplayer matches in VR, on its own maps, alongside
  players with or without a headset. Your aim, movement, vehicles and walls work there as they do in
  the campaign (see [Multiplayer with MJOLNIR Core](#multiplayer-with-mjolnir-core)).
- **True 1:1 motion aim** — the mod writes Halo's own aim state directly, upstream of the game's
  aim acceleration, deadzone and aim-assist, so projectiles, target logic, and vehicles keep
  working exactly as the game intends. Shots converge to your sightline, so what you're pointing
  at is what you hit — even leaning or stepping around the room.
- **On-target reticle** — the game's own crosshair (hit marker included) placed on the actual
  surface you're aiming at, traced the same way bullets are. It's drawn by your headset's compositor
  rather than into the game's scene, so the game's exposure and bloom can't wash it out (see
  [Crisp reticule and waypoints](#crisp-reticule-and-waypoints)). An optional colored ring is
  available too; both are configurable.
- **Waypoints in the world** — objective markers sit out in the world in the direction of the
  objective instead of sliding around with your aim, and they're compositor-drawn too, so a wall
  can't hide them. In Firefight, ordnance drops and the King of the Hill hill are marked in the world
  too.
- **Motion tracker follows your head** — up on the tracker is where you look, not where the gun
  points.
- **Two-handed aiming** — bring your off hand to the weapon's front handle and squeeze its grip: the
  gun is held at both points and steers like a rifle, including weapons whose handle sits off to the
  side of the barrel. The controller buzzes when it takes hold. Pistols, the plasma rifle, the
  needler and the SMG take the grip for zooming but keep one-handed aim.
- **Aim follows the barrel** — shots go where the weapon's barrel actually points, measured from the
  weapon itself, so there is no aim calibration to do. Most weapons ship with their barrel
  pre-measured.
- **Aim Frame zoom** — while you're gripping two-handed (pistols too), the left trigger zooms with
  Halo's own zoom, shown on a large frame on your aim line: each weapon's real magnification, zoom
  levels, art and sound. Tap to zoom and stay zoomed, or hold to zoom while held (see
  [How to zoom](#how-to-zoom)). Without the grip, the same trigger throws a grenade. It needs the
  headset-drawn layer on OpenXR; without it, an older magnified lens on the gun takes its place.
- **Nothing vanishes when you aim away** — the game's culling follows your head, not your gun, so
  enemies, bodies and effects stay drawn wherever you point.
- **Player IK** — your first-person arms follow your real hands: the game's own arm skeleton is
  solved to your controllers, with elbows, forearm twist, weapon recoil, the off hand on the
  weapon's grip when you hold it two-handed, and the off hand joining reloads, melees and grenade
  throws.
- **Hand smoothing** — your tracked hands are steadied before anything reads them, so aim, the arms
  and two-handed holds all see the same steady hands: a still hand is held still, a fast move passes
  through with little lag. Melee still reads your raw swing.
- **Hand gestures** — a free hand shapes its fingers from your controller: fist, point, thumbs up and
  OK, from the grip, the trigger and the thumb sensors. With [our UEVR build](#uevr-version) a finger
  resting on the trigger or a thumb resting on the stick counts too. The poses are yours to tune in
  `halo_vr_handposes.json`.
- **Manual reload** — on by default: drop the magazine, take a fresh one from your belt with your
  other hand and push it into the gun, then work the slide, pump or charging handle. Each weapon
  reloads its own way, and the gun's ammo counter shows the rounds you actually have. A part-used
  magazine let go at your chest is stowed instead of dropped (`reloadstow`). Set it up per
  weapon in the menu's **Manual reload** section (Calibration, in the order a weapon is set up), or
  switch it off there (`reloadvr=0`) for the game's own reload. Originally contributed by
  [blindcowboy24](https://github.com/blindcowboy24).
- **Your whole body** — look down and see the Chief's chest, hips and legs, facing the way your head
  does. Only your own view changes. How far back it stands is on the menu's **Comfort** page, under
  Advanced; `tpbody=0` goes back to the game's own legs, with no chest.
- **Physical melee and weapon switching** — squeeze the grip and swing either hand to melee, and the
  strike follows the swing rather than wherever the gun ended up pointing. Reach over your right
  shoulder and squeeze the grip to switch weapons; over your left shoulder to put the weapon away and
  free your gun hand for gestures (squeeze there again to bring it back).
- **Head-relative movement** — push the stick where you look, walk where you look, independent of
  where the gun points; or walk where a hand points instead (Controls > Walking direction,
  `movedir`). Snap turn supported.
- **Roomscale** — walk around your play space and Chief walks with you, through the game's own
  movement, so walls and collision still hold him. Standing straight, you see from Chief's eyes, and
  your view follows your head down from there. Ducking in the room crouches him, and your head is kept
  out of walls. If your view ends up beside Chief, it slides back over him when you jump, start walking
  or walk with the stick. Each part can be switched off in the in-game menu. Its **Height** page has
  **Calibrate height**, and **Highest view** if you want to stand taller than him (`heightcap=-1` for
  your full real height).
- **Vehicles in VR** — your own cameras in every vehicle seat and turret (at your seat, at the
  Chief's head, or behind the vehicle; held level or turning with it), and you aim the vehicle with
  your hand. Every camera is yours to edit in `halo_vr_vehcams.json`. See
  [Controls in vehicles and turrets](#controls-in-vehicles-and-turrets).
- **VR control layout** — crouch on right-stick-down, equipment on left-X, and the d-pad on the
  right stick whenever a hand is near your head (or, with `mapdpadshift=1`, on the left stick while
  you hold right-stick-up), all remappable. Menu-aware: in menus your right controller's B acts as
  *back* and the gameplay remaps stand down.
- **HUD height settings** — move the top and bottom of the HUD up or down separately, so it frames your view like Chief's visor.
  Set both to taste on the **Crosshair and HUD** page (`hudtopheight`, `hudbottomheight`; 0 for both =
  one piece).
- **Full-view fades** — when the game fades to black or loads, the black covers your
  whole view instead of a rectangle in front of you (`viewfade=0` for the rectangle).
- **Cutscenes and sound that work in VR** — pre-rendered cutscenes play on a single flat screen in
  front of you (size adjustable), and positional audio follows your head rather than your gun.
- **Pose-match calibration** — optional per-hardware tuning: line your controller up with the visual
  weapon to calibrate grip, and record where a weapon's front handle is
  — all armed from the in-game menu and persisting across sessions, with per-weapon adjustments on
  top (see [Custom calibration](#custom-calibration)). The shipped defaults work without it.
- **Point and click in the game's menus** — point your weapon hand at the main menu, the pause menu
  or the settings, and pull the trigger to click; the game's own cursor follows where you point.
  Hold it to drag; the right stick scrolls. The left
  stick, d-pad and buttons still work (`menupointer=0` for those only).
- **In-game settings** — a settings menu in the UEVR overlay (its own **Halo VR** page) edits your personal
  `halo_vr_user.cfg` live, no restart, and the mod never writes over your choices. Calibration can be
  run from the menu too — no keyboard needed. (When a new release lands, install it fresh — see
  [Updating](#updating-install-every-release-fresh).)
- **Experimental features** — early previews, off by default, in the menu's own panel: a wrist HUD
  with the motion tracker, ForceTube gunstock kicks and more,
  contributed by [blindcowboy24](https://github.com/blindcowboy24). Expect rough edges.

## Requirements

- **Halo: Campaign Evolved** — Steam, or Game Pass / Microsoft Store. Both use the same profile
  and the same install steps.
- **Windows 10 or 11, 64-bit, with Microsoft's .NET Desktop Runtime 6 or newer (x64)** for the
  launcher. Many PCs have it already; if yours does not, Windows says so the first time you open the
  launcher and offers the download from Microsoft.
- **UEVR** — nothing to get: the launcher comes with [our UEVR build](#uevr-version).
- A VR headset set to the **OpenXR** runtime — the shipped config selects this for you. OpenVR is
  not supported; see [Runtime](#runtime-use-openxr) if yours ends up on it.
- A VR controller pair. Developed against Quest touch controllers over Steam Link, and used on
  several other setups since.

> [!WARNING]
> **Cracked or pirated copies of the game are not tested and not supported.** This mod is developed
> and tested against the Steam and Microsoft Store / Game Pass releases only. Much of what it does
> depends on the exact layout of the game's own binary, which an unofficial build changes, so
> expect features to be broken or missing, and expect that a report from one can't be diagnosed.

> **If motion controls do nothing, press a trigger or a face button once, in game.** UEVR withholds
> real controller poses until it has seen controller *input* — waving a controller around is not
> enough to start it. One click is often the whole fix, and it costs nothing to try before anything
> else on this page.

## UEVR version

### Our UEVR build (recommended)

**Built into the launcher.** It is stock UEVR nightly-01139 plus
changes made for this mod (all source diffs ship inside it, in its `patches` folder):

- **PureDark's Alternate Frame Warping (AFW)**, from his beta 6 build, as an optional Rendering
  Method, included with his permission. It needs DirectX 12 and the game's upscaler set to DLSS.
  Native Stereo stays the default.
- **Mono rendering** (optional): one view shown to both eyes, for roughly one eye's cost.
- **Per-frame view switching**, so zooming costs less under Native Stereo and AFW.
- **Capacitive touch on the trigger and the thumbstick.** Stock UEVR does not expose them, so a finger
  resting on the trigger or a thumb resting on the stick is invisible to a mod. With them, your
  in-game index finger follows your real one without pulling the trigger, and your thumb goes down
  when it rests on the stick. Quest-style controllers; others simply use the trigger pull.
- **Injection fixes for this game.** Stock UEVR sometimes hangs the game while injecting (see
  [Known issues](#known-issues)). This build fixes the causes we found for that hang, and injecting
  has been far more reliable with it.
- **Steady head tracking.** About one injection in twenty used to come up with jittery head rotation
  that only a game restart cured; this build detects and repairs it.
- **Fixes** for a plugin deadlock during hitches, the crash at game exit, and a crash at start-up on
  some laptops with two graphics chips.
- **OpenXR only**, like the mod (see [Runtime](#runtime-use-openxr)).

The launcher uses it with nothing for you to set up. It is an unofficial build, not a praydog or PureDark build: please report problems with it to us, not
to the UEVR project or to PureDark.

### Stock UEVR

The launcher always uses our build, and since the December 15 game update the launcher is the way to
play (see [No installing by hand](#no-installing-by-hand)). For anyone injecting UEVR themselves, the
minimum is below.

**Minimum: [nightly-01138](https://github.com/praydog/UEVR-nightly/releases/tag/nightly-01138-158232aa0703f39014931a8a2320e0633c3c47d4).
Newer is fine.**

**Anything older will not work**, and this is the one hard rule here. Halo: Campaign Evolved runs a
nonstandard UE 5.5.4 that needs the double-precision view-matrix handling introduced in 01138 —
before that, the scene renders black with a working HUD. That is a floor, not a ceiling.

**Newer nightlies and forks work in practice.** 01138 is what the mod is *developed against*, so it
is the safest answer if something is behaving oddly and you want to remove a variable. But later
nightlies (01139 among them) and PureDark's **AFW** fork are in regular use with this mod, including
by the people who build it. Being on one of those is not a red flag and is not the first thing to
suspect when something breaks.

If you do hit a problem, the version is worth *mentioning* — the mod logs it at startup, so it is
already in your `log.txt` — but please do not assume it is the cause and reinstall on that basis.

## Install

1. From this repo's **Releases** page, download `HaloCEVR-Launcher-0.97.1.zip`.
2. Unzip **all** of it into a folder of its own, for example `C:\Games\HaloCEVR`, and keep that
   folder: the launcher runs from it every time. Not inside the game's folder or inside
   `%APPDATA%\UnrealVRMod\` (the launcher refuses to run from either).
3. Open `HaloCEVRLauncher.exe` in that folder. It is not code-signed yet, so Windows may show
   *Windows protected your PC*: click **More info**, then **Run anyway**.
4. Check that **Game installation** shows your copy of the game. The launcher finds the Steam and the
   Xbox app copies by itself; **Browse** picks one it did not find.
5. Connect your headset and start the app you play through (SteamVR, Virtual Desktop, Quest Link...),
   then press **Launch**.

The first time, Launch installs the mod and then starts the game. The game enters VR as it starts,
so there is no injecting by hand and no waiting at the main menu. While the game is in VR, the same
button quits it.

> **If the game hangs or closes while it starts**, tick **Wait for the main menu before entering VR**
> under the Launch button and launch again. The game then opens flat: at its main menu (never
> mid-mission), press **Enter VR** in the launcher, or Ctrl+Shift+F9.

The launcher's other tabs hold the troubleshooting and performance guides, buttons to open the mod's
folders, **Export Config** / **Import Config**, and UEVR's own settings for this game (**Game
Settings**).

### What the launcher does on your PC

- **It installs the mod into `%APPDATA%\UnrealVRMod\HaloCampaignEvolved\`**, the folder UEVR uses
  for this game. If that folder already holds another version of the mod, or a mod with files you
  changed, it asks first. Installing **renames** the old folder to
  `HaloCampaignEvolved.replaced-<date>-<time>` beside it and never deletes it. A tick box carries
  your settings and calibration across into the new install; see [Updating](#updating-install-every-release-fresh)
  for why that is a convenience and not a guarantee.
- **It writes nothing into the game's folder.** It starts the game without the game's anti-cheat,
  with the game's own `-noeac` option: the Steam copy by starting the game's own program (Steam must
  be running and signed in), the Xbox app's copy through Windows, in two starts (see
  [Known issues](#known-issues)). Then it puts
  UEVR into it with `HaloCEVRInject.exe`, a small helper beside UEVR's files that
  loads only UEVR's own files from its own folder, and only into Halo: Campaign Evolved.
- **It needs no administrator rights, no installer and no registry changes.** Its own log and
  settings (`HaloCEVRLauncher.log`, `HaloCEVRLauncher.settings.json`) stay in its own folder, and
  **Export Config** saves to `%APPDATA%\UnrealVRMod\ExportedConfigs\`.
- **It only goes online when you ask it to**: **Check for updates**, or opening the version list.
  It downloads only from this repo's releases on GitHub, checks every download against the checksum
  GitHub publishes for it, and installs nothing that does not match.

### No installing by hand

Since the December 15 game update, the launcher is the way to play. The game has to be started
without its anti-cheat before UEVR can go in, and the launcher does that for you, on both the Steam
and the Xbox app copies. The mod and our UEVR build come inside the launcher's zip, so releases no
longer attach them as separate downloads.

## Multiplayer with MJOLNIR Core

[MJOLNIR Core](https://mjolnircore.com) by devnull9090 is a separate mod that adds multiplayer to the
game: lobbies, game modes and maps. This mod plays alongside it in the same game. Neither one contains
or changes the other.

1. Install MJOLNIR Core with [its own launcher](https://mjolnircore.com/download).
2. Start the game with **our** launcher, as always. MJOLNIR comes up by itself.
3. Host or join a match from MJOLNIR's lobby.

**On the Xbox app / Game Pass copy too, start the game from our launcher, not from MJOLNIR's.** It needs
v0.97.1 or newer. See [the steps](docs/PLAYING_ONLINE.md#mjolnir-core-with-the-xbox-app--game-pass-copy).

Hold left Y with your left hand near your head for the scoreboard, and press left X there to talk. More
in [Playing Online](docs/PLAYING_ONLINE.md#multiplayer-matches-with-mjolnir-core). Please report VR problems in
MJOLNIR matches to us first, not to MJOLNIR.

## Updating: install every release fresh

**With the launcher:** press **Check for updates**, then **Install update**. It downloads the new
release and installs it fresh: your current profile folder is renamed and kept, as above, and the new
one starts clean. Leave **Also update this launcher from the selected version** ticked so the launcher moves to the same
release. You can also download the new `HaloCEVR-Launcher-<version>.zip` from the Releases page and
unzip it into an empty folder; on first Launch it offers the same fresh install.

Every release is built and tested as a fresh install, and that is how we recommend you run it.

Why: installing over the top only *adds and overwrites* — it never removes anything. Files a later
release retired, settings that changed meaning, and leftovers from older experiments all stay in the
folder and keep applying. A profile that has been updated in place several times is not a profile
anyone has tested.

**You can try to keep your settings, but we can't guarantee they carry over.** The launcher's tick
box copies these across for you, or copy them yourself from the renamed folder into the new one:

| File | What it holds |
|---|---|
| `halo_vr_user.cfg` | every setting you have changed |
| `halo_vr_calib.cfg` | your calibration |
| `halo_vr_weapons.cfg` | per-weapon adjustments |
| `halo_vr_handposes.json` | your edited hand poses |
| `halo_vr_vehcams.json` | your vehicle cameras, if you edited them |
| `halo_vr_reloads.json` | how each weapon reloads by hand, including your per-weapon reload calibrations |
| `halo_vr_restposes.txt` | the resting pose of any weapon the mod has none built in for, as learned in play (it learns it again if deleted) |
| `data\Controls Presets\` | the controls presets you saved |

Settings get added, renamed and re-tuned between releases, and a value measured against an older
build can leave you worse off than the new defaults. So treat restoring them as a convenience, not a
guarantee: **if anything feels off after putting them back, delete them and use the shipped defaults**
— that is always a valid state, and recalibrating takes under a minute. With the launcher, that is
**Install** again with the tick box cleared.

If you would rather not think about it: install fresh, restore nothing. Release notes still call out
anything that specifically invalidates a setting or a calibration.

## Uninstall

Delete the `%APPDATA%\UnrealVRMod\HaloCampaignEvolved\` folder, and the launcher's own folder. Also
delete any `HaloCampaignEvolved.replaced-...` folders the launcher set aside in
`%APPDATA%\UnrealVRMod\`, and the `ExportedConfigs` folder there if you exported configs and no
longer want them.

If — and only if — you registered the OpenXR layer by hand under the v0.4.0–v0.4.2 instructions
(see [Crisp reticule and waypoints](#crisp-reticule-and-waypoints)), run
`apilayer\Unregister-XrApiLayer.ps1` from inside that folder **before** deleting it. That
registration is the one thing this mod ever put outside its own folder, and the script is the way to
take it back out. If you have already deleted the folder, unzip the launcher's zip anywhere and run the
script from its `ModFiles\apilayer` folder with `-All`.

## Required game settings

| Setting | Value | Why |
|---|---|---|
| Frame generation | **Off** | Interpolated frames fight the VR reprojection |
| Motion blur | Off (recommended) | Comfort |
| HDR | Off (recommended) | UI compositing artifacts |

## Runtime: use OpenXR

**The launcher always starts UEVR on OpenXR, and the shipped config selects it too, so a fresh
install needs nothing from you.** OpenXR asks Windows' *default* OpenXR runtime for your headset, so
the app you play through (SteamVR, Virtual Desktop, Quest Link) must be that default; if the
launcher says VR did not start because no headset was found, see
[Troubleshooting](docs/TROUBLESHOOTING.md#the-launcher).

**OpenVR is not supported.** The game still runs on it, but much of the mod is missing: the Aim
Frame zoom (you get the older lens on the gun), the crisp reticule, the waypoint markers, the
text notes, the HUD's separate heights and the whole-view black screens all need OpenXR, and your controller buttons come through mapped wrong, so the control
layout below won't match what your controllers do. The mod says so: a panel under UEVR's screen at
the main menu, and an `OPENVR IS NOT SUPPORTED` line in `log.txt`. The usual cause is an older install, or a UEVR frontend with a runtime selected from another game.

To fix it, use this release's launcher, or set this in
`%APPDATA%\UnrealVRMod\HaloCampaignEvolved\config.txt`:

```
Frontend_RequestedRuntime=openxr_loader.dll
```

OpenXR does have one trade-off worth knowing: losing session focus (the SteamVR dashboard, an overlay
app, a remote-desktop connection) stops controller poses updating until the game has focus and input
again — see [Known issues](#known-issues). That's an annoyance; wrong button mappings are a blocker.

## Crisp reticule and waypoints

**On by default, with nothing to set up.** The reticule and the mission waypoints are drawn by your
headset's own compositor instead of being painted into the game's scene. Halo's exposure and
tonemapping apply to everything *in* the scene — a crosshair drawn there dims on a bright beach and
blows out in shade — but the compositor receives these *after* all of that image processing, so they
stay readable everywhere, and a waypoint is never hidden behind a wall.

Reaching that stage of the pipeline takes an **OpenXR API layer**, which ships in the profile's
`apilayer\` folder. The mod switches it on for the game's own process as it loads, so there is
nothing to register and nothing is written outside the mod's folder.

- The layer checks which program it is in the moment it starts, and in anything that is not Halo it
  does nothing at all — no interception, no work, no files written.
- To go back to drawing them in the world, set `xrlayer=0` (reticule) and `xrlayernav=0`
  (waypoints) in `halo_vr_user.cfg`. `xrlayer=0` also puts the HUD back in one piece and black
  screens back on the game's 2D picture. Setting the environment variable `HALOVR_LAYER_DISABLE=1`
  stops the layer loading at all.
- **Run the game normally, not as administrator.** In an elevated program the OpenXR loader ignores
  the layer path the mod hands it, so that ordinary software cannot inject code into elevated
  software, and you get the in-world reticule instead.

**How to tell whether it's working:** a `halo_vr_layer.log` file appears in the `apilayer` folder the
first time the layer loads into the game.

> **Registered the layer by hand under the v0.4.0–v0.4.2 instructions?** That registration is no
> longer needed. Run `apilayer\Unregister-XrApiLayer.ps1` once (right-click → **Run with
> PowerShell**) to remove it. It removes only what it added and leaves other software's OpenXR layers
> alone.

## Controls (Quest-style controllers)

| Input | Action |
|---|---|
| Right controller aim | Weapon aim (the game's aim follows it) |
| Left stick | Move, relative to where you look |
| Right stick **up** | Sprint (`mapdpadshift=1` makes right stick up the d-pad shift on the left stick again) |
| Left stick **click** (tap) | Switch grenade, frag or plasma. Rebind it under Controls > Action buttons; `bindgswitch=0` makes the click sprint again. The click also stays sprint while right stick up is not (the "Fewer gestures" preset) |
| Right stick left/right | Snap turn |
| Hand **near your head** | Right stick becomes the d-pad (turning, crouch and sprint pause until you lower the hand):<br>**D-pad up** — Flashlight<br>**D-pad right** — Switch grenade<br>**D-pad left** — Equipment<br>**D-pad down (hold)** — Drop weapon |
| Right stick **down** | Crouch |
| Right stick **click** | Melee — or squeeze a grip and swing that hand (either hand; `meleegrip=0` to swing without the grip). Zoomed with the sniper or beam rifle, it steps the zoom, as in the flat game |
| Right trigger | Fire |
| Left grip | Grip the weapon two-handed — put your hand where you'd hold its front (see [How to zoom](#how-to-zoom)); the controller buzzes when it takes hold. With [manual reload](#configuration): grip at your belt to take a fresh magazine or shell, grip a magazine in the gun to hold it (on weapons that need it, the reload button then releases it), and grip the slide, pump or charging handle to rack it |
| Left trigger | Throw grenade — or, while gripping two-handed, zoom: **tap** to zoom and stay zoomed (tap again for the next zoom level or to zoom out), **hold** to zoom while held (see [How to zoom](#how-to-zoom)). While your left hand holds something for a reload it throws no grenade, and on a magazine gripped in the gun it releases it |
| Right grip | Reach over your right shoulder and squeeze to switch weapons; over your left shoulder or at your right hip to put the weapon away and free your hand (squeeze there again to bring it back) |
| Left / right grip, **dead in co-op** | Switch which player you watch (the game's d-pad up and down; `deadgripswitch=0` to turn it off) |
| Right A | Jump |
| Left Y | Switch weapon — with your left hand near your head, hold it for the **scoreboard** instead (`scorehead=0` to turn it off) |
| Left Y + right B together | **Pause**, and the same again resumes from the pause menu (`pausechord=0` to turn it off) |
| Left X | Equipment / overshield — with your left hand near your head, **voice chat** on, and again for off; the game's voice chat must be set to push to talk (`voicehead=0` to turn it off) |
| Right B | **Tap:** reload — with manual reload on (the default) a tap drops the magazine (on some weapons it unlocks it or lifts the cover; on the shotgun it does nothing, shells come from your belt). On weapons set up for it, a tap with a loaded magazine just seated and the slide locked back releases the slide instead. **Hold:** the game's interact, weapon swap and get-into-vehicle, as quick as in the flat game (a press longer than 250 ms, `reloadhold`, is never a tap). A weapon without a manual reload, or `reloadvr=0`, leaves B entirely to the game. Pressed with left Y: **pause**. In menus: **Back** |

### How to zoom

Zooming needs **both hands on the weapon**:

1. Put your left hand where you'd really hold the front of the weapon, and squeeze the **left
   grip**. Where that is depends on the weapon:
   - **Rifles:** just forward of your firing hand, under the barrel, where a foregrip would be.
   - **Weapons with an off-centre front handle** — the rocket launcher, sentinel beam, beam rifle,
     spike rifle, shotgun and flak cannon: the handle itself, not the barrel. The mod ships where
     each of those handles sits and moves the grab spot onto it.
   - **Pistols and other one-handers, and the SMG:** cup the gun at or just under your firing hand.
     The grip is there for zooming; these keep one-handed aim.

   The controller buzzes when it takes hold. Nothing is drawn to show the grip is in reach unless
   you pick a **Grip guide style** (the Weapons page's Advanced settings, `grabguidemode`). If a
   weapon's handle isn't where the mod expects, record it once with **Calibrate weapon grip** (see
   [Custom calibration](#custom-calibration)).
2. **Tap or hold the left trigger.** Halo's own zoom appears on a large frame on your aim line, the
   **Aim Frame**, with the weapon's real magnification, zoom levels, art and sound.
   - A quick **tap** zooms and stays zoomed. Tap again to step to the next zoom level (sniper rifle
     and beam rifle) or to zoom out.
   - A longer **hold** zooms while you hold it and zooms out when you let go.
   - On those two, the right stick click also steps the zoom while zoomed, as in the flat game.

Without the grip, the left trigger throws a grenade instead, so a zoom that "won't open" usually
means the grip hadn't taken hold yet. Letting go of the grip also ends the zoom.

On the Halo VR menu's **Weapons** page, under **Zoom**: untick **Tap to stay zoomed, hold to zoom
while held** (`zoomtaphold=0`) to zoom only while the trigger is held, as the flat game does.

**The older lens.** The Aim Frame needs the headset-drawn layer on OpenXR (see
[Crisp reticule and waypoints](#crisp-reticule-and-waypoints)). On OpenVR, with `xrlayer=0`, or if
the frame can't take the zoom, a magnified lens rises on the gun instead, while you hold the
trigger. Untick **Aim Frame Zoom** (`scopeframe=0`) to always use the lens. Only the lens uses
**How the zoom trigger works** (`scopehold=0` taps it open and shut), **Zoom with the left
trigger** (`scope`) and the **Old lens zoom** settings under Advanced, such as `scopezoom`. The menu
shows those only while the lens is what zooms.

If zooming never works, check that **Two-handed aiming** is on (`twohand=1`, the default) on the
**Weapons** page of the **Halo VR** menu (see [Configuration](#configuration)). An older
`halo_vr_user.cfg` carried across from a previous release is the usual reason for it to be off.

The mod ships with a working calibration out of the box — try it as-is first. If the weapon doesn't
sit right in your hand, or shots don't land where you're pointing, see **Custom calibration** below.

## Controls in vehicles and turrets

Getting into a vehicle seat or a mounted turret gives you **the mod's own vehicle cameras**, and
**you aim the vehicle with your hand**. Both are on by default, and each has its own switch.

- **Cameras.** Every seat has a list of cameras to step through: at your seat, at the Chief's head,
  or behind and around the vehicle. Each camera has **tethering modes**: in *Untethered* only your
  head turns your view (the comfortable one), and the *Tethered* modes turn your view with the
  vehicle as well. A short note in front of you says which vehicle, camera and mode you are in
  whenever it changes; anything that turns your view is shown in yellow.
- **Hand aim.** The vehicle aims where your controller points, with a ring showing where the
  vehicle itself is aiming as it catches up. In a driver's seat pointing also steers, because Halo
  steers a vehicle toward where it aims. The right stick turns your view.

| Input | Action |
|---|---|
| Your aiming hand | Aim the vehicle — and steer it, in a driver's seat |
| Left stick | Drive — throttle and steering |
| Right stick | Turn your view |
| Left Y | Next camera |
| Left X | The camera's next tethering mode |
| Left X or left Y, held a second | Reset the view: lined up with the vehicle, your head back on the camera's point |
| Left stick click | Switch that seat between aiming with your hand and aiming with the stick |
| Left grip | Switch seat |
| Right grip | Hard brake |
| Right A | Banshee trick — flip/roll (still the hard brake in ground vehicles) |
| Left trigger (hold) | Handbrake — the sharp, quick turn. **In passenger seats: switch weapon** |
| Right trigger | Fire |
| Right stick click | Banshee: drop the bomb. **Seraph: switch between its cannon and its bombs** (the right trigger fires both) |
| Head | Free look, as always. Left Y + right B still pauses, and left Y or X with your left hand near your head is still the scoreboard and voice chat |

Good to know:

- **The left stick click is remembered per seat**, along with your last camera and tethering mode,
  in `halo_vr_vehcams_last.txt`. A seat switched to the stick is aimed with the right stick, as on
  a gamepad. Delete the file with the game closed to start every seat from its defaults again.
- **The right stick turns your view smoothly** (120 degrees a second, whatever your on-foot turn
  setting), and the view stays where you leave it. `vehstick=2` gives the stick back to the game.
- **In a passenger seat** you keep your own weapons, so the left trigger switches weapon there
  (left Y is the camera). `vehpassswap=0` gives both back to the game.
- **In the Seraph** the game switches weapons on left Y, which is the camera here, so the switch is on
  the right stick click. `vehweaponswitch=0` gives both back to the game.
- **The left grip and the passenger trigger must be let go once after you sit down** before they
  act, so one held while boarding does nothing.
- **The opening Pelican ride** is left to the game's own camera.
- **Don't want the camera panel?** Untick **Camera readout** on the Halo VR menu's **Vehicles**
  page, or set `vehcamreadout=0`. `xrtext=0` turns off every text panel.
- **The panel needs the headset-drawn layer** ([Crisp reticule and waypoints](#crisp-reticule-and-waypoints)),
  so on OpenVR, or with `xrlayer=0`, the cameras work but nothing is shown when they change.
- **Cutscenes and deaths** still use the game's own camera and gamepad controls. That switch is
  automatic — the mod works it out from the game's camera leaving first person, so standing on foot
  with no weapon keeps motion controls. If you ever find a case it misses, please report it; as a
  stopgap you can add `stickforce=1` to `halo_vr_user.cfg` (the key is documented in
  `halo_vr_dev.cfg`) to force gamepad controls on, and remove it to go back to automatic.

### Make the cameras your own

The cameras live in `halo_vr_vehcams.json`, next to your settings file. It is yours: the mod writes
it once, from its built-in cameras, and never touches it again. Edit it while you sit in a vehicle
and a saved change applies within a couple of seconds; a mistake leaves the cameras you had and
tells you what is wrong. A vehicle whose built-in cameras came in a later release than your file (the
Seraph) uses them without your file being changed; an entry of your own for it takes over. The file
opens with its own guide to every setting, and
`halo_vr_vehicle_mesh_reference.txt` beside it lists each vehicle's part names for hiding parts of
the vehicle (`hideMeshes`) and its bone and socket names for placing a camera on a moving part
(`origin`). **Delete `halo_vr_vehcams.json` to get the built-in cameras back.**

### The game's own vehicle camera and controls

Prefer vehicles the way the game ships them? Untick **Vehicle cameras** on the Halo VR menu's
**Vehicles** page (`vehtp=0`). Getting into a seat then switches the mod to classic gamepad controls with the game's
own chase camera, and motion aim steps aside until you get out:

| Input | Action |
|---|---|
| Right stick | Aim and swing the camera (the game's own vehicle look) |
| Left stick | Drive — throttle and steering |
| **Either grip** | Hard brake |
| Right A | Banshee trick — flip/roll (still the hard brake in ground vehicles; either grip also brakes) |
| Left trigger (hold) | Handbrake — the sharp, quick turn |
| Right trigger | Fire |
| Head | Free look, as always |

To keep the cameras and only give up hand aim, untick **Aim vehicles with your hand** (`vehaim=0`):
every seat then starts out aimed with the right stick, and the left stick click still switches a
seat to your hand.

## Configuration

Your settings file is `%APPDATA%\UnrealVRMod\HaloCampaignEvolved\halo_vr_user.cfg` (created on
first run). Every available setting — with comments and its default — is listed in
`halo_vr_user_reference.txt` next to it (the on/off switches of the Experimental features are the
exception: those are on the menu's Experimental page): copy the keys you want into your file, remove the
leading `#`, set your value, save. It applies live while you play (~2 s), and the file is yours —
nothing the mod does rewrites it. (A new release is installed fresh, and your old folder is renamed
and kept; the launcher's tick box can carry this file across: see
[Updating](#updating-install-every-release-fresh).) The important knobs:

| Key | Default | Meaning |
|---|---|---|
| `aimmesh` | 0 | Optional geometric ring at the aim point (off; the game's own crosshair now shows in colour) |
| `aimmeshcr/cg/cb` | blue | Ring colour, if `aimmesh=1` (RGB 0–1) |
| `aimmeshscale` | 0.14 | Ring size |
| `aimreticuledist` | 500 | How far away the reticle floats when you aren't aiming at anything, in cm |
| `aimwidget` | 1 | Host the game's own crosshair (with hit marker) at the aim point |
| `aimwidgetgain` | 5 | Brightness of the hosted crosshair (multiplies with `aimwidgettint`). Unlit UI is scaled down by the scene's exposure, so it needs lifting back; lower it if the crosshair blooms |
| `hudhide` | 0 | Hide the game's original flat crosshair |
| `turnmode` / `snapdeg` | 1 / 45 | Snap turn on, 45° per step (`turnmode=2` for smooth turning) |
| `scopeframe` | 1 | Zoom on the Aim Frame, the game's own zoom on your aim line (0 = the older lens on the gun) |
| `zoomtaphold` | 1 | Tap to stay zoomed, hold to zoom while held (0 = zoomed only while held) |
| `scope` | 1 | The older lens on the gun, used when the Aim Frame isn't |
| `scopezoom` | 16 | The older lens's magnification |
| `xrlayer` / `xrlayernav` | 1 / 1 | Draw the reticule / waypoints with the headset's compositor (0 = draw them in the world) |
| `hudtopheight` / `hudbottomheight` | -12 / -21 | Height of the HUD's top and bottom parts, in percent of the HUD's height; negative = lower, 0 / 0 = the HUD in one piece |
| `viewfade` | 1 | The game's black screens and fades cover your whole view (0 = only its 2D picture) |
| `cutscenesize` | 0.75 | Size of the cutscene screen (1.0 = edge to edge) |

[`halo_vr_user_reference.txt`](profile/halo_vr_user_reference.txt) is the full player-facing
catalog — organised by concern, safe to explore, and refreshed by every release, so newly added
settings always appear there. Your `halo_vr_user.cfg` stays short: just the keys you chose to
change — which is also what makes it the one file worth keeping a copy of across releases.
**Deleting it resets every setting to the built-in defaults** (a fresh template regenerates on
the next launch), and that is a perfectly good place to be.

**Prefer menus?** Open the UEVR overlay (Insert on the keyboard, or press both
thumbsticks). With the UEVR build that comes with the mod, one quick press of both thumbsticks opens it
at once, and the next press closes it. Each press also recenters your view to the way you are looking.
Both can be changed on the menu's **Controls** page, under **This menu**: hold the sticks to open it
instead, or leave your view alone. With that build it opens on the **Halo VR** page. With any other
UEVR, or if you have moved to another page, pick **Halo VR** at the bottom of the overlay's left
column (under LuaLoader; if it isn't listed, tick **Show Advanced Options**). The menu also shows
on your monitor while it is open, so you can use it there with the mouse and keyboard.

- **Pages.** Quick setup (the settings most players change first), Comfort, Height,
  Controls, Weapons, Manual reload, Crosshair and HUD, Vehicles, Calibration, Graphics and performance,
  Troubleshooting, Experimental and Support. Each page shows the settings players usually want, with
  a line of help under each, and keeps the fine tuning in a closed **Advanced settings** section at
  its foot. Point at a setting for its full description.
- **Troubleshooting**: frame rate, injection, motion controls and what to send with a bug report,
  with the link to ask for help at its foot.
- **Search.** The box at the top finds any setting by name, help text or everyday words ("bigger
  crosshair", "fps"). Words can come in any order; `"quotes"` keep words together, `-word` leaves one
  out and `OR` finds either. Each result is the setting itself, so you can change it right there, or
  press **Go to** to open its page with it highlighted. Typing needs a keyboard (the one at your
  desk works while the menu is open).
- **Controls presets** (Controls page, and Quick setup). Pick a whole control layout at once:
  **Default**, **Seated** (roomscale and physical crouch off, view raised to Chief's height) or
  **Fewer gestures** (buttons instead of swing melee, holsters and manual reload, and the d-pad on
  the left stick while you hold right stick up, instead of reaching for your head). Change anything
  and the menu says so, with **Undo changes**. Choosing one of these three, or undoing back to it,
  replaces your rebinds and gesture tuning but leaves your holster and belt spots where you put them.
  Save your own as a preset: each is a file in the profile's `data\Controls Presets` folder, so you can
  share it (copy your presets out before a fresh install). A preset holds your whole control scheme:
  turning, roomscale, crouching and every button (all on the Controls page), the two-handed, zoom,
  melee and holster settings (Weapons), your holster and belt spots, the manual reload switches and
  vibration, and the vehicle seat controls. Never your calibration, crosshair or graphics. A saved
  preset keeps the values you saved even when an update changes a default.
- **Action buttons** (Controls page): put crouch, melee, reload, equipment,
  grenade or the d-pad shift on a button of your choice. Press **Rebind**, close the menu, then press
  the button: it records what your controller actually sends.
- **Manual reload**: its switches and a few basics, then **Calibration**, numbered in the order you
  set a weapon up (belt spot, the magazine in your hand, grab zones, the charge handle, the
  magazine's animations, sounds), then **Advanced**. Hold the weapon you are setting up; each button
  arms one calibration and the steps show in your headset.
- **Calibration**: the calibration gestures as buttons, no keyboard needed. Arm one, close the
  menu (controllers don't reach the game while it's open), line your controller up, then **right
  trigger saves & finishes** or **left trigger saves & re-arms** for another pass. Triggers won't
  fire your weapon while a calibration is armed. With the older lens in use, its placement is armed from
  here too. The resets back to the shipped fit are at the foot of the page.
- **Experimental**: early previews, every one off until you switch it on: a wrist HUD with the
  motion tracker, a grenade throw on grip release, ForceTube gunstock kicks, a vehicle seat camera
  and more, contributed by [blindcowboy24](https://github.com/blindcowboy24). They are works in
  progress and may break things or feel unfinished.

A setting you changed is marked with a cyan bar and gets a **Reset** button, each page in the list
shows how many of its settings you changed, and **Reset this page to defaults** at the foot of a page
takes the whole page back (it never touches your calibration). Changes save to `halo_vr_user.cfg`, exactly as a hand
edit would, and apply within a couple of seconds. While a calibration or a rebind is armed, the top
of the menu says so. The developers' research settings are on a **Developer** page that shows only
if you switch it on under Support; leave them alone unless troubleshooting asks. Drag the overlay
bigger and the page list moves into a column beside the page.

This ships as `scripts/halo_vr_settings.lua` and needs nothing extra: UEVR's built-in Lua
scripting loads it automatically.

The defaults themselves are built into the plugin — there is no shipped settings file to hand-edit
or lose. Two other files do ship next to yours:

- `halo_vr.cfg` now holds **only the shipped weapon calibration**. Don't edit it — recalibrate
  instead (see [Custom calibration](#custom-calibration)); your results go to separate files of your
  own that override it.
- [`halo_vr_dev.cfg`](profile/halo_vr_dev.cfg) is the catalog of internal tuning, research and
  diagnostic knobs — including the aim-drive tunables — every line commented out. **Leave it alone
  unless you know exactly what you are doing**: wrong values there can wreck performance or aim.
  Troubleshooting may ask you to uncomment a key in it; the everyday diagnostics, like `perflog=1`
  for a stutter report, are in the player catalog instead. Updates overwrite it, so experiments
  never linger.

## Custom calibration

The shipped calibration was measured on **Quest Touch controllers**, so it encodes one particular set
of hardware and one particular way of holding it. It's a starting point, not a universal fit — try
the mod as-is first, and expect to want this section if you're on different controllers.

If the visual weapon doesn't sit right in your hand, these calibrations let you match the mod to your
own hardware and grip. They run in-mission, **persist across sessions** once set, and are armed from
the **Halo VR** menu's **Calibration** page (see [Configuration](#configuration)): arm one, close the menu, line
up, then **right trigger saves & finishes** or **left trigger saves & re-arms**.

Two keyboard keys also calibrate directly, without arming anything: **`Page Down`** captures the held
weapon's barrel line, and holding **`Delete`** places the scope lens (both described below). They only
respond while the game window is in front, so typing in another window can't set them off — but a
stray press while you're in the game will save, so if a fit suddenly changes, that is the first
thing to suspect.

| Panel button | Calibration | Workflow |
|---|---|---|
| **Calibrate weapon pose** | **Pose-match** (grip) | Line your controller up with the frozen on-screen weapon, then save. This aligns the weapon's grip to how you actually hold your controller. |
| **Calibrate weapon pose — THIS WEAPON only** | **Per-weapon pose** | The same gesture, stored as an adjustment for the weapon in your hands. Every other weapon keeps the global fit. |
| **Calibrate weapon grip (off-centre handles)** | **Front handle** | Click it and the weapon freezes. Put your support hand where that weapon's front handle really is, then click **SAVE grip**. Only the two-handed hold changes. |
| **Place the zoom lens: this weapon only** / **every weapon** | **Lens placement** (the older lens; the buttons show with `scopeframe=0`) | The lens stays visible while either is armed. Hold `Delete`, move the lens to where you want it on the gun, then release. With the per-weapon trim armed it's stored for the weapon in your hands; otherwise it's stored for every weapon — including when you hold `Delete` without arming anything. |

**Aim needs no calibration.** Shots follow the weapon's own barrel. If a particular weapon still
shoots off its barrel for you, hold it steady where it should point and tap `Page Down` to capture
that weapon's barrel line; it's remembered from then on.

Do the weapon pose first — it sets where the weapon sits. If a calibration ever feels off, just repeat
it — the latest one wins.

**Reset your play area first, and calibrate standing where you normally play.** With the default
settings this is automatic: roomscale walks Chief to wherever you stand, so your eye stays with the
place the game thinks you are. It matters if you've turned roomscale off (`roomscale=0`) without
turning the head leash on (`hmdleash=1`). Then your eye can be metres from where the game thinks
you are, and the mod bends your aim to compensate —
so calibrating from over there measures your grip through that correction instead of measuring your
grip. Recentre, calibrate from your neutral position, and the result is exact and stays correct
wherever you wander afterwards. If you skip this, the fit will be a little noisier; nothing is
broken, it's just not as good as it could be.

**One global fit, adjusted per weapon.** The global calibration is what every weapon starts from,
which is why the original calibration was done on the magnum: a middle-of-the-road result beats one
that's perfect on a pistol and wrong on a rocket launcher. Where a particular weapon still sits
wrong, hold that weapon and store an adjustment for it alone with the per-weapon calibration.

### Where your calibration is stored

Calibrations write to two files next to the config:

```
%APPDATA%\UnrealVRMod\HaloCampaignEvolved\halo_vr_calib.cfg     (the global fit, captured barrel lines)
%APPDATA%\UnrealVRMod\HaloCampaignEvolved\halo_vr_weapons.cfg   (per-weapon adjustments, front handles)
```

They override the shipped calibration in `halo_vr.cfg`. Keeping them separate is deliberate: a new
release brings a fresh shipped calibration, and your measured fit stays a file of your own that you
can keep, drop, or recapture.

**To go back to the shipped calibration, delete `halo_vr_calib.cfg` — and `halo_vr_weapons.cfg` to
clear every per-weapon adjustment.** Neither is part of the download, so there's no original copy to
restore, and deleting one simply lets the shipped defaults apply again. `halo_vr_calib.cfg` only
appears once you've calibrated; `halo_vr_weapons.cfg` is created on first launch as an empty
template listing the weapon names, and comes back that way if you delete it.

Once you have a calibration you like, copy those files somewhere safe, along with `halo_vr_user.cfg`
if you've changed settings. They're small, plain text, and yours — as are `halo_vr_handposes.json`
and `halo_vr_vehcams.json` if you edited them; everything else can be re-downloaded. That copy is
what lets you *try*
carrying your fit into the next release, which we recommend installing fresh
([Updating](#updating-install-every-release-fresh)); if the restored fit feels wrong on a new build,
delete it and recapture rather than fighting it.

## Reporting a problem

The quickest way to send everything we need is one zip, made for you:

- **In the launcher (preferred):** open the **Report a Problem** tab, say what went wrong, and press
  **Create report**. This works even when the game will not start or never gets into VR.
- **In VR, from the game:** open the UEVR overlay, pick **Halo VR**, then **Support** >
  **Report a problem**.

Both make the same zip in `%APPDATA%\UnrealVRMod\HaloCampaignEvolved\reports\`: what you wrote,
your logs and settings, and a short description of your PC, with your Windows user name, PC name
and account numbers taken out. Nothing is sent anywhere. Post the zip in the
[Flat2VR Discord thread](https://discord.com/channels/747967102895390741/1513840962546434158) or attach it to a
[GitHub issue](https://github.com/MOTYSHIZ/HaloCampaignEvolved_UEVR/issues), and say whether you play
on Steam or the Microsoft Store / Game Pass.

## Known issues

- **Game Pass / Microsoft Store: the game starts twice, and VR comes on a few minutes after Launch.**
  The Xbox app's copy only runs while Windows holds a fresh licence for it, and a licence comes only
  from a normal start, which runs the anti-cheat. So the launcher starts the game the usual way, waits
  for the licence, closes that game, then starts it again without its anti-cheat and puts VR into it
  about 40 seconds later. It explains each step as it goes. An anti-cheat error on the first start,
  or that game closing by itself, is expected. Offline play does not need to be switched on. This has
  been tested on a PC where the anti-cheat refuses the first start; where the first start plays
  normally, it has not been tried yet. If the first start does not close by itself, the launcher asks
  you to close it.
- **Sudden 3DoF (frozen hands) that recovers when you press something.** Three separate causes, all
  with the same symptom:
  1. **Motion controllers going to sleep.** If you set the controllers down or hold still long
     enough — a long cutscene, a pause in the menus — they sleep to save battery and stop reporting
     poses, so your weapon freezes in place. Move or press something to wake them. Most likely to
     bite during cutscenes, exactly when you're least likely to be moving.
  2. **UEVR retiring idle controllers** after its own inactivity timeout. The mod raises this to its
     maximum (100 s) via `vrinactivity`, which covers the common case.
  3. **Loss of session focus on OpenXR** — the SteamVR dashboard, an overlay app, or a remote-desktop
     connection stops controller poses updating at the runtime level. Give the game focus and press
     something to recover. Though this doesn't always appear to work. Any feedback on reliable fixes are welcome.
- **Buttons mapped wrong?** You're on the OpenVR runtime. See [Runtime](#runtime-use-openxr) for the
  one-line fix.
- **Your hands are invisible until you pick up your first weapon.** Motion aim and turning work
  normally while you're unarmed — but you won't see arms. With no weapon in hand the game never
  builds a first-person arm pose at all, so there is nothing for the mod's arm solver to drive;
  what the game does draw is a T-pose, which in VR would sit right in front of you. Once you have a
  weapon, putting it away over your shoulder keeps your hands visible.
- **The older lens (`scopeframe=0`):** its lighting can differ from the scene around it, because it
  leaves Lumen lighting out for performance (`scopelumen=1` brings it in at a real GPU cost). It can
  also jump out of place after shooting or reloading: switch weapons, then close the lens and open
  it again.
- **A very quick duck can leave Chief crouched** after you stand back up, because the game's
  controller crouch is a toggle by default. Duck again to stand him up, or turn on the game's
  **Hold to crouch** controller setting.
- **Right after a system recenter**, physical crouch can press or release for up to a second while
  the mod re-measures your floor.
- **Auto height needs the headset-drawn reticule on OpenXR.** With it switched off (`xrlayer=0`),
  auto height can't find your real floor, so it follows your eye level instead and physical crouch
  stays off.
- **PureDark's AFW build of UEVR: doubled reticle and waypoint markers.** 0.6.x drew them doubled
  there. 0.7.0 reworked how the mod handles AFW's alternating eyes, and we now test with our
  own AFW build, but we can't promise it is fixed on yours. If they still double, set `xrlayer=0`
  and `xrlayernav=0`, and please tell us.
- **Vehicles:** the first time you board a vehicle in a session can hitch once. Rarely, after
  spawning into a vehicle from a checkpoint, the cameras sit in the wrong place; get out and back in.
  The vehicle cameras were developed on the Steam version and have not been tried on the Microsoft
  Store / Game Pass version: if vehicles misbehave there, `vehtp=0` gives the game's own camera and
  controls back, and please tell us.
- **MJOLNIR Core:** the first campaign level loaded after a MJOLNIR match can put you in the wrong
  place; load it again. If MJOLNIR offers an update at the main menu, its **Update and restart**
  starts the game again without VR: choose not now, update from MJOLNIR's own launcher, then press
  Launch in ours. The Microsoft Store / Game Pass copy works with MJOLNIR from v0.97.1, but we have
  only tried matches there on our own, with no other players.
- **Fades to black** can show faint lines at the edges of the game's 2D picture while you
  turn your head.
- **Entering VR sometimes fails.** The game either hangs while UEVR goes in, or comes up rendering
  **only one eye** once a mission is entered. **[Our UEVR build](#our-uevr-build-recommended), which
  the launcher uses, addresses the hang.** If it still happens, quit the game (the launcher's **Quit game**, or Task Manager) and
  launch again — it's intermittent, and a retry normally works. If it keeps happening, tick **Wait
  for the main menu before entering VR**. As far as we
  can tell this is a UEVR issue rather than a mod bug: the hang has been observed with the plugin
  removed from the profile entirely, and stereo rendering is UEVR's own hook, which this mod never
  touches.
- Putting the game into VR mid-mission is unreliable — expect rendering glitches or a hang. Enter VR
  as the game starts (the launcher's default) or at the main menu.

More in [docs/TROUBLESHOOTING.md](docs/TROUBLESHOOTING.md).

## Building from source

C++ under `src/`, built with MSVC against the UEVR plugin SDK — no CMake, no other dependencies:

```powershell
scripts\build.ps1 -SdkPath <path-to-a-praydog/UEVR-checkout>
```

Every `.cpp` under `src/` is compiled automatically, so **adding a file needs no build-script edit**.
`scripts\build.ps1 -Deploy` also installs the DLL into your live profile, and `scripts\package.ps1`
assembles the mod zip that goes inside the launcher package (`scripts\package-launcher.ps1`).

The OpenXR API layer that draws the crisp reticule and waypoints is a separate DLL under
`apilayer/`, built by `scripts\build-apilayer.ps1`. It needs nothing but the Windows SDK and the
OpenXR headers vendored in the repo — no UEVR checkout — and `scripts\package.ps1` builds it for you.

Full instructions, the source layout, and the conventions for splitting a new module out of
`Plugin.cpp` are in [COMPILING.md](COMPILING.md). **Contributions welcome** — the code is being
split by feature to make that easier.

## Credits

**Special thanks to [elliotttate](https://github.com/elliotttate)** — for hosting the Flat2VR
community, without which none of this work would have found the people who made it possible, and for
writing **CutsceneDetectionPlugin**, which this profile bundled up to v0.4.1 to handle cutscene
comfort (disabling decoupled pitch and camera offsets around cutscene camera cuts). That plugin is
his work, not ours — and this mod's first cutscene handling (the flattened cutscene view,
`cutscene2d`) followed the approach his plugin pioneered. Since v0.4.2 the mod presents cutscenes
itself, so the plugin is no longer bundled.

He also started this mod's **Player IK**: the arms are posed through Halo's own first-person arm
skeleton by a route ported from his project, and everything the arms do here was built on top of
that start.

**Special thanks to [praydog](https://github.com/praydog/UEVR)** — for UEVR itself, which every one
of these projects stands on, for the nonstandard 5.5.4 fix that had this game rendering in VR within
days of its release, and for the plugin SDK this mod is written against. Hail to the king.

**Special thanks to [devnull9090](https://github.com/devnull9090)** — for
[MJOLNIR Core](https://github.com/devnull9090/mjolnir-core), the multiplayer this mod plays alongside.

**Special thanks to [blindcowboy24](https://github.com/blindcowboy24)** — My main direct contributor to the project! He's responsible for many neat feature additions and fixes (per-weapon calibration, directional melee including the left-hand directional melee, over the shoulder holster, and more on the way). 
Unparalleled patience and politeness in his manner of contribution, with great communication and flexibility in direction. Honestly wasn't expecting this kind of big help. Can't thank you enough, bro!

The vehicle cameras added in 0.7 stand on his work too: they know you are in a seat from his seat
detection, hide your body with his hider, and take several of their safeguards (which mesh is the
vehicle, one view for both eyes) from his seat camera. 

- **[Pande4360](https://github.com/Pande4360) and [deterministicj](https://github.com/deterministicj)** — For welcoming me into the Flat2VR community as a modder and providing useful learning/community resources!
- **[pancreations / Halo-MCC-VR](https://github.com/pancreations/Halo-MCC-VR)** — a reference for
  Player IK, and the design of the older scope pane. Code adapted from his MIT-licensed project is
  credited at the point of use.
- **[LunchAndVR](https://www.youtube.com/@LunchAndVR)** — For creating the community UEVR profile this
  configuration descends from, and for bundling elliotttate's cutscene plugin with it, which is how
  this project found it. Also for reporting the periodic microstutter fixed in 0.1.2, and — more
  usefully than the report itself — for pinning it to *this* profile rather than his own. That one
  observation is what turned an open-ended performance hunt into a search of our own plugin, where
  the cause turned out to be two full object-array sweeps burning ~5% of game-thread time.
- **ShadowNK** — for the field report and logs on 0.2's movement direction. Those logs exposed that
  the mod's recorded memory addresses were measurements of one specific game build — silently wrong
  on any other — and drove the move to verified, self-reporting address resolution that can survive
  game updates. Exactly the kind of report that makes the mod better for everyone.

### Referenced mod credit

Techniques taken directly from these projects, and where they ended up:

- **[HaloCampaignEvolved-UEVR](https://github.com/elliotttate/HaloCampaignEvolved-UEVR)**
  (elliotttate) — a **separate, independently developed** Halo: Campaign Evolved UEVR project,
  running in parallel with this one. Studied with his permission. Two projects, two sets of trade-offs — worth
  looking at directly rather than assuming this one supersedes it.
- **[OblivionVR](https://github.com/Pande4360/OblivionVR)** (Pande4360) — the widget-component
  construction sequence from `Profile/scripts/VRHud.lua`: deferred creation, with the material and
  blend mode set *before* registration. That sequence is what makes hosting the game's own crosshair
  possible, and it was solved here only after finding it solved there. Credited again at the point of
  use in `src/Reticule.cpp`.
- **[uevrlib](https://github.com/jbusfield/uevrlib)** (jbusfield) — its reticule module is the model
  for how the world-space reticule is built, including the bounds-scale fix that stops small widget
  components being frustum-culled; its widget-lifecycle handling informed ours. uevrlib is itself a
  community effort, and its own credit should carry across to here — it names **Pande4360, qwizdek,
  markmon, DJ, Mutar, CJ117, Ashok, Rusty Gere, lobotomy, letmein and Lukasblaster** as having
  provided code, ideas and inspiration.

#### Studied while building this

No code from these is used, but each was read closely enough to change how this mod is written, and
that's worth saying out loud:

- **[Dead Island 2 VR](https://github.com/Ashmwell/DeadIsland2VR)** — a model for composing a VR
  profile out of library modules rather than one monolithic script.
- **[SH2R-UEVR](https://github.com/praydog/SH2R-UEVR)** — the reference for getting aim right on a
  title that fights you, and the clearest example of the "fix the aim, not the mesh" doctrine.
- **[stalker2-uevr](https://github.com/praydog/stalker2-uevr)** — how to test VR mod logic without
  launching the game.
- **[AtomicHeart-UEVR](https://github.com/praydog/AtomicHeart-UEVR)** — hand-rolled VR feature work
  and comfort options, useful precisely because it does not lean on a framework.

## License & Disclaimer

Licensed under the **MIT License** — see [LICENSE.md](LICENSE.md). Fork it, build on it, ship it;
just keep the copyright notice. Note that the UEVR plugin SDK this builds against is praydog's and
carries its own terms, which is why it is fetched at build time rather than vendored here.

This is an unofficial fan project, not affiliated with or endorsed by Microsoft, Xbox Game Studios,
or Halo Studios. It distributes **no game assets** — only configuration, original code and original
art. (Releases up to v0.4.1 also bundled elliotttate's community cutscene plugin,
`plugins\CutsceneDetectionPlugin.dll`, credited above, which is his work rather than ours and so
isn't covered by this project's MIT licence.) Halo is a trademark of Microsoft Corporation.

### AI Usage

Claude Code was used extensively in the development of this.

I share sentiments when it comes to how AI has ruined many spaces and has so many more ethical
problems. Not going to make excuses, it's become a daily use tool in my professional work. It's a
crazy powerful development tool and I wouldn't have been able to do this nearly as quickly without
it.

Totally understandable if AI usage here is too "fly in the soup" for you, and honestly, respect to
that.

For Software Engineering, I don't consider it to be the same kind of issue as with art, as we are
constantly building off of "stolen" and open-source work anyways. Engineering is very
results-oriented, while for the arts the personal journey part of it is more essential for the
individual and shape of the end work.

### Support
If you feel inclined to support me, please feel free to at:
- Patreon: https://patreon.com/cw/NitsuJack
- Ko-fi: https://ko-fi.com/nitsujack
- YouTube: https://youtube.com/@nitsujack7720
