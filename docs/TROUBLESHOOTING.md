# Troubleshooting

The in-game **Halo VR** menu has a **Troubleshooting** page too: frame rate, injection, motion
controls and what to send with a bug report, with the link to ask for help at its foot. If UEVR's menu
opens on a different page, pick **Halo VR** at the bottom of its left column (if it isn't listed, tick
**Show Advanced Options**).

## Install

**Nothing the mod does is happening — no motion controls, and changing settings has no effect.**

Before anything else, confirm the plugin actually loaded. Near the top of `log.txt` you should see
UEVR load it, followed by the mod's own banner and the UEVR build it is running on:

```
[PluginLoader] Loaded ...\UnrealVRMod\HaloCampaignEvolved\plugins\halo_vr.dll
[Halo-CampE-UEVR] Halo: Campaign Evolved VR  v0.97.0  (halo_vr.dll)
[Halo-CampE-UEVR] UEVR backend: tag=... branch=... commit=...
```

If `Loading plugins...` is followed by **no `Loaded` lines at all**, the plugin is not installed, and
nothing else in this document applies — a profile can look completely correct in the UEVR frontend
while `plugins\` is empty. In the launcher, press **Install** under **Mod version**.

Searching `log.txt` for `Halo-CampE-UEVR` is the quickest form of this check: no matches means the
mod never ran, whatever else the log says.

Do **not** read anything into `[PluginLoader] Created directory for plugins` — UEVR logs that line on
every launch, including ones where the plugin loads perfectly. It is not evidence of a missing folder.

**I'm installing a new release over an older one.**

The launcher does this for you: its **Install update**, and the first Launch of a new launcher, rename
the old profile folder and install the new release fresh. Installing over the top only adds and overwrites files, so anything an
earlier version left behind stays and keeps applying, and that mixed folder is not what any release
was tested as. If the mod behaves oddly right after an update, this is the first thing to rule out.

The launcher's tick box *Keep my settings and calibration* carries your own files across
(`halo_vr_user.cfg`, your calibration files and your saved controls presets), but that is
a convenience and not a guarantee: settings change between releases, and an old value can behave
differently on a new build. If anything feels wrong after restoring them, delete them and use the
shipped defaults.

**I have the Game Pass / Microsoft Store version.**

It is supported. Since the December 15 game update the launcher starts the Xbox app's copy twice:
once the usual way, so Windows gives the game its licence, then again without its anti-cheat
(`-noeac`), which is the start VR goes into: see *The Xbox app's copy starts twice* under [The launcher](#the-launcher).
UEVR names the profile folder after the game's program, which is `HaloCampaignEvolved.exe` in both
copies, so both use `%APPDATA%\UnrealVRMod\HaloCampaignEvolved\` and nothing needs renaming.

The two builds are genuinely different binaries, so if something misbehaves on only one of them,
please say which store you play on when you report it.

## The launcher

**Windows says "Windows protected your PC" when I open the launcher.**
That is SmartScreen: the launcher is not code-signed yet, and Windows warns about any new program
without a signature. Click **More info**, then **Run anyway**. If you want to check the download
first, compare `HaloCEVR-Launcher-<version>.zip` with the SHA-256 GitHub shows for it on the release
page.

**Windows says I must install .NET to run it.**
The launcher needs Microsoft's **.NET Desktop Runtime**, version 6 or newer, x64. Click **Yes** in that
message to go to Microsoft's download page, install it, and open the launcher again.

**"This copy of the launcher is incomplete or damaged", or "Cannot start HaloCEVRInject.exe".**
The launcher checks every file of its folder against its own list when it starts. A file is missing
or changed, and the usual reason is an antivirus that quarantined one, most often
`UEVR\HaloCEVRInject.exe` (the small helper that puts UEVR into the game) or `UEVRBackend.dll`.
Tools that put code into another program are exactly what antivirus heuristics look for. Restore the
file from quarantine, or allow the launcher's folder, and start the launcher again. If that does not
help, download the zip again and unzip **all** of it into an empty folder: opening the exe from
inside the zip without unzipping does not work.

**"The launcher is inside UEVR's own folder" / "The launcher is inside the game's folder."**
Move the launcher's whole folder somewhere of its own, for example `C:\Games\HaloCEVR`, and run it
from there. Inside `%APPDATA%\UnrealVRMod\` a fresh install would rename the launcher aside along with
the old profile, and inside the game's folder a game update or uninstall would remove it.

**"Halo: Campaign Evolved was not found."**
The launcher looks for the copies Steam and the Xbox app have installed. Press **Detect** after
installing the game, or **Browse** and pick the game's folder (the one that has `Meteorite` in it). A
copy that neither Steam nor the Xbox app lists shows as **Other**: the launcher starts its program
directly, but only the Steam and Xbox app copies are tested and supported.

**"Steam did not finish starting within 2 minutes."**
Since the December 2026 update the launcher starts the game's own program with `-noeac`, the game's
switch for playing without Easy Anti-Cheat, so Steam itself no longer starts the game. Steam still
has to be running and signed in, and the launcher starts it if it is not. Start Steam, sign in, then
press **Launch** again.

**"VR did not start: your headset was not connected."**
UEVR found no headset, so the game is running flat. Press **Quit game**, then check that the headset
is connected and the app you play through (SteamVR, Virtual Desktop, Quest Link) is running, and
launch again. If it was connected, the usual cause is Windows' default OpenXR runtime being a
different app from the one you play through: see
[The game injects, but nothing shows in the headset](#injection) below for how to change it.

**"VR did not start, so the game is running without it."**
Press **Quit game** and launch again. If it keeps happening, the reason is in `log.txt`: on the
launcher's **Files and Help** tab, press **Open Global Directory**, then open the `HaloCampaignEvolved`
folder.

**"The game closed while it was starting" / the game hangs while it starts.**
Close it (the launcher's **Quit game**, or Task Manager), tick **Wait for the main menu before entering
VR** under the Launch button, and launch again. The game then opens flat: at its main menu, never
mid-mission, press **Enter VR** in the launcher, or Ctrl+Shift+F9.

**An error that ends "If the game runs as administrator, close it and start it normally."**
A program that is not elevated cannot put UEVR into one that is. Turn off *Run as administrator* for
the game (and for Steam, if you set it there), then launch again. The launcher itself never needs
administrator rights.

**"A different version of the mod is installed."**
The profile folder holds another release, or files you changed. **Install** renames that folder to
`HaloCampaignEvolved.replaced-<date>-<time>` and installs this release fresh; nothing is deleted.
**Keep what I have** launches with the folder as it is, and the launcher stops asking until it
carries a different release.

**The Xbox app's copy starts twice, or shows an anti-cheat error first.**
Expected. The Xbox app's copy runs only while Windows holds a fresh licence for it, and only a normal
start gets one. So the launcher starts the game the usual way first, waits for the licence (up to a
few minutes), closes that game, then starts it again without its anti-cheat. An anti-cheat error, or
the first game closing by itself, is part of the first start. Leave the anti-cheat's window alone if it
stays open: the second start can need it, and the launcher closes it for you later. A second
`HaloCEVRLauncher.exe` in Task Manager is part of this too, and goes away by itself. VR comes on about 40 seconds after the
second start is up: stay at the title screen or main menu until then. Offline play does not need to
be switched on. If the first game does not close by itself, the launcher asks you to close its window.

**The launcher says it is moving MJOLNIR aside, or MJOLNIR's files are missing from the Xbox app's copy.**
The first of those two starts runs the anti-cheat, and the game must not have another mod's files in it
then. So the launcher moves them to a folder named `HaloCEVR - mods set aside` and the date, beside the
game's folder, and puts them back before the second start. If it was cut short, open the launcher again
with the game closed: it puts them back, though it first waits a few minutes if that first start may
still be coming up. If you installed MJOLNIR again in the meantime, the new files
stay in the game and the old ones stay in that folder, which you can then delete.

**Windows or the Xbox app says "This game is already running", but no game is open.**
Something the game left behind is still running, usually its crash report window. Close that message and
the crash report window, then press **Launch** again: the launcher closes a leftover crash report by
itself first. If the message comes back, end `CrashReportClient.exe` and `start_protected_game.exe` in
Task Manager, or restart the PC.

**The launcher says Windows is showing an Xbox message.**
Windows asks something before it starts the Xbox app's copy, in a window of its own that can sit behind the
others. Answer it and the launch goes on. The usual one is "Looks like you're signed in on another device":
**Sign in here** can sign you out there, so first make sure nobody is playing on it.

**The Xbox app's copy does not start from the launcher.**
Don't start it from the Xbox app or the Start menu and then press **Enter VR**: started that way it
runs Easy Anti-Cheat, and the mod must never be put into it. The Xbox app's copy needs the Xbox app
signed in, and on its first start it can ask you to sign in, in the game's window. If the second start
closes by itself within its first half minute, press **Launch** again. Otherwise
tell us what the launcher said in the Discord thread.

**Matchmaking (Firefight Quick Play) says protected multiplayer is unavailable.**
Expected: the launcher starts the game without its anti-cheat (`-noeac`), and the game refuses its
protected online play then. The campaign, co-op, serverless Firefight and MJOLNIR Core matches work; see
[Playing Online](https://github.com/MOTYSHIZ/HaloCampaignEvolved_UEVR/blob/main/docs/PLAYING_ONLINE.md).

**Since the December 15 game update, an older launcher cannot put the game into VR.**
Launchers before 0.95.1 start the game with Easy Anti-Cheat. Update the launcher: **Check for
updates**, with **Also update this launcher from the selected version** ticked.

**"GitHub is limiting requests from your network right now."**
Updates use GitHub's public list of releases, which allows a limited number of requests an hour. Try
again later, or press **Release page** and download the new `HaloCEVR-Launcher-<version>.zip` yourself.

## Vehicles

**Vehicles feel different since 0.7, and I want the old camera and controls back.**
From 0.7 a vehicle seat gives you the mod's own cameras, and the vehicle aims where your controller
points. On the **Halo VR** menu's **Vehicles** page, untick **Vehicle cameras** (`vehtp=0`) for the game's own chase
camera with gamepad controls, or untick only **Aim vehicles with your hand** (`vehaim=0`) to keep the
cameras and aim with the right stick. In a single seat, clicking the left stick switches between
hand and stick aim. See [Controls in vehicles and turrets](../README.md#controls-in-vehicles-and-turrets).

**My view turns with the vehicle and it is uncomfortable.**
You are in one of a camera's *Tethered* modes. Press left X to step back to *Untethered*, where only
your head turns your view; the note that appears shows anything that turns your view in yellow.

**The left grip no longer brakes in a vehicle.**
It switches seat now, because left X steps the camera's tethering mode. The right grip still brakes.
`vehseatgrip=0` puts the seat switch back on left X and the brake back on both grips.

## Injection

**The game hangs when I inject.**
See [the game hangs while it starts](#the-launcher).

**Injection failed even though I did it at the main menu.**
It happens, and it is intermittent rather than a setup problem. Two shapes:

- the game **hangs** during injection and never reaches VR, or
- it comes up **rendering only one eye**.

Same remedy for both: close the game (the launcher's **Quit game**, or Task Manager) and launch
again. A retry normally works, and nothing needs
reconfiguring in between.

If one eye keeps coming up black, check that UEVR's own **Native Stereo Fix** is off (UEVR's
**Unreal** page, under **Native Stereo Fix**). The mod ships it off; with it on, one eye can go black.

**For the hang, use our UEVR build.** The launcher always does: it fixes the
causes we found for it, and injecting has been far more reliable with it — see
[Our UEVR build](../README.md#our-uevr-build-recommended) in the README. If you are on stock UEVR,
switching is the first thing to try.

This is a **UEVR-side problem, not a mod bug**, on the evidence we have. The hang has been seen with
the plugin removed from the profile entirely, so it happens with no mod code loaded at all; and
stereo rendering belongs to UEVR's hook, which this plugin never touches — it only starts once
stereo is already running. Its signature in `log.txt` is `Hooked DirectX 12` followed by
`Received frontend command: 2` and then silence, with no further plugin lines.

If you can reproduce either reliably — especially a sequence that triggers it every time — that is
worth reporting upstream to UEVR rather than here.

**On an AMD Radeon card, the game crashes or freezes the moment the headset picture starts.**
The game's crash reporter says `Interfaces.CopyCommandList->Close() failed` with `E_INVALIDARG`, or
the game stops responding at its main menu as soon as VR starts, every time. We have one report of
this so far, on an RX 9070 XT. The likely cause is the game's own **FSR** upscaler, which is the
game's usual choice on AMD cards, running with two eyes. **This is not confirmed yet**: we test on
NVIDIA cards, where the game uses DLSS, so we have never seen FSR run in VR. Things to try, in order:

1. **Set the game's upscaler to TSR.** Start the game from Steam without the launcher, so it runs
   flat. Under Settings > Graphics, set **Upscaler** to **TSR** (Unreal's own upscaler), then quit and
   launch through the launcher again. Or edit the setting by hand: open
   `%LOCALAPPDATA%\Meteorite\Saved\Config`, then the folder named with a long number, and in
   `HaloLocalGameUserSettings.ini` change the line **Upscaler=FSR** to **Upscaler=TSR**.
2. If it still crashes, turn off AMD Software's FSR 4 upgrade (override) for Halo: Campaign Evolved.
3. If it still crashes, go back to the AMD driver you had before.

Whatever the result, please send a report from the launcher's **Report a Problem** tab, saying what
you tried. It is what will confirm or rule out this cause.

**The game injects, but nothing shows in the headset (most often on the Microsoft Store / Game Pass version).**
UEVR asks Windows' default OpenXR runtime for your headset. If that default is not the app you play
through, the runtime has no headset to offer: `log.txt` says
`Could not create openxr system: XR_ERROR_FORM_FACTOR_UNAVAILABLE`, and the mod's lines keep
repeating `hmd not active`. Both copies are started with the Windows default runtime, so check it
whichever version you have. A common case: Meta Horizon Link (the Oculus app) is the default,
but you play through Steam Link or Virtual Desktop.

The launcher says *VR did not start: your headset was not connected* in this case. Close the game
(UEVR cannot switch runtimes in a running game), make the app you play through the default OpenXR
runtime, then launch again:

- **SteamVR** (Steam Link, or Virtual Desktop / Quest Link played through SteamVR): SteamVR Settings →
  OpenXR → *Set SteamVR as OpenXR Runtime*.
- **Virtual Desktop's own runtime (VDXR)**: choose it as the OpenXR runtime in the Virtual Desktop
  Streamer app.
- **Quest Link / Air Link**: in the Meta Horizon Link app, Settings → General → OpenXR Runtime, set it
  as active.

When it works, the `OpenXR system Name:` line in `log.txt` names the runtime the game is using.

**UEVR says the runtime failed / SteamVR's compositor never starts.**
Check which OpenXR runtime is Windows' default (the entry above) before assuming SteamVR is broken — a
mismatch between it and what is actually running looks exactly like a corrupt install.
On a SteamVR-only setup, an OpenXR selection has been seen to leave `vrcompositor` never starting.
That is the one case where trying `Frontend_RequestedRuntime=openvr_api.dll` in the profile's
`config.txt` is worth it — but OpenVR is not supported: the control layout comes through wrong, and
the Aim Frame zoom, the crisp reticule, the waypoint markers, the text notes, the HUD's separate
heights and the whole-view black screens are missing (the mod shows a panel saying so at the main menu). Treat it as a diagnostic rather than a fix, and report
it. **OpenXR is the supported runtime**; see the README's runtime section.

**My antivirus flags the DLL, or the launcher's `HaloCEVRInject.exe`.**
Injection tooling is exactly what AV heuristics look for. Verify your download against the SHA-256
GitHub shows for it on the release page; if it matches, restore the file and add an exclusion for its
folder, or build from source yourself.

## In VR

**Motion controls never worked at all — the gun ignores my hand from the moment I load in.**

**Try this first: press a trigger or a face button once, in game.** UEVR withholds real controller
poses until it has observed controller *input*; waving a controller is not enough to start it. This
is the single most common cause and it costs nothing to rule out.

The mod logs UEVR's controller state whenever it changes:

```
[Halo-CampE-UEVR] VR STATE CHANGE: hmd_active=1 using_controllers=0  <-- controllers dropped: ...
```

`using_controllers=0` means UEVR is not handing the mod controller poses right now. Before your first
button press that is expected — it is exactly what the press above fixes. If it drops to 0 in the
middle of play, you are looking at the frozen-hands problem below, and a press brings it back.

If controllers read 1 and the gun still ignores you, `log.txt` can tell you whether poses are
arriving at all. About every 20 seconds it logs a line like:

```
[Halo-CampE-UEVR]   rig: travel=0.000m rigOff=(0.0,0.0,0.0)cm ...
```

`travel` is the furthest your hand got from its resting point during that window. **Wave your hands
about, then check the most recent few:** varying, non-zero numbers mean poses are live and the
problem is elsewhere (calibration, or the mod standing down — see the vehicle and stick-mode notes
in the README). `0.000` throughout, or the *same* number repeated exactly, means the poses are frozen
and nothing the mod does downstream can help. It only updates while you are on foot with a weapon,
so it reads 0 in a vehicle or a cutscene whatever your hands are doing.

**My hands suddenly freeze (3DoF) but buttons still work — pressing something fixes it.**
Three known causes:
1. The controllers themselves going to sleep after you hold still or set them down — a long
   cutscene is the usual trigger. Move or press something to wake them.
2. UEVR's motion-controls inactivity timeout. The mod raises it to its maximum (100 s) at startup,
   but the ceiling is UEVR's, not ours.
3. On the **OpenXR** runtime, losing session focus (opening the SteamVR dashboard, an overlay app,
   remoting into the PC) stops controller poses updating at the runtime level. Give the game focus
   and press something to recover. OpenVR is not exposed to this, since it sources poses from the
   compositor — but the mod does not support OpenVR (wrong control layout, and much of the mod
   missing), so this is a known trade-off rather than a reason to switch.

**My view is at the wrong height, or Chief crouches when I sit down.**
Auto height (on by default) measures your head above your real floor. Standing straight puts your view
at Chief's eyes, never above them, and your view follows your head down from there. Earlier releases
used your full real height, which put most players above his eyes, so your view can be lower than you
remember. Physical crouch crouches Chief whenever your head drops below about 80 to 85% of your standing
height. Both assume you play standing, so sitting down reads as a crouch.

- **Playing seated:** on the **Halo VR** menu, pick the **Seated** controls preset, or set **How you
  play** to **Seated** on the **Height** page (`heightmode=seated`), or untick **Physical
  crouch: duck to crouch** (`heightcrouch=0`).
- **The height feels off:** press **Calibrate height** (at the top of the **Height** page), close the
  menu, and stand up straight for a moment.
- **The view is too low:** on the **Height** page, raise **Highest view** (`heightcap`, in game
  centimetres above Chief's eyes). `heightcap=-1` takes the limit off and gives you your full real
  height, as in earlier releases. It works while **How you play** is **Standing**.
- **Switching between standing and seated mid-session:** change **How you play** to match, then
  calibrate again. Your standing height is only ever raised, never lowered, so a standing
  measurement still applies after you sit.
- **Chief stays crouched after a very quick duck:** the game's controller crouch is a toggle by
  default. Duck again, or turn on the game's **Hold to crouch** controller setting.
- **Right after a system recenter,** physical crouch can press or release for up to a second while
  the mod re-measures your floor. That settles on its own.
- **Auto height never seems to measure anything on OpenXR:** it needs the headset-drawn reticule
  (`xrlayer=1`, the default) to find your real floor. With it off, auto height follows your eye
  level instead and physical crouch stays off.

If the weapon or aim still feels offset after changing stance, recentre through your runtime's
play-area reset (SteamVR: long-press the system button, or Settings → Play Area).

**Aim feels laggy or overshoots on fast sweeps.**
With the shipping aim this should not happen — pointing is written directly into the game, 1:1,
with no control loop to lag or overshoot, and your in-game sensitivity setting has no effect on it.
If it does: check `log.txt` for `DEV OVERRIDES ACTIVE` (a leftover experiment in `halo_vr_dev.cfg`
may have switched the aim path), and try deleting `halo_vr_user.cfg` to rule out a stale setting.
Only the fallback stick-steer path (`aimdirect=0`) has feel tuning — `ffgain`, `dgain`, `dead` in
`halo_vr_dev.cfg` — and only that path is affected by in-game sensitivity.

**The ring reticule is missing at mission start.**
The ring is off by default (`aimmesh=0`); this only applies if you turned it on. Its material
streams in a few seconds after spawn and the mod rebinds automatically. If it never appears, check
`log.txt` for `reticule mesh asset` / `textured reticule` lines.

**The ring reticule disappeared after a game update.**
Most likely the game moved or removed an asset, not a bug in the mod. The ring is not shipped art —
it is built from two assets inside the game's own content, named by path in `halo_vr_dev.cfg`
(uncomment a key there to point it elsewhere):

```
aimmeshpath=StaticMesh /Game/FX/Meshes/Primitives/Torus/SM_Torus_ThinDense_01.SM_Torus_ThinDense_01
aimmeshparent=/Game/FX/Meshes/Debug/Materials/MI_Arrow.MI_Arrow
```

If a patch renames or strips either, the ring stops appearing. `log.txt` will show the load failing
rather than nothing happening. `MI_Arrow` is the likelier casualty — it lives under a `Debug/` path,
which is the sort of content a shipping patch removes.

Workarounds, in order of preference: point `aimmeshparent` at another material the game still has;
or set `aimmesh=0` (its default) in `halo_vr_user.cfg` and rely on the hosted crosshair
(`aimwidget=1`), which depends on no fixed asset path. Please report the game version if you hit
this — the built-in default should be changed to whatever survives.

**The reticle/ring is the wrong colour or too big.**
`aimmeshcr/cg/cb` and `aimmeshscale` in `halo_vr_user.cfg`, live.

**Zoom won't work.**
Zooming needs both hands on the weapon: put your left hand where you'd really hold the front of
the gun — the foregrip on a rifle, the front handle on weapons like the rocket launcher and sentinel
beam, just under your firing hand on a pistol — and squeeze the left grip until it takes hold (the
controller buzzes), then tap or hold the left trigger. Without the grip, the left trigger throws a
grenade. If a weapon never takes hold where you naturally hold it, record its handle with
**Calibrate weapon grip** on the Halo VR menu's **Calibration** page.

- **Check two-handed aiming.** `twohand=1` is the default; an old `halo_vr_user.cfg` carried over
  from a previous release is the usual reason for it to be off.
- **A tap zooms and stays zoomed.** Tap again to step to the next zoom level or to zoom out, or hold
  the trigger to zoom only while held. `zoomtaphold=0` gives the flat game's hold-only zoom.
- **You get a lens on the gun instead of the Aim Frame.** The Aim Frame needs the headset-drawn
  layer on OpenXR (see the next section). On OpenVR, with `xrlayer=0`, or with **Aim Frame Zoom**
  unticked (`scopeframe=0`), the older lens takes its place. The lens also needs **Zoom with the
  left trigger** (`scope=1`, the default) on the **Weapons** page.

**Y at my head no longer pauses.**

Since 0.97 it is the scoreboard, while you hold it. Press left Y and right B together to pause, and
again to resume. To have the old way back, set `pausehead=1`; the scoreboard then gives way to it.

If Y at your head still pauses, a controls preset saved before 0.97 switched it back on: untick **Y at
your head pauses instead** on the menu's **Controls** page, then save the preset again.

**The HUD sits lower than it used to, or in two parts.**

Since 0.97 the top and bottom of the HUD each have their own height, a little lower by default. Set
them on the menu's **Crosshair and HUD** page. **Put the parts back together** there (or
`hudtopheight=0` and `hudbottomheight=0`) gives the HUD of 0.95 back.

**When the game goes black, something looks wrong around the edges.**

The game's black screens and fades cover your whole view since 0.97. `viewfade=0` keeps them on the
game's 2D picture, as before. Please tell us which headset and runtime you use.

**Sticks, triggers and buttons do nothing, or I walk where my hand points (campaign or MJOLNIR Core).**

Older versions of this mod did that when VR started at the main menu with Epic's overlay loaded. Update
to 0.97 or newer. If it still happens, send us your log: its lines with `PAD:` in them say what the
mod found.

**Menus respond to the wrong buttons.**
Menu handling needs `menudetect=1` (default). In menus, right-controller B is Back and the
gameplay remaps are suspended; if a specific menu misbehaves, report which one.

## Crisp reticule and waypoints (the OpenXR layer)

The reticule and waypoints are drawn by your headset's compositor through a small OpenXR API layer
that ships in the profile's `apilayer\` folder. The mod switches it on for the game's own process as
it loads — there is nothing to register — and when the layer is not available the mod falls back to
drawing the reticule in the world.

**The reticule looks dim or washed out, or waypoints hide behind walls — the layer isn't working.**
Check for `halo_vr_layer.log` in `%APPDATA%\UnrealVRMod\HaloCampaignEvolved\apilayer\`. The layer
writes it the first time it loads into the game, so its absence and its presence point in different
directions:

- **No file at all** — the layer never loaded. `log.txt` has an `XRLAYER:` line from the mod saying
  what it did at startup:
  - `HALOVR_LAYER_DISABLE is set` — that environment variable switches the layer off; remove it.
  - `no apilayer\ in the profile` — the layer files are missing. Install the mod again from the launcher.
  - `API layer enabled for THIS PROCESS ONLY` — the mod did its part, so the OpenXR loader declined.
    Most likely the game is running on **OpenVR** rather than OpenXR (the layer only exists on the
    OpenXR side — see *Runtime: use OpenXR* in the README), or it is being run **as
    administrator**, where the loader ignores the layer path by design.
  - No `XRLAYER:` line at all — the plugin itself never loaded; see the top of this page.
- **The file exists** — the layer is loading and the problem is downstream. Send `log.txt` and this
  file together; the mod's log also carries an `[XRBRIDGE]` line saying whether the plugin and the
  layer agreed on a version.

To turn the compositor drawing off and go back to the in-world reticule and waypoints, set
`xrlayer=0` and `xrlayernav=0` in `halo_vr_user.cfg`. `xrlayer=0` also puts the HUD back in one piece and
black screens back on the game's 2D picture.

**I registered the layer by hand under the v0.4.0–v0.4.2 instructions.**
That registration is no longer needed, and it still points at whichever copy of the layer you
registered — possibly an older one than the release you now run. Run
`apilayer\Unregister-XrApiLayer.ps1` once (right-click → **Run with PowerShell**) — it removes only
what it added and leaves other software's OpenXR layers alone. If you have since deleted or moved
the folder you registered from, run it with `-All` from the `ModFiles\apilayer` folder of any copy of the launcher's zip.

**Another VR game started behaving oddly.**
The layer checks which program it is in the moment it starts and does nothing at all outside this
game, and the mod only switches it on inside the game's own process. If you registered it by hand on
v0.4.0–v0.4.2, run `Unregister-XrApiLayer.ps1` as above. You can also set the environment variable
`HALOVR_LAYER_DISABLE=1`, which switches it off everywhere. Please report it either way — the layer
is meant to be inert outside this game.

## Logs

The easiest way to send them is a report zip: the launcher's **Report a Problem** tab (preferred; it
works even when the game will not start), or **Halo VR > Support > Report a problem** in the
UEVR overlay in VR. Either one packs the files below, with your personal details taken out. See
[Reporting a problem](../README.md#reporting-a-problem). If you would rather send files by hand:

Nearly everything the mod does is logged with a `[Halo-CampE-UEVR]` prefix (the layer bridge logs as
`[XRBRIDGE]`) in
`%APPDATA%\UnrealVRMod\HaloCampaignEvolved\log.txt`. Include the tail of that file in bug reports,
and say whether you play on Steam or Game Pass.

The launcher keeps its own log, `HaloCEVRLauncher.log`, in its folder (**Launcher Log** on its
**Files and Help** tab). Attach it too if the problem is in launching or installing.

If the reticule or waypoints misbehave, `apilayer\halo_vr_layer.log` in the same profile folder is
worth attaching too.

## Uninstall

Delete `%APPDATA%\UnrealVRMod\HaloCampaignEvolved\` and the launcher's own folder. Also delete any
`HaloCampaignEvolved.replaced-...` folders the launcher set aside in `%APPDATA%\UnrealVRMod\`, and
the `ExportedConfigs` folder there if you exported configs and no longer want them.

That is everything — **unless you registered the OpenXR layer by hand under the v0.4.0–v0.4.2
instructions**, which recorded one value under `HKEY_CURRENT_USER` pointing at the mod's folder. In
that case run `apilayer\Unregister-XrApiLayer.ps1` before deleting the folder and that value goes
too. If the folder is already gone, unzip the launcher's zip anywhere and run the script from its
`ModFiles\apilayer` folder with `-All`.
