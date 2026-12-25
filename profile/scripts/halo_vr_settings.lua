-- halo_vr_settings.lua -- in-game settings menus for the Halo: Campaign Evolved VR mod.
--
-- One page in the UEVR overlay, "Halo VR" in its left column (uevr.lua.add_script_panel; a UEVR without
-- that draws the same page under Script UI). The mod's own UEVR build opens on it. A header (title, the mod's state, tabs) over five tabs:
--   Controls      the mod's own actions, rebound by capture.
--   Settings      every player-facing setting, one page per catalog section (plus Manual reload);
--                 saves to halo_vr_user.cfg, so changes survive updates and apply in ~2 s.
--   Calibration   buttons for the calibration gestures + resets to the shipped fit. Arming a
--                 gesture hands the finish to the TRIGGERS (see below).
--   Experimental  the feature tiers, each off until switched on.
--   DEV           the internal/research knobs from halo_vr_dev.cfg. Big warning: these can break
--                 things; updates overwrite that file on purpose.
-- The look (palette, sizes, the page list and tab strip) is in "the look" below.
--
-- HOW IT TALKS TO THE MOD. UEVR sandboxes script file access to <profile>/data/, so this
-- script cannot touch the real cfg files. halo_vr.dll bridges on its ~2 s poll:
--   data/halo_vr_user_reference.txt  mirrored player catalog (sections/comments/defaults) READ
--   data/halo_vr_user_mirror.cfg     mirrored halo_vr_user.cfg                            READ
--   data/halo_vr_dev_mirror.cfg      mirrored halo_vr_dev.cfg (catalog + active overrides) READ
--   data/halo_vr_calib_mirror.cfg    mirrored halo_vr_calib.cfg (empty = shipped fit)     READ
--   data/halo_vr_status.txt          plugin status (armed calibration mode; handready)     READ
--   data/halo_vr_status.txt          plugin status (armed calibration mode; refmissing,    READ
--                                    devmissing = that profile file is absent)
--   data/halo_vr_effective.txt       the value each feature switch is RUNNING with, after  READ
--                                    every cfg layer and every dependency rule is applied
--   data/halo_vr_menu_set.txt        command file this script WRITES; the plugin applies it:
--                                      key=value / -key             -> halo_vr_user.cfg
--                                      dev:key=value / dev:-key     -> halo_vr_dev.cfg
--                                      calib:pose|aim|hand|off      -> arm/disarm calibration
--                                      calib:wpnpose                -> arm the PER-WEAPON pose
--                                      calibreset:wpnpose           -> drop the EQUIPPED weapon's
--                                                                      pose delta
--                                      calibreset:pose|aim|hand|scope|all
--                                                                   -> strip/delete calib file
--                                      calibreset:wpnscope          -> drop the EQUIPPED weapon's
--                                                                      scope trim (weapons cfg)
--                                      calib:wpngrip|wpngripoff     -> arm/disarm the support-hand
--                                                                      grip capture (off-centre
--                                                                      handles: rocket launcher)
--                                      calibreset:wpngrip           -> drop the EQUIPPED weapon's
--                                                                      recorded handle
--                                      calibreset:palette           -> delete halo_vr_palette_calib.cfg
--                                      calibreset:palwpn            -> drop the EQUIPPED weapon's
--                                                                      weapon placement capture
-- If the catalog mirror is missing, the plugin is not loaded/current -- the menu says so.

-- One table, not eight locals: Lua allows a chunk 200 locals and this file is near the limit.
local FILES = {
    REF    = "halo_vr_user_reference.txt",
    USER   = "halo_vr_user_mirror.cfg",
    DEV    = "halo_vr_dev_mirror.cfg",
    CALIB  = "halo_vr_calib_mirror.cfg",
    STATUS = "halo_vr_status.txt",
    CMD    = "halo_vr_menu_set.txt",
    EFF    = "halo_vr_effective.txt",
    FEAT   = "halo_vr_features.txt",
    LAYOUT = "halo_vr_layout.txt",
    -- The game's controller layout as the plugin last read it (core/ControlsLayout), parsed in refresh().
    layout = { state = "", notes = {},
               -- What each mask the mod sends DOES, named by action. The plugin publishes these from the
               -- game's default layout (action= lines); this is the fallback until it has.
               actions = { [0x2000] = "Crouch", [0x0080] = "Melee", [0x4000] = "Reload / Use",
                           [0x0200] = "Equipment", [0x0100] = "Throw grenade", [0x0040] = "Sprint" } },
}

-- NOT DRAWN. The fork's weapon placement driver (palettewpn, armdriver 3) is deprecated in favour of
-- the base mod's own arms: its switch, its two capture keys and its calibration resets are left out
-- of every panel. The keys still work from a cfg file. Deleting the driver starts with this list.
local MENU_HIDDEN = { palettewpn = true, palettecalibkey = true, palettewpncalibkey = true, reloadhintlook = true }

-- Developer leftovers in the player catalog: placeholder hand and magazine meshes from before Player IK, the arm-hide
-- internals, the first reload's belt keys, and the calibration-written per-weapon lines. Kept off the player's pages;
-- the Developer page lists them.
local PLAYER_HIDDEN = { handsvr = true, handmesh = true, handscale = true, handoffx = true, handoffy = true,
    handoffz = true, handshowaim = true, magshow = true, magmesh = true, magscale = true, magoffx = true,
    magoffy = true, magoffz = true, armhidebone = true, armhideall = true, armhidemode = true, armkeeppose = true,
    reloadbeltdrop = true, reloadbeltrad = true, reloadjoin = true, reloadnofire = true, reloadcancel = true,
    reloadtimeout = true, wpngrip = true, wpnscope = true, holstergswitchmask = true }

-- Which calibration keys belong to which gesture (mirror of the plugin's own lists) -- used
-- only to show the per-gesture "overridden" state and its 'x'.
local POSE_KEYS = { "calibver", "grip", "gripyaw", "griproll", "dirgrip", "dirgripyaw",
                    "dirgriproll", "diroffx", "diroffy", "diroffz", "offx", "offy", "offz",
                    "pivauto", "pivx", "pivy", "pivz" }
local AIM_KEYS  = { "aimcalibver", "aimoffyaw", "aimoffpitch" }
local HAND_KEYS = { "handfixver", "handfix" }
-- The Delete-key scope placement block. Must match SCOPE_CALIB_KEYS in Config.cpp -- scopemount
-- included: it is what selects the frame the other six are expressed in, so a reset that left it
-- behind would be worse than no reset at all.
local SCOPE_KEYS = { "scopemount", "scopedist", "scoperight", "scopeup",
                     "scoperotp", "scoperoty", "scoperotr" }

-- Players never see raw codes: key-binding and button settings render as named dropdowns, and
-- the file keeps the numeric form. {value, display name} pairs.
local KEY_NAMES = {
    { 0x00, "disabled" },
    { 0x23, "End" }, { 0x24, "Home" }, { 0x21, "Page Up" }, { 0x22, "Page Down" },
    { 0x2D, "Insert" }, { 0x2E, "Delete" },
    { 0x70, "F1" }, { 0x71, "F2" }, { 0x72, "F3" }, { 0x73, "F4" },
    { 0x74, "F5" }, { 0x75, "F6" }, { 0x76, "F7" }, { 0x77, "F8" },
    { 0x78, "F9" }, { 0x79, "F10" }, { 0x7A, "F11" }, { 0x7B, "F12" },
}
local BTN_NAMES = {
    { 0x0000, "disabled" },
    { 0x1000, "A" }, { 0x2000, "B" }, { 0x4000, "X" }, { 0x8000, "Y" },
    { 0x0100, "LB" }, { 0x0200, "RB" },
    { 0x0040, "L3 (left stick click)" }, { 0x0080, "R3 (right stick click)" },
    { 0x0010, "Start" }, { 0x0020, "Back / View" },
    { 0x0001, "D-pad up" }, { 0x0002, "D-pad down" },
    { 0x0004, "D-pad left" }, { 0x0008, "D-pad right" },
}
local function named_lookup(list, v)
    for _, e in ipairs(list) do
        if e[1] == v then return e[2] end
    end
    return nil
end

-- ---------------------------------------------------------------- UI hints (widget shapes only;
-- defaults and grouping come from the catalog files, so a key with no hint still renders).
-- hide = no widget at all (the section text is expected to cover it); textdesc = print the
-- description as plain text above the widget instead of a hover tooltip.
local HINTS = {
    turnmode       = { t = "enum", items = { "0 - off", "1 - snap turn", "2 - smooth turn" }, values = { 0, 1, 2 } },
    snapdeg        = { t = "slider", min = 5, max = 90, int = true },
    smoothdps      = { t = "slider", min = 10, max = 360, int = true },
    turndz         = { t = "slider", min = 0.1, max = 0.95 },
    mapdpadshift   = { t = "bool" },
    mapdpaddz      = { t = "slider", min = 0.2, max = 0.95 },
    maprstickdz    = { t = "slider", min = 0.2, max = 0.95 },
    maprstickdown  = { t = "btn" },
    maprstickup    = { t = "btn" },
    mapfrom        = { t = "btn" },
    mapto          = { t = "btn" },
    mapbtnlog      = { t = "bool" },
    mapmenuback    = { t = "btn" },
    -- Action binds. Shown here too (as dropdowns) so the catalog stays complete, but the
    -- Controls panel's capture is the way these are meant to be set -- see the note there.
    bindcrouch     = { t = "btn" },
    bindmelee      = { t = "btn" },
    bindreload     = { t = "btn" },
    bindscope      = { t = "btn" },
    binddpadshift  = { t = "btn" },
    bindcapturems  = { t = "slider", min = 2000, max = 120000, int = true },
    menusuppress   = { t = "bool" },
    menudetect     = { t = "bool" },
    calibkey       = { t = "key" },
    aimcalibkey    = { t = "key" },
    palettecalibkey = { t = "key" },
    palettewpncalibkey  = { t = "key" },
    hmdleash       = { t = "bool" },
    hmdleashlat    = { t = "slider", min = 0, max = 100 },   -- cm
    hmdleashvert   = { t = "slider", min = 0, max = 100 },   -- cm
    -- Cutscenes. Only the SIZE is a player tunable; cutscenemono is the on/off + diagnostic
    -- modes and is hidden so the menu does not invite flipping the fix off (cfg still can).
    cutscenemono   = { t = "hide" },
    cutscenesize   = { t = "slider", min = 0.25, max = 1.5 },
    menuscreen     = { t = "bool" },
    menupointer    = { t = "bool" },
    viewfade       = { t = "bool" },
    tpbody         = { t = "bool" },
    tpbodybehindhead       = { t = "slider", min = -30, max = 30, needs = { "tpbody" } },   -- cm
    tpbodybehindheadcrouch = { t = "slider", min = -30, max = 60, needs = { "tpbody" } },   -- cm
    cutscenestay   = { t = "bool" },
    aimreticule    = { t = "bool" },
    aimreticuletrace = { t = "bool" },
    aimreticulemaxdist    = { t = "drag", min = 50, max = 100000 },
    aimreticulesurfaceoff = { t = "drag", min = 0, max = 500 },
    aimreticuleminscale     = { t = "drag", min = 0, max = 10 },
    aimreticuleminscaledist = { t = "drag", min = 1, max = 10000 },
    aimreticulemaxscale     = { t = "drag", min = 0.001, max = 20 },
    aimreticuledist       = { t = "drag", min = 100, max = 10000 },
    aimreticuledistveh    = { t = "drag", min = 0, max = 20000 },
    aimreticulescaleveh   = { t = "drag", min = 0.05, max = 5 },
    aimreticulesmoothms     = { t = "slider", min = 0, max = 500, int = true },
    aimreticulesmoothctrlms = { t = "slider", min = 0, max = 500, int = true },
    aimwidget      = { t = "bool" },
    aimwidgetscale = { t = "drag", min = 0.005, max = 5 },
    aimwidgetgain  = { t = "drag", min = 0, max = 1024 },
    aimwidgettint  = { t = "drag", min = 0, max = 1024 },
    hudhide        = { t = "bool" },
    aimmesh        = { t = "bool" },
    aimmeshscale   = { t = "drag", min = 0.005, max = 5 },
    aimmeshcr      = { t = "slider", min = 0, max = 1 },
    aimmeshcg      = { t = "slider", min = 0, max = 1 },
    aimmeshcb      = { t = "slider", min = 0, max = 1 },
    aimtexfile     = { t = "text" },
    scope          = { t = "bool" },
    scoperes       = { t = "drag", min = 128, max = 2048, int = true },
    scopezoom      = { t = "drag", min = 1.05, max = 300, speed = 0.5 },
    scopelenslumen = { t = "enum", items = { "the game's own setting", "none", "same as the main view", "cheaper approximation" }, values = { -1, 0, 1, 2 } },
    scoperes       = { t = "drag", min = 128, max = 2048, int = true },
    scopediv       = { t = "slider", min = 1, max = 8, int = true },
    scopeshape     = { t = "bool" },
    scopecalibkey  = { t = "key" },
    scopecamroll   = { t = "drag", min = -180, max = 180 },
    scopecamlock   = { t = "bool" },
    scopedist      = { t = "drag", min = 10, max = 300 },
    scopesize      = { t = "drag", min = 5, max = 100 },
    scoperight     = { t = "drag", min = -100, max = 100 },
    scopeup        = { t = "drag", min = -100, max = 100 },
    scopebright    = { t = "drag", min = 0, max = 10 },
    scopethresh    = { t = "slider", min = 0.05, max = 1 },
    scopehold      = { t = "bool" },
    scopeframe     = { t = "bool" },
    scopeframesize = { t = "drag", min = 10, max = 170 },
    scopeframestrength = { t = "drag", min = 0.25, max = 8, speed = 0.05 },
    scopeframehudwidth = { t = "slider", min = 0.5, max = 2 },
    scopeframemono = { t = "bool", needs = { "scopeframe" } },
    zoomtaphold    = { t = "bool", needs = { "scopeframe" } },
    zoomtapms      = { t = "slider", min = 80, max = 1000, int = true, needs = { "scopeframe", "zoomtaphold" } },
    -- Rows the generic widget got wrong: armdriver drew as a raw integer over +-1,000,000 (a drag
    -- could swap the arms out), and these floats drew as integer drags because their catalog default
    -- is spelled without a decimal point ("#roomscalegain=4").
    armdriver      = { t = "enum", items = { "the game's own arms", "the older rig route", "Player IK" }, values = { 0, 1, 2 } },
    twohand        = { t = "bool" },
    twohandgrabms  = { t = "slider", min = -1, max = 1000, int = true, needs = { "twohand" } },
    roomscalegain  = { t = "drag", min = 0.1, max = 50 },
    slidezoneback  = { t = "drag", min = -0.2, max = 0.2 },
    slidefireentry = { t = "drag", min = 0, max = 1 },
    reloadanimrate = { t = "drag", min = 0, max = 200 },
    -- Sub-settings of the switchable features (drawn nested under their feature, which greys them
    -- while it is off). `needs` = other settings that must be on for this one to do anything.
    -- Roomscale, auto height and head block are released (Stable) since 2026-09-27, so they are drawn
    -- in User Settings with their own switch first; `needs` greys their settings while it is off.
    roomscale      = { t = "bool" },
    roomscalethrottle = { t = "enum", items = { "through the left stick", "through the Spartan's own movement" }, values = { 0, 3 }, needs = { "roomscale" } },
    roomscalerecenterjump      = { t = "bool", needs = { "roomscale" } },
    roomscalerecenterjumptime  = { t = "slider", min = 0.05, max = 1, needs = { "roomscale", "roomscalerecenterjump" } },
    roomscalerecenterstart     = { t = "bool", needs = { "roomscale" } },
    roomscalerecenterstarttime = { t = "slider", min = 0.05, max = 1, needs = { "roomscale", "roomscalerecenterstart" } },
    roomscalerecenterwalk      = { t = "bool", needs = { "roomscale" } },
    roomscalerecenterwalkspeed = { t = "slider", min = 10, max = 300, needs = { "roomscale", "roomscalerecenterwalk" } },   -- cm/s
    wristhudplacement   = { t = "enum", items = { "On the wrists", "On the weapon" }, values = { 0, 1 } },
    heightcal      = { t = "bool" },
    heightmode     = { t = "choice", items = { "absolute", "seated", "eyes" }, needs = { "heightcal" } },
    heightsrc      = { t = "enum", items = { "automatic", "OpenXR stage", "OpenVR standing", "headset pose only" }, values = { 0, 1, 2, 3 }, needs = { "heightcal" } },
    heightsample   = { t = "enum", items = { "one still window", "continuously", "only when asked" }, values = { 0, 1, 2 }, needs = { "heightcal" } },
    heighttrim     = { t = "drag", min = -50, max = 50, needs = { "heightcal" } },
    heightkey      = { t = "key", needs = { "heightcal" } },
    heightcrouch     = { t = "bool", needs = { "heightcal" } },
    heightcrouchfrac = { t = "slider", min = 0, max = 0.9, needs = { "heightcal", "heightcrouch" } },
    heightleash      = { t = "drag", min = -1, max = 60, needs = { "heightcal" } },
    heightcap        = { t = "drag", min = -1, max = 60, needs = { "heightcal" } },
    heightstickcrouch = { t = "bool", needs = { "heightcal" } },
    -- A MODE, not a switch: a checkbox wrote 1 on re-tick and silently replaced a chosen 2 or 3.
    headblock      = { t = "enum", items = { "off", "on", "on, feeling for walls with a sphere", "only limit how far you lean" }, values = { 0, 1, 2, 3 } },
    headblockradius = { t = "drag", min = 1, max = 50, needs = { "headblock" } },
    stabilityfixes = { t = "bool" },
    handsmooth        = { t = "bool" },
    handsmoothhands   = { t = "enum", items = { "both hands", "the aim hand only", "the other hand only" }, values = { 0, 1, 2 } },
    handsmoothposmin  = { t = "drag", min = 0, max = 30 },
    handsmoothposbeta = { t = "drag", min = 0, max = 5000 },
    handsmoothrotmin  = { t = "drag", min = 0, max = 30 },
    handsmoothrotbeta = { t = "drag", min = 0, max = 100 },
    handsmoothdcut    = { t = "drag", min = 0.1, max = 100 },
    handsmoothmelee   = { t = "bool" },
    handsmoothline    = { t = "bool", needs = { "handsmooth" } },
    -- min = max = 0: a drag with no limit (ImGui's rule); the plugin clamps a negative to 0 (off).
    handsmoothlinestrength      = { t = "slider", min = 0, max = 100, int = true, needs = { "handsmooth", "handsmoothline" } },
    handsmoothlinebeta     = { t = "drag", min = 0, max = 100, needs = { "handsmooth", "handsmoothline" } },
    handsmoothlinezoom1strength = { t = "slider", min = 0, max = 100, int = true, needs = { "handsmooth", "handsmoothline" } },
    handsmoothlinezoom1beta = { t = "drag", min = 0, max = 100, needs = { "handsmooth", "handsmoothline" } },
    handsmoothlinezoom2strength = { t = "slider", min = 0, max = 100, int = true, needs = { "handsmooth", "handsmoothline" } },
    handsmoothlinezoom2beta = { t = "drag", min = 0, max = 100, needs = { "handsmooth", "handsmoothline" } },
    handsmoothlog     = { t = "bool" },
    aimbore       = { t = "enum", items = { "By your hand", "Along the drawn barrel" }, values = { 0, 1 } },
    reloadseat     = { t = "drag", min = 0.05, max = 1 },
    reloadholdfire = { t = "bool" },
    rackeject      = { t = "bool" },
    rackejectlose  = { t = "bool" },
    rackejectgravity = { t = "drag", min = 0, max = 5 },
    reloadmagthrow = { t = "drag", min = 0, max = 3 },
    reloadmagthrowmax = { t = "drag", min = 1, max = 50 },
    reloadejectinherit = { t = "drag", min = 0, max = 2 },
    coverbuttonhand = { t = "bool" },
    reloadprompts  = { t = "bool" },
    reloadpromptdelay = { t = "drag", min = 0, max = 10000 },
    reloadinsertdelay = { t = "drag", min = 0, max = 10000 },
    reloadpromptwidth = { t = "drag", min = 2, max = 50 },
    reloadpromptlift  = { t = "drag", min = 0, max = 30 },
    reloadpromptalpha = { t = "drag", min = 0.1, max = 1 },
    reloadpromptfade  = { t = "drag", min = 1, max = 2000 },
    reloadhintstyle   = { t = "enum", items = { "Words", "A glowing outline on the part", "Both" }, values = { 0, 1, 2 } },
    reloadhintturn    = { t = "bool" },
    reloadhintlook    = { t = "enum", items = { "UNSC holotable", "Spartan shield shimmer", "overshield glow" }, values = { 0, 1, 2 } },
    reloadhintthick   = { t = "drag", min = 0.02, max = 3 },
    reloadhintalpha   = { t = "drag", min = 0, max = 4 },
    reloadhintglow    = { t = "drag", min = 0, max = 4 },
    reloadhintcolor   = { t = "text" },
    reloadpromptfont  = { t = "enum", items = { "the game's HUD font (Oxanium)", "the game's subtitle font (Normative Pro)", "a Windows font (Bahnschrift)" }, values = { 0, 1, 2 } },
    reloadwithhold = { t = "bool" },
    reloadvrlog    = { t = "bool" },
    reloadresetholds = { t = "bool" },
    reloadposefreeze = { t = "bool" },
    reloadgunhold     = { t = "enum", items = { "off", "the base mod's own hold", "leave the gun where it was", "gun only, hand keeps tracking" }, values = { 0, 1, 2, 3 } },
    reloadgunholdms = { t = "drag", min = 0, max = 3000 },
    reloadslidekeep = { t = "drag", min = 0, max = 1 },
    reloadgunholdramp = { t = "drag", min = 0, max = 1000 },
    reloadgunholdlog  = { t = "bool" },
    reloadhaptic      = { t = "bool" },
    slidemarker       = { t = "bool" },
    gripzonemarker    = { t = "bool" },
    slidemarkeralpha  = { t = "slider", min = 0, max = 1 },
    reloadhapticamp   = { t = "drag", min = 0, max = 2 },
    reloadhapticms    = { t = "drag", min = 0, max = 500 },
    reloadrumblemute  = { t = "enum", items = { "off", "cancel", "strength 0", "cancel + strength 0", "stop", "cancel + stop", "strength 0 + stop", "all three" }, values = { 0, 1, 2, 3, 4, 5, 6, 7 } },
    reloadrumblelog   = { t = "bool" },
    grenadegunholdms  = { t = "drag", min = 0, max = 4000 },
    grenadegunholdlog = { t = "bool" },
    holstergren       = { t = "bool" },
    stabilitygrenminthrow = { t = "drag", min = 0, max = 6 },
    forcetubelog      = { t = "bool" },
    reloadshotgunlog     = { t = "enum", items = { "off", "shotguns only", "every weapon" }, values = { 0, 1, 2 } },
    holsterpollthrowlog = { t = "bool" },
    grenadeswallowlog = { t = "bool" },
    palettetwohandmin = { t = "drag", min = 0, max = 2 },
    palettetwohandmax = { t = "drag", min = 0, max = 2 },
    palettetwohandagreemin = { t = "drag", min = -1, max = 1 },
    palettetwohandagreefull = { t = "drag", min = -1, max = 1 },
    palettetwohandlog = { t = "bool" },
    reloadmagbelt  = { t = "text" },
    reloadmagpick  = { t = "enum", items = { "old behaviour", "look again each reload", "look again every quarter second", "look up by name first" }, values = { 0, 1, 2, 3 } },
    zonesnap   = { t = "enum", items = { "old behaviour", "one instant", "off the gun you see", "one instant, held steady" }, values = { 0, 1, 2, 3 } },
    gripexclusive  = { t = "bool" },
    reloadakmute   = { t = "slider", min = 0, max = 4, int = true },
    reloadakmimic        = { t = "slider", min = 0, max = 7, int = true },
    reloadpresspartial   = { t = "enum", items = { "At the seat: the chambered round can still fire", "At the drop: nothing fires until the seat", "When the fresh magazine leaves your belt" }, values = { 0, 1, 2 } },
    wristradar     = { t = "bool", needs = { "blamangles" } },
    forcetubekick  = { t = "slider", min = 0, max = 255, int = true },
    vehview        = { t = "bool" },
    vehhidebody    = { t = "enum", items = { "off", "hide", "hide and shrink" }, values = { 0, 1, 2 } },
    vehcamguard    = { t = "bool" },
    vehcamhullcheck = { t = "bool" },
    -- The author's own vehicle cameras (vehtp) and hand aiming in them (vehaim): Stable, each with its
    -- own switch first, and their settings greyed while it is off.
    vehtp          = { t = "bool" },
    vehaim         = { t = "bool", needs = { "vehtp" } },
    vehcamhidebody = { t = "enum", items = { "never (you see the Chief)", "hide", "hide and shrink" }, values = { 0, 1, 2 }, needs = { "vehtp" } },
    vehcamreadout  = { t = "bool", needs = { "vehtp" } },
    vehcamrecenter = { t = "bool", needs = { "vehtp" } },
    vehcamrecenterpos = { t = "bool", needs = { "vehtp" } },
    vehmarker      = { t = "bool", needs = { "vehtp" } },
    vehmarkersize  = { t = "drag", min = 0.2, max = 5, needs = { "vehtp" } },
    vehmarkerradius = { t = "slider", min = 0.02, max = 0.48, needs = { "vehtp" } },
    vehmarkerthick = { t = "slider", min = 0.004, max = 0.1, needs = { "vehtp" } },
    vehmarkerdot   = { t = "slider", min = 0, max = 0.1, needs = { "vehtp" } },
    vehmarkercr    = { t = "slider", min = 0, max = 1, needs = { "vehtp" } },
    vehmarkercg    = { t = "slider", min = 0, max = 1, needs = { "vehtp" } },
    vehmarkercb    = { t = "slider", min = 0, max = 1, needs = { "vehtp" } },
    vehmarkeralpha = { t = "slider", min = 0, max = 1, needs = { "vehtp" } },
    vehctrlclick   = { t = "enum", items = { "off (the click is the game's)", "on", "on, and the game gets the click too" }, values = { 0, 1, 2 }, needs = { "vehtp" } },
    vehseatgrip    = { t = "enum", items = { "left X (as the game ships)", "left grip", "right grip" }, values = { 0, 1, 2 }, needs = { "vehtp" } },
    vehpassswap    = { t = "bool", needs = { "vehtp" } },
    vehweaponswitch = { t = "bool", needs = { "vehtp" } },
    xrtext         = { t = "bool" },
    xrtextdist     = { t = "drag", min = 30, max = 500 },
    xrtextup       = { t = "drag", min = -150, max = 150 },
    xrtextright    = { t = "drag", min = -150, max = 150 },
    xrtextwidth    = { t = "drag", min = 10, max = 200 },
    xrtextfadein   = { t = "drag", min = 0, max = 3000, int = true },
    xrtexthold     = { t = "drag", min = 0, max = 10000, int = true },
    xrtextfadeout  = { t = "drag", min = 0, max = 5000, int = true },
    xrtextbg       = { t = "slider", min = 0, max = 1 },
    xrtextscale    = { t = "drag", min = 0.3, max = 3 },
    vehstick       = { t = "enum", items = { "turns your view", "the game's" }, values = { 1, 2 }, needs = { "vehaim" } },
    vehorbitrate   = { t = "drag", min = 10, max = 720, needs = { "vehaim" } },
    vehorbitreturn = { t = "drag", min = 0, max = 360, needs = { "vehaim" } },
    -- The author's released features in his own sections.
    xrlayer        = { t = "bool", needs = { "aimreticule" } },
    cullfix        = { t = "bool" },
    lumensoftware  = { t = "bool" },
    -- The parser's own range (10000..1e8, Config.cpp): below 10000 it clamped silently while the row
    -- kept showing the written value, and a documented 9999999 was pulled down to the old 200000 cap.
    culldist       = { t = "slider", min = 3000, max = 200000, int = true, needs = { "cullfix" } },
    perflog        = { t = "bool" },
    rigfast        = { t = "bool" },
}

-- Plain-language names for the User Settings panel, which never shows a raw key. The DEV panel keeps
-- the keys: it is the developers' view.
local LABELS = {
    scopeframe = "Aim Frame Zoom", scopeframesize = "Aim Frame size",
    scopeframestrength = "Aim Frame zoom strength", scopeframehudwidth = "HUD width in the frame",
    zoomtaphold = "Tap or hold to zoom", zoomtapms = "Tap length (ms)",
    turnmode = "Turning", snapdeg = "Snap turn angle", smoothdps = "Smooth turn speed",
    turndz = "Turn stick dead zone", mapdpadshift = "Right stick up is the d-pad shift (not sprint)",
    mapdpaddz = "D-pad stick threshold", maprstickdz = "Right stick gesture threshold",
    maprstickdown = "Right stick down presses", maprstickup = "Right stick up presses", mapfrom = "Rebind this button", mapto = "...so it sends this button",
    mapmenuback = "Back button in menus", mapbtnlog = "Log button presses", menusuppress = "Pause remaps in menus",
    menudetect = "Detect menus", calibkey = "Weapon pose calibration key", aimcalibkey = "Aim calibration key",
    palettecalibkey = "Weapon placement calibration key", palettewpncalibkey = "This weapon's placement calibration key",
    hmdleash = "Keep the game camera with you", hmdleashlat = "Free movement sideways",
    hmdleashvert = "Free movement up and down", cutscenesize = "Cutscene screen size", menuscreen = "Main menu stays in place", menupointer = "Point and click in the game's menus", viewfade = "Black screens cover your whole view", tpbody = "See your whole body", tpbodybehindhead = "Body behind your head (cm)", tpbodybehindheadcrouch = "Body behind your head while crouched (cm)", cutscenestay = "Cutscene screen stays in place",
    aimreticule = "Show the reticule", aimreticuletrace = "Place the reticule on the surface you aim at",
    aimreticulemaxdist = "Farthest reticule distance", aimreticulesurfaceoff = "Lift the reticule off walls",
    aimreticuleminscale = "Smallest reticule size", aimreticuleminscaledist = "Reticule fade-in distance",
    aimreticulemaxscale = "Largest reticule size", aimreticuledist = "Reticule distance when nothing is hit",
    aimreticuledistveh = "Reticule distance in vehicles", aimreticulescaleveh = "Reticule size in vehicles",
    aimreticulesmoothms = "Reticule smoothing", aimreticulesmoothctrlms = "Reticule steadiness",
    xrlayer = "Draw the reticule on the headset layer", aimwidget = "Show the crosshair",
    aimwidgetscale = "Crosshair size", aimwidgetgain = "Crosshair brightness", aimwidgettint = "Crosshair tint",
    hudhide = "Hide the flat crosshair", aimmesh = "Show a ring", aimmeshscale = "Ring size",
    aimmeshcr = "Ring red", aimmeshcg = "Ring green", aimmeshcb = "Ring blue", aimtexfile = "Ring image file",
    cullfix = "Keep distant objects drawn", culldist = "Draw distance", perflog = "Record performance",
    lumensoftware = "Faster lighting (software Lumen)",
    rigfast = "Fast weapon tracking",
    scoperes = "Lens sharpness", scopelenslumen = "Lens lighting",
    scopehold = "Hold the trigger to zoom (off: tap to open, tap to close)", armhidemode = "Hiding method", armhideall = "Hide on every body part",
    aimbore = "Where your shots go", gripexclusive = "The grip never throws grenades",
    reloadseat = "Magazine seating distance", reloadmagbelt = "Belt magazine spot",
    reloadmagpick = "How the magazine is found", zonesnap = "When the gun and your hand are measured",
    reloadposefreeze = "Hold the weapon still while you reload",
    reloadgunhold = "Hold the weapon still under the base mod's arms",
    reloadgunholdms = "How long the reload animation is kept off the gun",
    reloadslidekeep = "How far your hand can drift while sliding the magazine in",
    reloadgunholdramp = "How gently the weapon is handed back",
    reloadgunholdlog = "Record the reload hold",
    reloadhaptic = "Buzz for the magazine out and in",
    reloadhapticamp = "How strong the reload buzz is",
    reloadhapticms = "How long the reload buzz lasts",
    reloadrumblemute = "No game rumble during the hidden reload",
    reloadrumblelog = "Record the game's rumble",
    grenadegunholdms = "How long the throw animation is kept off the gun",
    grenadegunholdlog = "Record the throw hold",
    holstergren = "Grab grenades from your chest pouches",
    stabilitygrenminthrow = "Slowest swing that still throws",
    forcetubelog = "Record the gunstock kicks",
    reloadholdfire = "No firing while the magazine is out", rackeject = "Pulling charging handle can eject usable rounds", rackejectlose = "Ejected rounds come out of your reserve", rackejectgravity = "Ejected rounds fall (x gravity)", reloadmagthrow = "Throw magazines you let go of (x hand speed)", reloadmagthrowmax = "Fastest magazine throw (m/s)", reloadejectinherit = "Dropped magazines and rounds keep your motion", coverbuttonhand = "Reload button opens a cover with your left hand", reloadprompts = "Show reload prompts", reloadpromptdelay = "Prompt delay for the charging handle (ms)", reloadinsertdelay = "INSERT hint delay (ms)", reloadpromptwidth = "Prompt size (cm wide)", reloadpromptlift = "Prompt distance from the spot (cm)", reloadpromptalpha = "Prompt opacity", reloadpromptfade = "Prompt fade (ms)", reloadpromptfont = "Prompt font", reloadhintstyle = "Reload hints show as", reloadhintturn = "Hints on the gun turn with it", reloadhintlook = "Outline look", reloadhintthick = "Outline thickness (cm)", reloadhintalpha = "Outline strength", reloadhintglow = "Outline glow", reloadhintcolor = "Outline colour (red,green,blue 0 to 1)", reloadvrlog = "Record the reload gesture", reloadresetholds = "Clear the reload after a death or a ride", reloadshotgunlog = "Record every reload value",
    holsterpollthrowlog = "Record grenade throws",
    grenadeswallowlog = "Record the grenade button strip",
    palettetwohandmin = "Two-handed hold: closest grip", palettetwohandmax = "Two-handed hold: furthest grip",
    palettetwohandagreemin = "Two-handed hold: agreement to start", palettetwohandagreefull = "Two-handed hold: agreement for full hold",
    palettetwohandlog = "Record the two-handed hold",
    reloadakmute = "Silence the game's reload sound",
    reloadakmimic = "Reload step sounds",
    reloadpresspartial = "When the game's own reload starts",
    reloadring = "Reload ring around the crosshair",
    reloadhold = "Reload button: longest press that counts as a tap (ms)",
    reloadwithhold = "Reload button: keep presses from the game until they are holds (old)",
    meleespeed = "Swing speed needed", holstermarkers = "Holster markers", holsterradius = "Holster reach",
    wristradar = "Radar dots on the motion tracker", wristhudplacement = "HUD placement", forcetubekick = "Kick strength",
    vehview = "View turns with the vehicle", vehhidebody = "Hide your body while seated",
    vehcamguard = "Hold the seat while the vehicle moves", vehcamhullcheck = "Check the vehicle body",
    vehcamhidebody = "Hide your body in the seat cameras",
    vehmarker = "Vehicle aim ring", vehmarkersize = "Vehicle aim ring size", vehmarkerradius = "Vehicle aim ring radius",
    vehmarkerthick = "Vehicle aim ring thickness", vehmarkerdot = "Vehicle aim ring dot",
    vehmarkercr = "Vehicle aim ring red", vehmarkercg = "Vehicle aim ring green", vehmarkercb = "Vehicle aim ring blue",
    vehmarkeralpha = "Vehicle aim ring opacity",
    vehtp = "Vehicle cameras", vehaim = "Aim vehicles with your hand",
    vehcamreadout = "Camera readout", vehcamrecenter = "Line up with the vehicle when the camera changes",
    vehcamrecenterpos = "Put your head back when the camera changes",
    vehcamresethold = "Hold left X or Y to reset the view (ms)",
    vehctrlclick = "Left stick click switches hand and stick aiming", xrtext = "Text notices",
    vehseatgrip = "Switch seat button", vehpassswap = "Passenger seats: left trigger switches weapon",
    vehweaponswitch = "Seraph: right stick click switches weapon",
    xrtextdist = "Notice distance", xrtextup = "Notice height", xrtextright = "Notice sideways",
    xrtextwidth = "Notice width", xrtextfadein = "Notice fade in", xrtexthold = "Notice hold",
    xrtextfadeout = "Notice fade out", xrtextbg = "Notice backing", xrtextscale = "Notice text size",
    vehstick = "Right stick in a vehicle", vehorbitrate = "View turn speed", vehorbitreturn = "View turn return",
    roomscale = "Roomscale: your steps move the Spartan", heightcal = "Auto height",
    headblock = "Keep my head out of walls", stabilityfixes = "Stability fixes",
    roomscalethrottle = "How your steps move you", heightmode = "Height fit", heightsrc = "Height source",
    roomscalerecenterjump = "Bring the view back over Chief on a jump", roomscalerecenterjumptime = "On a jump: slide time (s)",
    roomscalerecenterstart = "Bring the view back when you start moving", roomscalerecenterstarttime = "When you start moving: slide time (s)",
    roomscalerecenterwalk = "Bring the view back while you move", roomscalerecenterwalkspeed = "While you move: speed (cm/s)",
    heightsample = "When your height is measured", heighttrim = "Height nudge",
    heightkey = "Height keyboard key", headblockradius = "Head clearance",
    heightcrouch = "Crouch when you duck", heightcrouchfrac = "Crouch line (share of your height, 0 = auto)",
    heightleash = "Lowest view (cm below Chief's eyes, -1 off)",
    heightcap = "Highest view (game cm above Chief's eyes, -1 off)",
    heightstickcrouch = "Stick crouch lowers your view",
    handsmooth = "Steady my hands", handsmoothhands = "Hands to steady", handsmoothposmin = "Still-hand position steadiness",
    handsmoothposbeta = "Position follow speed", handsmoothrotmin = "Still-hand angle steadiness",
    handsmoothrotbeta = "Angle follow speed", handsmoothdcut = "Speed estimate smoothing",
    handsmoothmelee = "Melee uses the steadied hands",
    handsmoothline = "Steady the two-handed aim line",
    handsmoothlinestrength = "Two-handed steadiness (not zoomed)", handsmoothlinebeta = "Two-handed follow speed (not zoomed)",
    handsmoothlinezoom1strength = "Two-handed steadiness (zoom 1)", handsmoothlinezoom1beta = "Two-handed follow speed (zoom 1)",
    handsmoothlinezoom2strength = "Two-handed steadiness (zoom 2)", handsmoothlinezoom2beta = "Two-handed follow speed (zoom 2)",
    -- Rows whose first comment line is a sub-heading or another key's orphaned paragraph (blank lines
    -- never reach the parser), so the fallback in label_for would name them wrongly.
    armdriver = "Arms", twohand = "Two-handed aiming", twohandgrabms = "Two-handed grab window (ms)", meleeswing = "Melee by swinging",
    holster = "Holsters (reach over a shoulder or to your chest)", armhide = "Hide the stock arms",
    grabguide = "Show where to grab the barrel", gripoffsets = "Use recorded front-handle positions",
    handsvr = "Draw VR hands (placeholder mesh)", wpnoffsets = "Use per-weapon adjustments",
    magshow = "Show the magazine in your hand", magmesh = "Magazine mesh", magscale = "Magazine size",
    magoffx = "Magazine offset X", magoffy = "Magazine offset Y", magoffz = "Magazine offset Z",
    reloadstate = "Reload state kept per weapon", reloadstatesave = "When a weapon's reload state is saved",
    reloadstatehide = "How a magazine that is out stays hidden",
    reloadstatewaitms = "Wait for the weapon's identity (ms)",
    reloadstatedrop = "When a swapped-out weapon's state is forgotten",
    reloadstatedeath = "Forget every weapon's state at death",
    reloadstatelevel = "What a level load does to weapon states",
    slideradius = "Rack grab reach (m)", chargehandleradius = "Charge handle grab reach (cm)", vehwheelsteersign = "Steering direction",
}

do   -- merged into HINTS and LABELS; a block of its own keeps the chunk under Lua's 200 locals
-- Widget shapes for the rows the menu shows up front (the curated pages below). Only what the table above
-- does not already say: a 0/1 setting is a checkbox, a mode is a dropdown of named choices, a range is a slider.
local MORE_HINTS = {
    movedir        = { t = "enum", items = { "Where you look", "Where your other hand points", "Where your aim hand points" }, values = { 0, 1, 2 } },
    dpadhead       = { t = "bool" },
    scorehead      = { t = "bool" },
    voicehead      = { t = "bool" },
    pausehead      = { t = "bool" },
    pausechord     = { t = "bool" },
    rgripswallow   = { t = "bool" },
    holster        = { t = "bool" },
    holstergren    = { t = "bool" },
    holstermarkers = { t = "enum", items = { "Off", "When your hand comes near", "Always" }, values = { 0, 1, 2 } },
    holstergrenhand = { t = "enum", items = { "Aim hand only", "Other hand only", "Either hand" }, values = { 0, 1, 2 } },
    meleeswing     = { t = "bool" },
    meleegrip      = { t = "bool", needs = { "meleeswing" } },
    meleeleft      = { t = "bool", needs = { "meleeswing" } },
    meleespeed     = { t = "slider", min = 0.8, max = 4, needs = { "meleeswing" } },
    grabguide      = { t = "bool", needs = { "twohand" } },
    grabguidemode  = { t = "enum", items = { "None (your hand on the gun is the cue)", "The word \"Grip\" at your hand", "A beam to the grab spot" }, values = { 2, 0, 1 }, needs = { "twohand" } },
    xrlayernav     = { t = "bool" },
    cutsceneup     = { t = "slider", min = -60, max = 60 },
    cutscenepitch  = { t = "slider", min = -45, max = 45 },
    reloadvr       = { t = "bool" },
    aimwidgetscale = { t = "slider", min = 0.05, max = 1 },
    aimwidgetgain  = { t = "slider", min = 0.5, max = 40 },
    scopeframesize = { t = "slider", min = 40, max = 170, needs = { "scopeframe" } },
    scopeframestrength = { t = "slider", min = 0.5, max = 4, needs = { "scopeframe" } },
    scopeframehudwidth = { t = "slider", min = 0.5, max = 2, needs = { "scopeframe" } },
    scopehold      = { t = "enum", items = { "Tap to open, tap to close", "Hold the trigger" }, values = { 0, 1 } },
    snapdeg        = { t = "slider", min = 10, max = 90, int = true },
    smoothdps      = { t = "slider", min = 30, max = 360, int = true },
    turnmode       = { t = "enum", items = { "Off (head only)", "Snap turn", "Smooth turn" }, values = { 0, 1, 2 } },
    heighttrim     = { t = "slider", min = -30, max = 30, needs = { "heightcal" } },
    heightcap      = { t = "slider", min = -1, max = 60, int = true, needs = { "heightcal" } },
    heightmode     = { t = "choice", items = { "absolute", "seated", "eyes" },
                       names = { "Standing", "Seated", "Eyes at Chief's eye height" }, needs = { "heightcal" } },
    vehorbitrate   = { t = "slider", min = 30, max = 360, needs = { "vehaim" } },
    vehtp          = { t = "bool" },
    xrtextscale    = { t = "slider", min = 0.5, max = 2, needs = { "xrtext" } },
    twohandgrabms  = { t = "slider", min = -1, max = 1000, int = true, needs = { "twohand" } },
    armhide        = { t = "bool" },
    wpnoffsets     = { t = "bool" },
    scopeoffsets   = { t = "bool" },
    gripoffsets    = { t = "bool" },
    gripfixaim     = { t = "bool" },
    meleeaimmode   = { t = "enum", items = { "Where you were looking", "Along the swing" }, values = { 0, 1 } },
    holsterhaptic  = { t = "bool" },
    xrlayerhidescope = { t = "bool" },
    xrlayerscopereticle = { t = "bool" },
    scopeparent    = { t = "enum", items = { "The arms (older)", "The weapon" }, values = { 0, 1 } },
    scopefpdepth   = { t = "bool" },
    rigfast        = { t = "bool" },
    hudreservescale = { t = "slider", min = 0, max = 3 },
    hudtopheight    = { t = "slider", min = -100, max = 100, int = true, needs = { "xrlayer" } },   -- percent of the HUD's height
    hudbottomheight = { t = "slider", min = -100, max = 100, int = true, needs = { "xrlayer" } },
}
for k, v in pairs(MORE_HINTS) do HINTS[k] = v end

-- Plain names for rows the table above leaves to the catalog's wording (which reads as documentation, not a label).
local MORE_LABELS = {
    movedir = "Stick forward walks",
    dpadhead = "Reach for your head: the right stick is the d-pad", scorehead = "Hold Y at your head for the scoreboard", voicehead = "Press X at your head to talk, again to stop",
    pausehead = "Y at your head pauses instead", pausechord = "Press Y+B together to pause",
    maprstickup = "Right stick up presses", rgripswallow = "Keep the right grip for weapon switching",
    bindgswitch = "Switch grenade button", bindequip = "Equipment button", grenadefrom = "Grenade button", grenadeaction = "...which sends",
    xrlayernav = "Sharp waypoints (drawn by the headset)", cutsceneup = "Cutscene screen height",
    cutscenepitch = "Cutscene screen tilt", reloadvr = "Manual reload",
    holster = "Holsters: reach over a shoulder to switch or stow", holstergren = "Grab grenades from chest pouches",
    holstermarkers = "Show the pouches", holstergrenhand = "Hand that takes grenades",
    meleeswing = "Melee by swinging", meleegrip = "Only while you make a fist (grip held)", meleeleft = "Punch with your other hand too",
    grabguide = "Show the grip guide", grabguidemode = "Grip guide style",
    scope = "Zoom with the left trigger", scopeframe = "Aim Frame Zoom (the game's zoom on a large frame)",
    scopeframesize = "Aim Frame size (degrees)", scopeframestrength = "Aim Frame zoom strength",
    scopehold = "How the zoom trigger works", zoomtaphold = "Tap to stay zoomed, hold to zoom while held",
    scopeframemono = "Faster while zoomed (draw one view)",
    handsmoothline = "Steady two-handed aim (per zoom level)",
    handsmoothlinestrength = "Steadiness, not zoomed", handsmoothlinezoom1strength = "Steadiness, zoomed once",
    handsmoothlinezoom2strength = "Steadiness, zoomed twice (sniper, beam rifle)",
    hudtopheight = "Top part height (% of the HUD)", hudbottomheight = "Bottom part height (% of the HUD)",
    hudreservescale = "Reserve ammo number size (0 = the game's own)", vrmapping = "Follow the game's controller layout",
    roomscalerecenterjump = "After a jump, bring your view back over Chief",
    roomscalerecenterjumptime = "Jump slide time (seconds)",
    roomscalerecenterstart = "When you start walking, bring your view back over Chief",
    roomscalerecenterstarttime = "Walk-start slide time (seconds)",
    roomscalerecenterwalk = "While you walk, keep bringing your view back",
    roomscalerecenterwalkspeed = "Walking catch-up speed (cm per second)", aimwidgetscale = "Crosshair size", aimwidgetgain = "Crosshair brightness",
    snapdeg = "Snap turn angle (degrees)", smoothdps = "Smooth turn speed (degrees a second)",
    heightmode = "How you play", heighttrim = "Nudge your view height (cm)",
    heightcap = "Highest view (game cm above Chief's eyes)",
    heightcrouch = "Physical crouch: duck to crouch", heightstickcrouch = "Stick crouch lowers your view too",
    heightcrouchfrac = "Crouch line (share of your height; 0 = automatic)",
    vehaim = "Aim vehicles with your hand", vehtp = "Vehicle cameras", vehstick = "Right stick in a vehicle",
    vehorbitrate = "View turn speed in vehicles", cullfix = "Keep distant objects drawn", culldist = "Draw distance (cm)",
    lumensoftware = "Faster lighting (software Lumen)",
    xrtext = "Text notes in front of you", xrtextscale = "Note text size",
    xrtextdist = "Note distance (cm)", xrtextup = "Note height (cm)", xrtextright = "Note sideways (cm)",
    xrtextwidth = "Note width (cm)", xrtextfadein = "Note fade in (ms)", xrtexthold = "Note hold (ms)",
    xrtextfadeout = "Note fade out (ms)", xrtextbg = "Note backing",
    turnmode = "Turn style", headblock = "Keep your head out of walls", hmdleash = "Keep the game camera with you (for no roomscale)",
    roomscale = "Roomscale: walking in your room moves you", handsmooth = "Steady my hands", handsmoothhands = "Hands to steady",
    cutscenesize = "Cutscene screen size", menuscreen = "Main menu stays in place", menupointer = "Point and click in the game's menus", viewfade = "Black screens cover your whole view", tpbody = "See your whole body", tpbodybehindhead = "Body behind your head (cm)", tpbodybehindheadcrouch = "Body behind your head while crouched (cm)", cutscenestay = "Cutscene screen stays in place",
    aimreticule = "Show the crosshair where your shots land",
    xrlayer = "Sharp crosshair (drawn by the headset)", aimwidget = "Use the game's own crosshair art",
    aimwidgettint = "Crosshair tint strength", aimreticuletrace = "Put the crosshair on what you aim at",
    aimreticulemaxdist = "Farthest crosshair distance (cm)", aimreticulesurfaceoff = "Lift the crosshair off walls (cm)",
    aimreticuleminscale = "Smallest crosshair size", aimreticuleminscaledist = "Crosshair fade-in distance (cm)",
    aimreticulemaxscale = "Largest crosshair size", aimreticuledist = "Crosshair distance when nothing is hit (cm)",
    aimreticuledistveh = "Crosshair distance in vehicles (cm)", aimreticulescaleveh = "Crosshair size in vehicles",
    aimreticulesmoothms = "Crosshair smoothing (ms)", aimreticulesmoothctrlms = "Crosshair steadiness while still (ms)",
    aimmesh = "Show the aim ring around the crosshair", xrlayerhidescope = "Hide the main crosshair while zoomed",
    xrlayerscopereticle = "Crosshair on the lens", xrlayerscopereticlesize = "Lens crosshair size",
    xrlayerscopereticledepth = "Lens crosshair depth (cm)", reloadring = "Reload ring around the crosshair",
    hudhide = "Hide the game's flat crosshair", perflog = "Record performance (for a stutter report)",
    mapbtnlog = "Log button presses (for a controls report)", rigfast = "Fast weapon tracking",
    armhide = "Hide the game's own arms", armdriver = "Arm system", wpnoffsets = "Use per-weapon pose fits",
    scopeoffsets = "Use per-weapon scope trims", gripoffsets = "Use recorded front-handle positions",
    gripfixaim = "Correct aim for off-centre handles", twohanddeny = "Weapons that never two-hand",
    meleeaimmode = "Melee strikes", holsterhaptic = "Buzz on a holster grab",
    stabilitygrenminthrow = "Slowest swing that still throws (m/s)",
    xrlayerhidescope = "Hide the main reticule while zoomed", xrlayerscopereticle = "Reticule on the lens",
    scopeparent = "Lens hangs off", scopefpdepth = "Keep the arms from drawing over the lens",
}
for k, v in pairs(MORE_LABELS) do LABELS[k] = v end

-- Names for the Advanced sections, where the catalog's first words used to stand in ("Colour, 0", "How far").
local ADV_LABELS = {
    handsmoothlinestrength = "Not zoomed: steadiness (higher = steadier, 0 = off)", handsmoothlinebeta = "Not zoomed: let-go speed",
    handsmoothlinezoom1strength = "First zoom: steadiness (higher = steadier, 0 = off)", handsmoothlinezoom1beta = "First zoom: let-go speed",
    handsmoothlinezoom2strength = "Second zoom: steadiness (higher = steadier, 0 = off)", handsmoothlinezoom2beta = "Second zoom: let-go speed",
    zoomtapms = "Tap length (ms): shorter presses count as a tap",
    roomscalemin = "Slowest stick push (stick route)", handsmoothposmin = "Still hand: position (lower = steadier)",
    handsmoothrotmin = "Still hand: angle (lower = steadier)", handsmoothposbeta = "Moving hand: position let-go speed",
    handsmoothrotbeta = "Moving hand: angle let-go speed", handsmoothdcut = "Hand speed smoothing",
    aimreticuleminscale = "Smallest crosshair scale (by distance)", aimreticulemaxscale = "Largest crosshair scale (by distance)",
    mapdpadshift = "Right stick up is the d-pad shift (old way)", roomscaledz = "Game's stick dead zone (stick route)",
    roomscalethrottleysign = "Sidestep direction", roomscalegain = "Walking response",
    dpadheadcm = "How near your head (cm)", dpadheadhyst = "Extra distance before it lets go (cm)",
    dpadheaddwell = "How long your hand must stay there (ms)", rgripmask = "Right grip's button code",
    bindcapturems = "How long a rebind waits for a press (ms)", meleemask = "Button a melee presses",
    holsterswapmask = "Button the weapon-switch reach presses", holsterthrowmask = "Button the grenade reach presses",
    holstergswitchmask = "Grenade type switch button (not used yet)", reloadmask = "Reload button code",
    reloadgrip = "Magazine grip button code", scopecalibkey = "Lens placement key", wpncalibkey = "Per-weapon pose key",
    grabguider = "Grip guide red", grabguideg = "Grip guide green", grabguideb = "Grip guide blue",
    grabguidelabelcm = "\"Grip\" label size (cm)", grabguidethick = "Beam thickness (cm)",
    grabguidemin = "Hide the beam when shorter than (cm)", scopethresh = "How far to squeeze to zoom",
    scopezoom = "Lens magnification", scopediv = "Update the lens every Nth frame", scopeshape = "Round lens (off: square)",
    scopebright = "Lens brightness", scopecamroll = "Lens picture rotation (degrees)",
    scopecamlock = "Lens picture tilts with the gun", xrlayerscopereticlesize = "Lens reticule size",
    xrlayerscopereticledepth = "Lens reticule depth (cm)", scopedist = "Lens distance (cm)", scopesize = "Lens size (cm)",
    scoperight = "Lens sideways (cm)", scopeup = "Lens height (cm)",
    meleedisp = "Chop travel (m)", meleefwd = "Share of a swing that must go forward (0 to 1)",
    meleeext = "Arm extension speed needed (m/s)", meleereach = "Reach needed (m)",
    meleemaxspeed = "Fastest believable swing (m/s)", meleemaxreach = "Longest believable reach (m)",
    meleetau = "Swing speed smoothing (ms)", meleecooldown = "Time between melees (ms)",
    meleehold = "Melee button hold (ms)", meleeaimhold = "Strike direction hold (ms)",
    meleeaimramp = "Strike direction blend back (ms)", holsterradius = "Holster reach (m)",
    holstergradius = "Grenade pouch reach (m)", holsterrs = "Right shoulder spot (m: right, up, back)",
    holsterls = "Left shoulder spot (m: right, up, back)", holsterrh = "Right hip spot (m: right, up, back)",
    holsterlc = "Frag grenade pouch spot (m: right, up, back)", holsterrc = "Plasma grenade pouch spot (m: right, up, back)",
    holstermarkerscale = "Pouch sphere size (m)", holsteraimhold = "Grenade direction hold (ms)",
    holsteryawdead = "Look-around cone (degrees)", holsteryawrate = "Body re-centre speed (degrees a second)",
    holsteryawlookdown = "Looking this far down holds your gear still (degrees)",
    holsteryawcatch = "Gear catch-up time (s)", holsterneckdown = "Neck pivot below your eyes (m)",
    holsterneckback = "Neck pivot behind your eyes (m)",
    xrlayerringradius = "Stand-in ring radius", xrlayerringthick = "Stand-in ring thickness",
    xrlayerringdot = "Stand-in ring dot",
    shotkick = "Shot kick per weapon (Name:ms/strength)", reloadringalpha = "Reload ring opacity",
    reloadringscale = "Reload ring size", reloadringthick = "Reload ring thickness",
    reloadwellmarker = "Ring at the magazine well", reloadroomanchor = "Reload markers stay put in the room",
    shotpumpwait = "Pump waits for the recoil", slidefire = "Rack through the fire animation (older method)",
    slidefireback = "Fire-animation rack length (s)", slidefireentry = "Fire-animation rack start (s)",
    reloadmagrad = "Belt magazine reach (m)", reloadlift = "Magazine travel before it can go in (m)",
    reloadalign = "Magazine alignment (degrees)", reloadslidems = "Magazine slide-in time (ms)",
    slidetravel = "Rack pull length", reloadmagoffw = "Belt spot for each weapon", reloadhandoff = "Magazine position in your hand (m)",
    reloadhandrot = "Magazine angle in your hand (degrees)", reloadmagbelt = "Belt magazine spot (m: right, up, back)",
    reloadmagbeltrot = "Belt magazine turn (degrees)", slideoff = "Rack zone fallback position (m)",
    slidezoneback = "Rack zone shift back (m)", slidepartrotaxis = "Hinge axis", reloadpumphapticms = "Pump buzz length (ms)",
    vehwheelsteersign = "Steering direction", vehfacing = "Vehicle facing",
}
for k, v in pairs(ADV_LABELS) do LABELS[k] = v end
for k, v in pairs(MORE_LABELS) do LABELS[k] = v end   -- the up-front names win over both
local SIGN = { t = "enum", items = { "Standard", "Flipped" }, values = { -1, 1 } }
local UNIT = { t = "slider", min = 0, max = 1 }
for _, k in ipairs({ "grabguider", "grabguideg", "grabguideb", "xrtextbg", "reloadringalpha", "slidemarkeralpha" }) do HINTS[k] = UNIT end
for k, v in pairs({ holsterradius = { t = "slider", min = 0.05, max = 0.4 }, holstergradius = { t = "slider", min = 0.05, max = 0.4 },
                    holstermarkerscale = { t = "slider", min = 0.02, max = 0.2 },
                    xrlayerringradius = { t = "slider", min = 0.02, max = 0.48 },
                    xrlayerringthick = { t = "slider", min = 0.001, max = 0.1 },
                    xrlayerringdot = { t = "slider", min = 0, max = 0.1 },
                    reloadringscale = { t = "slider", min = 0.5, max = 4 }, reloadringthick = { t = "slider", min = 0.2, max = 3 },
                    meleecooldown = { t = "slider", min = 100, max = 2000, int = true },
                    reloadhidearms = { t = "enum", items = { "Never", "Always", "Always (fallback, if Always leaves them showing)", "Only during a reload" },
                                       values = { 0, 1, 2, 3 } } }) do HINTS[k] = v end
for k, v in pairs({ reloadwellmarker = { t = "bool" }, reloadroomanchor = { t = "bool" }, shotpumpwait = { t = "bool" },
                    slidefire = { t = "bool" }, roomscalethrottleysign = SIGN, vehwheelsteersign = SIGN,
                    slidepartrotaxis = { t = "enum", items = { "Pitch", "Yaw", "Roll" }, values = { 0, 1, 2 } },
                    vehfacing = { t = "enum", items = { "Worked out from how it moves", "Read from the vehicle" },
                                  values = { 0, 1 } } }) do
    HINTS[k] = v
end
end


-- The tooltip of an up-front setting: what the one line of help leaves out, in a sentence or two. A setting with help
-- and no entry here shows only its default: the catalog's text was written for the settings file.
local TIPS = {
    reloadpresspartial = "Only matters when you drop a magazine with a round still in the chamber. At the seat, that round still fires while the magazine is out. At the drop, the wait after the seat is shortest.",
    reloadhintstyle = "With the outline alone, the words still show for anything that has nothing to outline.",
    zoomtaphold = "Off: the game's own zoom, zoomed only while the trigger is held. How short a tap is: Advanced, Tap length.",
    handsmoothline = "Off: the line between your hands gets no steadying of its own, and the three steadiness values on the Weapons page do nothing. A fast swing always gets through.",
    roomscale = "Pushing your own stick always wins while you push it. Turn it off if you play seated or in a small space.",
    headblock = "\"With a sphere\" feels for walls all round your head; \"Only limit how far you lean\" never looks for walls.",
    hmdleash = "How far you can move freely before it follows is under Advanced.",
    handsmooth = "Your headset is never smoothed. Melee reads your hands unsmoothed unless you change that under Advanced.",
    cutscenesize = "It changes the screen's size only; a smaller screen looks further away, though it sits in the same place.",
    heightcal = "Calibrate height measures you again. In a seat, a ride or a cutscene your on-foot height is kept.",
    heightmode = "Standing measures your head above the real floor. Seated lifts your view to Chief's height while you sit. "
              .. "Eyes at Chief's eye height uses the headset alone, for setups that report no floor.",
    heightcrouch = "Your standing height is measured while you stand still. Crouching with the stick pauses it until you stand up.",
    heightcrouchfrac = "0.8 crouches Chief at 80% of your standing height, or a little sooner (up to 85%) if heightcap lowers your view.",
    aimwidgetgain = "The game's auto-exposure dims the crosshair along with the scenery; this fights it.",
    twohand = "Squeezing in the grab spot keeps the hold until you let go of the grip. One-handed weapons never two-hand.",
    scope = "Without the two-handed grip, the left trigger throws a grenade instead.",
    scopeframe = "Without the two-handed grip, the left trigger throws a grenade instead. Off: the older zoom lens on the gun, whose settings then show here and under Advanced.",
    meleeswing = "Never in vehicles, cutscenes, after death or while calibrating.",
    holster = "Y still switches weapons as well. While your gun is put away, the trigger does not fire.",
    holstergren = "Off by default, because it throws a grenade with no button pressed. Left chest: frag; right chest: plasma.",
    reloadvr = "Off: the game's own reload, on right B.",
    vehtp = "Left Y steps to the next camera, left X through its tethering modes; hold either to reset the view.",
    cullfix = "Off brings back the game's own behaviour after a restart.",
    lumensoftware = "Switching it makes the game pause for a moment.",
    dpadhead = "If it triggers when you did not mean it, raise the distance or the wait under Advanced.",
    scorehead = "Your left hand, near your head. Off while Y at your head pauses instead.",
    voicehead = "Your left hand, near your head. The game's voice chat must be set to push to talk.",
    pausehead = "The scoreboard gives way to it. Works everywhere but the main menu, and the same gesture resumes.",
    rgripswallow = "Off hands the right grip back to the game, where it is the equipment button.",
}

-- Catalog text, as a tooltip: setting names instead of file keys (plain_text, below), no file names in brackets,
-- no shouting, no double dashes.
local function tidy_tip(s)
    s = s:gsub("%s*%([^%)]*%.json[^%)]*%)", ""):gsub("%s*%([^%)]*%.cfg[^%)]*%)", "")
    s = s:gsub(" %-%- ", ", ")
    s = s:gsub("%f[%w](%u%u%u%u+)%f[^%w]", function(w)
        if w == "UEVR" or w == "OPENXR" then return w end
        return w:lower()
    end)
    s = s:gsub("^%l", string.upper):gsub("\n%l", function(c) return c:upper() end)
    return s
end

-- One short line under each up-front setting, in the secondary colour: what it does for you, not how it works.
-- The catalog's full text stays in the tooltip. Search reads these too.
local HELP = {
    movedir = "Which way pushing the left stick forward walks you: where your head faces, or where one of your hands points. A hand pointing almost straight up or down keeps its last direction.",
    hudtopheight = "How high the top part of the HUD sits, like a helmet's visor. Positive = higher, negative = lower. The crosshair and anything in the middle of the screen stay where they are. 0 for both parts = the HUD in one piece.",
    hudbottomheight = "The grenades, weapon, ammo and lower visor lines. Negative = lower. Menus, cutscenes and the Aim Frame show the HUD in one piece.",
    hudreservescale = "The small spare-ammo number beside your rounds: brightened to match them, and this many times its own size.",
    vrmapping = "The VR controls keep doing the same thing whatever button layout the game is set to (Bumper Jumper, Recon...).",
    roomscalerecenterjump = "Walking in your room can leave your view beside Chief instead of over him. This slides it back while you jump, when it is hard to notice. Turn it off if the slide feels strange.",
    roomscalerecenterjumptime = "Shorter is quicker; longer is gentler.",
    roomscalerecenterstart = "The same slide back over Chief, as you push the stick to walk.",
    roomscalerecenterstarttime = "Shorter is quicker; longer is gentler.",
    roomscalerecenterwalk = "Keeps closing the gap between your view and Chief for as long as you walk with the stick.",
    roomscalerecenterwalkspeed = "Lower is gentler; higher catches up faster.",
    handsmoothlinestrength = "Higher is steadier (+10 makes it twice as steady); 0 turns it off.",
    rackeject = "Pulling the charging handle with a round in the chamber throws that round out, as on a real gun. Off: pulling it on a loaded gun does nothing.",
    rackejectlose = "On: a round you throw out is gone. Off: it goes back to your spare ammo.",
    reloadprompts = "Small hints (PULL, MAG, SHELL) over what a stalled reload is waiting for. Each fades once you take hold of it.",
    reloadhintturn = "The hints on the gun turn with the gun instead of always facing you.",
    reloadringscale = "How big the reload ring is.",
    reloadringthick = "How thick the reload ring's line is.",
    zoomtaphold = "A quick tap zooms and stays zoomed; tap again for the second zoom of the sniper or beam rifle, or to zoom out. Hold the trigger instead to zoom only while you hold it.",
    handsmoothline = "Steadies the line between your hands that aims a two-handed weapon, with its own settings for each zoom level.",
    turnmode = "How the right stick turns you. Snap turns in steps, which most people find more comfortable.",
    snapdeg = "How far each snap turns you.",
    smoothdps = "How fast smooth turning turns you.",
    roomscale = "Step around your play space and your Spartan walks with you.",
    headblock = "Your view stops at walls instead of passing through them when you lean in.",
    hmdleash = "Without roomscale, the world follows you once you step away, so your view stays with the Spartan.",
    handsmooth = "Holds still hands steady; fast moves pass straight through. Still shaky? Lower \"Still hand: position\" and \"Still hand: angle\".",
    handsmoothhands = "\"The other hand only\" steadies two-handed holds without touching your aim.",
    cutscenesize = "Cutscenes play on one flat screen in front of you. 1 fills the view; smaller looks like a screen further away.",
    cutsceneup = "Raise or lower that screen (cm).",
    menuscreen = "On: the main menu stands still in front of you. Off: it follows your head.",
    viewfade = "On: when the game goes black (loading, dying, the end of a level), the black covers your whole view. Off: it stays on a rectangle in front of you.",
    menupointer = "Point your weapon hand at the game's own menus and pull its trigger to click. Hold it to drag; the right stick scrolls. The left stick, d-pad and buttons still work.",
    tpbody = "Look down and see your chest, hips and legs. Off: the game's own legs, with no chest.",
    tpbodybehindhead = "How far behind your head your hips and legs stand. Higher keeps them out of the way when you look down.",
    tpbodybehindheadcrouch = "The same, while you crouch.",
    cutscenestay = "On: the cutscene screen stays where it appears, so you can look around it. Off: it follows your head.",
    heightcal = "Your view height follows your real head height, so ducking lowers it.",
    heightmode = "Seated raises your view to Chief's height. The Seated controls preset sets this, with roomscale and physical crouch off.",
    heighttrim = "Raise your view if it feels too low, or lower it if it feels too high.",
    heightcap = "At 0, standing straight puts you at Chief's eyes, not above. View too low? Raise it, or set -1 for no limit: your own full height.",
    heightcrouch = "Duck in your room and Chief crouches, so he fits under things.",
    heightcrouchfrac = "How far you duck before Chief crouches.",
    heightstickcrouch = "When you crouch with the stick, your view goes down with Chief.",
    aimreticule = "The crosshair out in the world, exactly where your shots land.",
    xrlayer = "Sharp, and never dimmed by the game's lighting. Falls back by itself if your setup cannot.",
    aimwidgetscale = "How big the crosshair is.",
    aimwidgetgain = "Raise it if the crosshair is hard to see outdoors.",
    hudhide = "Hides the crosshair stuck to the middle of the screen.",
    xrlayernav = "Waypoints stay readable and are never hidden behind walls. Off: drawn in the world as the game does.",
    xrtext = "Short notes such as the vehicle camera readout.",
    xrtextscale = "Size of the writing in those notes.",
    twohand = "Bring your other hand to the barrel and squeeze its grip to steady your aim.",
    grabguide = "Draws the style above whenever squeezing your other hand's grip would take hold of the gun. With the style at None it draws nothing.",
    scope = "Hold the gun two-handed and squeeze the left trigger to zoom.",
    scopeframe = "Hold the gun two-handed and squeeze the left trigger: the game's own zoom shows on a large frame where you aim.",
    scopeframesize = "How wide the Aim Frame is.",
    scopeframestrength = "1 is the flat game's zoom; higher zooms further.",
    scopeframemono = "While the frame is up both eyes see the same picture, so the game is drawn once instead of twice: about half the cost while zoomed. Needs the UEVR build that ships with this mod and Native Stereo.",
    scopehold = "Hold to zoom like the flat game, or tap to open and tap again to close.",
    meleeswing = "Swing your hand to melee.",
    meleegrip = "Stops fast reaches and quick aim turns from counting as a punch.",
    meleeleft = "Your free hand can punch as well.",
    holster = "Over your right shoulder switches weapons; over your left puts your gun away.",
    holstergren = "Reach to your chest, grab a grenade and throw it by hand.",
    holstermarkers = "Spheres that mark where the pouches are.",
    reloadvr = "Drop the magazine, take a fresh one from your belt and push it in.",
    reloadring = "A thin ring round the crosshair fills while the game finishes its reload, so you know when you can fire.",
    reloadhaptic = "A buzz as the magazine drops out and as the new one goes home.",
    reloadhapticamp = "1 as designed, 2 doubles it, 0 turns it off.",
    reloadholdfire = "The trigger does nothing until the new magazine is in. To still fire the round in the chamber, set \"When the game's own reload starts\" (under Advanced) to At the seat. Off makes the reload for show only.",
    reloadpresspartial = "Only matters when you drop a magazine with a round still in the chamber.",
    reloadhidearms = "With the default arms your hands stay to hold the magazine until you pick a choice here yourself. Pick Never to keep them for good.",
    slidemarker = "Shows every grab zone (slide, magazine, the gun's well) as a see-through sphere, to set them by eye.",
    gripzonemarker = "Shows where your other hand takes the gun two-handed, as a see-through tube.",
    vehtp = "Your own cameras in every seat. Off gives the game's chase camera and gamepad controls.",
    vehaim = "The vehicle aims where your controller points. Off: every seat aims with the right stick. To switch only the seat you are in, click the left stick there.",
    vehstick = "With hand aiming, the right stick turns your view.",
    vehorbitrate = "How fast the right stick turns your view in a vehicle.",
    vehseatgrip = "Which button switches seats, since left X steps the camera mode.",
    vehpassswap = "In a passenger seat, the left trigger switches your weapon instead of zooming.",
    vehweaponswitch = "In the Seraph, the right stick click switches between its cannon and its bombs.",
    vehctrlclick = "Clicking the left stick in a seat switches between hand and stick aiming.",
    vehcamhidebody = "Hide Chief's body in the cameras that sit at your seat.",
    vehmarker = "A ring where the vehicle itself is aiming, beside your crosshair.",
    vehcamreadout = "A short note in front of you whenever the vehicle camera changes.",
    cullfix = "Keeps things you are not looking at loaded out to the draw distance. Only needed if distant things still pop out; it costs frame rate.",
    culldist = "40000 is 400 metres. Further costs frame rate; nearer buys it back.",
    lumensoftware = "About 20 percent less graphics work in our test. Bounced light comes out cooler and a little darker.",
    maprstickup = "Pushing the right stick up presses this button. L3 (left stick click) is sprint, the default.",
    mapdpadshift = "Hold right stick up to turn the left stick into the d-pad (the old way).",
    dpadhead = "Bring a hand near your head and the right stick becomes the d-pad.",
    scorehead = "Shows the scoreboard for as long as you hold left Y with that hand near your head.",
    voicehead = "Left X with that hand near your head opens your microphone; the same press closes it.",
    pausehead = "Opens the pause menu, even when the game window is not focused.",
    pausechord = "Left Y and right B pressed together open the pause menu; the same chord resumes.",
    rgripswallow = "The right grip switches weapons over your shoulder, so the game never sees it.",
    gripexclusive = "The left grip is for holding things, so it never throws a grenade (the left trigger does).",
    perflog = "Turn on, play a minute or two, turn off, then send log.txt from the mod's profile folder (UnrealVRMod\\HaloCampaignEvolved in your AppData Roaming folder).",
    rigfast = "Leave on. Off switches weapon tracking to an older, slower path, only for comparison when asked.",
    mapbtnlog = "Writes every button press to log.txt in the profile folder, to report a controls problem.",
}

-- ---------------------------------------------------------------- state
local user_catalog = nil   -- sections parsed from the reference
local dev_catalog  = nil   -- sections parsed from the dev mirror
local user_over    = {}    -- key -> value (active lines of halo_vr_user.cfg)
local dev_over     = {}    -- key -> value (active lines of halo_vr_dev.cfg)
local calib_over   = {}    -- key -> value (active lines of halo_vr_calib.cfg)
local pending_user = {}    -- key -> value string, or false = remove
local pending_dev  = {}
local once_cmds    = {}    -- one-shot commands (calib arm/reset), flushed on next write
local editbuf     = {}     -- "layer:key" -> in-progress text for text/hex fields
local calib_mode  = 0      -- plugin-reported armed calibration mode
local scope_arm   = 0      -- plugin-reported per-weapon scope trim armed (1 = waiting for a capture)
-- Same, for the per-weapon support-hand grip (off-centre handles). Absent from an older plugin's
-- status file reads 0, which shows the unarmed label rather than claiming a state it cannot have.
local grip_arm    = 0
local scope_base_arm = 0   -- plugin-reported BASE (global-fit) scope calibration armed
                           -- DECLARE IT HERE. Assigned in the status read and consumed by the
                           -- button; without a local it becomes a global assignment, which this
                           -- script's environment rejects -- and a raised error takes the WHOLE
                           -- panel down, not just this row. That is what "nothing shows in
                           -- Script UI" looks like (2026-09-06).
local hand_ready  = 0      -- plugin-reported: can the support-hand gesture do anything right now
local bind_capture = 0     -- plugin-reported armed bind capture (1 = waiting for a press)
local bind_key     = ""    -- which cfg key that capture will write
local eff_vals    = {}     -- key -> value the plugin is actually running (data/halo_vr_effective.txt)
local status_seen = false  -- the plugin has written a status file this session
local ref_missing = 0      -- plugin-reported: halo_vr_user_reference.txt is absent from the profile
local dev_missing = 0      -- plugin-reported: halo_vr_dev.cfg is absent from the profile
-- Plugin-reported setup problems for the warning box (issue_<name>=1 in the status file), and the box's
-- draw function, set beside warn_block. One table, so the next problem adds a field, not a top-level local.
local issues = { vdfix = 0 }
local height_status = nil  -- plugin-reported `height=` status line (auto height), shown verbatim
local reload_cal = 0       -- plugin-reported reload calibration: 0 none, 1 magazine hold, 2 belt spot
local reload_cal_tgt = 0   -- which animation range mode 7 calibrates
local reload_wpn = 0       -- the weapon in hand: 0 none, 1 no entry, 2 entry off, 3 on
local reload_wpn_name = ""
-- What the weapon in hand has (one table: the main chunk is near Lua's 200-local limit): a cover (the rocket launcher),
-- and a magazine the hand pulls out of the gun. `equip`: the plugin's "<weapon key>|<1 plays its equip animation,
-- 0 not, -1 no weapon>" report.
local reload_has = { cover = false, pullmag = false, chamber = false, maggrip = false, magbutton = true, absok = false, absolute = false }
local reload_engine = 0    -- 1: manual reload runs, so the support grip zone has its live calibration
local features     = nil   -- feature registry rows, from data/halo_vr_features.txt (plugin-generated)
local tier_state   = {}    -- tier name -> { on, source }
local feature_by_key = {}  -- master key -> feature row
local subkey_owner = {}    -- sub-setting key -> row of the feature it belongs to
local frame       = 0

-- ---------------------------------------------------------------- the look
-- The NitsuJack brand's dark mode (its brand bible, section 2): neutral blue-greys on "night", one accent, NitsuJack
-- blue, and amber/green only where they mean something (armed, running). Square corners: the brand's shapes are
-- rings and straight-edged pieces, never rounded rectangles. Colours are written 0xRRGGBB and packed for ImGui as
-- 0xAABBGGRR with arithmetic rather than bit operators, so the file stays plain Lua 5.1 syntax for the syntax check.
local function rgba(hex, a)
    local r = math.floor(hex / 65536) % 256
    local g = math.floor(hex / 256) % 256
    local b = hex % 256
    local al = math.floor((a or 1) * 255 + 0.5)
    -- An INTEGER, always: UEVR's push_style_color pushes nothing for a value it does not read as an int,
    -- and the recorded push would then pop someone else's colour.
    return math.floor(al * 16777216 + b * 65536 + g * 256 + r)
end
local C = {
    -- brand tokens: night (ground), panel (plates), raised (a second level), line (rules), snow / mist (text)
    panel = rgba(0x0E1217), pane = rgba(0x0E1217), column = rgba(0x161C23),
    frame = rgba(0x1F2630), frame_hover = rgba(0x29323E), frame_held = rgba(0x33404E),
    hairline = rgba(0x2C3540), hairline_bright = rgba(0x4A5866),
    text = rgba(0xE9EDF0), dim = rgba(0xA9B4BC),
    -- blue for shapes and fills; blue bright for small blue text; blue deep for fills under white text
    accent = rgba(0x2F9ECF), accent_text = rgba(0x4CB5E4), accent_deep = rgba(0x1E6F94),
    grab = rgba(0x1E6F94), grab_held = rgba(0x2F9ECF),
    wash = rgba(0x142B38),                -- blue at ~18% over night: the selected row, a header's fill
    warn = rgba(0xF4C552), good = rgba(0x7FE39A),
    armed = rgba(0x8A6414),               -- a button that is waiting on you (a calibration or capture is armed)
    clear = 0, row_alt = rgba(0xFFFFFF, 0.025),
}
-- Indices into the ImGui (1.89.9) that UEVR builds with: ImGuiCol_*, ImGuiStyleVar_*, and the flags used here.
local COL = { Text = 0, TextDisabled = 1, WindowBg = 2, ChildBg = 3, PopupBg = 4, Border = 5, BorderShadow = 6,
    FrameBg = 7, FrameBgHovered = 8, FrameBgActive = 9, ScrollbarBg = 14, ScrollbarGrab = 15,
    ScrollbarGrabHovered = 16, ScrollbarGrabActive = 17, CheckMark = 18, SliderGrab = 19,
    SliderGrabActive = 20, Button = 21, ButtonHovered = 22, ButtonActive = 23, Header = 24,
    HeaderHovered = 25, HeaderActive = 26, Separator = 27, TableHeaderBg = 42, TableBorderStrong = 43,
    TableBorderLight = 44, TableRowBg = 45, TableRowBgAlt = 46, TextSelectedBg = 47, NavHighlight = 49 }
local VAR = { WindowPadding = 2, ChildRounding = 7, ChildBorderSize = 8, PopupRounding = 9,
    PopupBorderSize = 10, FramePadding = 11, FrameRounding = 12, FrameBorderSize = 13, ItemSpacing = 14,
    ItemInnerSpacing = 15, IndentSpacing = 16, CellPadding = 17, ScrollbarSize = 18,
    ScrollbarRounding = 19, GrabMinSize = 20, GrabRounding = 21, ButtonTextAlign = 23 }
local WF_NO_SCROLLBAR, WF_NO_SCROLL_MOUSE, WF_PADDING = 8, 16, 65536
local TF_ROW_BG, TF_BORDERS_INNER_H, TF_STRETCH_PROP = 64, 128, 3 * 8192
local TC_STRETCH, TC_FIXED = 8, 16
-- Latin-1 only: UEVR's font atlas carries 0x20-0xFF, so anything past it draws as '?'.
local LAQUO, RAQUO, MIDDOT = "\194\171", "\194\187", "\194\183"

-- EVERY PUSH IS RECORDED, AND UNWOUND IF THE DRAW THROWS. The draw runs inside a pcall; a throw between a push
-- and its pop would be caught while ImGui's style stack (or a child window) stayed open -- one leak per frame,
-- which takes the rest of UEVR's menu with it. So each push notes what must close it, and the page unwinds
-- whatever is still open, innermost first, after the pcall returns.
local ui_stack = {}
local CLOSE = {
    col   = function() imgui.pop_style_color(1) end,
    var   = function() imgui.pop_style_var(1) end,
    font  = function() imgui.pop_font() end,
    child = function() imgui.end_child_window() end,
    window = function() imgui.end_window() end,
    table = function() imgui.end_table() end,
}
local function ui_open(kind) ui_stack[#ui_stack + 1] = kind end
local function ui_close(kind)
    local top = ui_stack[#ui_stack]
    if top ~= kind then error("closing a " .. kind .. " while a " .. tostring(top) .. " is innermost") end
    ui_stack[#ui_stack] = nil
    CLOSE[kind]()
end
local function ui_unwind(depth)
    while #ui_stack > depth do
        local kind = ui_stack[#ui_stack]
        ui_stack[#ui_stack] = nil
        pcall(CLOSE[kind])
    end
end
local function push_col(idx, c) imgui.push_style_color(idx, c); ui_open("col") end
local function pop_col(n) for _ = 1, (n or 1) do ui_close("col") end end
local function push_var(idx, v) imgui.push_style_var(idx, v); ui_open("var") end
-- A two-value style var needs UEVR's Vector2f; the binding silently pushes NOTHING for anything else, so a
-- missing type must not be recorded as a push. Returns 1 when it pushed, for the matching pop.
local function push_var2(idx, x, y)
    if Vector2f == nil or Vector2f.new == nil then return 0 end
    imgui.push_style_var(idx, Vector2f.new(x, y))
    ui_open("var")
    return 1
end
local function pop_var(n) for _ = 1, (n or 1) do ui_close("var") end end
local function push_font(idx) if idx ~= nil then imgui.push_font(idx); ui_open("font") end end
local function pop_font(idx) if idx ~= nil then ui_close("font") end end
local function begin_child(id, w, h, flags)
    local shown = imgui.begin_child_window(id, { w, h }, false, flags or 0)
    ui_open("child")   -- EndChild is owed whatever BeginChild returned
    return shown
end
local function end_child() ui_close("child") end

-- Sizes follow UEVR's own Font Size setting: `s` is 1 at the default 16 px.
local UI = { base = 16, s = 1, pad_x = 10, pad_y = 6, gap_x = 10, gap_y = 8, win_pad = 14, scroll_w = 16 }
local fonts = nil   -- { size, body, title, head, icons }: loaded by UI.load_fonts, never while UEVR's menu is drawn
-- ON STOCK UEVR, FONTS ARE NEVER LOADED WHILE THE MENU IS ON SCREEN. A load makes UEVR rebuild its font atlas, and on
-- D3D12 stock UEVR frees the old font texture, pipeline and vertex buffers at once
-- (ImGui_ImplDX12_InvalidateDeviceObjects) without waiting for the GPU, which may still be drawing earlier frames of
-- the menu with them. That is a GPU use-after-free; it can fault the driver, and UEVR then crashes uploading the new
-- atlas. So there the page only measures; the loads happen from the game tick, once UEVR's menu has been closed for
-- a while (see the bottom of this file), and until then the page draws in UEVR's own font, without badge logos.
-- The mod's own UEVR build waits for the GPU before a rebuild and says so through imgui.font_reload_is_safe(); there
-- draw_page loads the fonts at once, so the page follows a Font Size change while the menu is open (UI.live_fonts).
UI.load_fonts = function(base)
    -- The brand's typeface, Barlow (SIL OFL 1.1, licence beside it in fonts\): Medium for the page, SemiBold for the
    -- title and headings. Medium, not Regular: thin strokes shimmer in a headset, and UEVR's own Roboto is a Medium.
    -- A missing file makes UEVR load its own font at that size instead, so the page still reads.
    -- Each file and size is loaded once; UEVR rebuilds its atlas on the next frame.
    local okb, b = pcall(function() return imgui.load_font("Barlow-Medium.ttf", base, nil) end)
    local okt, t = pcall(function() return imgui.load_font("Barlow-SemiBold.ttf", math.floor(base * 1.45 + 0.5), nil) end)
    local okh, h = pcall(function() return imgui.load_font("Barlow-SemiBold.ttf", math.floor(base * 1.2 + 0.5), nil) end)
    -- The Support page's platform logos: a four-glyph font shipped in the profile's fonts\ folder
    -- (halo_vr_brand_icons.ttf, glyphs U+E000-E003). Without the file UEVR loads its own font
    -- instead, which has no such glyphs; the badges measure for that and drop the logo. The range also asks
    -- for "?" (0x3F): a font built with NO glyphs at all crashes ImGui, which is what a missing file would give.
    local oki, ic = pcall(function() return imgui.load_font("halo_vr_brand_icons.ttf", base, { 0x3F, 0x3F, 0xE000, 0xE003, 0 }) end)
    fonts = { size = base, body = okb and b or nil, title = okt and t or nil, head = okh and h or nil, icons = oki and ic or nil }
end
local function ensure_fonts()
    local ok, base = pcall(function() return imgui.get_default_font_size() end)
    if not ok or type(base) ~= "number" or base < 8 then base = 16 end
    UI.want_font_size = base   -- the tick loads fonts at this size (again, if UEVR's font size changes)
    local s = base / 16
    UI.base, UI.s = base, s
    UI.pad_x, UI.pad_y = math.floor(10 * s + 0.5), math.floor(6 * s + 0.5)
    UI.gap_x, UI.gap_y = math.floor(10 * s + 0.5), math.floor(8 * s + 0.5)
    UI.win_pad, UI.scroll_w = math.floor(14 * s + 0.5), math.floor(16 * s + 0.5)
end

local function push_theme()
    local s = UI.s
    push_col(COL.Text, C.text);              push_col(COL.TextDisabled, C.dim)
    push_col(COL.ChildBg, C.pane);           push_col(COL.PopupBg, C.column)
    push_col(COL.Border, C.hairline);        push_col(COL.BorderShadow, C.clear)
    push_col(COL.FrameBg, C.frame);          push_col(COL.FrameBgHovered, C.frame_hover)
    push_col(COL.FrameBgActive, C.frame_held)
    push_col(COL.ScrollbarBg, C.pane);       push_col(COL.ScrollbarGrab, C.hairline)
    push_col(COL.ScrollbarGrabHovered, C.hairline_bright)
    push_col(COL.ScrollbarGrabActive, C.accent_deep)
    push_col(COL.CheckMark, C.accent)
    push_col(COL.SliderGrab, C.grab);        push_col(COL.SliderGrabActive, C.grab_held)
    push_col(COL.Button, C.frame);           push_col(COL.ButtonHovered, C.frame_held)
    push_col(COL.ButtonActive, C.accent_deep)
    push_col(COL.Header, C.wash);            push_col(COL.HeaderHovered, C.frame_hover)
    push_col(COL.HeaderActive, C.frame_held)
    push_col(COL.Separator, C.hairline)
    push_col(COL.TableHeaderBg, C.column);   push_col(COL.TableBorderStrong, C.hairline)
    push_col(COL.TableBorderLight, C.hairline)
    push_col(COL.TableRowBg, C.clear);       push_col(COL.TableRowBgAlt, C.row_alt)
    push_col(COL.TextSelectedBg, C.accent_deep)
    push_col(COL.NavHighlight, C.accent)
    push_var(VAR.FrameRounding, 2 * s);      push_var(VAR.GrabRounding, 2 * s)
    push_var(VAR.PopupRounding, 2 * s);      push_var(VAR.ChildRounding, 0)
    push_var(VAR.ScrollbarRounding, 0)
    push_var(VAR.FrameBorderSize, 1);        push_var(VAR.PopupBorderSize, 1)
    push_var(VAR.ChildBorderSize, 1)
    push_var(VAR.GrabMinSize, 16 * s);       push_var(VAR.ScrollbarSize, UI.scroll_w)
    push_var(VAR.IndentSpacing, 18 * s)
    -- A controller's ray is a coarse pointer: roomy frames and gaps make bigger targets.
    push_var2(VAR.FramePadding, UI.pad_x, UI.pad_y)
    push_var2(VAR.ItemSpacing, UI.gap_x, UI.gap_y)
    push_var2(VAR.ItemInnerSpacing, 8 * s, 6 * s)
    push_var2(VAR.CellPadding, 8 * s, 6 * s)
    push_var2(VAR.WindowPadding, UI.win_pad, 12 * s)
end

-- A straight line on the current window's draw list (UEVR's draw.* helpers paint BEHIND every window, so they
-- cannot decorate one). A thick line doubles as a filled bar.
local function stroke(x1, y1, x2, y2, color, thick)
    imgui.draw_list_path_clear()
    imgui.draw_list_path_line_to({ x1, y1 })
    imgui.draw_list_path_line_to({ x2, y2 })
    imgui.draw_list_path_stroke(color, false, thick)
end

-- Width left on this line of the current window, keeping clear of a scrollbar that may appear.
local function avail_w()
    local ok, w = pcall(function()
        return imgui.get_window_size().x - imgui.get_cursor_pos().x - UI.win_pad - UI.scroll_w
    end)
    if not ok or w == nil or w < 60 then return 60 end
    return w
end

-- The heading strip's rule: a hairline across, a short thick stretch of the accent at its left.
local function accent_rule(w)
    local p = imgui.get_cursor_screen_pos()
    stroke(p.x, p.y + 1, p.x + w, p.y + 1, C.hairline, 1)
    stroke(p.x, p.y + 1.5, p.x + math.min(96 * UI.s, w), p.y + 1.5, C.accent, 3 * UI.s)
    imgui.item_size({ p.x, p.y }, { p.x + w, p.y + 4 * UI.s }, nil)
end

-- A search result's "Go to" lands here. go_to() only says where to go: the jump ARMS on the next frame, when the page
-- itself draws, because the result row draws the same setting right after its button and would otherwise take the
-- jump there, in the search list (the page then opened no section and scrolled to wherever that row had been). The
-- page opens every section holding the target, scrolls its row to the top of the view, washes it in the accent for a
-- moment, and keeps a screen of room under its end so a row near the bottom can still reach the top.
local jump = nil      -- { id, page, armed, wait, scrolled, until_frame }
local JUMP = { land = nil } -- land: { page, id } once landed; cleared when you leave that page or search again
function JUMP.wants(ids)
    if jump == nil or not jump.armed or jump.scrolled then return false end
    if type(ids) ~= "table" then return jump.id == ids end
    for _, k in ipairs(ids) do if k == jump.id then return true end end
    return false
end
-- Call right before a tree node that holds any of ids.
function JUMP.open_if(ids)
    if JUMP.wants(ids) then pcall(function() imgui.set_next_item_open(true) end) end
end
-- Call right before the row is drawn (set_scroll_here_y would aim at the row ABOVE: it uses the last item).
function JUMP.before(id)
    if not JUMP.wants(id) then return end
    pcall(function()
        local y = imgui.get_cursor_screen_pos().y - imgui.get_window_pos().y
        imgui.set_scroll_from_pos_y(y - UI.gap_y, 0.0)
    end)
    jump.scrolled = true
    jump.until_frame = frame + 150
    JUMP.land = { page = jump.page, id = id }
end
function JUMP.after(id, p0)
    if jump == nil or jump.id ~= id or jump.until_frame == nil then return end
    if frame >= jump.until_frame then jump = nil; return end
    local p1 = imgui.get_cursor_screen_pos()
    local wx, ww = imgui.get_window_pos().x, imgui.get_window_size().x
    local h = math.max(4, p1.y - p0.y - UI.gap_y * 0.5)
    local fade = (jump.until_frame - frame) / 150
    stroke(wx + 2, p0.y + h / 2, wx + ww - 2, p0.y + h / 2, rgba(0x2F9ECF, 0.18 * fade), h)
    stroke(wx + 4 * UI.s, p0.y, wx + 4 * UI.s, p0.y + h, C.accent, 4 * UI.s)
end

-- A heading is a jump target too ("head:<text>"): a calibration button found by search lands on its heading.
local function heading(text, color)
    imgui.spacing()
    local id = "head:" .. text
    JUMP.before(id)
    local p0 = imgui.get_cursor_screen_pos()
    push_font(fonts and fonts.head)
    imgui.text_colored(text, color or C.text)
    pop_font(fonts and fonts.head)
    accent_rule(avail_w())
    JUMP.after(id, p0)
end

-- A row of a page list: as tall as two lines of text, the selected one washed in the accent with a bar at its
-- left, and an optional note at its right (how many settings on that page you changed). True when clicked.
local function nav_row(id, label, selected, note, w, note_col)
    local h = math.floor(UI.base * 2.2 + 0.5)
    local p0 = imgui.get_cursor_screen_pos()
    local v = push_var2(VAR.ButtonTextAlign, 0, 0.5)
    push_col(COL.Button, selected and C.wash or C.clear)
    push_col(COL.ButtonHovered, C.frame_hover)
    push_col(COL.ButtonActive, C.frame_held)
    push_col(COL.Text, selected and C.text or C.dim)
    local clicked = imgui.button("    " .. label .. "##" .. id, { w, h })
    local hovered = imgui.is_item_hovered()
    pop_col(4)
    pop_var(v)
    if selected or hovered then
        stroke(p0.x + 2 * UI.s, p0.y, p0.x + 2 * UI.s, p0.y + h, selected and C.accent or C.hairline_bright, 4 * UI.s)
    end
    if note ~= nil and note ~= "" then
        local after = imgui.get_cursor_screen_pos()
        local tw = imgui.calc_text_size(note).x
        imgui.set_cursor_screen_pos({ p0.x + w - tw - UI.pad_x * 2, p0.y + (h - UI.base) / 2 })
        imgui.text_colored(note, note_col or C.accent_text)
        imgui.set_cursor_screen_pos({ after.x, after.y })
    end
    return clicked
end

-- The tab strip: flat buttons, the current one washed and underlined in the accent; wraps when narrow.
-- tabs = { {id, label, color} }. Returns the tab chosen this frame (or `cur`).
local function tab_strip(tabs, cur, w)
    local h = UI.base + UI.pad_y * 2
    local used = 0
    for i, t in ipairs(tabs) do
        local tw = imgui.calc_text_size(t.label).x + UI.pad_x * 2
        if i > 1 then
            if used + UI.gap_x + tw <= w then imgui.same_line() else used = 0 end
        end
        local sel = (cur == t.id)
        local p0 = imgui.get_cursor_screen_pos()
        push_col(COL.Button, sel and C.wash or C.clear)
        push_col(COL.ButtonHovered, C.frame_hover)
        push_col(COL.ButtonActive, C.frame_held)
        push_col(COL.Text, t.color or (sel and C.text or C.dim))
        if imgui.button(t.label .. "##tab_" .. t.id, { tw, h }) then cur = t.id end
        pop_col(4)
        if sel then stroke(p0.x, p0.y + h - 1.5 * UI.s, p0.x + tw, p0.y + h - 1.5 * UI.s, C.accent, 3 * UI.s) end
        used = used + (used > 0 and UI.gap_x or 0) + tw
    end
    return cur
end

-- The quiet button that takes something back to its default: flat until hovered. One per id scope.
local function reset_button()
    push_col(COL.Button, C.clear)
    push_col(COL.Text, C.dim)
    local clicked = imgui.button("Reset")
    pop_col(2)
    return clicked
end

local function trim(s)
    return (s:gsub("^%s+", ""):gsub("%s+$", ""))
end

-- A row's name: its plain label, else the first clause of its description, never the raw key.
local function label_for(entry)
    local l = LABELS[entry.key]
    if l ~= nil then return l end
    -- The first line collected since the previous key -- USUALLY this key's own first sentence. Blank
    -- lines never reach parse_file, so a sub-heading ("# ---- NAME ----") or a paragraph belonging to
    -- something else can come first: strip every heading dash, and when what is left is a value list
    -- ("0 = ...") or nothing, show the key itself rather than a stranger's sentence as this row's name.
    local d = (entry.desc or ""):gsub("\n.*", "")
    d = d:gsub("^[%-%s]+", ""):gsub("[%-%s]+$", "")
    -- "Feature: what this one does". Many sub-settings open with their feature's name, which gave
    -- every row under a feature the same label; take what follows when it reads as a description
    -- (a value list after the colon, "Lens shape: 1 = round", keeps the name before it).
    local head, rest = d:match("^([^:]+):%s*(.+)$")
    if head ~= nil and #head <= 24 and rest:match("^%a") then d = rest:sub(1, 1):upper() .. rest:sub(2) end
    local cut = d:find("[%.:%(]")
    if cut ~= nil then d = d:sub(1, cut - 1) end
    d = trim(d)
    if d == "" or d:match("^%d") then return entry.key end
    return d
end

local function need_names(list)
    local out = {}
    for _, k in ipairs(list) do
        local f = feature_by_key[k]
        out[#out + 1] = LABELS[k] or (f ~= nil and f.name) or (k == "blamangles" and "the aim hook (a developer setting)") or "another setting"
    end
    return table.concat(out, ", ")
end

-- Parse a catalog-shaped file: centered or left-aligned `# ==== NAME ====` banners open a
-- section; comment lines document; `#key=value` entries carry the defaults; ACTIVE `key=value`
-- lines are collected as overrides (the dev mirror holds catalog and overrides in one file).
-- Comment lines between a banner and an empty `#` line become the SECTION's own text.
local function parse_file(text)
    local sections = {}
    local active = {}
    if text == nil or text == "" then return sections, active end
    local current = nil
    local desc = {}
    local preamble = nil   -- non-nil while collecting section text
    local last_was_key = false
    for line in (text .. "\n"):gmatch("([^\n]*)\n") do
        line = line:gsub("\r$", "")
        -- A truly blank line (not an empty "#") ends a block: what came before it belonged to something else
        -- (another key's notes, a file-format example), not to the next key.
        if line == "" then
            if preamble == nil then desc = {}; last_was_key = false end
        end
        local banner = line:match("^#%s*=+%s(.-)%s=+%s*$")
        if banner == nil then
            local m = line:match("^#%s*=+%s+(.+)$")
            if m ~= nil then banner = (m:gsub("%s*=+%s*$", "")) end
        end
        local ckey, cdef = line:match("^#([%w_]+)=(.*)$")
        local akey, aval = line:match("^([%w_]+)=(.*)$")
        if banner ~= nil and banner ~= "" and not banner:match("^=+$") then
            if banner ~= "FULL SETTINGS CATALOG" then
                current = { name = banner, text = nil, keys = {} }
                sections[#sections + 1] = current
                preamble = {}
            else
                current = nil
                preamble = nil
            end
            desc = {}
            last_was_key = false
        elseif ckey ~= nil and current ~= nil then
            if preamble ~= nil then
                -- no separator seen: the collected lines were this key's description
                desc = preamble
                preamble = nil
            end
            current.keys[#current.keys + 1] = { key = ckey, default = trim(cdef), desc = table.concat(desc, "\n") }
            last_was_key = true
        elseif akey ~= nil then
            active[akey:lower()] = trim(aval)
        elseif line:match("^#") then
            local c = line:match("^#%s?(.*)$")
            if c ~= nil and not c:match("^=+$") then
                if preamble ~= nil then
                    if c == "" then
                        -- empty comment closes the section preamble
                        if #preamble > 0 and current ~= nil then current.text = table.concat(preamble, "\n") end
                        preamble = nil
                    else
                        preamble[#preamble + 1] = c
                    end
                elseif c:match("^%-%-%-%-") then
                    -- A dashed sub-heading ("---- TWO-ARM RECON ----") starts a new block: whatever came before it
                    -- belonged to something else, and the heading itself is not anyone's description.
                    desc = {}
                    last_was_key = false
                elseif c ~= "" then
                    if last_was_key then
                        desc = {}
                        last_was_key = false
                    end
                    desc[#desc + 1] = c
                end
            end
        end
    end
    return sections, active
end

local function write_commands()
    local lines = {}
    for k, v in pairs(pending_user) do
        lines[#lines + 1] = (v == false) and ("-" .. k) or (k .. "=" .. v)
    end
    for k, v in pairs(pending_dev) do
        lines[#lines + 1] = (v == false) and ("dev:-" .. k) or ("dev:" .. k .. "=" .. v)
    end
    for _, c in ipairs(once_cmds) do
        lines[#lines + 1] = c
    end
    fs.write(FILES.CMD, table.concat(lines, "\n") .. "\n")
    once_cmds = {}
end

local function queue(layer, key, value)
    if layer == "dev" then pending_dev[key] = value else pending_user[key] = value end
    write_commands()
end

local function fire(cmd)
    once_cmds[#once_cmds + 1] = cmd
    write_commands()
end

local function fmt_num(n, as_int)
    if as_int then return string.format("%d", math.floor(n + 0.5)) end
    return string.format("%.6g", n)
end

local function refresh()
    frame = frame + 1
    if (frame % 60) ~= 1 then return end
    -- command file gone = the plugin consumed it; the mirrors refresh in the same poll
    if (next(pending_user) ~= nil or next(pending_dev) ~= nil) and fs.read(FILES.CMD) == "" then
        pending_user = {}
        pending_dev = {}
    end
    local _
    _, user_over  = parse_file(fs.read(FILES.USER))
    _, calib_over = parse_file(fs.read(FILES.CALIB))
    dev_catalog, dev_over = parse_file(fs.read(FILES.DEV))
    if dev_catalog ~= nil and #dev_catalog == 0 then dev_catalog = nil end
    if user_catalog == nil then
        local s = parse_file(fs.read(FILES.REF))
        if #s > 0 then user_catalog = s end
    end
    _, eff_vals = parse_file(fs.read(FILES.EFF))
    local status = fs.read(FILES.STATUS)
    status_seen = (status ~= nil and status ~= "")
    calib_mode = tonumber(status:match("calibmode=(%d+)") or "0") or 0
    -- The plugin is the authority on this too: the arm is CONSUMED by the capture, so a button
    -- tracking its own click would keep claiming "armed" after the gesture had already spent it.
    scope_arm  = tonumber(status:match("scopearm=(%d+)") or "0") or 0
    -- Same authority rule as scope_arm: the plugin owns it, because the capture consumes the arm.
    grip_arm   = tonumber(status:match("griparm=(%d+)") or "0") or 0
    reload_has.equip = status:match("equipanim=([^\r\n]*)")
    -- Same reasoning as scope_arm: the plugin CONSUMES this on capture, so the panel reads it
    -- back rather than trusting its own click. Absent (older plugin) reads 0, which simply shows
    -- the unarmed label instead of claiming a state the plugin does not have.
    scope_base_arm = tonumber(status:match("scopebasearm=(%d+)") or "0") or 0
    -- The plugin is the authority on the armed state, not our own click: an arm expires on a
    -- timeout we never see, and a capture completes while the menu is closed. Reading it back
    -- is what stops the panel from claiming "armed" at a plugin that has long since moved on.
    bind_capture = tonumber(status:match("bindcapture=(%d+)") or "0") or 0
    bind_key     = status:match("bindkey=([%w_]*)") or ""
    -- Absent (an older plugin) reads as 0, which shows the "not available" note rather than
    -- offering a button that would arm a mode nothing looks at. Failing toward the explanation is
    -- the right way round for a mismatch the player did not cause.
    hand_ready   = tonumber(status:match("handready=(%d+)") or "0") or 0
    ref_missing = tonumber(status:match("refmissing=(%d+)") or "0") or 0
    dev_missing = tonumber(status:match("devmissing=(%d+)") or "0") or 0
    -- Absent (an older plugin, or the API layer not running) reads 0: no box, rather than a guess.
    issues.vdfix = tonumber(status:match("issue_vdfix=(%d+)") or "0") or 0
    -- Written only by a build made from a release tag. Any other build names no version, and neither does the menu.
    UI.modversion = status:match("modversion=([%w%.%-_]+)") or ""
    height_status = status:match("height=([^\r\n]*)")
    -- The plugin owns it: a save from the trigger ends the calibration while this menu is closed.
    reload_cal = tonumber(status:match("reloadcal=(%d+)") or "0") or 0
    -- Which of the animation-range calibrations is armed, and the weapon in hand: 0 none, 1 no entry of its own (the
    -- game's reload), 2 its entry is switched off, 3 on; its name runs to the end of the line.
    reload_cal_tgt  = tonumber(status:match("reloadcaltgt=(%d+)") or "0") or 0
    reload_wpn      = tonumber(status:match("reloadwpn=(%d+)") or "0") or 0
    reload_engine   = tonumber(status:match("reloadengine=(%d+)") or "0") or 0
    reload_wpn_name = status:match("reloadwpnname=([^\r\n]*)") or ""
    reload_has.cover   = status:match("reloadcover=1") ~= nil
    reload_has.pullmag = status:match("reloadpullmag=1") ~= nil
    reload_has.chamber = status:match("reloadchamber=1") ~= nil
    reload_has.maggrip = status:match("reloadmaggrip=1") ~= nil
    reload_has.magbutton = status:match("reloadmagbutton=0") == nil
    reload_has.absok    = status:match("reloadabsok=1") ~= nil
    reload_has.absolute = status:match("reloadabsolute=1") ~= nil
    -- The game's own controller layout: whether the mod is re-sending the VR buttons in it.
    local ltext = fs.read(FILES.LAYOUT) or ""
    local lnotes = {}
    for n in ltext:gmatch("note=([^\r\n]*)") do lnotes[#lnotes + 1] = n end
    local lactions = {}
    local any_action = false
    for code, name in ltext:gmatch("action=0x(%x+)|([^\r\n]*)") do
        lactions[tonumber(code, 16)] = name
        any_action = true
    end
    if not any_action then lactions = FILES.layout.actions end
    FILES.layout = { state = ltext:match("state=(%a+)") or "", notes = lnotes, actions = lactions }
    -- The feature registry lives in the plugin; the menu only draws what it publishes.
    local ftext = fs.read(FILES.FEAT)
    if ftext ~= nil and ftext ~= "" then
        local list, tl, byk, subs = {}, {}, {}, {}
        for line in ftext:gmatch("[^\r\n]+") do
            local p = {}
            for field in (line .. "|"):gmatch("([^|]*)|") do p[#p + 1] = field end
            if p[1] == "tier" and #p >= 4 then
                tl[p[2]] = { on = tonumber(p[3]) or 0, source = p[4] }
            elseif p[1] == "feature" and #p >= 11 then
                local FEATURE_NAMES = { worldscalefollow = "UEVR's world scale sets the arm scale" }
                local f = { key = p[2], on = p[3], tier = p[4], group = p[5], name = FEATURE_NAMES[p[2]] or p[6], desc = p[7],
                            subkeys = {}, needs = {}, value = tonumber(p[10]) or 0, source = p[11] }
                for k in p[8]:gmatch("[^,]+") do f.subkeys[#f.subkeys + 1] = k; subs[k] = f end
                for k in p[9]:gmatch("[^,]+") do f.needs[#f.needs + 1] = k end
                list[#list + 1] = f
                byk[f.key] = f
            end
        end
        features, tier_state, feature_by_key, subkey_owner = list, tl, byk, subs
    end
end

-- current value as a STRING: queued, else the file's override, else the catalog default
local function effective(entry, layer)
    local pend = (layer == "dev") and pending_dev or pending_user
    local over = (layer == "dev") and dev_over or user_over
    local p = pend[entry.key]
    if p ~= nil and p ~= false then return p, true end
    if p == false then return entry.default, false end
    local o = over[entry.key]
    if o ~= nil then return o, true end
    -- No override of yours: show what the plugin is RUNNING, not the catalog default. They differ
    -- whenever halo_vr.cfg itself sets the key, and a checkbox that disagrees with the game is
    -- worse than no checkbox.
    if layer ~= "dev" and eff_vals[entry.key] ~= nil then return eff_vals[entry.key], false end
    return entry.default, false
end

-- Running value of any key by name, for dependency checks: queued, else your override, else the
-- plugin-reported value, else nil (unknown).
local function running_value(key)
    local p = pending_user[key]
    if p ~= nil and p ~= false then return p end
    if user_over[key] ~= nil then return user_over[key] end
    return eff_vals[key]
end

-- A dependency is unmet only when the plugin has told us it is off. Unknown (older plugin, no
-- effective mirror yet) never greys anything out.
local function unmet_needs(hint)
    if hint == nil or hint.needs == nil then return nil end
    local missing = {}
    for _, dep in ipairs(hint.needs) do
        local v = tonumber(running_value(dep))
        if v ~= nil and v == 0 then missing[#missing + 1] = dep end
    end
    if #missing == 0 then return nil end
    return missing
end

-- begin_disabled/end_disabled exist in current UEVR builds; guarded so an older build only loses
-- the greying, never the panel.
local function begin_disabled(on)
    if not on then return false end
    local ok = pcall(function() imgui.begin_disabled(true) end)
    return ok
end
local function end_disabled(active)
    if active then pcall(function() imgui.end_disabled() end) end
end

-- ---------------------------------------------------------------- text wrapping
-- imgui.text does not wrap, and this build's Lua bindings expose no wrapped-text call, so long
-- lines clip at the panel edge. Wrap to the panel's MEASURED width instead: each source line is
-- kept as its own line (so aligned value tables survive), and only over-long lines are
-- soft-wrapped at word boundaries. Prose continues flush left; a list item's continuation hangs
-- under its text, not under its number or dash.
-- The width is measured with the font in use and stops short of the scrollbar, which is drawn over the page. The
-- wrapped lines are kept per text and width, so a page that does not change measures nothing.
UI.wrapped = { n = 0, lines = {} }
UI.fits = function(line, w)   -- the longest start of `line` that fits in `w`, and the rest (nil when it all fits)
    if imgui.calc_text_size(line).x <= w then return line, nil end
    local best = nil
    for p in line:gmatch("%S()%s+") do
        if imgui.calc_text_size(line:sub(1, p - 1)).x > w then break end
        best = p
    end
    if best ~= nil then return line:sub(1, best - 1), line:sub(best) end
    -- One word wider than the page (a path): cut it, never in the middle of a character.
    local n = #line
    while n > 1 and (imgui.calc_text_size(line:sub(1, n)).x > w or (line:byte(n + 1) or 0) >= 0x80 and line:byte(n + 1) < 0xC0) do
        n = n - 1
    end
    return line:sub(1, n), line:sub(n + 1)
end

-- Lines that must keep their own line: indented text, numbered/dashed list items, banners.
local function is_verbatim(line)
    return line:match("^%s") ~= nil or line:match("^%d+%s*[=%.%)]") ~= nil
        or line:match("^[-%*>]") ~= nil
end

-- `w` is the width to keep to; without it, the width left on this line of the window.
local function print_text_block(s, w)
    if s == nil or s == "" then return end
    w = math.max(60, math.floor(w or avail_w()))
    local id = w .. ":" .. math.floor(imgui.calc_text_size("0123456789").x) .. ":" .. s
    local done = UI.wrapped.lines[id]
    if done == nil then
        -- REFLOW first: the catalog files hard-wrap their prose at file width, which reads as a
        -- sawtooth once re-wrapped to the panel. Consecutive plain prose lines merge into one
        -- paragraph so the panel's own wrap decides every break; verbatim lines stay as they are.
        local units = {}
        local prose = nil
        for line in s:gmatch("[^\n]+") do
            if is_verbatim(line) then
                if prose ~= nil then units[#units + 1] = prose; prose = nil end
                units[#units + 1] = line
            elseif prose == nil then
                prose = line
            else
                prose = prose .. " " .. line
            end
        end
        if prose ~= nil then units[#units + 1] = prose end

        done = {}
        for _, unit in ipairs(units) do
            -- continuation lines hang under a list item's text, not under its number
            local lead = unit:match("^(%s*%d+[%.%)=]%s)") or unit:match("^(%s*[-*]%s)")
            local hang = lead ~= nil and string.rep(" ", #lead) or ""
            local line = unit
            while line ~= nil do
                local head, rest = UI.fits(line, w)
                if trim(head) ~= "" then done[#done + 1] = head end
                rest = (rest ~= nil) and trim(rest) or ""
                line = nil
                if rest ~= "" then line = (#head > #hang) and (hang .. rest) or rest end
            end
        end
        if UI.wrapped.n >= 600 then UI.wrapped.n, UI.wrapped.lines = 0, {} end   -- texts with live numbers in them
        UI.wrapped.n = UI.wrapped.n + 1
        UI.wrapped.lines[id] = done
    end
    for _, line in ipairs(done) do imgui.text(line) end
end

-- A name or a heading that may be longer than the page is wide.
UI.line = function(s, color)
    push_col(COL.Text, color or C.text)
    print_text_block(s)
    pop_col(1)
end

-- Explanations in the secondary colour, warnings in amber: the same wrapping, a different voice.
local function dim_block(s)
    if s == nil or s == "" then return end
    push_col(COL.Text, C.dim)
    print_text_block(s)
    pop_col(1)
end
local function warn_block(s)
    if s == nil or s == "" then return end
    push_col(COL.Text, C.warn)
    print_text_block(s)
    pop_col(1)
end

-- THE SETUP-PROBLEM BOX: problems the mod can see in how the game is being run, each with what to do about it. At
-- the top of Quick setup, the narrow layout's page list and Troubleshooting, and ABSENT when nothing is wrong:
-- an "all clear" box every time would teach players to skip it.
issues.draw = function()
    local list = {}
    if issues.vdfix ~= 0 then
        list[#list + 1] = { "UEVR's Virtual Desktop Fix is on",
            "The mod normally switches it off, but that has been turned off (xrlayervdfixdrop=0 in " ..
            "halo_vr_dev.cfg). The fix makes head turns judder with current versions of Virtual Desktop, even " ..
            "at a steady frame rate. Remove that line to let the mod switch it off again, or untick Virtual " ..
            "Desktop Fix in UEVR's menu under Runtime" .. (UI.host.on and " (click UEVR settings in the page list first)" or "") ..
            ". UEVR turns it back on at every launch through SteamVR " ..
            "while Virtual Desktop's Streamer is open." }
    end
    if #list == 0 then return end
    imgui.spacing()
    local p0 = imgui.get_cursor_screen_pos()
    local inset = math.floor(14 * UI.s)
    imgui.indent(inset)
    push_font(fonts and fonts.head)
    imgui.text_colored(#list == 1 and "Problem found" or (#list .. " problems found"), C.warn)
    pop_font(fonts and fonts.head)
    for _, it in ipairs(list) do
        imgui.text_colored(it[1], C.warn)
        print_text_block(it[2])
    end
    imgui.unindent(inset)
    local p1 = imgui.get_cursor_screen_pos()
    stroke(p0.x + 2 * UI.s, p0.y, p0.x + 2 * UI.s, p1.y - UI.gap_y, C.warn, 3 * UI.s)
    imgui.spacing()
end

-- ---------------------------------------------------------------- widgets
-- Binding/button defaults show by NAME in tooltips; everything else shows its raw value.
local function default_label(entry, hint)
    if entry.default == "" then return "(empty)" end
    if hint ~= nil and (hint.t == "key" or hint.t == "btn") then
        local n = tonumber(entry.default)
        if n ~= nil then
            local nm = named_lookup(hint.t == "key" and KEY_NAMES or BTN_NAMES, math.floor(n))
            if nm ~= nil then return nm end
        end
    end
    if hint ~= nil and (hint.t == "enum" or hint.t == "choice") then
        local dv = tonumber(entry.default)
        for i, v in ipairs(hint.values or {}) do
            if v == dv then return (hint.disp or hint.names or hint.items)[i] or entry.default end
        end
        if hint.t == "choice" then
            for i, v in ipairs(hint.items) do if v == entry.default then return (hint.names or hint.items)[i] end end
        end
    elseif hint ~= nil and hint.t == "bool" then
        return (tonumber(entry.default) or 0) ~= 0 and "on" or "off"
    end
    return entry.default
end

-- THE RIGHT WIDGET FOR A SETTING NOBODY WROTE A HINT FOR. Read from the setting itself: a key or button code is a
-- named dropdown; a setting whose text lists its numbered choices ("0 = off, 1 = on, 2 = ...", or "(0 off, 1 hide,
-- 2 hide and shrink)") is a dropdown of those choices, or a checkbox when the choices are just 0 and 1; a 0/1 setting
-- whose text says what 0 or 1 does is a checkbox. Anything less certain stays a number: a checkbox on a setting that
-- takes 0..2 would silently replace a chosen 2 with a 1.
local function parse_choices(desc, default)
    if desc == nil or desc == "" then return nil end
    local dv = tonumber(default)
    if dv == nil or dv ~= math.floor(dv) then return nil end
    local function collect(iter)
        local vals, items, seen = {}, {}, {}
        for v, t in iter do
            local n = tonumber(v)
            t = trim(t or "")
            if n ~= nil and t ~= "" and not seen[n] then
                seen[n] = true
                vals[#vals + 1] = n
                items[#items + 1] = (t:gsub("^%l", string.upper))
            end
        end
        return vals, items, seen
    end
    local vals, items, seen = collect(desc:gmatch("(%-?%d+)%s*=%s*([^,;%.\n%)]+)"))
    if #vals < 2 or not seen[dv] then
        local inner = desc:match("%((%-?%d+ [^%)]+)%)")
        if inner == nil then return nil end
        local parts = {}
        for part in (inner .. ","):gmatch("%s*([^,]+),") do
            local v, t = part:match("^(%-?%d+)%s+(.+)$")
            if v == nil then return nil end
            parts[#parts + 1] = { v, t }
        end
        local i = 0
        vals, items, seen = collect(function() i = i + 1; if parts[i] then return parts[i][1], parts[i][2] end end)
        if #vals < 2 or not seen[dv] then return nil end
    end
    for _, v in ipairs(vals) do if v ~= math.floor(v) then return nil end end
    return vals, items
end

local inferred = {}
local function infer_hint(entry)
    local cached = inferred[entry.key]
    if cached ~= nil then return cached or nil end
    local d, desc = entry.default or "", entry.desc or ""
    local h = false
    if d:match("^0x%x+$") then
        h = { t = (#d <= 4) and "key" or "btn" }
    else
        local vals, items = parse_choices(desc, d)
        if vals ~= nil then
            local only01 = (#vals == 2 and ((vals[1] == 0 and vals[2] == 1) or (vals[1] == 1 and vals[2] == 0)))
            if only01 then h = { t = "bool" } else h = { t = "enum", items = items, values = vals } end
        elseif (d == "0" or d == "1") and not desc:find("[2-9]%s*=") and not desc:find("[,;:]%s*[2-9]%s+%a") then
            local l = " " .. desc:lower()
            for _, cue in ipairs({ "[^%d%.]0 = ", "[^%d%.]1 = ", " 0 is off", " 0 turns", " 0 off", " 1 on",
                                   "set to 0", "set 0", " 0 never", " 0 ignores", " 0 hides", " 0 disables",
                                   " 0 leaves", " 0 keeps", " 0 makes", " 0 = " }) do
                if l:find(cue) then h = { t = "bool" }; break end
            end
        end
    end
    inferred[entry.key] = h
    return h or nil
end


-- Tooltips come from the catalog, written for the settings file: "set mapbtnlog=1". In the menu that reads as
-- "\"Log button presses\" on". Only keys the catalog knows are rewritten.
local plain_map, plain_for = nil, nil
local function plain_text(s)
    if s == nil or user_catalog == nil then return s end
    if plain_for ~= user_catalog then
        plain_map, plain_for = {}, user_catalog
        for _, section in ipairs(user_catalog) do for _, e in ipairs(section.keys) do plain_map[e.key] = e end end
    end
    return (s:gsub("([%a][%w_]*)=([%w%.%-]*)", function(k, v)
        local e = plain_map[k:lower()]
        if e == nil or PLAYER_HIDDEN[e.key] then return nil end
        local h = HINTS[e.key] or infer_hint(e)
        if v == "" then return "\"" .. label_for(e) .. "\"" end
        if h ~= nil and h.t == "bool" and (v == "0" or v == "1") then v = (v == "1") and "on" or "off" end
        return "\"" .. label_for(e) .. "\" " .. v
    end))
end

local function draw_entry(entry, layer, opts)
    if MENU_HIDDEN[entry.key] or (layer == "user" and UI.lens.hides(entry.key)) then return end
    local key = entry.key
    local hint = HINTS[key]
    -- Dev knobs never take the player hints (their ranges are player UX), but a 0/1 or numbered-choice knob still
    -- gets the right widget.
    if layer == "dev" or hint == nil then hint = infer_hint(entry) end

    if layer == "user" then JUMP.before(key) end
    local jp0 = imgui.get_cursor_screen_pos()
    imgui.push_id(layer .. ":" .. key)

    if hint ~= nil and (hint.hide or hint.t == "hide") then
        imgui.pop_id()
        return
    end
    if hint ~= nil and hint.textdesc then
        print_text_block(entry.desc)
    end

    local cur, overridden = effective(entry, layer)
    local num = tonumber(cur)
    local lbl = (layer == "dev") and key or label_for(entry)
    local y0 = imgui.get_cursor_screen_pos().y

    -- DEPENDENCIES. A switch whose prerequisite is off is greyed out and says which one, instead
    -- of accepting a change that would silently do nothing.
    local missing = (layer ~= "dev") and unmet_needs(hint) or nil
    if missing ~= nil then
        warn_block("Needs " .. need_names(missing) .. " on")
    end
    local disabled = begin_disabled(missing ~= nil)

    -- LAYOUT: a switch is one line, its name beside the box. Everything else puts its name on its own line
    -- and the control under it at full width, so a long name is never cut off at the pane's edge. The
    -- control stops short of the Reset button's room whether or not the button shows, so every control on
    -- the page lines up.
    local is_bool = (hint ~= nil and hint.t == "bool")
    local reset_w = imgui.calc_text_size("Reset").x + UI.pad_x * 2
    local label_hovered = false
    if not is_bool then
        print_text_block(lbl)
        label_hovered = imgui.is_item_hovered()
        imgui.set_next_item_width(math.max(80, avail_w() - reset_w - UI.gap_x))
    end
    local wl = "##" .. key   -- the name is drawn above; the control keeps an id of its own

    if is_bool then
        local box = lbl
        if imgui.calc_text_size(lbl).x + UI.base * 2 + UI.pad_x > avail_w() then   -- a name too long to sit beside its box
            print_text_block(lbl)
            label_hovered = imgui.is_item_hovered()
            box = "On" .. wl
        end
        local changed, v = imgui.checkbox(box, (num or 0) ~= 0)
        if changed then queue(layer, key, v and "1" or "0") end
    elseif hint ~= nil and hint.t == "slider" and hint.int then
        local changed, v = imgui.slider_int(wl, math.floor((num or 0) + 0.5), hint.min, hint.max)
        if changed then queue(layer, key, fmt_num(v, true)) end
    elseif hint ~= nil and hint.t == "slider" then
        local changed, v = imgui.slider_float(wl, num or 0, hint.min, hint.max)
        if changed then queue(layer, key, fmt_num(v, false)) end
    elseif hint ~= nil and hint.t == "drag" and hint.int then
        local changed, v = imgui.drag_int(wl, math.floor((num or 0) + 0.5), 1, hint.min, hint.max)
        if changed then queue(layer, key, fmt_num(v, true)) end
    elseif hint ~= nil and hint.t == "drag" then
        local speed = hint.speed or ((hint.max - hint.min) / 250)
        local changed, v = imgui.drag_float(wl, num or 0, speed, hint.min, hint.max)
        if changed then queue(layer, key, fmt_num(v, false)) end
    elseif hint ~= nil and hint.t == "enum" then
        local idx = 1
        for i, val in ipairs(hint.values) do
            if val == math.floor((num or 0) + 0.5) then idx = i end
        end
        -- Choices read as names, so each starts with a capital (the tables keep their own spelling).
        if hint.disp == nil then
            hint.disp = {}
            for i, s in ipairs(hint.items) do hint.disp[i] = (s:gsub("^%l", string.upper)) end
        end
        local changed, sel = imgui.combo(wl, idx, hint.disp)
        if changed and hint.values[sel] ~= nil then queue(layer, key, fmt_num(hint.values[sel], true)) end
    elseif hint ~= nil and hint.t == "choice" then
        local idx = 1
        for i, s in ipairs(hint.items) do
            if s == tostring(cur):lower() or tostring(i - 1) == tostring(cur) then idx = i end
        end
        local changed, sel = imgui.combo(wl, idx, hint.names or hint.items)
        if changed and hint.items[sel] ~= nil then queue(layer, key, hint.items[sel]) end
    elseif hint ~= nil and (hint.t == "key" or hint.t == "btn") then
        -- named dropdown: the file stores a numeric code, the player picks a name
        local list = (hint.t == "key") and KEY_NAMES or BTN_NAMES
        local v = math.floor((num or 0) + 0.5)
        local items = {}
        local idx = nil
        for i, e in ipairs(list) do
            items[i] = e[2]
            if e[1] == v then idx = i end
        end
        if idx == nil then
            items[#items + 1] = "(custom value from the file)"
            idx = #items
        end
        local changed, sel = imgui.combo(wl, idx, items)
        if changed and list[sel] ~= nil then
            queue(layer, key, string.format("0x%04X", list[sel][1]))
        end
    elseif (hint ~= nil and (hint.t == "hex" or hint.t == "text")) or num == nil then
        -- buffered text: commit with the Set button so half-typed values never reach the file
        local bkey = layer .. ":" .. key
        local buf = editbuf[bkey]
        if buf == nil then buf = cur end
        imgui.set_next_item_width(math.max(80, avail_w() - reset_w - UI.gap_x * 2
                                               - imgui.calc_text_size("Set").x - UI.pad_x * 2))
        local changed, v = imgui.input_text(wl, buf, 0)
        if changed then editbuf[bkey] = v end
        imgui.same_line()
        if imgui.button("Set") then
            local text = trim(editbuf[bkey] or cur)
            if hint ~= nil and hint.t == "hex" then
                local n = tonumber(text)
                if n ~= nil then queue(layer, key, string.format("0x%04X", math.floor(n))) end
            else
                queue(layer, key, text)
            end
            editbuf[bkey] = nil
        end
    else
        -- no hint (dev knobs, or a key added by a newer release): generic numeric widget
        local is_int = (cur:match("^-?%d+$") ~= nil)
        if is_int then
            local changed, v = imgui.drag_int(wl, math.floor(num + 0.5), 1, -1000000, 1000000)
            if changed then queue(layer, key, fmt_num(v, true)) end
        else
            local changed, v = imgui.drag_float(wl, num, 0.01, -1000000.0, 1000000.0)
            if changed then queue(layer, key, fmt_num(v, false)) end
        end
    end

    end_disabled(disabled)

    if not (hint ~= nil and hint.textdesc) and (label_hovered or imgui.is_item_hovered()) then
        local tip = entry.desc
        if tip == nil or tip == "" then tip = lbl end
        if layer == "user" then tip = tidy_tip(plain_text(tip)) end
        if layer == "user" and HELP[key] ~= nil then
            tip = TIPS[key] or ""
            -- Under Advanced the help line is not drawn beneath the row, so the tooltip carries it.
            if opts and opts.no_help then tip = HELP[key] .. ((tip ~= "") and (" " .. tip) or "") end
        end
        -- A tooltip is a few lines to read in a headset, not the reference: past ~600 characters it stops at a
        -- sentence and points at the full text.
        if #tip > 600 then
            local cut = tip:sub(1, 600):match("^.*()%.%s") or 600
            tip = tip:sub(1, cut) .. " (More in halo_vr_user_reference.txt.)"
        end
        if hint ~= nil and hint.needs ~= nil then
            tip = tip .. "\n\nneeds: " .. need_names(hint.needs)
        end
        local def = default_label(entry, hint)
        imgui.set_tooltip((tip ~= "" and (tip .. "\n\n") or "") .. "Default: " .. def)
    end

    if overridden then
        imgui.same_line()
        push_col(COL.Button, C.clear)
        push_col(COL.Text, C.dim)
        if imgui.button("Reset") then
            queue(layer, key, false)
            editbuf[layer .. ":" .. key] = nil
        end
        pop_col(2)
        if imgui.is_item_hovered() then
            imgui.set_tooltip("Remove your change: back to the default (" ..
                default_label(entry, hint) .. ")")
        end
        -- A setting you changed carries a cyan bar at the page's left edge, so a page shows at a glance
        -- what differs from the defaults.
        local wx = imgui.get_window_pos().x + 4 * UI.s
        local y1 = imgui.get_cursor_screen_pos().y - UI.gap_y
        stroke(wx, y0, wx, y1, C.accent, 3 * UI.s)
    end

    -- The one line of help under an up-front setting (the full text stays in the tooltip).
    if layer == "user" and HELP[key] ~= nil and not (opts and opts.no_help) then
        push_col(COL.Text, C.dim)
        print_text_block(HELP[key])
        pop_col(1)
    end

    imgui.pop_id()
    if layer == "user" then JUMP.after(key, jp0) end
end

-- A catalog entry that belongs to a switchable feature (its master or one of its sub-settings) is
-- drawn under that feature, in its tier section, instead of here. The author's released features
-- (tier stable) keep their rows in his own sections.
local function owned_by_tier_section(key)
    local f = feature_by_key[key] or subkey_owner[key]
    return f ~= nil and f.tier ~= "stable"
end

-- Auto height has a one-shot measurement, and this button is how a player takes one. Drawn beside
-- the Auto height switch: in User Settings while heightcal is Stable (below), under the feature's
-- group in its tier section otherwise. Only one of the two ever draws it -- the catalog skips the
-- switch whenever a tier section owns it. Defined above draw_catalog so that call can see it.
local function draw_height_calibration()
    imgui.push_id("calheight")
    if imgui.button("Calibrate height") then fire("calib:height") end
    if imgui.is_item_hovered() then
        imgui.set_tooltip("Measures your standing height. Press it, close this menu, then stand up\n" ..
                          "straight and look ahead while it measures.")
    end
    if height_status ~= nil and height_status ~= "" then
        -- The plugin's line names its modes and settings by their file words; show the menu's names.
        local hs = height_status:gsub("^absolute head", "standing, head"):gsub("^seated head", "seated, head")
                                :gsub("^eyes head", "eye height mode, head")
                                :gsub("needs absolute %+ a floor", "needs Standing and a floor")
                                :gsub("held by heightleash", "kept above Chief's eyes (Lowest view, under Advanced)")
                                :gsub("held by heightcap", "kept at Chief's eyes (Highest view, on the Height page)")
                                :gsub("lowered (%d+) cm by heightcap", "lowered %1 cm to Chief's eyes (Highest view, on the Height page)")
        print_text_block("Height: " .. hs)
    else
        print_text_block("Height: no reading yet (this version of the mod may not support the button yet)")
    end
    imgui.pop_id()
end

-- ---------------------------------------------------------------- MANUAL RELOAD
-- Manual reload and Rack the slide have their own section in User Settings (on by default since the manual reload
-- rework, 2026-11-17): the two switches, a few BASICS, then CALIBRATION in the order a player sets a weapon up, then
-- ADVANCED grouped by what each setting is about. Every key listed here, and every other setting the plugin lists
-- under either feature, is drawn there and nowhere else; a setting of theirs not listed lands in Advanced > Other,
-- so a key added later is never lost from the menu.
local RELOAD_BASICS  = { "reloadring", "reloadhaptic", "reloadholdfire", "rackeject", "rackejectlose", "reloadprompts", "reloadhintstyle", "reloadhidearms" }
local RELOAD_MARKERS = { "slidemarker", "gripzonemarker", "slidemarkeralpha" }
local RELOAD_ADVANCED = {
    { "Magazine", { "reloadseat", "reloadalign", "reloadlift", "reloadslidems", "reloadslidekeep", "reloadmagpick",
                    "reloadwellmarker", "reloadhandoff", "reloadhandrot" } },
    { "Belt", { "reloadmagbelt", "reloadmagbeltrot", "reloadmagoffw", "reloadmagrad", "reloadroomanchor" } },
    { "Charge handle (slide, pump, cover)", { "chargehandleradius", "slidetravel", "shotpumpwait", "coverbuttonhand", "slideoff",
                    "slidezoneback", "slidepartrotaxis", "slidefire", "slidefireback", "slidefireentry" } },
    { "Prompts", { "reloadhintturn", "reloadpromptdelay", "reloadinsertdelay", "reloadpromptwidth", "reloadpromptlift", "reloadpromptalpha", "reloadpromptfade",
                   "reloadpromptfont", "reloadhintthick", "reloadhintalpha", "reloadhintglow", "reloadhintcolor" } },
    { "Reload ring", { "reloadringscale", "reloadringthick" } },
    { "Feel and sound", { "reloadhapticamp", "shotkick", "reloadhapticms", "reloadpumphapticms", "reloadrumblemute", "reloadringalpha", "reloadakmute", "reloadakmimic" } },
    { "The game's reload underneath", { "reloadpresspartial", "reloadposefreeze", "reloadgunhold", "reloadgunholdms",
                    "reloadgunholdramp", "reloadanimrate", "reloadresetholds" } },
    { "Each weapon's reload state", { "reloadstate", "reloadstatesave", "reloadstatehide", "reloadstatewaitms",
                    "reloadstatedrop", "reloadstatedeath", "reloadstatelevel" } },
    { "Reload button and grip", { "reloadhold", "reloadwithhold", "zonesnap" } },
}
local RELOAD_OWN = { reloadvr = true, slidevr = true }
for _, k in ipairs(RELOAD_BASICS) do RELOAD_OWN[k] = true end
for _, k in ipairs(RELOAD_MARKERS) do RELOAD_OWN[k] = true end
for _, g in ipairs(RELOAD_ADVANCED) do for _, k in ipairs(g[2]) do RELOAD_OWN[k] = true end end

-- Drawn by the Manual reload section, so the catalog's own sections skip it.
local function reload_panel_owns(key)
    if RELOAD_OWN[key] then return true end
    local f = subkey_owner[key]
    return f ~= nil and (f.key == "reloadvr" or f.key == "slidevr")
end

local draw_reload_panel   -- defined below draw_feature, which it uses

-- PAGES. Each catalog section is a page of its own, reached from a list (or, when the menu is wide, from a
-- column beside it), instead of one long run of collapsing headers. The banners are capitals in the files;
-- the menu shows them in sentence case with the acronyms kept, and the list drops the parenthetical.
local ACRONYMS = { vr = true, hud = true, xr = true, pr = true, ui = true, fov = true }
local function nice_name(name)
    local s = name:lower():gsub("%s+%-%-%s+", ": ")
    s = s:gsub("%a+", function(w) return ACRONYMS[w] and w:upper() or w end)
    s = s:gsub("^%l", string.upper)
    return trim(s)
end
local function short_name(name)
    return trim((nice_name(name):gsub("%s*%b()", ""):gsub("%s*%b[]", "")))
end

-- How many of a page's settings you changed (queued or saved), for the note on its row.
local function count_changed(keys, layer)
    local over = (layer == "dev") and dev_over or user_over
    local pend = (layer == "dev") and pending_dev or pending_user
    local n = 0
    for _, k in ipairs(keys) do
        local p = pend[k]
        if (p ~= nil and p ~= false) or (p == nil and over[k] ~= nil) then n = n + 1 end
    end
    return n
end

local function catalog_pages(catalog, layer)
    local pages = {}
    local reload_added = false
    local function add_reload()
        pages[#pages + 1] = {
            id = "user:Manual reload", title = "Manual reload", short = "Manual reload",
            draw = function() draw_reload_panel() end,
            changed = function()
                local keys = {}
                for k, _ in pairs(user_over) do if reload_panel_owns(k) then keys[#keys + 1] = k end end
                for k, _ in pairs(pending_user) do
                    if reload_panel_owns(k) and user_over[k] == nil then keys[#keys + 1] = k end
                end
                return count_changed(keys, "user")
            end,
        }
        reload_added = true
    end
    for _, section in ipairs(catalog) do
        -- Manual reload sits with the weapon handling, just ahead of it.
        if layer == "user" and not reload_added and section.name:match("^VR WEAPON HANDLING") then add_reload() end
        local visible, keys = {}, {}
        for _, entry in ipairs(section.keys) do
            if not MENU_HIDDEN[entry.key] and (layer ~= "user"
                    or (not owned_by_tier_section(entry.key) and not reload_panel_owns(entry.key))) then
                visible[#visible + 1] = entry
                keys[#keys + 1] = entry.key
            end
        end
        if #visible > 0 then
            pages[#pages + 1] = {
                id = layer .. ":" .. section.name, title = nice_name(section.name), short = short_name(section.name),
                draw = function()
                    dim_block(section.text)
                    for _, entry in ipairs(visible) do
                        draw_entry(entry, layer)
                        if layer == "user" and entry.key == "heightcal" then draw_height_calibration() end
                    end
                end,
                changed = function() return count_changed(keys, layer) end,
            }
        end
    end
    if layer == "user" and not reload_added then add_reload() end
    return pages
end

-- Draw a set of pages. Narrow (UEVR's menu at its usual size): a list of pages, and a page with a way back
-- to the list. Wide (the menu dragged bigger): the list as a column beside the page. `intro` draws above.
local nav_sel  = {}   -- nav id -> page id shown ("" or nil = the list, in the narrow layout)
local nav_last = {}   -- nav id -> page id drawn last frame, to start a newly opened page at its top
local function draw_pages(nav_id, pages, intro, list_name, force_narrow)
    local w = avail_w()
    local wide = (not force_narrow) and w >= 760 * UI.s
    local sel = nav_sel[nav_id]
    local page = nil
    for _, p in ipairs(pages) do if p.id == sel then page = p end end
    if wide and page == nil and #pages > 0 then page = pages[1]; nav_sel[nav_id] = page.id end

    local function note_for(p)
        local n = p.changed and p.changed() or 0
        return (n > 0) and (n .. " changed") or nil
    end

    if not wide then
        local shown = page and page.id or ""
        if nav_last[nav_id] ~= nil and nav_last[nav_id] ~= shown then imgui.set_scroll_y(0) end
        nav_last[nav_id] = shown
        if page == nil then
            if intro then intro() end
            imgui.spacing()
            for i, p in ipairs(pages) do
                if nav_row(nav_id .. i, p.short, false, note_for(p), w) then nav_sel[nav_id] = p.id end
            end
            return
        end
        if nav_row(nav_id .. "back", LAQUO .. "  " .. list_name, false, nil, w) then nav_sel[nav_id] = nil end
        heading(page.title)
        page.draw()
        return
    end

    if intro then intro() end
    -- the column is widened by the scrollbar it may grow, and the rows keep clear of it
    local col_w = math.floor(250 * UI.s) + UI.scroll_w
    push_col(COL.ChildBg, C.column)
    begin_child("##nav_" .. nav_id, col_w, 0, WF_PADDING)
    local rw = col_w - UI.win_pad * 2 - UI.scroll_w
    for i, p in ipairs(pages) do
        if nav_row(nav_id .. i, p.short, p == page, note_for(p), rw) then nav_sel[nav_id] = p.id end
    end
    end_child()
    pop_col(1)
    imgui.same_line()
    begin_child("##page_" .. nav_id, 0, 0, WF_PADDING)
    if page ~= nil then
        if nav_last[nav_id] ~= page.id then imgui.set_scroll_y(0) end
        nav_last[nav_id] = page.id
        heading(page.title)
        page.draw()
    end
    end_child()
end

-- ---------------------------------------------------------------- feature tiers
-- Every switchable feature, from the plugin's registry, in a section per tier. The tier decides the
-- default; the player's own switch always wins, and the 'x' puts a feature back on its default.
-- A catalog entry by key, through a table built once per catalog load: the pages, the presets and the search ask for
-- hundreds of entries a frame, and a walk of the whole catalog for each one cost milliseconds while the menu is open.
local entry_map, entry_map_for = nil, nil
local function find_entry(key)
    if user_catalog == nil then return nil end
    if entry_map_for ~= user_catalog then
        entry_map, entry_map_for = {}, user_catalog
        for _, section in ipairs(user_catalog) do
            for _, e in ipairs(section.keys) do
                if entry_map[e.key] == nil then entry_map[e.key] = e end
            end
        end
    end
    return entry_map[key]
end

-- Which tiers each panel draws. devexperimental is deliberately NOT in TIER_ORDER: it belongs under
-- DEV Settings, beside the other knobs that carry a warning, not in the panel a curious player opens.
local TIER_ORDER     = { "beta", "preview", "experimental" }
local TIER_ORDER_DEV = { "devexperimental" }
local TIER_WORD  = { beta = "Beta", preview = "Preview", experimental = "Experimental",
                     devexperimental = "Dev experimental" }
local TIER_TEXT  = {
    beta = "Nearly finished features. They are on unless you switch them off.",
    preview = "Features close to ready. They are off until you switch them on.",
    experimental = "Features still being tested in the headset. They are off until you switch them on, " ..
                   "and they may change between releases.",
    devexperimental = "*** NOT READY TO BE OFFERED *** Unverified, or suspected redundant against " ..
                      "something the mod already does. These are here so they can be tested, not " ..
                      "because they are ready to use. Expect breakage, and expect them to disappear.",
}
-- Settings shown with a feature group though they are not that feature's own sub-settings.
local GROUP_EXTRAS = { Roomscale = { "hmdleashvert" }, ["Melee and grenades"] = { "holstergren", "stabilitygrenminthrow" } }

local function tier_switch_row(tier)
    local key = "tier" .. tier
    local ts = tier_state[tier] or { on = 0, source = "tier" }
    local p = pending_user[key]
    local cur = (p ~= nil and p ~= false) and p or user_over[key] or tostring(ts.on)
    if p == false then cur = tostring(ts.on) end
    local on = (tonumber(cur) or 0) ~= 0
    imgui.push_id("tierswitch")
    local changed, v = imgui.checkbox("Turn on every " .. TIER_WORD[tier] .. " feature", on)
    if changed then queue("user", key, v and "1" or "0") end
    if imgui.is_item_hovered() then
        imgui.set_tooltip("Switches every " .. TIER_WORD[tier] .. " feature at once.\n" ..
                          "A feature you switched yourself keeps your choice.")
    end
    if user_over[key] ~= nil and p == nil then
        imgui.same_line()
        push_col(COL.Button, C.clear)
        push_col(COL.Text, C.dim)
        if imgui.button("Reset") then queue("user", key, false) end
        pop_col(2)
        if imgui.is_item_hovered() then imgui.set_tooltip("Back to this tier's default") end
    end
    imgui.pop_id()
end

local function feature_source_text(f, on)
    if pending_user[f.key] ~= nil then return "saving..." end
    if user_over[f.key] ~= nil then return "your choice" end
    if f.source == "base" then return "set by the mod's configuration" end
    if f.source == "dev" then return "set by a developer file" end
    if f.source == "switch" then
        return (on and "on" or "off") .. " with every " .. TIER_WORD[f.tier] .. " feature"
    end
    return on and "on by default" or "off by default"
end

-- part: nil draws the checkbox and its settings; "master" only the checkbox line; "subs" only the
-- settings, under a label.
local function draw_feature(f, part)
    imgui.push_id("feature:" .. f.key)
    local p = pending_user[f.key]
    local cur = (p ~= nil and p ~= false) and p or user_over[f.key] or tostring(f.value)
    if p == false then cur = tostring(f.value) end
    local on = (tonumber(cur) or 0) ~= 0
    if part ~= "subs" then
        JUMP.before("feat:" .. f.key)
        local jp0 = imgui.get_cursor_screen_pos()
        local y0 = jp0.y
        local missing = unmet_needs(f)
        if missing ~= nil then warn_block("Needs " .. need_names(missing) .. " on") end
        -- Greyed only while off: a feature whose prerequisite went away can still be switched off.
        local dis = begin_disabled(missing ~= nil and not on)
        local changed, v = imgui.checkbox(f.name, on)
        if changed then queue("user", f.key, v and f.on or "0") end
        end_disabled(dis)
        if imgui.is_item_hovered() then imgui.set_tooltip(f.desc) end
        imgui.same_line()
        imgui.text_colored("(" .. feature_source_text(f, on) .. ")", C.dim)
        if user_over[f.key] ~= nil and p == nil then
            imgui.same_line()
            push_col(COL.Button, C.clear)
            push_col(COL.Text, C.dim)
            if imgui.button("Reset") then queue("user", f.key, false) end
            pop_col(2)
            if imgui.is_item_hovered() then imgui.set_tooltip("Back to this feature's default") end
            local wx = imgui.get_window_pos().x + 4 * UI.s
            stroke(wx, y0, wx, imgui.get_cursor_screen_pos().y - UI.gap_y, C.accent, 3 * UI.s)
        end
        JUMP.after("feat:" .. f.key, jp0)
    end
    if part ~= "master" and #f.subkeys > 0 then
        if part == "subs" then imgui.text_colored(f.name .. " settings", C.dim) end
        imgui.indent(20)
        local sub_dis = begin_disabled(not on)
        for _, sk in ipairs(f.subkeys) do
            local e = find_entry(sk)
            if e ~= nil then draw_entry(e, "user") end
        end
        end_disabled(sub_dis)
        imgui.unindent(20)
    end
    imgui.pop_id()
end

-- Whether a feature is on as the menu shows it: queued, else your override, else what the plugin runs.
local function feature_on(f)
    if f == nil then return true end
    local p = pending_user[f.key]
    local cur = (p ~= nil and p ~= false) and p or user_over[f.key] or tostring(f.value)
    if p == false then cur = tostring(f.value) end
    return (tonumber(cur) or 0) ~= 0
end

-- THE RELOAD CALIBRATIONS (the plugin's core/reload/Engine_calib.inl), in the order a weapon is set up. Each button
-- arms one; its steps are told on the text panel in the headset, so a button only says what it arms and shows that it
-- is armed. The armed state is read back from the plugin, which ends it on the trigger's save.
local function draw_reload_calibration()
    imgui.push_id("calreload")
    -- One of the calibrations that take a target, with its X to clear what it set.
    local function ma(cmd, mode, tgt, label, armed_label, clear, tip, clear_tip)
        local armed = (reload_cal == mode) and ((mode ~= 7 and mode ~= 10 and mode ~= 9 and mode ~= 2 and mode ~= 12) or reload_cal_tgt == tgt)
        if armed then imgui.push_style_color(21, C.armed) end
        if imgui.button(armed and armed_label or label) then fire(armed and "reloadcal:off" or cmd) end
        if armed then imgui.pop_style_color(1) end
        if imgui.is_item_hovered() then imgui.set_tooltip(tip) end
        imgui.same_line()
        if imgui.button("Clear##clr" .. clear) then fire("reloadcal:clear:" .. clear) end
        if imgui.is_item_hovered() then imgui.set_tooltip(clear_tip) end
        if armed then
            imgui.same_line()
            imgui.text_colored("<-- ARMED: close this menu", C.warn)
        end
    end
    local function one(mode, label, armed_label, tip)
        local armed = (reload_cal == mode) and (mode ~= 2 or reload_cal_tgt == 0)   -- mode 2 target 1 is the weapon-only belt row
        if armed then imgui.push_style_color(21, C.armed) end
        if imgui.button(armed and armed_label or label) then
            local arm = ({[1] = "reloadcal:hold", [2] = "reloadcal:belt", [3] = "reloadcal:grip", [5] = "reloadcal:capture", [6] = "reloadcal:item"})[mode]
            fire(armed and "reloadcal:off" or arm)
        end
        if armed then imgui.pop_style_color(1) end
        if imgui.is_item_hovered() then imgui.set_tooltip(tip) end
        if armed then
            imgui.same_line()
            imgui.text_colored("<-- ARMED: close this menu", C.warn)
        end
    end
    local function step(title, body)
        if imgui.tree_node(title) then
            body()
            imgui.tree_pop()
        end
    end

    print_text_block("Hold the weapon you are setting up and work down the steps. Each button arms one " ..
                     "calibration: press it, close this menu, and the steps show in your headset. Results are " ..
                     "saved for the weapon in your hand, except where a button says every weapon.")
    -- A calibration armed under a closed step still shows here, with its way out.
    if reload_cal ~= 0 then
        imgui.text_colored("A calibration is armed: close this menu to do it.", C.warn)
        imgui.same_line()
        if imgui.button("Cancel it") then fire("reloadcal:off") end
    end
    -- THE WEAPON IN HAND (halo_vr_reloads.json): a weapon with no entry of its own reloads the game's way.
    if reload_wpn == 0 then
        imgui.text("Weapon in hand: none")
    elseif reload_wpn == 1 then
        print_text_block("Weapon in hand: " .. reload_wpn_name .. " (no reload entry: the game's own reload)")
        if imgui.button("Create reload entry for held weapon") then fire("reloadweapon:create") end
        if imgui.is_item_hovered() then
            imgui.set_tooltip("Adds an entry for the weapon in your hand to halo_vr_reloads.json, named after it, with the\n" ..
                              "default magazine behaviour. Manual reload stays OFF for it until you switch it on here, so a\n" ..
                              "weapon you are still setting up can never trap you in a reload it cannot finish.")
        end
    else
        local on = (reload_wpn == 3)
        print_text_block("Weapon in hand: " .. reload_wpn_name .. (on and " (manual reload on)" or " (manual reload OFF)"))
        imgui.same_line()
        if imgui.button(on and "Switch off##rwpn" or "Switch on##rwpn") then fire(on and "reloadweapon:off" or "reloadweapon:on") end
        if imgui.is_item_hovered() then
            imgui.set_tooltip("Manual reload for this weapon only (its entry's \"enabled\" in halo_vr_reloads.json).\n" ..
                              "Off, it reloads the game's own way.")
        end
    end
    -- THE ZONES, SHOWN: the view to set a weapon up by.
    for _, k in ipairs(RELOAD_MARKERS) do
        local e = find_entry(k)
        if e ~= nil then draw_entry(e, "user") end
    end
    imgui.spacing()

    step("1. Belt: where your spare magazines hang", function()
        one(2, "Calibrate belt magazine spot (every weapon)", "Cancel belt spot calibration",
            "Where your spare magazines hang, for every weapon (and the shotgun's shells).\n" ..
            "Press it, close this menu: grip the magazine on your belt, carry it where you\n" ..
            "want it and let go; it turns with your hand. Left stick up/down sizes how near\n" ..
            "your hand must come to take it. The trigger saves and finishes.\n" ..
            "It follows your body's turn, not your head's tilt. Weapons with a spot of their own keep it.")
        ma("reloadcal:beltw", 2, 1, "Calibrate belt spot for this weapon only", "Cancel weapon belt spot calibration", "beltw",
            "Where THIS weapon's spare hangs, how it turns, and how near your hand must come to take it -- for big\n" ..
            "ones like the rocket launcher's rockets, which hang better upright. Grip it, carry it, let go; left stick\n" ..
            "up/down sizes the reach; the trigger saves. Every other weapon keeps the global spot.",
            "Forget this weapon's own belt spot: its spare goes back to the global one.")
        ma("reloadcal:zone:4", 10, 4, "Calibrate stow zone (every weapon)", "Cancel stow zone calibration", "stowzone",
           "Where a magazine you pulled out is put away when you let go of it: it vanishes with a sound instead\n" ..
           "of falling. Only one that still has rounds; an empty one always falls. An upright cylinder at your\n" ..
           "chest that moves with your body like the belt magazine.\n" ..
           "Press it, close this menu: hold X and move your hand to slide it forward/back, hold Y for right/left,\n" ..
           "hold the left trigger for up/down. Left stick up/down: wider/narrower; left/right: taller/shorter.\n" ..
           "The RIGHT trigger saves (it does not fire). Saved in halo_vr_user.cfg (reloadstowpos, reloadstowsize).",
           "Put the stow zone back to its built-in place at your chest.")
    end)
    step("2. The magazine in your hand", function()
        one(1, "Calibrate magazine hold", "Cancel magazine hold calibration",
            "How your off hand sits on your controller while it holds this weapon's magazine (or shell).\n" ..
            "Press it, close this menu: a practice magazine is put in your hand, held the way the game holds it.\n" ..
            "Hold the grip: your hand and the magazine stay put while you move the controller. Let go: they\n" ..
            "follow the controller from there.\n" ..
            "Stick left/right scrubs your hand through the game's own animation, fingers and magazine\n" ..
            "together: a slight tilt creeps, a full tilt sweeps. Stop where it looks right.\n" ..
            "Stick up/down picks another of this weapon's reloads, or the built-in hold.\n" ..
            "The trigger saves and finishes. Saved for that weapon only, in halo_vr_reloads.json.")
        one(6, "Calibrate magazine position in the hand", "Cancel magazine hand offset calibration",
            "Where the magazine (or shell) sits in your drawn hand, on top of its hold and any pose override.\n" ..
            "Press it, close this menu: a practice magazine is in your hand. Hold the grip: the magazine\n" ..
            "stays put while your hand moves; move your hand around it to where it should hold it, let go.\n" ..
            "The trigger saves and finishes. Saved for that weapon only, in halo_vr_reloads.json (handHoldOffset).")
        imgui.same_line()
        if imgui.button("Clear##clearitem") then fire("reloadcal:clearitem") end
        if imgui.is_item_hovered() then imgui.set_tooltip("Clear the magazine hand offset of the weapon in your hand.") end
    end)
    step("3. Grab zones: how near your hand must come", function()
        local zone_tip = "Press it, close this menu: the zone is drawn on the gun. Hold X and move your hand to slide it\n" ..
                         "along the gun (forward/back), hold Y to slide it across (right/left), hold the left trigger to\n" ..
                         "move it up/down: only that axis moves. Left stick up/down grows or shrinks it.\n" ..
                         "The RIGHT trigger saves (it does not fire). Saved for that weapon only, in halo_vr_reloads.json."
        ma("reloadcal:zone:3", 10, 3, "Calibrate receiver zone", "Cancel receiver zone calibration", "receiver",
           "How near a magazine or shell must come to the gun's well or load port to go in: bigger is easier.\n" ..
           "Press it, close this menu: the zone is drawn at the receiver. Left stick up/down grows or shrinks it;\n" ..
           "it does not move. The RIGHT trigger saves (it does not fire). Saved for that weapon only, in halo_vr_reloads.json.",
           "Put the receiver zone of the weapon in your hand back to the global reach (reloadseat).")
        ma("reloadcal:eject", 11, 0, "Calibrate round eject", "Cancel round eject calibration", "ejectcal",
           "Where a round the charging handle throws out leaves the gun, which way it flies and how fast.\n" ..
           "Press it, close this menu: an arrow is drawn on the gun from the ejection point. Grip it with your left\n" ..
           "hand to carry it: it keeps its place in your hand, so move it to the ejection port and turn it the way\n" ..
           "the round should fly. Left stick up/down: faster/slower (the arrow grows). X throws a test round, Y puts\n" ..
           "the default back. The RIGHT trigger saves (it does not fire). Saved for that weapon only, in halo_vr_reloads.json.",
           "Put the round eject of the weapon in your hand back to the default throw (from the charging handle, out to the right).")
        if reload_has.chamber then
            ma("reloadcal:chamber", 13, 0, "Place chambered round", "Cancel chambered round placement", "chambercal",
               "Where the round in the chamber sits, shown whenever one is chambered (pull the slide back a little to see it).\n" ..
               "Press it, close this menu: the round shows. Grip it with your left hand to carry it: it keeps its place and\n" ..
               "turn in your hand, so put it where the chamber is. Left stick up/down: bigger/smaller. Y puts the built-in\n" ..
               "place back. The RIGHT trigger saves (it does not fire). Saved for that weapon only, in halo_vr_reloads.json.",
               "Put the chambered round of the weapon in your hand back to its built-in place.")
        end
        if reload_has.cover then
            ma("reloadcal:zone:0", 10, 0, "Calibrate cover grab zone", "Cancel cover zone calibration", "handlezone",
               "Where your hand grabs the cover to lift it open or push it shut, and how near it must be.\n" ..
               "With the cover open, a grip goes to whichever is nearer: the cover or the rockets.\n" .. zone_tip,
               "Put the cover grab zone of the weapon in your hand back to its built-in place.")
        else
            ma("reloadcal:zone:0", 10, 0, "Calibrate charge handle grab zone", "Cancel charge handle zone calibration", "handlezone",
               "Where your hand grabs the slide, pump or charging handle, and how near it must be.\n" .. zone_tip,
               "Put the charge handle grab zone of the weapon in your hand back to its built-in place.")
        end
        if reload_has.pullmag then
            ma("reloadcal:zone:1", 10, 1, reload_has.cover and "Calibrate rocket grab zone" or "Calibrate magazine grab zone (pull-out magazines)",
               "Cancel magazine zone calibration", "magzone",
               "Where your hand takes a magazine you pull out of the gun (the rockets, the Fuel Rod's rods, the Spike\n" ..
               "Rifle's magazine), and how near it must be.\n" .. zone_tip,
               "Put the magazine grab zone of the weapon in your hand back to its built-in place.")
            if not reload_has.cover then
                local changed, v = imgui.checkbox("Grab the magazine while it is in the gun", reload_has.maggrip)
                if changed then fire(v and "reloadweapon:magwell:on" or "reloadweapon:magwell:off") end
                if imgui.is_item_hovered() then
                    imgui.set_tooltip("For the weapon in your hand. On: a grip in the magazine grab zone takes the magazine.\n" ..
                                      "With the box below ticked your hand only holds it, until the reload button releases it;\n" ..
                                      "unticked, you pull it straight out. Off: the zone takes nothing.\n" ..
                                      "Saved in halo_vr_reloads.json (magazine.gripInWell).")
                end
                local bchanged, bv = imgui.checkbox("It comes out only with the reload button", reload_has.magbutton)
                if bchanged then fire(bv and "reloadweapon:magbutton:on" or "reloadweapon:magbutton:off") end
                if imgui.is_item_hovered() then
                    imgui.set_tooltip("For the weapon in your hand. On: the magazine stays locked in until you press reload --\n" ..
                                      "gripped first (box above), or two-handed, where the button hands it straight to you.\n" ..
                                      "Off: a grab pulls it out without the button. Saved in halo_vr_reloads.json\n" ..
                                      "(magazine.pullNeedsRelease).")
                end
            end
        end
        ma("reloadcal:zone:2", 10, 2, "Calibrate support grip zone (two-handed hold)", "Cancel support grip zone calibration", "gripzone",
           "Where your support hand grabs the weapon to hold it two-handed: a see-through tube along\n" ..
           "the barrel, green while your hand is in it. Press it, close this menu.\n" ..
           "Hold X and move your hand to slide it along the gun, hold Y to slide it across (right/left),\n" ..
           "hold the left trigger to move it up/down. Left stick up/down: thicker/thinner;\n" ..
           "left/right: longer/shorter. The RIGHT trigger saves (it does not fire).\n" ..
           "Saved for that weapon only (halo_vr_weapons.cfg).",
           "Forget the support grip zone of the weapon in your hand: it goes back to its built-in handle\n" ..
           "(if it has one) and the global zone.")
    end)
    local scrub = "Press it, close this menu: the gun is posed from one of its own animations.\n" ..
                  "Left stick left/right scrubs (a slight tilt creeps a frame at a time, a full tilt sweeps);\n" ..
                  "up/down picks another of the weapon's animations. Left trigger marks the START, then the END.\n" ..
                  "Y cancels. Saved for that weapon only, in halo_vr_reloads.json."
    step("4. Charge handle: slide, pump or cover", function()
        one(3, "Calibrate charge handle grip (your hand on it)", "Cancel slide grab calibration",
            "How your off hand grips this weapon's slide or charging handle.\n" ..
            "Press it, close this menu. Stick left/right scrubs through the game's animation, played on\n" ..
            "your arms and the gun (a slight tilt creeps, a full tilt sweeps): stop where it looks right.\n" ..
            "Stick up/down picks another animation (this weapon's own first, such as the Magnum's draw),\n" ..
            "the built-in grip, or \"your own hand\": put your hand where it grabs the part.\n" ..
            "Hold the grip and move your hand to nudge it from where the animation puts it; let go to keep it.\n" ..
            "The trigger saves and finishes. Saved for that weapon only, in halo_vr_reloads.json.")
        ma("reloadcal:anim:5", 7, 5, "Calibrate charge handle animation", "Cancel charge handle animation calibration", "chargeanim",
           "The stretch of the gun's own animation your hand scrubs as it works the slide, pump or charging handle: the\n" ..
           "START is the part at rest, the END fully back. Everything the animation moves with it (hammer, bolt, port)\n" ..
           "moves too, and your hand rides the part. Let go and it plays back to the start. Pick a stretch where the\n" ..
           "gun's body holds still (a shot animation's slide often does).\n" .. scrub,
           "Clear the charge handle animation of the weapon in your hand (the part then moves by your pull, as before).")
        ma("reloadcal:zone:5", 10, 5, "Calibrate locked-back position (empty gun)", "Cancel locked-back calibration", "lockback",
           "Shows the gun is empty: its slide, bolt or charging handle stays back from the shot that empties it until\n" ..
           "you rack it (or release it with the reload button once a loaded magazine is in).\n" ..
           "Press it, close this menu: the part is held back on the gun. Left stick up/down moves it further back or\n" ..
           "forward. The RIGHT trigger saves (it does not fire). Saved for that weapon only, in halo_vr_reloads.json.\n" ..
           "Not needed on the Magnum: its slide locks back by itself.",
           "Turn off the locked-back position of the weapon in your hand.")
        if reload_has.absok then
            local achanged, av = imgui.checkbox("Charge handle ignores the game's animation", reload_has.absolute)
            if achanged then fire(av and "reloadweapon:absolute:on" or "reloadweapon:absolute:off") end
            if imgui.is_item_hovered() then
                imgui.set_tooltip("For the weapon in your hand. On: its slide or charging handle sits only where your hand\n" ..
                                  "pulls it, or at the locked-back position while the gun is empty -- whatever the game's\n" ..
                                  "own animation does (the Battle Rifle's reload puts it back whenever the magazine is out).\n" ..
                                  "Off: it moves with the game's animation, and your pull and the locked-back position add to it.\n" ..
                                  "With it on, set a locked-back position (above), or an empty gun shows the part forward.\n" ..
                                  "Saved in halo_vr_reloads.json (chargeHandle.absolute).")
            end
        end
        ma("reloadcal:anim:9", 7, 9, "Calibrate cover close animation (rocket launcher)", "Cancel cover close calibration", "coverclose",
           "For a weapon whose charge handle is a COVER (the rocket launcher): the stretch of its animation your hand\n" ..
           "scrubs as it pushes the cover shut -- START the cover open, END shut. Its lift is the UNLOCK animation\n" ..
           "in step 5 (START shut, END open). Close the cover before arming this.\n" .. scrub,
           "Clear the cover close animation of the weapon in your hand: the charge handle is racked again, as before.")
    end)
    step("5. Magazine animations", function()
        local either = "\nAn EMPTY gun is one whose magazine came out with nothing left to fire (the Magnum's slide locked back);\n" ..
                       "a FULL gun still had a round in it. Either one left unset uses the other.\n"
        imgui.text("Out of the gun:")
        ma("reloadcal:anim:0", 7, 0, "Calibrate eject animation", "Cancel eject animation calibration", "eject",
           "What plays when the eject button drops the magazine (the Needle Rifle's spent magazine thrown out).\n" ..
           "The gun stays where it ends until a magazine is in.\n" .. scrub, "Clear the eject animation of the weapon in your hand.")
        ma("reloadcal:anim:1", 7, 1, "Calibrate unlock animation (also the cover's lift)", "Cancel unlock animation calibration", "unlock",
           "What plays when the eject button unlocks the magazine (ejectButton \"unlock\"): it pops out a little\n" ..
           "and waits for your hand. On a weapon with a cover (the rocket launcher) this is the cover's LIFT, by\n" ..
           "hand or by the button: START shut, END open.\n" .. scrub, "Clear the unlock animation of the weapon in your hand.")
        ma("reloadcal:anim:3", 7, 3, "Calibrate pull-out animation, empty gun", "Cancel pull-out (empty) calibration", "pullout",
           "What your hand scrubs as it pulls the magazine out of an empty gun (the Fuel Rod's rods, the Spike Rifle's\n" ..
           "magazine; the Magnum's with its slide locked back)." .. either .. scrub,
           "Clear the empty gun's pull-out animation of the weapon in your hand.")
        ma("reloadcal:anim:10", 7, 10, "Calibrate pull-out animation, full gun", "Cancel pull-out (full) calibration", "pulloutfull",
           "What your hand scrubs as it pulls the magazine out of a gun that still has a round in it (the slide stays\n" ..
           "forward)." .. either .. scrub,
           "Clear the full gun's pull-out animation of the weapon in your hand.")
        ma("reloadcal:pullend", 8, 0, "Calibrate pull-out end", "Cancel pull-out end calibration", "pullend",
           "Where the magazine is fully out: press it, close this menu, put your left hand there and pull the left\n" ..
           "trigger. It sets how far you pull. The direction is the one the pull-out animation moves the magazine\n" ..
           "(measured on the first pull); until then, the line from the magazine to that point.\n" ..
           "A magazine brought back to the end is pushed in along the same line. Y cancels.",
           "Clear the pull-out end of the weapon in your hand (it pulls straight up until set).")
        imgui.text("Into the gun:")
        ma("reloadcal:anim:4", 7, 4, "Calibrate push-in animation, empty gun", "Cancel push-in (empty) calibration", "pushin",
           "What your hand scrubs as it pushes a magazine in from the pull-out end, into an empty gun.\n" ..
           "Both push-ins cleared, the pull-out plays backwards." .. either .. scrub,
           "Clear the empty gun's push-in animation of the weapon in your hand.")
        ma("reloadcal:anim:7", 7, 7, "Calibrate push-in animation, full gun", "Cancel push-in (full) calibration", "pushinfull",
           "What your hand scrubs as it pushes a magazine in from the pull-out end, into a gun that still had a round in it." .. either .. scrub,
           "Clear the full gun's push-in animation of the weapon in your hand.")
        ma("reloadcal:anim:2", 7, 2, "Calibrate insert animation, empty gun", "Cancel insert (empty) calibration", "insert",
           "What plays as a magazine seats in an empty gun (the Needle Rifle closing over its new magazine)." .. either .. scrub,
           "Clear the empty gun's insert animation of the weapon in your hand.")
        ma("reloadcal:anim:6", 7, 6, "Calibrate insert animation, full gun", "Cancel insert (full) calibration", "insertfull",
           "What plays as a magazine seats in a gun that still had a round in it." .. either .. scrub,
           "Clear the full gun's insert animation of the weapon in your hand.")
        ma("reloadcal:anim:8", 7, 8, "Calibrate needles' return (Needle Rifle)", "Cancel needles' return calibration", "ammoshow",
           "Where in the insert animation the parts that show the rounds (the Needle Rifle's needles) come back: the moment\n" ..
           "its effects show them coming out of their holes. Until then they stay as the game showed them when the reload\n" ..
           "began. Press it, close this menu: the gun is posed from its insert. Left stick left/right scrubs (a slight tilt\n" ..
           "creeps a frame at a time); the left trigger saves this moment. Y cancels. Saved for that weapon only.",
           "Clear it: they come back when the insert has finished.")
    end)
    step("6. Sounds", function()
        local pick = "Press it, close this menu: left stick up/down chooses where the sounds come from (this weapon, every\n" ..
                     "weapon, the player, everything), left/right flips through them, each playing as it comes up.\n" ..
                     "X plays it again, the left trigger saves, Y cancels."
        ma("reloadcal:sound", 9, 0, "Choose unlock sound", "Cancel unlock sound choice", "sound",
           "The sound as you press the magazine button: it unlocks the magazine, or drops it on a weapon\n" ..
           "whose button drops it (it replaces the automatic drop sound).\n" .. pick,
           "Clear the unlock sound of the weapon in your hand.")
        ma("reloadcal:sound:1", 9, 1, "Choose grab sound", "Cancel grab sound choice", "grabsound",
           "The sound as you take a magazine (or shell) from your belt, so you know you have it without looking, or\n" ..
           "pull one out of the gun by hand (the rocket launcher's tubes); your hand pulses too.\n" .. pick,
           "Clear the grab sound of the weapon in your hand (the grab still pulses your hand).")
        ma("reloadcal:sound:2", 9, 2, "Choose insert sound", "Cancel insert sound choice", "insertsound",
           "The sound as a magazine (or shell) goes home in the gun; it replaces the automatic seat sound.\n" .. pick,
           "Clear the insert sound of the weapon in your hand (the automatic seat sound comes back).")
        if reload_has.cover then
        imgui.text("The cover:")
        ma("reloadcal:sound:3", 9, 3, "Choose cover grab sound", "Cancel cover grab sound choice", "covergrabsound",
           "The sound as your hand takes the cover, to lift it open or to push it shut.\n" .. pick,
           "Clear the cover grab sound of the weapon in your hand.")
        ma("reloadcal:sound:4", 9, 4, "Choose cover open sound", "Cancel cover open sound choice", "coveropensound",
           "The sound as the cover reaches open, by hand or by the button.\n" .. pick,
           "Clear the cover open sound of the weapon in your hand (the unlock sound plays instead).")
        ma("reloadcal:sound:5", 9, 5, "Choose cover close sound", "Cancel cover close sound choice", "coverclosesound",
           "The sound as the cover reaches shut.\n" .. pick,
           "Clear the cover close sound of the weapon in your hand.")
        end
    end)
    step("7. Reload hints: where PULL, MAG, SHELL and INSERT show", function()
        local hint_tip = "Press it, close this menu: the hint stays up beside these instructions. Grip anywhere with your left\n" ..
                         "hand: the hint moves with your hand, keeping its distance. Let go to see how it rides (PULL rides the\n" ..
                         "gun, MAG and SHELL your belt). Left stick up/down: bigger/smaller; left/right: turn the arrow.\n" ..
                         "The RIGHT trigger saves it for this weapon (it does not fire); X saves it as the base for every\n" ..
                         "weapon; Y puts it back on the base (again: on the built-in place). Saved in halo_vr_reloads.json."
        ma("reloadcal:hint:0", 12, 0, "Place the PULL hint", "Cancel PULL hint placement", "pullhint",
           "Where PULL shows over the charging handle.\n" .. hint_tip,
           "Clear this weapon's own PULL hint place (the base stays).")
        ma("reloadcal:hint:1", 12, 1, "Place the MAG hint", "Cancel MAG hint placement", "maghint",
           "Where MAG shows over the magazine on your belt.\n" .. hint_tip,
           "Clear this weapon's own MAG hint place (the base stays).")
        ma("reloadcal:hint:2", 12, 2, "Place the SHELL hint", "Cancel SHELL hint placement", "shellhint",
           "Where SHELL shows over the shell on your belt (shell-fed weapons).\n" .. hint_tip,
           "Clear this weapon's own SHELL hint place (the base stays).")
        ma("reloadcal:hint:3", 12, 3, "Place the INSERT hint", "Cancel INSERT hint placement", "inserthint",
           "Where INSERT shows while you hold a magazine (under the well) or a shotgun shell (at the shell door). Drop the magazine first.\n" .. hint_tip,
           "Clear this weapon's own INSERT hint place (the base stays).")
    end)
    step("Hand poses (for editing halo_vr_reloads.json)", function()
        one(5, "Capture a hand pose", "Cancel hand pose capture",
            "Save the fingers of a moment of the game's own animations as a hand pose of your own.\n" ..
            "Press it, close this menu: your off hand shows the animation's fingers. Stick left/right\n" ..
            "scrubs, up/down picks another animation (this weapon's first). The trigger adds the pose to\n" ..
            "halo_vr_handposes.json, named after the frame: rename and edit it there, then name it as a\n" ..
            "weapon's handPoseOverride (magazine or shell) or rack.handPoseOverride (slide) in halo_vr_reloads.json.")
    end)
    imgui.pop_id()
end

-- THE MANUAL RELOAD PAGE of the Settings tab: the switches, the basics, then Calibration and Advanced.
draw_reload_panel = function()
    imgui.push_id("reloadpanel")
    local fr, fs = feature_by_key["reloadvr"], feature_by_key["slidevr"]
    if fr ~= nil then draw_feature(fr, "master") end
    if fs ~= nil then draw_feature(fs, "master") end
    if fr == nil and status_seen then dim_block("The reload switches are loading.") end
    local on = feature_on(fr)
    if not on then warn_block("Manual reload is off: the settings below do nothing until you switch it on.") end
    local function rows(keys)
        local dis = begin_disabled(not on)
        for _, k in ipairs(keys) do
            local e = find_entry(k)
            -- The ring's size and thickness sit under its switch, shown while it is on.
            local ring_off = (k == "reloadringscale" or k == "reloadringthick")
                             and tonumber(running_value("reloadring") or "1") == 0
            if e ~= nil and not ring_off then draw_entry(e, "user") end
        end
        end_disabled(dis)
    end
    rows(RELOAD_BASICS)
    imgui.spacing()
    -- A search's "Go to" opens the section its target is in.
    local open_for = JUMP.open_if
    open_for({ "reload:calibration", "slidemarker", "gripzonemarker", "slidemarkeralpha" })
    -- A calibration button found by search lands on this section's own line.
    JUMP.before("reload:calibration")
    local cal_p0 = imgui.get_cursor_screen_pos()
    local cal_open = imgui.tree_node("Calibration")
    JUMP.after("reload:calibration", cal_p0)
    if cal_open then
        draw_reload_calibration()
        imgui.tree_pop()
    end
    local all_adv = {}
    for _, g in ipairs(RELOAD_ADVANCED) do for _, k in ipairs(g[2]) do all_adv[#all_adv + 1] = k end end
    open_for(all_adv)
    if imgui.tree_node("Advanced") then
        dim_block("Fine tuning, rarely needed. The defaults are what the mod is tested with; hover a setting for what it does.")
        for _, g in ipairs(RELOAD_ADVANCED) do
            open_for(g[2])
            if imgui.tree_node(g[1]) then
                rows(g[2])
                imgui.tree_pop()
            end
        end
        -- Settings of either feature not placed in a group above (a key added later): never lost from the menu.
        local other = {}
        if user_catalog ~= nil then
            for _, section in ipairs(user_catalog) do
                for _, e in ipairs(section.keys) do
                    if reload_panel_owns(e.key) and not RELOAD_OWN[e.key] then other[#other + 1] = e.key end
                end
            end
        end
        if #other > 0 and imgui.tree_node("Other") then
            rows(other)
            imgui.tree_pop()
        end
        imgui.tree_pop()
    end
    imgui.pop_id()
end

local function draw_tier_sections(order, no_heading)
    if features == nil then
        if status_seen then dim_block("The list of features is loading.") end
        return
    end
    for _, tier in ipairs(order or TIER_ORDER) do
        local groups, order, count = {}, {}, 0
        for _, f in ipairs(features) do
            if f.tier == tier then
                count = count + 1
                local g = f.group or ""
                if groups[g] == nil then groups[g] = {}; order[#order + 1] = g end
                groups[g][#groups[g] + 1] = f
            end
        end
        if count > 0 then
            if not no_heading then heading(TIER_WORD[tier] .. " features") end
            do
                imgui.push_id("tier:" .. tier)
                dim_block(TIER_TEXT[tier])
                tier_switch_row(tier)
                imgui.spacing()
                for _, g in ipairs(order) do
                    if g ~= "" then
                        local held = {}
                        for _, f in ipairs(groups[g]) do held[#held + 1] = "feat:" .. f.key end
                        for _, xk in ipairs(GROUP_EXTRAS[g] or {}) do held[#held + 1] = xk end
                        JUMP.open_if(held)
                    end
                    local open = (g == "") or imgui.tree_node(g)
                    if open then
                        local lead = {}
                        for _, f in ipairs(groups[g]) do
                            if not lead[f.key] and not MENU_HIDDEN[f.key] then draw_feature(f) end
                        end
                        for _, xk in ipairs(GROUP_EXTRAS[g] or {}) do
                            local e = find_entry(xk)
                            if e ~= nil then draw_entry(e, "user") end
                        end
                        if g == "Roomscale" then
                            imgui.spacing()
                            draw_height_calibration()
                        end
                        if g ~= "" then imgui.tree_pop() end
                    end
                end
                imgui.pop_id()
            end
        end
    end
end

-- ---------------------------------------------------------------- tabs
local function draw_user()
    if user_catalog == nil then
        if ref_missing ~= 0 then
            warn_block("Part of the mod's installation is missing, so the settings cannot be shown. " ..
                       "Reinstall the mod from its release package.")
        elseif status_seen then
            dim_block("The mod is running and is loading its settings. This takes a couple of seconds.")
        else
            warn_block("The Halo VR mod is not running, so its settings cannot be shown. Start the " ..
                       "game with the mod installed, then open this menu again.")
        end
        return
    end
    draw_pages("settings", catalog_pages(user_catalog, "user"), function()
        dim_block("Changes save automatically and apply within about two seconds. A setting you changed " ..
                  "is marked with a cyan bar and has a Reset button that takes it back to the default.")
    end, "All settings")
end

local function draw_dev()
    local function intro()
        warn_block("These are internal research and debugging knobs, primarily for development. Wrong " ..
                   "values can tank framerate (nausea), break aim, or invalidate a calibration. Change " ..
                   "something only if you know exactly what you are doing, or troubleshooting asked you to.")
        dim_block("Changes save to halo_vr_dev.cfg, which mod updates OVERWRITE -- deliberately, so " ..
                  "experiments cannot linger. Keys tagged [dev build] do nothing on a normal (release) " ..
                  "build of the mod.")
        -- The support hand's drift probe (dev builds only): press as soon as the off hand sits away from its controller.
        if imgui.button("Mark: the support hand drifted") then fire("padrift:mark") end
        if imgui.is_item_hovered() then
            imgui.set_tooltip("[dev build] Press it as soon as you see your off hand sit away from your controller.\n" ..
                              "The log keeps the last 20 seconds of where the hand was and why (PADRIFT lines).")
        end
    end
    if dev_catalog == nil then
        intro()
        dim_block("Waiting for the dev catalog mirror (data/" .. FILES.DEV .. ").")
        return
    end
    local pages = catalog_pages(dev_catalog, "dev")
    -- Dev-experimental tier, last: rows not ready to be offered to players at all. Here rather than in the
    -- Experimental tab so a curious player does not meet them first.
    if features ~= nil then
        local any = false
        for _, f in ipairs(features) do if f.tier == "devexperimental" then any = true end end
        if any then
            pages[#pages + 1] = { id = "dev:tier", title = "Dev experimental features", short = "Dev experimental",
                                  draw = function() draw_tier_sections(TIER_ORDER_DEV, true) end }
        end
    end
    -- The player catalog's developer leftovers (PLAYER_HIDDEN): their switches still work, so they stay reachable.
    if user_catalog ~= nil then
        local rows = {}
        for _, section in ipairs(user_catalog) do
            for _, e in ipairs(section.keys) do if PLAYER_HIDDEN[e.key] then rows[#rows + 1] = e end end
        end
        if #rows > 0 then
            pages[#pages + 1] = { id = "dev:retired", title = "Retired and placeholder settings", short = "Retired settings",
                                  draw = function()
                                      dim_block("Player-catalog settings from before Player IK and the manual reload " ..
                                                "rework, and lines the calibrations write. They still work.")
                                      for _, e in ipairs(rows) do draw_entry(e, "user") end
                                  end }
        end
    end
    -- Inside the Developer page the list never becomes a second column beside the main one.
    draw_pages("dev", pages, intro, "All developer settings", true)
end

local function any_key_active(keys)
    for _, k in ipairs(keys) do
        if calib_over[k] ~= nil then return true end
    end
    return false
end

local function draw_calib()
    local ARMED_NAME = {
        [1] = "WEAPON POSE (hold controller on the weapon)",
        [2] = "AIM RAY (point at the frozen reticle)",
        [3] = "SUPPORT HAND (put your real hand where the frozen one is)",
    }
    -- An armed calibration leads the tab, with its way out: it is the one thing here waiting on you.
    if calib_mode ~= 0 then
        warn_block("ARMED: " .. (ARMED_NAME[calib_mode] or "UNKNOWN") ..
                   "\nClose this menu, align, then use the triggers.")
        if imgui.button("Cancel calibration mode") then fire("calib:off") end
        imgui.spacing()
    end
    -- Short on purpose: each button's tooltip carries its own steps.
    dim_block("The mod ships a fit made on Quest Touch controllers. Calibrate only if yours feels off: " ..
              "press a button, close this menu, line up, then the RIGHT trigger saves (the LEFT saves and " ..
              "lets you go again). The triggers never fire while a calibration is armed.")
    dim_block("Manual reload has its own calibration (belt, magazine hold, charging handle): on the Manual reload " ..
              "page, under Calibration.")

    -- The resets go LAST, under their own heading: the one button here that throws work away should not be
    -- the first thing under the pointer. Defined here, drawn at the bottom.
    local function reset_rows()
    if imgui.button("Use the shipped calibration for everything") then fire("calibreset:all") end
    if imgui.is_item_hovered() then
        imgui.set_tooltip("Deletes halo_vr_calib.cfg (this hand) -- the shipped Quest Touch fit\n" ..
                          "applies again within ~2 s. That is everything in it at once: weapon\n" ..
                          "pose, captured barrel lines, the older zoom lens's placement and the\n" ..
                          "support hand. Per-weapon adjustments (halo_vr_weapons.cfg) are kept.")
    end
    imgui.spacing()

    -- THE WEAPON PLACEMENT ("Weapon follows your hand") keeps its captures in its own file, so it has its own resets.
    -- Not drawn while that driver is hidden (MENU_HIDDEN).
    if not MENU_HIDDEN.palettewpn then
    if imgui.button("Use shipped weapon placement calibration") then fire("calibreset:palette") end
    if imgui.is_item_hovered() then
        imgui.set_tooltip("Deletes halo_vr_palette_calib.cfg -- the shipped grip, aim and per-weapon\n" ..
                          "placement of 'Weapon follows your hand' applies again within ~2 s.\n" ..
                          "Those are captured with Page Up (grip), Home (this weapon) and\n" ..
                          "Page Down (aim) while that feature is on.")
    end
    if imgui.button("Use shipped weapon placement for THIS WEAPON") then fire("calibreset:palwpn") end
    if imgui.is_item_hovered() then
        imgui.set_tooltip("Clears the Home capture for the weapon IN YOUR HANDS RIGHT NOW ->\n" ..
                          "back to its shipped placement. If it has none, this does nothing and says so.")
    end
    imgui.spacing()
    end
    end   -- reset_rows

    heading("Weapon in your hand")
    -- ARMED STATE COMES FROM THE PLUGIN for every one of these: the mode is cleared by a RIGHT
    -- trigger save, so a button tracking its own click would keep claiming "armed" after the
    -- gesture had finished. calib_mode is the single arming authority now -- see the note at the
    -- grip button below for what that bought.
    imgui.push_id("calpose")
    local pose_on = (calib_mode == 1)
    if pose_on then imgui.push_style_color(21, C.armed) end
    if imgui.button(pose_on and "ARMED: weapon pose -- RIGHT trigger saves"
                             or  "Calibrate weapon pose") then
        fire(pose_on and "calib:off" or "calib:pose")
    end
    if pose_on then imgui.pop_style_color(1) end
    if imgui.is_item_hovered() then
        imgui.set_tooltip("How the weapon sits in your hand. Hold the controller so it lines up\n" ..
                          "with the on-screen weapon, then save with the trigger.\n" ..
                          "LEFT trigger saves and stays armed for another go; RIGHT trigger\n" ..
                          "saves and finishes. Neither reaches your weapon.")
    end
    if any_key_active(POSE_KEYS) then
        imgui.same_line()
        if reset_button() then fire("calibreset:pose") end
        if imgui.is_item_hovered() then
            imgui.set_tooltip("Your pose calibration is active. Remove it -> back to the shipped fit.")
        end
    end
    imgui.pop_id()

    -- PER-WEAPON POSE. The same gesture and the same solve as above; only the destination differs,
    -- which is why it reads "this weapon only" rather than being a separate kind of calibration.
    --
    -- It used to be a bare hotkey (Insert) that worked whether or not anything was armed. That is
    -- what made a stray press able to rewrite a calibration nobody was editing, so it now needs
    -- arming here like everything else.
    imgui.push_id("calwpnpose")
    local wpose_on = (calib_mode == 4)
    if wpose_on then imgui.push_style_color(21, C.armed) end
    if imgui.button(wpose_on and "ARMED: this weapon's pose -- RIGHT trigger saves"
                              or  "Calibrate weapon pose: this weapon only") then
        fire(wpose_on and "calib:off" or "calib:wpnpose")
    end
    if wpose_on then imgui.pop_style_color(1) end
    if imgui.is_item_hovered() then
        imgui.set_tooltip("Same gesture as above, stored for the weapon in your hands instead of\n" ..
                          "as the global fit. Every other weapon keeps using the global one.\n" ..
                          "Use this when one gun sits wrong and the rest are fine.\n" ..
                          "LEFT trigger saves and stays armed; RIGHT trigger saves and finishes.")
    end
    imgui.same_line()
    if reset_button() then fire("calibreset:wpnpose") end
    if imgui.is_item_hovered() then
        imgui.set_tooltip("Clear the per-weapon pose for the weapon IN YOUR HANDS RIGHT NOW ->\n" ..
                          "back to the global fit. If it has none, this does nothing and says so.")
    end
    imgui.pop_id()

    imgui.push_id("calaim")
    if imgui.button("Capture this weapon's barrel line") then fire("calib:aim") end
    if imgui.is_item_hovered() then
        imgui.set_tooltip("Where shots go relative to the weapon. Aim needs no calibration unless a\n" ..
                          "weapon shoots off its barrel. The capture happens the moment you press\n" ..
                          "this, with the weapon as you are holding it -- so the Page Down key,\n" ..
                          "tapped while you hold the weapon steady in game, is the easier way.")
    end
    if any_key_active(AIM_KEYS) then
        imgui.same_line()
        if reset_button() then fire("calibreset:aim") end
        if imgui.is_item_hovered() then
            imgui.set_tooltip("Your aim calibration is active. Remove it -> back to the shipped fit.")
        end
    end
    imgui.pop_id()

    -- ---- PER-WEAPON SCOPE TRIM. Arms the NEXT scope calibration to land in the held weapon's own
    -- trim instead of the global fit, so a sniper can sit differently from a pistol without
    -- re-fitting everything. The gesture itself is the ordinary scope calibration: this button only
    -- chooses where the answer is stored, which is why it reads "arm" rather than "calibrate".
    --
    -- Deliberately NOT a calib: mode like the three above -- the scope pane has its own hold in
    -- Scope.cpp, and duplicating that here would give two things to keep in agreement.
    if UI.lens.used() then
    heading("Older zoom lens")
    imgui.push_id("calwpnscope")
    -- ARMED STATE COMES FROM THE PLUGIN, not from our own click -- the capture consumes the arm, so
    -- a locally-tracked flag would keep saying "armed" after the gesture had spent it.
    -- ImGuiCol_Button = 21, read from the imgui the injected UEVR build actually ships. Colour is
    -- packed ABGR (0xAABBGGRR); C.armed is the amber that reads as "waiting on you".
    local armed = (scope_arm == 1)
    if armed then imgui.push_style_color(21, C.armed) end
    local label = armed and "Armed: place the zoom lens for this weapon" or "Place the zoom lens: this weapon only"
    if imgui.button(label) then fire(armed and "calib:wpnscopeoff" or "calib:wpnscope") end
    if armed then imgui.pop_style_color(1) end
    if imgui.is_item_hovered() then
        if armed then
            imgui.set_tooltip("Armed. The scope pane is being held VISIBLE so you can work --\n" ..
                              "raise the scope, hold the scope calibration key, move the pane where\n" ..
                              "you want it, then release. The result is stored for THIS weapon only.\n" ..
                              "Click again to cancel and go back to setting the global fit.")
        else
            imgui.set_tooltip("Store the next scope calibration as a trim for the weapon in your hands,\n" ..
                              "leaving every other weapon on the global fit.\n" ..
                              "While armed the pane stays visible even without the trigger, so two-handed\n" ..
                              "aiming will not keep closing it mid-calibration.\n" ..
                              "A weapon with no trim uses the global fit exactly as it does now.")
        end
    end
    if armed then
        imgui.same_line()
        imgui.text_colored("<-- pane held open", C.warn)
    end
    -- RESET THIS WEAPON'S TRIM. Shown UNCONDITIONALLY, unlike the 'x' rows built on
    -- any_key_active(): those read the calibration FILE, and per-weapon trims do not live there --
    -- they are rows in the machine-owned halo_vr_weapons.cfg, keyed by a weapon the menu cannot
    -- see. Rather than guess, the plugin answers: with nothing to clear it logs why and does
    -- nothing, which is the same outcome as a hidden button and does not require the menu to
    -- track weapon state it has no access to.
    imgui.same_line()
    if reset_button() then fire("calibreset:wpnscope") end
    if imgui.is_item_hovered() then
        imgui.set_tooltip("Clear the scope trim for the weapon IN YOUR HANDS RIGHT NOW ->\n" ..
                          "back to the global fit. Other weapons keep theirs.\n" ..
                          "Takes effect immediately, no reload. If that weapon has no trim\n" ..
                          "(or nothing is equipped) this does nothing and says so in the log.")
    end
    imgui.pop_id()
    end   -- UI.lens.used

    -- Drawn after the base scope row, under the two-handed heading with the support hand.
    local function grip_rows()
    -- ---- PER-WEAPON SUPPORT-HAND GRIP. Where a weapon's FRONT HANDLE sits relative to its barrel.
    --
    -- Same shape as the scope trim above and for the same reason: this button only chooses where
    -- the next calibration's answer is STORED, so it reads "arm" rather than "calibrate". The
    -- gesture is the ordinary weapon calibration -- hold the key, the weapon freezes -- which is
    -- exactly the freeze this needs, so nothing new is duplicated here either.
    imgui.push_id("calwpngrip")
    -- THE SUPPORT GRIP ZONE (2026-11-15): the tube the two-handed hold latches in, drawn and moved live -- the charge handle
    -- zone's calibration, third target. Writes the same wpngrip line the freeze-and-click capture did (the handle's
    -- offset), plus the zone's own size for this weapon; lines saved before keep exactly what they had.
    -- That calibration runs in the manual reload's engine. With manual reload off, the freeze-and-click capture (the
    -- handle's offset only) is offered instead, so the support grip can still be set without it.
    if reload_engine == 1 then
        local garmed = (reload_cal == 10 and reload_cal_tgt == 2)
        if garmed then imgui.push_style_color(21, C.armed) end
        if imgui.button(garmed and "Cancel support grip zone calibration" or "Calibrate support grip zone (weapon in hand)") then
            fire(garmed and "reloadcal:off" or "reloadcal:zone:2")
        end
        if garmed then imgui.pop_style_color(1) end
        if imgui.is_item_hovered() then
            imgui.set_tooltip("Where your support hand grabs the weapon to hold it two-handed: a see-through tube along\n" ..
                              "the barrel, green while your hand is in it. Press it, close this menu.\n" ..
                              "Hold X and move your hand to slide it along the gun, hold Y to slide it across (right/left),\n" ..
                              "hold the left trigger to move it up/down. Left stick up/down: thicker/thinner;\n" ..
                              "left/right: longer/shorter. The RIGHT trigger saves (it does not fire).\n" ..
                              "Saved for that weapon only (halo_vr_weapons.cfg). Show grab zones shows it any time.")
        end
        if garmed then
            imgui.same_line()
            imgui.text_colored("<-- ARMED: close this menu", C.warn)
        end
    else
        local garmed = (grip_arm == 1)
        if garmed then imgui.push_style_color(21, C.armed) end
        if imgui.button(garmed and "SAVE grip -- weapon is frozen" or "Calibrate weapon grip (off-centre handles)") then
            fire(garmed and "calib:wpngripoff" or "calib:wpngrip")
        end
        if garmed then imgui.pop_style_color(1) end
        if imgui.is_item_hovered() then
            if garmed then
                imgui.set_tooltip("The weapon is FROZEN. Put your SUPPORT hand where that weapon's\n" ..
                                  "front handle actually is, then press this again to save.")
            else
                imgui.set_tooltip("For weapons whose front handle is NOT on the barrel -- the rocket\n" ..
                                  "launcher, the sentinel beam.\n" ..
                                  "Click once: the weapon freezes. Put your support hand on its real\n" ..
                                  "handle. Click again: saved. Two-handed aiming then grabs at the handle.\n" ..
                                  "With Manual reload on, this becomes the live support grip zone calibration.")
            end
        end
        if garmed then
            imgui.same_line()
            imgui.text_colored("<-- hand on the handle, then click", C.warn)
        end
    end
    imgui.same_line()
    if reset_button() then fire("reloadcal:clear:gripzone") end
    if imgui.is_item_hovered() then
        imgui.set_tooltip("Forget the support grip zone of the weapon IN YOUR HANDS RIGHT NOW: it goes back to its\n" ..
                          "built-in handle (if it has one) and the global zone. Other weapons keep theirs.")
    end
    imgui.pop_id()
    end   -- grip_rows
    -- ---- BASE (GLOBAL) SCOPE CALIBRATION ------------------------------------------------------
    -- Its own button rather than "just press the key": the key alone no longer holds the pane open
    -- (the pane closes with the scope), so there was nothing on screen to place. Arming is what
    -- keeps it visible. The capture DESTINATION is unchanged -- with the per-weapon arm clear a
    -- capture has always written the global fit -- so this adds a way in, not a new write path.
    if UI.lens.used() then
    imgui.push_id("scopebase")
    local base_armed = (scope_base_arm == 1)
    if base_armed then imgui.push_style_color(21, C.armed) end
    local base_label = base_armed and "Armed: place the zoom lens for every weapon"
                                   or "Place the zoom lens: every weapon"
    if imgui.button(base_label) then
        fire(base_armed and "calib:scopebaseoff" or "calib:scopebase")
    end
    if base_armed then imgui.pop_style_color(1) end
    if imgui.is_item_hovered() then
        if base_armed then
            imgui.set_tooltip("Armed. Hold the scope calibration key, move the pane where you\n" ..
                              "want it, then release. The result becomes the GLOBAL fit that\n" ..
                              "every weapon starts from. Click again to cancel.")
        else
            imgui.set_tooltip("Set the GLOBAL scope fit -- what every weapon starts from.\n" ..
                              "Per-weapon trims are offsets ON TOP of this, so changing it moves\n" ..
                              "every weapon without a trim, and shifts the ones that have one by\n" ..
                              "the same amount.\n" ..
                              "While armed the pane stays visible even without the trigger.")
        end
    end
    if base_armed then
        imgui.same_line()
        imgui.text_colored("<-- pane held open", C.warn)
    end
    -- RESET THE GLOBAL FIT. Same 'x' idiom as the pose and aim rows above, and shown on the same
    -- condition: only when a stored calibration is actually overriding the built-in fit, so the
    -- control never appears offering to undo something that is not there.
    if any_key_active(SCOPE_KEYS) then
        imgui.same_line()
        if reset_button() then fire("calibreset:scope") end
        if imgui.is_item_hovered() then
            imgui.set_tooltip("Your global scope placement is active. Remove it -> back to the\n" ..
                              "shipped fit. Per-weapon trims are kept; they are offsets on top of\n" ..
                              "this, so they follow the fit back.")
        end
    end
    imgui.pop_id()
    end   -- UI.lens.used

    heading("Two-handed grip")
    grip_rows()

    -- ---- SUPPORT HAND. No keyboard equivalent: this one is menu-armed only, so the button is the
    -- gesture rather than a convenience alternative to a key. Everything after arming is identical
    -- to the two above, triggers included, which is the whole reason it was built this way.
    -- hand_ready: 0 = the running arm driver does not pose the support hand at all, so this row is
    -- HIDDEN (showing a permanently dead control to everyone on the default configuration is worse
    -- than not mentioning the feature); 1 = configured but nothing posed yet; 2 = ready.
    --
    -- A stored fix forces the row back regardless, so "I cannot undo it from here" never happens:
    -- the calibration outlives the driver that made it, and the reset must outlive it too.
    local have_hand = any_key_active(HAND_KEYS)
    if hand_ready ~= 0 or have_hand then
        imgui.push_id("calhand")
        if hand_ready == 2 then
            if imgui.button("Calibrate support hand") then fire("calib:hand") end
            if imgui.is_item_hovered() then
                imgui.set_tooltip("Where your OFF hand sits inside its controller -- the left hand,\n" ..
                                  "unless you have set aimhand=left. The hand freezes in place; put\n" ..
                                  "your real hand where it is, then save with the trigger.\n\n" ..
                                  "One capture covers every weapon and every session. Repeat\n" ..
                                  "captures refine it rather than starting over, so short passes\n" ..
                                  "are fine. Keep your AIM hand still while you align.")
            end
        elseif hand_ready == 1 then
            imgui.text("Calibrate support hand: nothing posed yet")
            if imgui.is_item_hovered() then
                imgui.set_tooltip("The arm driver is set up for it, but it has not posed your\n" ..
                                  "support hand yet -- get into a mission with a weapon in hand\n" ..
                                  "and controllers tracking. There is nothing to freeze at the\n" ..
                                  "main menu.")
            end
        else
            imgui.text("Support-hand calibration (stored, not active)")
            if imgui.is_item_hovered() then
                imgui.set_tooltip("You have a saved support-hand calibration, but the arm driver\n" ..
                                  "currently running does not use it. It is doing nothing; the 'x'\n" ..
                                  "removes it.")
            end
        end
        if have_hand then
            imgui.same_line()
            if reset_button() then fire("calibreset:hand") end
            if imgui.is_item_hovered() then
                imgui.set_tooltip("Your support-hand calibration is active. Remove it -> the hand\n" ..
                                  "goes back on the plain controller pose (the built-in default).")
            end
        end
        imgui.pop_id()
    end

    heading("Start over")
    reset_rows()
end

-- ---------------------------------------------------------------- controls / rebinding panel
--
-- WHY THIS IS NOT A DROPDOWN-ONLY PANEL. The physical-button -> XInput-mask mapping is not stable
-- across runtimes: on Quest the right controller's B arrives as 0x4000, which XInput (and the
-- BTN_NAMES list above) calls "X". So a player picking "B" from a list can silently bind the
-- wrong button, and the failure is invisible until a combat action does nothing. CAPTURE is the
-- primary path -- press the button, the plugin records what actually arrived -- and the dropdown
-- stays as the fallback for anyone who already knows their masks.
--
-- WHY CAPTURE NEEDS THE MENU CLOSED. With UEVR's overlay open the VR mod zeroes the pad upstream,
-- so no controller input reaches the plugin at all. The menu can only ARM; the player closes it
-- and presses. Exactly the flow the Calibration panel already uses, for exactly the same reason.
-- `builtin` is the control that does the action with no button bound, shown in the row instead of "not bound" (the
-- MCC VR rule: every action shows what it is really on). `keeps` = a bound button is ADDED and the built-in control
-- still works (the plugin injects the same mask the built-in sends; it consumes only the bound button).
local BIND_ROWS = {
    { key = "bindcrouch",    name = "Crouch",           def = "0x0000",
      builtin = "Right stick down", keeps = true,
      note = "Unbound = crouch is on RIGHT STICK DOWN (the shipped default)." },
    { key = "bindmelee",     name = "Melee",            def = "0x0000",
      builtin = "Right stick click, or swing your fist", keeps = true,
      note = "Unbound = melee is RIGHT STICK CLICK, plus the swing gesture." },
    { key = "bindreload",    name = "Reload",           def = "0x0000",
      builtin = "Right B, or the magazine gesture", keeps = true,
      note = "Unbound = reload is the game's own button (right B), or the magazine gesture\n" ..
             "while Manual reload is on (the default)." },
    { key = "bindscope",     name = "Older zoom lens",  def = "0x0000",
      builtin = "Left trigger", keeps = true,
      note = "Opens the older zoom lens. It does nothing while Aim Frame Zoom is on: that zooms with the left trigger." },
    { key = "binddpadshift", name = "D-pad shift",      def = "0x0000",
      builtin = "Reach for your head", keeps = true,
      note = "Hold to turn the left stick into the d-pad.\n" ..
             "Unbound = reach for your head for the d-pad (right stick UP is sprint)." },
    { key = "mapfrom",       name = "Extra button: press this",      def = "0x2000",
      note = "Press this button..." },
    { key = "mapto",         name = "...to do this",                  def = "0x0200", dest = true,
      note = "...and it does this action instead of its own. Shipped: left X does equipment, since crouch\n" ..
             "moved onto the right stick. The action follows your game's controller layout." },
    { key = "mapmenuback",   name = "Menu: Back",       def = "0x4000",
      note = "Acts as Back while a menu is open. Gameplay binds pause automatically there." },
    { key = "bindequip",     name = "Equipment",        def = "0x0004",
      builtin = "Left X only (through the swap above)",
      note = "Overshield or active camo. Also on left X. Unbound = left X only." },
    { key = "bindgswitch",   name = "Switch grenade",   def = "0x0040",
      builtin = "D-pad right (reach for your head)",
      note = "Tap it to switch between frag and plasma grenades. Sprint is on right stick up.\n" ..
             "Unbound = the left stick click is the game's own again (sprint)." },
    { key = "grenadefrom",   name = "Grenade",          def = "0x0000",
      builtin = "Left trigger, when one-handed",
      note = "The left grip belongs to the mod (the two-handed hold), so grenades moved.\n" ..
             "Unbound = grenades are on the LEFT TRIGGER whenever you are not gripping two-handed." },
}



-- Returns exactly ONE value. The parentheses are load-bearing: effective() returns
-- (value, overridden), and a bare `return effective(...)` forwards BOTH -- which then arrive as
-- tonumber(value, overridden) at any call site that does not assign to a single local, and Lua
-- reads that boolean as the numeric base. Truncating here rather than at each caller means a
-- future call site cannot reintroduce it.
local function bind_value(row)
    local entry = find_entry(row.key)
    if entry ~= nil then return (effective(entry, "user")) end
    -- Catalog missing this key (older plugin, or a data\ mirror not yet refreshed): fall back to
    -- the live override, then to this row's own default, so the panel still works.
    local p = pending_user[row.key]
    if p ~= nil and p ~= false then return p end
    local o = user_over[row.key]
    if o ~= nil then return o end
    return row.def
end

-- The gamepad name and, where it is known, the controller button that sends it: on Touch-style controllers left X
-- arrives as the gamepad's B and right B as its X (measured on this profile with "Log button presses").
local PHYSICAL = { [0x2000] = "your left X", [0x4000] = "your right B" }
local function mask_label(v, row)
    local n = tonumber(v)
    if n == nil then return tostring(v) .. " (unreadable)" end
    n = math.floor(n)
    if n == 0 then return (row and row.builtin) or "not bound" end
    if row and row.keeps and row.builtin then
        local label = mask_label(n)
        return label .. ", or " .. row.builtin:sub(1, 1):lower() .. row.builtin:sub(2)
    end
    local nm = named_lookup(BTN_NAMES, n)
    if row and row.dest then
        local act = FILES.layout.actions and FILES.layout.actions[n]
        if act ~= nil and act ~= "" then return act end
    end
    if nm ~= nil and PHYSICAL[n] ~= nil then
        return PHYSICAL[n]:sub(1, 1):upper() .. PHYSICAL[n]:sub(2) .. " (gamepad " .. nm .. ")"
    end
    if nm ~= nil then return nm end
    return string.format("button code 0x%04X", n)
end

local function draw_controls()
    -- An armed capture leads the tab, with its way out: it is the one thing here waiting on you.
    if bind_capture ~= 0 then
        local waiting = bind_key
        for _, row in ipairs(BIND_ROWS) do
            if row.key == bind_key then waiting = row.name end
        end
        warn_block("ARMED: waiting for a button for \"" .. tostring(waiting) .. "\".\n" ..
                   "CLOSE THIS MENU, then press the button you want.")
        if imgui.button("Cancel rebind") then
            fire("bind:capture=off")
            bind_capture = 0
        end
        imgui.spacing()
    end
    -- The game's own controller layout. The labels below name VR controls, and they stay true on any
    -- layout the game is set to: the plugin presses that layout's button for each action. Said only
    -- when it matters -- a layout that differs, one that could not be read, or matching switched off.
    do
        local gl = FILES.layout
        if gl.state == "moved" then
            dim_block("Your game's controller layout is not the default one. The controls below still do what " ..
                      "they say: the mod presses your layout's button for each action.")
        elseif gl.state == "unread" then
            warn_block("The game's controller layout could not be read, so the controls below are only right " ..
                       "on the game's Default layout.")
        elseif gl.state == "off" then
            warn_block("Follow the game's controller layout is off: the controls below are only right on " ..
                       "the game's Default controller layout.")
        end
        for _, n in ipairs(gl.notes) do dim_block(n) end
    end
    -- How to rebind, short; why capture rather than a list is in the tooltip (button names differ between runtimes:
    -- on Quest the right controller's B arrives as "X", so a list would bind the wrong button).
    dim_block("Each action shows what it is on now. Press Rebind, close this menu, then press the button you " ..
              "want: it is recorded, not fired, and the control already listed keeps working. " ..
              "Reopen the menu to see it.")

    -- Conflict scan. Two actions on one mask is not illegal (the apply order is defined), but it
    -- is almost always a mistake, and it is invisible in a per-row view -- which is exactly the
    -- kind of silent wrong binding this whole panel exists to prevent.
    local seen, clash = {}, {}
    for _, row in ipairs(BIND_ROWS) do
        if row.key ~= "mapto" then   -- a destination, not a source: sharing a mask is normal
            local n = tonumber(bind_value(row))
            if n ~= nil and n ~= 0 then
                n = math.floor(n)
                if seen[n] ~= nil then
                    clash[n] = true
                else
                    seen[n] = row.name
                end
            end
        end
    end

    -- One row per action: its name and what it is bound to on the left, its buttons on the right. A binding
    -- another action shares shows in amber.
    local btn_w = imgui.calc_text_size("Rebind").x + imgui.calc_text_size("Unbind").x +
                  imgui.calc_text_size("Default").x + UI.pad_x * 6 + UI.gap_x * 3
    if imgui.begin_table("##binds", 2, TF_ROW_BG + TF_BORDERS_INNER_H + TF_STRETCH_PROP, nil, nil) then
        ui_open("table")
        imgui.table_setup_column("Action", TC_STRETCH, 1.0, nil)
        imgui.table_setup_column("Buttons", TC_FIXED, btn_w, nil)
        for _, row in ipairs(UI.lens.bind_rows(BIND_ROWS, bind_value)) do
            imgui.push_id("bind:" .. row.key)
            local cur = bind_value(row)
            local n = tonumber(cur)
            local shared = (n ~= nil and clash[math.floor(n)])
            imgui.table_next_row(0, 0)
            imgui.table_next_column()
            imgui.text(row.name)
            local hovered = imgui.is_item_hovered()
            push_col(COL.Text, shared and C.warn or C.dim)
            print_text_block(mask_label(cur, row) .. (shared and ", shared with another action" or ""),
                             avail_w() - btn_w - UI.pad_x * 2)
            pop_col(1)
            if hovered or imgui.is_item_hovered() then
                local entry = find_entry(row.key)
                local tip = row.note
                if entry ~= nil and entry.desc ~= nil and entry.desc ~= "" then tip = entry.desc end
                local code = tonumber(cur)
                imgui.set_tooltip(plain_text(tip) .. (code ~= nil and string.format("\n\nButton code: 0x%04X", math.floor(code)) or ""))
            end

            imgui.table_next_column()
            local armed = (bind_capture ~= 0 and bind_key == row.key)
            if armed then imgui.push_style_color(21, C.armed) end
            if imgui.button("Rebind") then
                fire("bind:capture=" .. row.key)
                bind_capture = 1
                bind_key = row.key
            end
            if armed then imgui.pop_style_color(1) end
            if imgui.is_item_hovered() then
                imgui.set_tooltip("Arm capture for " .. row.name ..
                                  ".\nClose this menu, then press the button you want.")
            end

            imgui.same_line()
            if imgui.button("Unbind") then queue("user", row.key, "0x0000") end
            if imgui.is_item_hovered() then
                if row.keeps then
                    imgui.set_tooltip("Remove the extra button. " .. row.builtin .. " keeps doing it.")
                else
                    imgui.set_tooltip("Set this action to no button.\n" .. row.note)
                end
            end

            if user_over[row.key] ~= nil or pending_user[row.key] ~= nil then
                imgui.same_line()
                push_col(COL.Button, C.clear)
                push_col(COL.Text, C.dim)
                if imgui.button("Default") then queue("user", row.key, false) end
                pop_col(2)
                if imgui.is_item_hovered() then
                    imgui.set_tooltip("Back to the shipped binding (" .. mask_label(row.def, row.dest and row or nil) .. ")")
                end
            end
            imgui.pop_id()
        end
        ui_close("table")
    end

    imgui.spacing()
    dim_block("Not sure what your controller sends? Turn on \"Log button presses\" on the Support page.")
end

-- Experimental is a place you go deliberately: these features are off by default and change between
-- releases, so its page sits after the settled ones, and opens with its own warning.
local function draw_experimental()
    draw_tier_sections(TIER_ORDER)
end

local function count_keys(t)
    local n = 0
    for _ in pairs(t) do n = n + 1 end
    return n
end

-- ---------------------------------------------------------------- the menu's own memory
-- What the menu remembers for itself (the controls preset you chose, the page you were on, whether the Developer
-- page shows) lives in a file of its own in data\, never in a settings file: deleting it changes no setting.
FILES.STATE = "halo_vr_menu_state.txt"
local mstate = { preset = nil, page = nil, devpage = false }
local function load_state()
    local t = fs.read(FILES.STATE) or ""
    local p = t:match("preset=([^\r\n]*)")
    mstate.preset = (p ~= nil and trim(p) ~= "") and trim(p) or nil
    mstate.page = t:match("page=([%w_]+)")
    mstate.devpage = (t:match("devpage=(%d)") == "1")
end
local function save_state()
    fs.write(FILES.STATE, "# The settings menu's own memory. Deleting this file changes no setting.\n" ..
             "preset=" .. (mstate.preset or "") .. "\npage=" .. (mstate.page or "") ..
             "\ndevpage=" .. (mstate.devpage and "1" or "0") .. "\n")
end
pcall(load_state)

-- The presets and the search each live in a scope of their own (Lua allows a chunk 200 locals; this file is near it).
local Presets = (function()
-- ---------------------------------------------------------------- values the player has chosen
-- A key's value as the player's own settings make it: queued, else saved, else the catalog default. (Not what the
-- plugin runs: a preset is about the player's choices, and halo_vr.cfg carries only calibration.)
local PRESET_FALLBACK_DEFAULTS = { slidevr = "1" }   -- feature switches the catalog does not list
local function catalog_default(key)
    local e = find_entry(key)
    if e ~= nil then return e.default end
    return PRESET_FALLBACK_DEFAULTS[key]
end
local function user_value(key)
    local p = pending_user[key]
    if p ~= nil and p ~= false then return p end
    if p == false then return catalog_default(key) end
    if user_over[key] ~= nil then return user_over[key] end
    return catalog_default(key)
end
local function same_value(a, b)
    if a == nil or b == nil then return a == b end
    local na, nb = tonumber(a), tonumber(b)
    if na ~= nil and nb ~= nil then return math.abs(na - nb) < 0.0015 end
    return trim(tostring(a)):lower() == trim(tostring(b)):lower()
end
local function num_of(key) return tonumber(user_value(key)) end

-- ---------------------------------------------------------------- CONTROLS PRESETS
-- As in MCC VR and Halo Infinite VR: a preset is a named set of ONLY the control-scheme settings -- buttons, turning,
-- gestures, reload, holsters, seated or standing play, vehicle controls -- and never calibration or anything else.
-- Choosing one copies those settings and leaves every other setting alone. Built-ins cannot be saved over: once you
-- change one, the name box moves to "User Preset N". Saved presets are one file each in data\Controls Presets, so they
-- can be shared; a key a saved file does not name keeps your current value, so an older preset still means what it
-- meant. The menu remembers which preset you chose and says when your settings have moved away from it.
-- The scheme follows MCC VR's (input_preset.cpp): every button and action binding, turning, the head d-pad, physical
-- crouch, roomscale and how the view is brought back over the Spartan, each gesture with its tuning (melee, two-handed
-- grab and steadiness, holsters and where they sit, reload), controller vibration and the vehicle seat controls.
-- Calibration (height, weapon fit, zoom placement, reload poses) and display settings stay out. A saved file names
-- every key below, so its values stay what you saved when a release changes a default.
local PRESET_DIR = "Controls Presets"
local SCHEME = {
    -- Turning.
    "turnmode", "snapdeg", "smoothdps", "turndz", "movedir",
    -- Buttons: remaps, the mod's action buttons, and which button each action sends.
    "vrmapping", "maprstickup", "mapdpadshift", "maprstickdown", "mapfrom", "mapto", "rgripswallow", "rgripmask",
    "mapdpaddz", "maprstickdz", "bindcrouch", "bindmelee", "bindreload", "bindscope", "bindequip", "bindgswitch", "binddpadshift",
    "mapmenuback", "grenadefrom", "grenadeaction", "gripexclusive", "meleemask", "holsterswapmask", "holsterthrowmask",
    "holstergswitchmask", "reloadmask", "reloadgrip",
    -- Reaching for your head: the d-pad, the scoreboard, voice chat and the pause.
    "dpadhead", "dpadheadcm", "dpadheadhyst", "dpadheaddwell", "scorehead", "voicehead", "pausehead", "pausechord",
    -- Zoom.
    "scopehold", "zoomtaphold", "zoomtapms",
    -- Two-handed aiming and its steadiness.
    "twohand", "twohandgrabms", "twohanddeny", "handsmoothline", "handsmoothlinestrength", "handsmoothlinebeta",
    "handsmoothlinezoom1strength", "handsmoothlinezoom1beta", "handsmoothlinezoom2strength", "handsmoothlinezoom2beta",
    -- Melee by swinging, and its direction.
    "meleeswing", "meleegrip", "meleeleft", "meleedisp", "meleespeed", "meleefwd", "meleeext", "meleereach",
    "meleemaxspeed", "meleemaxreach", "meleetau", "meleecooldown", "meleehold", "meleeaimmode", "meleeaimhold",
    "meleeaimramp",
    -- Holsters and grenade pouches: whether they are on, how close you reach, and where they sit on you.
    "holster", "holstergren", "holstergrenhand", "holsterradius", "holstergradius", "holsterrs", "holsterls",
    "holsterrh", "holsterlc", "holsterrc", "stabilitygrenminthrow", "holsteraimhold", "holsteryawdead",
    "holsteryawrate", "holsteryawlookdown", "holsteryawcatch", "holsterneckdown", "holsterneckback",
    -- Manual reload and racking the slide.
    "reloadvr", "slidevr", "reloadhold", "reloadwithhold", "reloadtimeout", "reloadcancel", "reloadnofire",
    "reloadjoin", "reloadbeltdrop", "reloadbeltrad",
    -- Vibration.
    "reloadhaptic", "reloadhapticamp", "holsterhaptic",
    -- Standing or seated: roomscale, bringing the view back over the Spartan, the game camera, height and crouch.
    "roomscale", "roomscalethrottle", "roomscalethrottleysign", "roomscalegain", "roomscalemin", "roomscaledz",
    "roomscalerecenterjump", "roomscalerecenterjumptime", "roomscalerecenterstart", "roomscalerecenterstarttime",
    "roomscalerecenterwalk", "roomscalerecenterwalkspeed", "hmdleash", "hmdleashlat", "hmdleashvert",
    "heightmode", "heightcrouch", "heightcrouchfrac", "heightstickcrouch",
    -- Vehicle seats.
    "vehaim", "vehstick", "vehorbitrate", "vehorbitreturn", "vehcamresethold", "vehctrlclick", "vehseatgrip",
    "vehpassswap", "vehweaponswitch" }
local SCHEME_SET = {}
for _, k in ipairs(SCHEME) do SCHEME_SET[k] = true end
-- Fitted to the player's body, often by hand. A saved preset carries them; a built-in one knows no one's body, so
-- choosing it or undoing back to it leaves them as they are, and changing them does not count as changing it.
local BODY_FIT = {}
for _, k in ipairs({ "holsterradius", "holstergradius", "holsterrs", "holsterls", "holsterrh", "holsterlc", "holsterrc",
                     "holsterneckdown", "holsterneckback", "reloadbeltdrop", "reloadbeltrad" }) do BODY_FIT[k] = true end

local BUILTIN_PRESETS = {
    { name = "Default", builtin = true, values = {},
      desc = "The controls the mod ships: snap turning, roomscale, physical crouch, melee by swinging a fist, " ..
             "holsters, manual reload, the d-pad by reaching for your head, and vehicles aimed with your hand." },
    { name = "Seated", builtin = true,
      values = { roomscale = "0", hmdleash = "1", heightmode = "seated", heightcrouch = "0" },
      desc = "Default, for playing in a chair: roomscale and physical crouch off, your view raised to Chief's " ..
             "height, and the game camera kept with you." },
    { name = "Fewer gestures", builtin = true,
      values = { meleeswing = "0", holster = "0", reloadvr = "0", slidevr = "0", dpadhead = "0", mapdpadshift = "1" },
      desc = "Default with the gestures traded for buttons: melee on the right stick click, Y to switch weapons, " ..
             "the game's own reload on right B, and right stick up held for the d-pad." },
}

local saved_presets = {}
local function parse_preset(text, name)
    if text == nil or text == "" then return nil end
    local p = { name = name, values = {}, desc = "", builtin = false }
    local any = false
    for line in text:gmatch("[^\r\n]+") do
        local d = line:match("^%s*description%s*=%s*(.*)$")
        if d ~= nil then
            p.desc = trim(d)
        elseif not line:match("^%s*#") then
            local k, v = line:match("^%s*([%w_]+)%s*=%s*(.-)%s*$")
            if k ~= nil and SCHEME_SET[k:lower()] then p.values[k:lower()] = v; any = true end
        end
    end
    return any and p or nil   -- a file naming no control setting is not a preset (an emptied one is a deleted one)
end
local function scan_presets()
    local list = {}
    local files = fs.glob("Controls Presets[\\\\/][^\\\\/]+\\.cfg")
    if type(files) == "table" then
        for _, rel in ipairs(files) do
            local name = rel:match("([^\\/]+)%.cfg$")
            if name ~= nil then
                local p = parse_preset(fs.read(rel), name)
                if p ~= nil then list[#list + 1] = p end
            end
        end
    end
    table.sort(list, function(a, b) return a.name:lower() < b.name:lower() end)
    saved_presets = list
end
local function find_preset(name)
    if name == nil then return nil end
    for _, b in ipairs(BUILTIN_PRESETS) do if b.name == name then return b end end
    for _, p in ipairs(saved_presets) do if p.name == name then return p end end
    return nil
end
-- What a preset sets a key to; nil = it leaves that key as it is (a saved file that does not name it, or a built-in
-- and the player's body fit).
local function preset_target(p, key)
    local v = p.values[key]
    if v ~= nil then return v end
    if p.builtin and not BODY_FIT[key] then return catalog_default(key) end
    return nil
end
local function preset_modified(p)
    if p == nil or user_catalog == nil then return false end
    for _, k in ipairs(SCHEME) do
        local t = preset_target(p, k)
        if t ~= nil and catalog_default(k) ~= nil and not same_value(user_value(k), t) then return true end
    end
    return false
end
local preset_ui = { name = nil, desc = nil, confirm_delete = false, last_scan = -100000 }
local function apply_preset(p)
    for _, k in ipairs(SCHEME) do
        local t, d = preset_target(p, k), catalog_default(k)
        if t ~= nil and d ~= nil then
            if same_value(t, d) then
                -- Back to the default by removing your line, not by writing the default into your file.
                if user_over[k] ~= nil or (pending_user[k] ~= nil and pending_user[k] ~= false) then pending_user[k] = false end
            else
                pending_user[k] = t
            end
        end
    end
    write_commands()
    mstate.preset = p.name
    save_state()
    preset_ui.name, preset_ui.desc, preset_ui.confirm_delete = nil, nil, false
end
local DEVICE_NAMES = { con = true, prn = true, aux = true, nul = true }
local function safe_name(s)
    s = trim(s or "")
    if s == "" or #s > 48 or s:find("[^%w %-_]") then return nil end
    local l = s:lower()
    if DEVICE_NAMES[l] or l:match("^com%d$") or l:match("^lpt%d$") then return nil end
    for _, b in ipairs(BUILTIN_PRESETS) do if b.name:lower() == l then return nil end end
    return s
end
local function next_user_name()
    local n = 1
    while find_preset("User Preset " .. n) ~= nil do n = n + 1 end
    return "User Preset " .. n
end
local function save_preset(name, desc)
    local lines = { "# Halo VR controls preset, saved by the settings menu (Controls page). Copy this file to share it.",
                    "description = " .. ((desc or ""):gsub("[\r\n]+", " ")):sub(1, 240) }
    for _, k in ipairs(SCHEME) do
        local v = user_value(k)
        if v ~= nil then lines[#lines + 1] = k .. "=" .. v end
    end
    fs.write(PRESET_DIR .. "/" .. name .. ".cfg", table.concat(lines, "\n") .. "\n")
    mstate.preset = name
    save_state()
    pcall(scan_presets)
    preset_ui.name, preset_ui.desc, preset_ui.confirm_delete = nil, nil, false
end
-- The preset the menu shows as chosen: the one you picked, else the first built-in your settings still match.
local function active_preset()
    if mstate.preset ~= nil then return find_preset(mstate.preset) end
    for _, b in ipairs(BUILTIN_PRESETS) do if not preset_modified(b) then return b end end
    return nil
end

-- full = the Controls page (pick, undo, save, delete); otherwise just the picker (Quick setup).
local function draw_presets(full)
    imgui.push_id(full and "presets_full" or "presets_quick")
    if frame - preset_ui.last_scan > 120 then preset_ui.last_scan = frame; pcall(scan_presets) end
    if user_catalog == nil then
        dim_block("Presets show once the mod's settings have loaded.")
        imgui.pop_id()
        return
    end
    local active = active_preset()
    local names, idx = {}, nil
    for _, b in ipairs(BUILTIN_PRESETS) do names[#names + 1] = b.name end
    for _, p in ipairs(saved_presets) do names[#names + 1] = p.name end
    for i, n in ipairs(names) do if active ~= nil and n == active.name then idx = i end end
    if idx == nil then names[#names + 1] = "Custom (your own changes)"; idx = #names end
    imgui.text("Controls preset")
    imgui.set_next_item_width(math.max(80, avail_w()))
    local changed, sel = imgui.combo("##preset", idx, names)
    if changed and sel ~= idx then
        local p = find_preset(names[sel])
        if p ~= nil then apply_preset(p); active = p end
    end
    if full then
        dim_block("Choosing a preset sets all your controls at once: your rebinds and gesture tuning (such as melee " ..
                  "swing speed) are replaced. Default, Seated and Fewer gestures leave your holster and belt spots " ..
                  "as they are; a saved preset sets those too. Calibration always stays.")
    end
    if mstate.preset ~= nil and active == nil then
        warn_block("This preset's file is gone. Your settings stay as they are.")
    elseif active ~= nil and active.desc ~= nil and active.desc ~= "" then
        dim_block(active.desc)
    end
    local modified = active ~= nil and preset_modified(active)
    if modified then
        imgui.text_colored("Changed since you chose this preset.", C.warn)
        imgui.same_line()
        if imgui.button("Undo changes") then apply_preset(active) end
        if imgui.is_item_hovered() then imgui.set_tooltip(active.builtin
            and "Sets the preset's controls again: your rebinds and gesture tuning go back to it.\nYour holster and belt spots and your calibration stay."
            or "Sets everything saved in this preset again, its holster and belt spots too.\nYour calibration stays.") end
    end
    if full then
        imgui.spacing()
        if preset_ui.name == nil then
            preset_ui.name = (active ~= nil and not active.builtin) and active.name or next_user_name()
            preset_ui.desc = (active ~= nil and not active.builtin) and active.desc or ""
        end
        -- Saving a preset is a rare job: its form stays folded until asked for, so the page opens on the controls.
        if imgui.tree_node("Save your controls as a preset") then
        imgui.set_next_item_width(math.max(80, avail_w()))
        local c1, nv = imgui.input_text("##presetname", preset_ui.name, 0)
        if c1 then preset_ui.name = nv; preset_ui.confirm_delete = false end
        imgui.text_colored("Description (optional)", C.dim)
        imgui.set_next_item_width(math.max(80, avail_w()))
        local c2, dv = imgui.input_text("##presetdesc", preset_ui.desc or "", 0)
        if c2 then preset_ui.desc = dv end
        local name = safe_name(preset_ui.name)
        local exists = name ~= nil and find_preset(name) ~= nil
        local dis = begin_disabled(name == nil)
        if imgui.button(exists and "Save over preset" or "Save as new preset") and name ~= nil then
            save_preset(name, preset_ui.desc)
        end
        end_disabled(dis)
        if active ~= nil and not active.builtin then
            imgui.same_line()
            if not preset_ui.confirm_delete then
                if imgui.button("Delete preset...") then preset_ui.confirm_delete = true end
            else
                push_col(COL.Button, C.armed)
                if imgui.button("Yes: delete " .. active.name) then
                    fs.write(PRESET_DIR .. "/" .. active.name .. ".cfg", "")
                    mstate.preset = nil
                    save_state()
                    preset_ui.name, preset_ui.desc, preset_ui.confirm_delete = nil, nil, false
                    pcall(scan_presets)
                end
                pop_col(1)
            end
        end
        if name == nil and trim(preset_ui.name or "") ~= "" then
            warn_block("A name uses letters, digits, spaces, - and _, and is not a built-in's.")
        end
        dim_block("A preset holds your whole control scheme: everything on this page, the two-handed, zoom, melee " ..
                  "and holster settings on Weapons (where your holsters sit too), the Manual reload switches and vibration, and the seat controls " ..
                  "on Vehicles. Never your calibration, crosshair or graphics. A saved preset keeps its values when " ..
                  "an update changes a default. Saved presets are files in the profile's data\\Controls Presets " ..
                  "folder: copy one to share it, and copy them out before a fresh install.")
        imgui.tree_pop()
        end
    end
    imgui.pop_id()
end

return { draw = draw_presets, num_of = num_of, value = user_value }
end)()
local num_of = Presets.num_of

-- ---------------------------------------------------------------- THE PAGES
-- One list of pages, as in MCC VR and Halo Infinite VR: no tabs above a second list. Each page puts the settings
-- most players want first, a line of help under each, and everything else in a closed "Advanced settings" section at
-- its foot. Settings of features still being tested live on the Experimental page; developer knobs on the Developer
-- page, which shows only when you ask for it (Support). A key in the player catalog that no page places still shows,
-- under Support > Advanced, so nothing a release adds is ever lost from the menu.

-- Settings that only make sense in one mode show only in that mode (search still finds them). Each condition remembers
-- what it tests, so a row shown because a search went to it can say why the page usually hides it.
JUMP.why = setmetatable({}, { __mode = "k" })
-- Turning is a MODE PICKER, not a feature switch: snap and smooth have one setting each, and a player in the
-- other mode still needs to see that it exists. Hiding smoothdps put it out of reach of anyone on snap turn
-- (the default) -- a page places it, so it is not a leftover under Support either, and nothing said where it
-- had gone. So these rows stay on the page greyed out with their mode named (keep = true). Sub-options of a
-- switch that is OFF go on hiding: the switch itself is right there to turn on.
local function when_turn(m)
    local f = function() local v = num_of("turnmode"); return v == nil or v == m end
    JUMP.why[f] = { key = "turnmode", value = m, keep = true }
    return f
end
local function when_on(key)
    local f = function() local v = num_of(key); return v == nil or v ~= 0 end
    JUMP.why[f] = { key = key, on = true }
    return f
end
-- THE OLDER ZOOM LENS. Aim Frame Zoom replaced it, and while that has the zoom none of these settings does anything,
-- so the menu leaves them out: pages, search and the Calibration page alike. They come back when the lens is what
-- zooms (Aim Frame Zoom off, the headset-drawn layer it needs off, or OpenVR). Their lines in the settings files
-- keep working.
UI.lens = { keys = {} }
for _, k in ipairs({ "scope", "scopehold", "scopecalibkey", "xrlayerhidescope", "scopezoom", "scoperes", "scopediv",
                     "scopeshape", "scopebright", "scopecamroll", "scopecamlock", "scopeparent", "scopefpdepth",
                     "xrlayerscopereticle", "xrlayerscopereticlesize", "xrlayerscopereticledepth", "scopedist",
                     "scopesize", "scoperight", "scopeup", "scopeoffsets", "bindscope" }) do UI.lens.keys[k] = true end
UI.lens.used = function()
    if UI.lens.asked ~= frame then   -- once a frame: every row asks
        local ok, openvr = pcall(function() return uevr.params.vr.is_openvr() end)
        UI.lens.asked = frame
        UI.lens.zooms = (ok and openvr == true) or num_of("scopeframe") == 0 or num_of("xrlayer") == 0
    end
    return UI.lens.zooms
end
UI.lens.hides = function(k) return UI.lens.keys[k] == true and not UI.lens.used() end
-- The rebind table's rows: the lens's button only while the lens is used, or while a button is bound to it (that
-- button does nothing else, so its owner must be able to find and unbind it).
UI.lens.bind_rows = function(rows, value)
    local list = {}
    for _, r in ipairs(rows) do
        if not UI.lens.hides(r.key) or (tonumber(value(r)) or 0) ~= 0 then list[#list + 1] = r end
    end
    return list
end
-- The lens's hold/toggle choice does nothing while the Aim Frame has the zoom (it has its own, zoomtaphold).
local function when_off(key)
    local f = function() local v = num_of(key); return v ~= nil and v == 0 end
    JUMP.why[f] = { key = key, on = false }
    return f
end
-- The two view height settings each work in one mode only: the nudge with the eye height mode, the highest view with
-- Standing. Where the headset reports no floor, the plugin runs Standing as the eye height mode, and its status line
-- says so; the row that works there is then the nudge.
function JUMP.height_eyes()
    if (height_status or ""):find("^eyes") ~= nil then return true end
    return trim(tostring(Presets.value("heightmode") or "")):lower() == "eyes"
end
function JUMP.height_standing()
    return not JUMP.height_eyes() and trim(tostring(Presets.value("heightmode") or "absolute")):lower() == "absolute"
end
JUMP.why[JUMP.height_eyes] = { key = "heightmode", value = 2 }
JUMP.why[JUMP.height_standing] = { key = "heightmode", value = 0 }
-- The dependency a condition tests, worded for the middle of a sentence: 'when "Turn style" is Smooth turn'.
-- Fields of JUMP rather than locals of the chunk: the main chunk is at Lua's 200-local limit.
function JUMP.why_clause(fn)
    local w = JUMP.why[fn]
    if w == nil then return nil end
    local e = find_entry(w.key)
    local name = e ~= nil and label_for(e) or w.key
    if w.value ~= nil then
        local h = HINTS[w.key]
        local names = h ~= nil and (h.names or h.items) or nil
        local choice = names ~= nil and names[w.value + 1] or tostring(w.value)
        choice = tostring(choice):gsub("^%d+%s*%-%s*", "")
        return 'when "' .. name .. '" is ' .. choice
    end
    return 'while "' .. name .. '" is ' .. (w.on and "on" or "off")
end

-- Does an unmet condition keep its row on the page (greyed), instead of hiding it?
function JUMP.keeps(fn)
    local w = JUMP.why[fn]
    return w ~= nil and w.keep == true
end

-- A row the page keeps and greys out: what to change to use it, with no mention of searching.
function JUMP.need_text(fn)
    local c = JUMP.why_clause(fn)
    if c == nil then return nil end
    return "Used only " .. c
end

function JUMP.why_text(fn)
    local c = JUMP.why_clause(fn)
    if c == nil then return "This page shows it only in some setups; it is here because you went to it." end
    return "Used only " .. c .. ". Shown here because you went to it."
end

-- ---------------------------------------------------------------- credits
-- The people behind the mod, in a panel at the right of UEVR's window, as Halo MCC VR's menu has them. A short form
-- of the README's Credits section: when someone is added there, add them here too. Where the screen has no room
-- beside UEVR's window, the Support page lists them instead.
UI.credits = {   -- in UI, not a local of its own: the main chunk is at Lua's 200-local limit
    intro = "This mod is built on the work, reports and help of these people. Thank you!",
    list = {
        { name = "NitsuJack", what = "Created and maintains the mod." },
        { name = "blindcowboy24", what = "The main contributor: per-weapon calibration, directional melee (left hand " ..
          "too) and the over-the-shoulder holster. The vehicle cameras build on his seat detection, body hider and " ..
          "seat camera." },
        { name = "elliotttate", what = "Hosts the Flat2VR community. His CutsceneDetectionPlugin shaped the mod's " ..
          "cutscene handling, and he started its Player IK." },
        { name = "praydog", what = "UEVR itself, the fix that got this game rendering in VR within days of release, " ..
          "and the plugin SDK the mod is written against." },
        { name = "Pande4360 and deterministicj", what = "Welcomed me into the Flat2VR community as a modder and " ..
          "shared learning resources." },
        { name = "pancreations", what = "Halo-MCC-VR: a reference for Player IK, and the design of the " ..
          "older scope pane." },
        { name = "LunchAndVR", what = "The community UEVR profile this one descends from, and the microstutter " ..
          "report fixed in 0.1.2." },
        { name = "ShadowNK", what = "The movement report and logs that led to game addresses that survive updates." },
        { name = "Players in the Flat2VR Discord", what = "For the bug reports, logs and feedback." },
        { section = "Mods this one learned from" },
        { name = "HaloCampaignEvolved-UEVR (elliotttate)", what = "A separate Halo: Campaign Evolved UEVR project, " ..
          "studied with his permission." },
        { name = "OblivionVR (Pande4360)", what = "How to build a widget so the mod can host the game's own crosshair." },
        { name = "uevrlib (jbusfield)", what = "The model for the world-space reticule. Its own credits: Pande4360, " ..
          "qwizdek, markmon, DJ, Mutar, CJ117, Ashok, Rusty Gere, lobotomy, letmein and Lukasblaster." },
        { name = "Dead Island 2 VR, SH2R-UEVR, stalker2-uevr, AtomicHeart-UEVR", what = "Models for putting a VR " ..
          "mod together, getting aim right, testing without the game, and comfort options." },
    },
    shown = false,   -- the panel is beside UEVR's window this frame
}
UI.credits.draw_list = function()
    for _, c in ipairs(UI.credits.list) do
        if c.section ~= nil then
            imgui.spacing()
            heading(c.section)
        else
            UI.line(c.name, C.accent_text)
            dim_block(c.what)
            imgui.spacing()
        end
    end
end
-- The panel. Called inside our page before any child of ours opens, so the current window is UEVR's right-hand
-- pane: the panel takes that pane's top and height, and starts just past UEVR's window. Square, unmovable, never
-- takes focus from the menu, and is not drawn at all when it would run off the screen.
UI.credits.window = function()
    UI.credits.shown = false
    local ok, pos, size, disp = pcall(function()
        return imgui.get_window_pos(), imgui.get_window_size(), imgui.get_display_size()
    end)
    -- Our own UEVR build draws this panel beside its window itself, for every page, while its NitsuJack style is
    -- on, and leaves it out where its narrowest (360) does not fit. Stock UEVR has no such key and answers "".
    local okb, brand = pcall(function() return uevr.params.vr:get_mod_value("FrameworkConfig_NitsuJackStyle") end)
    if okb and brand == "true" then
        UI.credits.shown = ok and pos ~= nil and size ~= nil and disp ~= nil and size.y >= 200 * UI.s and
                           pos.x + size.x + math.floor(16 * UI.s + 0.5) + 360 * UI.s <= disp.x - 4
        return
    end
    if not ok or pos == nil or size == nil or disp == nil then return end
    local w = math.floor(330 * UI.s + 0.5)
    local x = pos.x + size.x + math.floor(16 * UI.s + 0.5)   -- past UEVR's own window padding and border
    if x + w > disp.x - 4 or size.y < 200 * UI.s then return end
    UI.credits.shown = true
    imgui.set_next_window_pos({ x, pos.y }, 1)   -- ImGuiCond_Always: it follows UEVR's window
    imgui.set_next_window_size({ w, size.y }, 1)
    push_col(COL.WindowBg, C.panel)
    -- NoTitleBar, NoResize, NoMove, NoCollapse, NoSavedSettings, NoFocusOnAppearing, NoBringToFrontOnFocus, NoNav
    imgui.begin_window("Halo VR credits##halovr_credits", nil, 1 + 2 + 4 + 32 + 256 + 4096 + 8192 + 262144 + 524288)
    ui_open("window")   -- End is owed whatever Begin returned
    heading("Credits")
    dim_block(UI.credits.intro)
    imgui.spacing()
    UI.credits.draw_list()
    ui_close("window")
    pop_col(1)
end

local ACT = {
    -- PER WEAPON, for the weapon in hand: the plugin reports it (equipanim=) and writes the choice into that
    -- weapon's wpnanim line. Off by default. The click shows at once and the report catches up on its ~2 s poll.
    equipanim = { id = "act:equipanim", label = "Play equip animation",
                  notes = "Whether the weapon in your hand plays its animation as you take it out or put it away.",
                  draw = (function()
                      local st = { want = nil, key = nil }
                      return function()
                          local key, n = (reload_has.equip or ""):match("^([^|]*)|(%-?%d+)")
                          n = tonumber(n or "-1") or -1
                          if key == nil or key == "" or n < 0 then
                              st.want = nil
                              dim_block("Play equip animation: hold a weapon to choose for it. Off by default, so a " ..
                                        "weapon you take out is simply in your hand.")
                              return
                          end
                          if st.key ~= key then st.key, st.want = key, nil end
                          local on = (n == 1)
                          if st.want ~= nil then
                              if st.want == on then st.want = nil else on = st.want end
                          end
                          local name = key:gsub("^FP_", ""):gsub("_?WeaponActor_C$", ""):gsub("(%l)(%u)", "%1 %2")
                          local changed, v = imgui.checkbox("Play equip animation: " .. name .. "##equipanim", on)
                          if changed then
                              st.want = v
                              fire(v and "wpnanim:equip:on" or "wpnanim:equip:off")
                          end
                          push_col(COL.Text, C.dim)
                          print_text_block("For the weapon in your hand only. Off (the default): taking it out or " ..
                                           "putting it away plays no animation; it is simply in your hand.")
                          pop_col(1)
                      end
                  end)() },
    height = { id = "act:height", label = "Calibrate height", notes = "Measure your standing height again.",
               draw = function() draw_height_calibration() end },
    presets_quick = { id = "act:presets", label = "Controls preset",
                      notes = "Pick a whole control layout at once: Default, Seated, Fewer gestures, or one you saved.",
                      draw = function() Presets.draw(false) end },
    presets_full = { id = "act:presets", label = "Controls preset",
                     notes = "Pick, save, share or delete a whole control layout: Default, Seated, Fewer gestures.",
                     draw = function() Presets.draw(true) end },
    binds = { id = "act:binds", label = "Action buttons",
              notes = "Rebind crouch, melee, reload, zoom, equipment, grenade, the d-pad shift and menu Back.",
              draw = function() draw_controls() end, live = false },
    -- THE TROUBLESHOOTING PAGE: the same text as the Troubleshooting tab of the mod's own UEVR injector. Advice,
    -- not settings: the headset app's own sliders decide most of the frame rate, then the Rendering Method trades
    -- picture for speed. Only blockers and big drags on play, not a full guide. imgui.text_colored formats its
    -- string, so headings here must not contain a percent sign; print_text_block is unformatted.
    perftips = { id = "act:perftips", label = "Troubleshooting",
                 notes = "Frame rate, injection, motion controls, and what to send with a bug report.",
                 draw = function()
                     -- The mod's own UEVR build shows this same text in the panel beside its window.
                     if UI.credits.shown and UI.uevr.get("FrameworkConfig_NitsuJackStyle") == "true" then
                         print_text_block("The whole guide is in the panel at the right of this window, on its " ..
                                          "Troubleshooting tab.")
                         return
                     end
                     local function sub(t)
                         imgui.spacing()
                         push_font(fonts and fonts.head); imgui.text_colored(t, C.text); pop_font(fonts and fonts.head)
                     end
                     local function minor(t) imgui.spacing(); imgui.text_colored(t, C.accent) end
                     heading("Performance Guide")
                     sub("Your headset app sets the ceiling")
                     print_text_block("Most of your frame rate is decided before this mod does anything: by how many " ..
                                      "pixels your headset app (SteamVR/Steam Link, Virtual Desktop, ALVR) asks the game " ..
                                      "to draw, and how often.")
                     imgui.spacing()
                     print_text_block("For example, Virtual Desktop: in its settings in the headset, VR Graphics Quality " ..
                                      "sets the resolution the game draws at, and VR Frame Rate sets how many frames a " ..
                                      "second it asks for. These two make the biggest difference. Godlike asks for far " ..
                                      "more than most PCs can draw in this game. Start at Medium, then raise it while the " ..
                                      "game stays smooth.")
                     imgui.spacing()
                     dim_block("If you need a better frame rate after changing the render resolution/graphics quality " ..
                               "from within your respective VR app, you'll likely see the best results by choosing a " ..
                               "different Rendering method, on the Graphics and performance page.")
                     sub("Rendering methods and SSW")
                     print_text_block("- Native Stereo (the default Rendering method) draws both eyes every frame: the " ..
                                      "best picture, and the most work.")
                     print_text_block("- Alternate Frame Warping (AFW): the eyes take turns, and the other eye is filled " ..
                                      "in from the last frame. In our test it took about 40 percent less graphics work " ..
                                      "than Native Stereo, only about 1 ms more than Mono, and you keep 3D depth. The " ..
                                      "cost: warping artifacts in the eye that is filled in. Some players don't mind them, " ..
                                      "others do, so try it yourself. Keep DLSS on in the game's " ..
                                      "graphics settings: AFW uses its motion data.")
                     print_text_block("- Mono: one picture for both eyes, so the game draws about half as much (about 45 " ..
                                      "percent less graphics work than Native Stereo in our test). Easily " ..
                                      "grants the most frame rate. The cost: no 3D depth, so the world no longer feels " ..
                                      "life-size around you. Mono only takes effect with Extreme Compatibility Mode and " ..
                                      "2D Screen Mode off (both ship off), and not on headsets with angled (canted) " ..
                                      "screens; otherwise you stay in stereo.")
                     print_text_block("- Synchronized Sequential and Alternating/AFR: Honestly, I wouldn't bother with " ..
                                      "these. They don't help much with performance.")
                     imgui.spacing()
                     dim_block("AFW (ported from PureDark's custom UEVR build, with his permission) and Mono come with " ..
                               "our UEVR build; stock UEVR doesn't have them.")
                     imgui.spacing()
                     print_text_block("Synchronous Spacewarp (SSW): a Virtual Desktop feature that can be applied " ..
                                      "independently on top of any Rendering Method. The game draws half the headset's " ..
                                      "frame rate and Virtual Desktop fills in the frames between. The cost: the " ..
                                      "crosshair, HUD and markers can trail or show a double, most when a nearby wall or " ..
                                      "object is behind them; the Aim Frame's picture can warp when you move it quickly, " ..
                                      "and black borders can show at the edges of your view when you turn your head " ..
                                      "quickly.")
                     -- The developer's own setup, boxed like the setup-problem box: a bar down its left edge.
                     imgui.spacing()
                     local inset = math.floor(14 * UI.s)
                     local p0 = imgui.get_cursor_screen_pos()
                     imgui.indent(inset)
                     push_font(fonts and fonts.head); imgui.text_colored("NitsuJack's Setup", C.accent)
                     pop_font(fonts and fonts.head)
                     print_text_block("On my PC with an RTX 4090 and a Ryzen 7 7800X3D:")
                     imgui.spacing()
                     print_text_block("With Virtual Desktop, the game runs on Ultra at a flawless 90 with VR Graphics " ..
                                      "Quality at Medium, SSW on, and the Rendering method set to Mono.")
                     imgui.spacing()
                     print_text_block("With Steam Link, it also feels like a steady 90 at 100% resolution and in Mono. " ..
                                      "Frame counters such as fpsVR may report less (something on the way to the headset " ..
                                      "seems to smooth it). I personally prefer the image quality in Steam Link over " ..
                                      "Virtual Desktop.")
                     imgui.unindent(inset)
                     local p1 = imgui.get_cursor_screen_pos()
                     stroke(p0.x + 2 * UI.s, p0.y, p0.x + 2 * UI.s, p1.y - UI.gap_y, C.accent, 3 * UI.s)
                     imgui.spacing()
                     dim_block("Steam Link doesn't behave as well outside of Mono, so if you want to use Native Stereo " ..
                               "or AFW, Virtual Desktop provides more control.")
                     sub("Further Measures")
                     minor("Render Resolution")
                     print_text_block("The next biggest lever is UEVR's own Resolution Scale: " ..
                                      UI.uevr.at("OpenXR_ResolutionScale", "it is on the Graphics and performance page",
                                                 "in UEVR's menu, open the Runtime page, then OpenXR Options") ..
                                      ". The image quality changes drastically with " ..
                                      "it, so I'd recommend trying the levers above first, then lowering this gradually " ..
                                      "for more frames.")
                     minor("Game Native Graphics Settings")
                     print_text_block("Most of these do surprisingly little. Two are worth changing:")
                     imgui.spacing()
                     print_text_block("- Upscaling: if DLSS is set to Native, switch it to Quality. In our test that took " ..
                                      "30 to 37 percent less graphics work, more than any other game setting. Balanced " ..
                                      "and Performance save a little more, with a softer picture.")
                     print_text_block("- Avoid Ultra. It took about 30 to 40 percent more work than Low, mostly from " ..
                                      "Reflections and Global Illumination on Ultra. The steps from Very Low to High " ..
                                      "differ by only about 10 to 15 percent.")
                     imgui.spacing()
                     print_text_block("Don't switch lighting features off with config tweaks to gain speed. In our " ..
                                      "test, turning off MegaLights or Lumen's bounced light made the game slower, not " ..
                                      "faster.")
                     imgui.spacing()
                     dim_block("Our test: RTX 4090, 2368 x 2536 per eye, one indoor spot. Your numbers will " ..
                               "differ, but the order of what helps most should hold.")
                     heading("Injection")
                     print_text_block("- Injected, but nothing shows in the headset (most often on the Microsoft Store / Game Pass " ..
                                      "version). UEVR asks Windows' default OpenXR runtime for your headset and finds none if that default " ..
                                      "isn't the app you play through: for example, Meta Horizon Link (the Oculus app) is the default but " ..
                                      "you play through Steam Link or Virtual Desktop. The Store version hits this most, because the Xbox " ..
                                      "app starts it with the Windows default. Close the game, make your app the default OpenXR runtime, " ..
                                      "then launch and inject again. SteamVR: SteamVR Settings > OpenXR > Set SteamVR as OpenXR Runtime. " ..
                                      "Virtual Desktop: choose VDXR as the OpenXR runtime in the Virtual Desktop Streamer app. Quest Link / " ..
                                      "Air Link: in the Meta Horizon Link app, Settings > General > OpenXR Runtime, set it as active.")
                     print_text_block("- The game hangs when you inject. Inject at the main menu, never mid-mission. Our " ..
                                      "UEVR build makes the hang much rarer; if it still hangs, close the game, " ..
                                      "relaunch, and inject again.")
                     print_text_block("- The game comes up in only one eye. Close the game, relaunch, and inject again at the " ..
                                      "main menu. If it keeps happening, check that UEVR's Native Stereo Fix is off (the " ..
                                      "mod ships it off): in UEVR's menu, on the Unreal page, under Native Stereo Fix.")
                     heading("Motion controls")
                     print_text_block("- The gun ignores your hand from the moment you load in. Press a trigger or a " ..
                                      "face button once. UEVR doesn't pass on your controllers until it sees a button " ..
                                      "press, and waving them isn't enough.")
                     print_text_block("- Your hands suddenly freeze but the buttons still work. Move or press something. " ..
                                      "Controllers go to sleep when held still, for example during a long cutscene. On " ..
                                      "OpenXR, opening the SteamVR dashboard or another overlay does the same.")
                     heading("Logs and bug reports")
                     print_text_block("The mod's log is log.txt in %APPDATA%\\UnrealVRMod\\HaloCampaignEvolved\\. When you " ..
                                      "report a bug, attach that file and say whether you play on Steam or Game Pass. If " ..
                                      "the crosshair or waypoints misbehave, also attach apilayer\\halo_vr_layer.log from " ..
                                      "the same folder.")
                 end },
    -- Only where no panel beside UEVR's window lists them (no room on the screen).
    credits = { id = "act:credits", label = "Credits", notes = "The people behind the mod.",
                show = function() return not UI.credits.shown end,
                draw = function()
                    if UI.credits.shown then
                        dim_block("The people behind the mod are listed in the panel at the right of this window.")
                    else
                        imgui.spacing()
                        imgui.text_colored("Credits", C.accent_text)
                        dim_block(UI.credits.intro)
                        imgui.spacing()
                        UI.credits.draw_list()
                    end
                end },
    devpage = { id = "act:devpage", label = "Show the Developer page (for testing)",
                notes = "Internal research settings. Wrong values can break aim or cost frame rate.",
                draw = function()
                    local c, v = imgui.checkbox("Show the Developer page (for testing)", mstate.devpage)
                    if c then mstate.devpage = v; save_state() end
                    push_col(COL.Text, C.dim)
                    print_text_block("Internal research settings. Wrong values can break aim or cost frame rate.")
                    pop_col(1)
                end },
    -- Where to report bugs. A button sends `open:<name>`; the plugin opens only the addresses compiled into it
    -- (src\features\supportlinks\SupportLinks.cpp), so add a page there AND here. The developer's note and the
    -- support links are in the About panel of the mod's own UEVR build and its injector, not here.
    thanks = (function() local me; me = { id = "act:thanks", label = "Report bugs and send feedback",
               notes = "Where to report bugs and send feedback: the Flat2VR Discord.",
               -- glyph: the platform's logo in halo_vr_brand_icons.ttf (Simple Icons, CC0); col: its brand colour
               links = { { name = "discord", label = "Flat2VR Discord", glyph = "\238\128\128", col = 0x5865F2,
                           url = "discord.com/channels/747967102895390741/1513840962546434158" } },
               draw = function()
                   me.hover, me.hover_now = me.hover_now, nil
                   -- A badge: the platform's colour, its logo and its name, over one invisible button.
                   local function link(l)
                       local h = math.floor(UI.base * 1.9 + 0.5)
                       local pad, gap = UI.pad_x, math.floor(7 * UI.s + 0.5)
                       local icon_w = 0
                       if fonts ~= nil and fonts.icons ~= nil then
                           push_font(fonts.icons)
                           local sz = imgui.calc_text_size(l.glyph)
                           pop_font(fonts.icons)
                           -- the logos are square; UEVR's own font (file missing) draws a narrow "?"
                           if sz.x >= UI.base * 0.8 then icon_w = sz.x end
                       end
                       local tw = imgui.calc_text_size(l.label).x
                       local w = pad * 2 + tw + (icon_w > 0 and (icon_w + gap) or 0)
                       local p0 = imgui.get_cursor_screen_pos()
                       local hov = (me.hover == l.name)
                       stroke(p0.x, p0.y + h / 2, p0.x + w, p0.y + h / 2, rgba(l.col, hov and 1.0 or 0.88), h)
                       -- an edge, so the black Patreon badge still reads on the dark panel
                       local edge = hov and C.hairline_bright or C.hairline
                       stroke(p0.x, p0.y, p0.x + w, p0.y, edge, 1);         stroke(p0.x, p0.y + h, p0.x + w, p0.y + h, edge, 1)
                       stroke(p0.x, p0.y, p0.x, p0.y + h, edge, 1);         stroke(p0.x + w, p0.y, p0.x + w, p0.y + h, edge, 1)
                       local white = rgba(0xFFFFFF, 1)
                       local x = p0.x + pad
                       if icon_w > 0 then
                           push_font(fonts.icons)
                           imgui.set_cursor_screen_pos({ x, p0.y + (h - icon_w) / 2 })
                           imgui.text_colored(l.glyph, white)
                           pop_font(fonts.icons)
                           x = x + icon_w + gap
                       end
                       imgui.set_cursor_screen_pos({ x, p0.y + (h - UI.base) / 2 })
                       imgui.text_colored(l.label, white)
                       imgui.set_cursor_screen_pos({ p0.x, p0.y })
                       if imgui.invisible_button("##link_" .. l.name, { w, h }) then
                           fire("open:" .. l.name)
                           me.opened, me.opened_until = l, frame + 900
                       end
                       if imgui.is_item_hovered() then
                           me.hover_now = l.name
                           imgui.set_tooltip("Opens " .. l.url .. " in your browser on the desktop")
                       end
                   end
                   print_text_block("Please report bugs and send any feedback you have here:")
                   link(me.links[1])
                   if me.opened ~= nil and frame < (me.opened_until or 0) then
                       dim_block("Opened in your browser on the desktop: " .. me.opened.url)
                       dim_block("The game keeps your controls. The page will be there when you take the headset off.")
                   end
               end }; return me end)(),
}

-- ---------------------------------------------------------------- UEVR's own settings on our pages
-- A FEW OF UEVR'S SETTINGS MATTER TO EVERY PLAYER (the rendering method, the resolution, the one-eye fix), and the
-- mod's own UEVR build folds UEVR's pages away behind one "UEVR settings" row. Each row below reads and writes UEVR's
-- own value through its script API, so it IS the setting on UEVR's page, never a copy, and UEVR keeps it in its own
-- config. A UEVR that does not answer for a key gets a line saying where that setting is instead.
-- `ship` is the value in the profile's config.txt (a row's Reset goes back to it): keep the two in step.
UI.uevr = { dirty = nil, reset_all_ask = false }
UI.uevr.get = function(key)   -- "" when this UEVR has no such setting
    local ok, v = pcall(function() return uevr.params.vr:get_mod_value(key) end)
    if ok and type(v) == "string" then return v end
    return ""
end
UI.uevr.set = function(key, value)
    pcall(function() uevr.params.vr.set_mod_value(key, value) end)
    UI.uevr.dirty = os.clock()
end
-- UEVR does not save its config on every way of closing its menu, so a change made here asks for the save itself,
-- half a second after the last one (a dragged slider saves once, not every frame).
UI.uevr.flush = function()
    if UI.uevr.dirty ~= nil and os.clock() - UI.uevr.dirty > 0.5 then
        UI.uevr.dirty = nil
        pcall(function() uevr.params.vr.save_config() end)
    end
end
pcall(function() uevr.sdk.callbacks.on_pre_engine_tick(function() UI.uevr.flush() end) end)
UI.uevr.missing = function(label, where)
    dim_block(label .. ": this UEVR build keeps it in its own menu, " .. where .. ".")
end
-- Where a UEVR setting is, for text that sends the player to it: a row on our page, else UEVR's own page.
UI.uevr.at = function(key, ours, theirs)
    if UI.uevr.get(key) ~= "" then return ours end
    return theirs
end
UI.uevr.reset = function(key, ship, shown)   -- beside a control that is off the value the mod ships
    imgui.same_line()
    push_col(COL.Button, C.clear)
    push_col(COL.Text, C.dim)
    if imgui.button("Reset##uevr_" .. key) then UI.uevr.set(key, ship) end
    pop_col(2)
    if imgui.is_item_hovered() then imgui.set_tooltip("Back to what the mod ships with (" .. shown .. ")") end
end
UI.uevr.toggle = function(o)   -- o: key, label, help, where, ship ("true" or "false")
    local v = UI.uevr.get(o.key)
    if v == "" then UI.uevr.missing(o.label, o.where) return end
    local changed, nv = imgui.checkbox(o.label .. "##uevr_" .. o.key, v == "true")
    if changed then UI.uevr.set(o.key, nv and "true" or "false") end
    if o.ship ~= nil and v ~= o.ship then UI.uevr.reset(o.key, o.ship, (o.ship == "true") and "on" or "off") end
    dim_block(o.help)
end
UI.uevr.slider = function(o)   -- o: key, label, help, where, min, max, ship (a number), busy (text while UEVR's value is not the player's)
    local v = tonumber(UI.uevr.get(o.key))
    if v == nil then UI.uevr.missing(o.label, o.where) return end
    if o.busy ~= nil and v < o.min * 0.5 then dim_block(o.label .. ": " .. o.busy) return end
    imgui.text(o.label)
    imgui.set_next_item_width(math.max(80, avail_w() - imgui.calc_text_size("Reset").x - UI.pad_x * 2 - UI.gap_x))
    local changed, nv = imgui.slider_float("##uevr_" .. o.key, v, o.min, o.max)
    if changed and type(nv) == "number" then UI.uevr.set(o.key, string.format("%.3f", nv)) end
    if o.ship ~= nil and math.abs(v - o.ship) > 0.0005 then
        UI.uevr.reset(o.key, string.format("%.3f", o.ship), (string.format("%.2f", o.ship):gsub("0$", "")))
    end
    dim_block(o.help)
end
-- The rendering method. UEVR stores a number, and every number it can hold has its name here: the row never shows a
-- bare number. The mod's own UEVR build has two more methods than stock (AFW and Mono). VR_AFW_FramewarpMode is a
-- setting only that build answers for, so it says whether those two can be offered; the method in use is listed
-- whatever the build, so the row always shows what is set.
UI.uevr.method_names = {
    [0] = "Native Stereo: both eyes drawn every frame (best picture)",
    [4] = "AFW (Alternate Frame Warping): faster, keeps 3D depth",
    [3] = "Mono: one picture for both eyes (fastest, no 3D depth)",
    [1] = "Synchronized Sequential",
    [2] = "Alternating / AFR",
}
UI.uevr.method = function()
    local key = "VR_RenderingMethod"
    local v = tonumber(UI.uevr.get(key))
    if v == nil then UI.uevr.missing("Rendering method", "on its Unreal page") return end
    local extra = UI.uevr.get("VR_AFW_FramewarpMode") ~= ""
    local names, values, idx = {}, {}, nil
    for _, val in ipairs({ 0, 4, 3, 1, 2 }) do
        if val < 3 or extra or val == v then
            names[#names + 1], values[#values + 1] = UI.uevr.method_names[val], val
            if val == v then idx = #values end
        end
    end
    if idx == nil then   -- a number no UEVR build we know uses
        names[#names + 1], values[#values + 1] = "Another method (" .. tostring(v) .. ")", v
        idx = #values
    end
    imgui.text("Rendering method")
    imgui.set_next_item_width(math.max(80, avail_w() - imgui.calc_text_size("Reset").x - UI.pad_x * 2 - UI.gap_x))
    local changed, sel = imgui.combo("##uevr_" .. key, idx, names)
    if changed and values[sel] ~= nil then UI.uevr.set(key, tostring(values[sel])) end
    if v ~= 0 then UI.uevr.reset(key, "0", "Native Stereo") end
    dim_block("The biggest frame rate setting. Native Stereo gives the best picture. AFW is faster and keeps 3D depth; " ..
              "keep DLSS on in the game's graphics settings with it. Mono is the fastest and has no 3D depth. The " ..
              "Troubleshooting page says more about each.")
end

-- The mod's own UEVR build has a Recenter view button in the window's header and recentres on the both-sticks
-- press, so this row (Quick setup, Comfort) is for a UEVR without them: the same test as ACT.uevr_l3r3_recenter.
-- It stays in the page lists so a search for it still finds a button.
ACT.recenter = { id = "act:recenter", label = "Recenter view",
                 notes = "Faces the game the way you are looking now.",
                 show = function() return UI.uevr.get("FrameworkConfig_L3R3RecenterView") == "" end,
                 draw = function()
                     if imgui.button("Recenter view##uevr") then pcall(function() uevr.params.vr.recenter_view() end) end
                     dim_block("Faces the game the way you are looking now. Look straight ahead, then press it.")
                 end }
ACT.uevr_method = { id = "uevr:VR_RenderingMethod", label = "Rendering method",
                    notes = "Native Stereo, AFW or Mono: the biggest frame rate setting.",
                    draw = function() UI.uevr.method() end }
ACT.uevr_res = { id = "uevr:OpenXR_ResolutionScale", label = "Resolution scale",
                 notes = "How sharply the game is drawn. Lower is faster and blurrier.",
                 draw = function()
                     UI.uevr.slider({ key = "OpenXR_ResolutionScale", label = "Resolution scale", min = 0.5, max = 2.0, ship = 1.0,
                                      where = "on its Runtime page, under OpenXR Options",
                                      help = "How sharply the game is drawn, on top of what your headset app asks for. " ..
                                             "Lower is faster and blurrier. Change your headset app's own resolution " ..
                                             "first: it decides more." })
                 end }
ACT.uevr_ghost = { id = "uevr:VR_GhostingFix", label = "Ghosting fix",
                   notes = "UEVR's fix for smearing behind moving things.",
                   draw = function()
                       UI.uevr.toggle({ key = "VR_GhostingFix", label = "Ghosting fix", ship = "true",
                                        where = "on its Unreal page",
                                        help = "UEVR's fix for smearing behind moving things. The mod ships it on, and AFW " ..
                                               "works best with it. If moving things leave squares or smears, try the " ..
                                               "other setting." })
                   end }
-- Shipped off, and off is what keeps both eyes: with it on, one eye can go black and every frame is drawn twice over.
-- So the row shows only where it has been switched on. UEVR's own Unreal page has the same switch.
ACT.uevr_oneeye = { id = "uevr:VR_NativeStereoFix", label = "UEVR's Native Stereo Fix",
                    notes = "Leave it off. With it on, one eye can go black.",
                    show = function() return UI.uevr.get("VR_NativeStereoFix") == "true" end,
                    draw = function()
                        UI.uevr.toggle({ key = "VR_NativeStereoFix", label = "UEVR's Native Stereo Fix", ship = "false",
                                         where = "on its Unreal page, under Native Stereo Fix",
                                         help = "Leave this off, as the mod ships it. With it on, one eye can go black " ..
                                                "and the game runs slower. It switches without a restart." })
                    end }
ACT.uevr_world = { id = "uevr:VR_WorldScale", label = "World scale",
                   notes = "How big the world looks around you.",
                   draw = function()
                       UI.uevr.slider({ key = "VR_WorldScale", label = "World scale", min = 0.8, max = 2.0, ship = 1.25,
                                        where = "on its Unreal page",
                                        busy = "not shown during a cutscene. Open this page again in gameplay.",
                                        help = "How big the world looks. Higher makes the world smaller around you, " ..
                                               "lower makes it bigger. The mod follows the value you set." })
                   end }
ACT.uevr_hud_dist = { id = "uevr:UI_Distance", label = "HUD and menu distance",
                      notes = "How far away the game's HUD, menus and cutscene screen sit.",
                      draw = function()
                          UI.uevr.slider({ key = "UI_Distance", label = "HUD and menu distance (metres)", min = 1.0, max = 5.0, ship = 2.43,
                                           where = "on its Runtime page, under Overlay Options",
                                           help = "How far away the game's HUD, its menus and the cutscene screen sit." })
                      end }
ACT.uevr_hud_size = { id = "uevr:UI_Size", label = "HUD and menu size",
                      notes = "How big the game's HUD and menus are.",
                      draw = function()
                          UI.uevr.slider({ key = "UI_Size", label = "HUD and menu size", min = 0.5, max = 4.0, ship = 2.0,
                                           where = "on its Runtime page, under Overlay Options",
                                           help = "How big the game's HUD and its menus are drawn." })
                      end }
ACT.hud_together = { id = "act:hudtogether", label = "Put the parts back together",
                     notes = "The HUD in one piece again: both heights back to 0.",
                     draw = function()
                         if imgui.button("Put the parts back together##hudtogether") then
                             pending_user.hudtopheight, pending_user.hudbottomheight = "0", "0"
                             write_commands()
                         end
                     end }
ACT.uevr_win_dist = { id = "uevr:UI_Framework_Distance", label = "This window: distance",
                      notes = "How far away this settings window sits.",
                      draw = function()
                          UI.uevr.slider({ key = "UI_Framework_Distance", label = "This window: distance (metres)", min = 0.5, max = 3.0, ship = 1.691,
                                           where = "on its Runtime page, under Overlay Options",
                                           help = "How far away this settings window sits." })
                      end }
ACT.uevr_win_size = { id = "uevr:UI_Framework_Size", label = "This window: size",
                      notes = "How big this settings window is.",
                      draw = function()
                          UI.uevr.slider({ key = "UI_Framework_Size", label = "This window: size", min = 0.5, max = 4.0, ship = 2.0,
                                           where = "on its Runtime page, under Overlay Options",
                                           help = "How big this settings window is drawn." })
                      end }
-- How large the menu is drawn on a monitor. The mod's own UEVR build sizes it by the screen's height (twice as large
-- at 4K as at 1080p) and keeps its size in the headset; this picks a fixed size instead. No other UEVR has the setting.
ACT.uevr_win_screen = { id = "uevr:FrameworkConfig_MenuScreenScale", label = "This window: size on a monitor",
                        notes = "How large this window and its text are on your monitor.",
                        show = function() return UI.uevr.get("FrameworkConfig_MenuScreenScale") ~= "" end,
                        draw = function()
                            local key = "FrameworkConfig_MenuScreenScale"
                            local v = tonumber(UI.uevr.get(key))
                            if v == nil then return end
                            local names = { "Auto: fits your screen", "100%", "125%", "150%", "200%", "250%", "300%" }
                            local values = { 0, 1, 1.25, 1.5, 2, 2.5, 3 }
                            local idx = 1
                            if v >= 0.5 then
                                for i = 2, #values do
                                    if math.abs(values[i] - v) < math.abs(values[idx] - v) or idx == 1 then idx = i end
                                end
                            end
                            imgui.text("This window: size on a monitor")
                            imgui.set_next_item_width(math.max(80, avail_w() - imgui.calc_text_size("Reset").x - UI.pad_x * 2 - UI.gap_x))
                            local changed, sel = imgui.combo("##uevr_" .. key, idx, names)
                            if changed and values[sel] ~= nil then UI.uevr.set(key, string.format("%.3f", values[sel])) end
                            if idx ~= 1 then UI.uevr.reset(key, "0.000", "Auto") end
                            dim_block("How large this window and its text are on your monitor. Auto follows your " ..
                                      "screen: twice as large at 4K as at 1080p. It never grows past what fits. " ..
                                      "Its size in the headset does not change; that is the row above.")
                        end }
ACT.uevr_hold = { id = "uevr:FrameworkConfig_L3R3LongPress", label = "Hold both sticks to open this menu",
                  notes = "Off: a quick press of both sticks opens this menu.",
                  draw = function()
                      UI.uevr.toggle({ key = "FrameworkConfig_L3R3LongPress", label = "Hold both sticks to open this menu", ship = "false",
                                       where = "on its FrameworkConfig page",
                                       help = "Off (the default): a quick press of both thumbsticks opens and closes " ..
                                              "this menu. On: hold them for a second to open it, if it opens by " ..
                                              "accident in a fight." })
                  end }
-- Only the mod's own UEVR build recenters on the both-sticks press, so only there is there a switch for it.
ACT.uevr_l3r3_recenter = { id = "uevr:FrameworkConfig_L3R3RecenterView", label = "Both sticks also recenter your view",
                  notes = "Pressing both sticks to open or close this menu faces the game the way you are looking.",
                  show = function() return UI.uevr.get("FrameworkConfig_L3R3RecenterView") ~= "" end,
                  draw = function()
                      UI.uevr.toggle({ key = "FrameworkConfig_L3R3RecenterView", label = "Both sticks also recenter your view", ship = "true",
                                       where = "on its FrameworkConfig page",
                                       help = "Pressing both thumbsticks to open or close this menu also faces the game " ..
                                              "the way you are looking, so you never need the Recenter view button." })
                  end }
-- Only the mod's own UEVR build folds its pages away, so only there is there anything to show.
ACT.uevr_pages = { id = "uevr:FrameworkConfig_ShowUEVRSettings", label = "Show UEVR's own settings pages",
                   notes = "UEVR is the tool that puts this game in VR. Its own pages are for people who know UEVR.",
                   draw = function()
                       if UI.uevr.get("FrameworkConfig_ShowUEVRSettings") == "" then
                           dim_block("UEVR is the tool that puts this game in VR. Its own settings are the other " ..
                                     "pages in the list at the left of this window.")
                           return
                       end
                       UI.uevr.toggle({ key = "FrameworkConfig_ShowUEVRSettings", label = "Show UEVR's own settings pages",
                                        where = "",
                                        help = "UEVR is the tool that puts this game in VR. Its own pages are for people " ..
                                               "who know UEVR, and are listed under the Halo VR pages while this is on " ..
                                               "(or click UEVR settings at the bottom of the list). What matters in this " ..
                                               "game is on the Halo VR pages; a setting that is in both places is the " ..
                                               "same setting." })
                   end }
-- Every change the player made on these pages, at once. Two clicks; calibration, saved presets and UEVR's settings stay.
ACT.reset_all = { id = "act:resetall", label = "Reset all Halo VR settings",
                  notes = "Back to the mod's defaults on every page. Calibration is kept.",
                  draw = function()
                      local n = count_keys(user_over)
                      if n == 0 then
                          UI.uevr.reset_all_ask = false
                          dim_block("Reset all Halo VR settings: nothing to reset. Every setting is at its default.")
                          return
                      end
                      if not UI.uevr.reset_all_ask then
                          if imgui.button("Reset all Halo VR settings...##resetall") then UI.uevr.reset_all_ask = true end
                      else
                          push_col(COL.Button, C.armed)
                          if imgui.button("Yes: reset " .. n .. (n == 1 and " setting" or " settings") .. "##resetallyes") then
                              for k, _ in pairs(user_over) do pending_user[k] = false end
                              write_commands()
                              UI.uevr.reset_all_ask = false
                          end
                          pop_col(1)
                          imgui.same_line()
                          if imgui.button("Cancel##resetallno") then UI.uevr.reset_all_ask = false end
                      end
                      dim_block("Puts every setting on the Halo VR pages back to the mod's default (" .. n ..
                                " changed). Your calibration, your saved control presets " ..
                                "and UEVR's own settings are kept.")
                  end }

-- REPORT A PROBLEM. The player types what went wrong and presses one button; the plugin packs that text, the logs
-- and the settings into one zip in the profile's reports folder (src\features\report\Report.cpp). Nothing is sent
-- anywhere: the player attaches the file to their message. The script writes the description to
-- data\halo_vr_report_text.txt and sends `report:create`; the plugin answers in data\halo_vr_report_status.txt.
ACT.report = (function() local me; me = { id = "act:report", label = "Report a problem",
    notes = "Makes one file with your description, the logs and your settings, to attach to a bug report.",
    text = "", dump = false, multi = true,
    read = function()
        local st = {}
        for line in (fs.read("halo_vr_report_status.txt") or ""):gmatch("[^\r\n]+") do
            local k, v = line:match("^(%w+)=(.*)$")
            if k ~= nil then st[k] = v end
        end
        return st
    end,
    draw = function()
        imgui.spacing()
        imgui.text_colored("Report a problem", C.accent_text)
        dim_block("Say what went wrong, then make the report file. It holds what you wrote, the mod's logs and your " ..
                  "settings. It stays on this PC, nothing is sent: you attach it to your message in the Flat2VR Discord.")
        imgui.text_colored("What went wrong, and what were you doing when it happened?", C.dim)
        local w = math.max(80, avail_w())
        local c, v = false, nil
        if me.multi then
            local ok
            ok, c, v = pcall(function()
                return imgui.input_text_multiline("##reporttext", me.text, { w, math.floor(UI.base * 6.5 + 0.5) }, 0)
            end)
            if not ok then me.multi, c = false, false end
        end
        if not me.multi then   -- a UEVR without the several-line box
            imgui.set_next_item_width(w)
            c, v = imgui.input_text("##reportline", me.text, 0)
        end
        if c and type(v) == "string" then me.text = v end
        dim_block("Typing needs the keyboard at your desk. You can also leave this empty and write it in your message.")
        local cd, dv = imgui.checkbox("Include the last crash dump, if there is one##reportdump", me.dump)
        if cd then me.dump = dv end
        if imgui.is_item_hovered() then
            imgui.set_tooltip("For crashes. A crash dump is a copy of part of the game's memory from its last crash.\n" ..
                              "Unlike the other files, names and folders on your PC cannot be taken out of it.")
        end
        if imgui.tree_node("What goes in the file##report") then
            dim_block("What you wrote above.")
            dim_block("The mod's and UEVR's log from this session and the one before (the newest part of each).")
            dim_block("Your Halo VR settings and calibration files, and UEVR's settings for this game.")
            dim_block("The game's own settings file (graphics and controls).")
            dim_block("A short description of this PC: Windows version, processor, memory, graphics card and driver, " ..
                      "the OpenXR runtime and layers, and the program files loaded into the game.")
            dim_block("Taken out of every text file where it can be found: your Windows user folder and user " ..
                      "name, your PC's name, and Steam or Xbox account numbers. A name written some other way " ..
                      "can remain. No save games are included.")
            imgui.tree_pop()
        end
        local st = me.st
        local final = st ~= nil and (st.state == "done" or st.state == "failed")
        local late = me.asked ~= nil and frame >= me.asked + 1800
        local busy = me.asked ~= nil and not final and not late
        if busy and (frame - me.asked) % 20 == 0 then me.st = me.read(); st = me.st end
        local dis = begin_disabled(busy)
        if imgui.button((busy and "Making the report file..." or "Make the report file") .. "##reportmake") and not busy then
            fs.write("halo_vr_report_text.txt", me.text:sub(1, 4000))
            fs.write("halo_vr_report_status.txt", "")
            fire(me.dump and "report:create:dump" or "report:create")
            me.asked, me.st, me.copied, me.shown = frame, nil, nil, nil
        end
        end_disabled(dis)
        if me.asked == nil then return end
        if st ~= nil and st.state == "done" then
            local mb = (tonumber(st.size) or 0) / 1048576
            imgui.text_colored(string.format("Report file made: %s (%.1f MB)", st.file or "", mb), C.good)
            dim_block("It is here: " .. (st.shown or st.path or ""))
            if imgui.button("Copy where it is##reportcopy") then
                if pcall(function() imgui.set_clipboard(st.path or "") end) then me.copied = frame end
            end
            imgui.same_line()
            if imgui.button("Show the folder on the desktop##reportopen") then
                fire("report:open")
                me.shown = frame
            end
            if me.copied ~= nil and frame < me.copied + 900 then
                dim_block("Copied. Paste it into the file box when you attach the file.")
            end
            if me.shown ~= nil and frame < me.shown + 900 then
                dim_block("The folder opens on the desktop. The game keeps your controls.")
            end
            dim_block("Attach that file to your message in the Flat2VR Discord (the button above)." ..
                      (st.dump == "1" and " It includes the crash dump." or ""))
        elseif st ~= nil and st.state == "failed" then
            warn_block("The report file could not be made: " .. (st.why or "unknown reason") .. ".")
        elseif late then
            warn_block("The mod did not answer. The report file needs the mod's plugin from the same release as this menu.")
        else
            dim_block("Collecting the logs and settings...")
        end
    end }; return me end)()

-- THE PAGE LIST IN UEVR'S LEFT COLUMN. The mod's own UEVR build can list this panel's pages there, one row each
-- (uevr.lua.set_panel_pages), with UEVR's own pages folded behind one row under them. The page then draws whichever
-- page that list has selected, and asks UEVR when a search or a link goes to another page. On any other UEVR the
-- calls do not exist, and the page keeps its own list. The functions are filled in below, where the page state is.
UI.host = { on = false, tried = false, sent = nil, go = function() end, sync = function() end }
-- The menu window's title: the mod's name, and its version when the plugin knows which release it is. Only the
-- mod's own UEVR build takes a title from a script; any other keeps its own.
UI.host.title = function()
    local t = "Halo Campaign Evolved VR"
    if (UI.modversion or "") ~= "" then t = t .. " v" .. UI.modversion end
    if UI.host.title_sent ~= t then
        UI.host.title_sent = t
        pcall(function() uevr.lua.set_menu_title(t) end)
    end
end


local PAGES = {
    { id = "graphics", title = "Graphics and performance",
      blurb = "The rendering method and resolution, and what they cost.",
      sections = { { name = "Frame rate and picture", items = { ACT.uevr_method, "lumensoftware", ACT.uevr_res, ACT.uevr_ghost } } },
      advanced = { { "Draw distance", { "cullfix", "culldist" } } } },
    { id = "quick", title = "Quick setup", no_index = true, no_reset = true, issues = true,
      blurb = "The settings most players change first. Each one is also on its own page.",
      sections = { { items = { ACT.uevr_method, ACT.presets_quick, "turnmode", { key = "snapdeg", show = when_turn(1) },
                               { key = "smoothdps", show = when_turn(2) }, "heightmode", "roomscale", "heightcrouch",
                               "aimwidgetscale", { key = "scopehold", show = when_off("scopeframe") },
                               { key = "zoomtaphold", show = when_on("scopeframe") }, "reloadvr", "vehaim", ACT.height,
                               ACT.recenter } } } },
    -- As MCC VR's Controls page: the preset first, then the scheme's movement settings (turning, roomscale, crouch),
    -- then the buttons. The gestures' own settings stay on Weapons, Manual reload and Vehicles, and the preset says so.
    { id = "controls", title = "Controls",
      blurb = "Your control scheme: presets, turning, moving in your room, crouching and buttons.",
      sections = {
          { items = { ACT.presets_full } },
          { name = "Turning", items = { "turnmode", { key = "snapdeg", show = when_turn(1) },
                                        { key = "smoothdps", show = when_turn(2) } } },
          { name = "Walking direction", items = { "movedir" } },
          { name = "Moving in your room", items = { "roomscale",
                                                    { key = "hmdleash", show = function() return num_of("roomscale") == 0 end } } },
          { name = "Crouching", items = { "heightcrouch" } },
          { name = "Action buttons", items = { ACT.binds } },
          { name = "Buttons and gestures", items = { "maprstickup", "dpadhead", "scorehead", "voicehead", "pausechord", "pausehead" } },
          { name = "The game's menus", items = { "menupointer" } },
          { name = "This menu", items = { ACT.uevr_hold, ACT.uevr_l3r3_recenter } } },
      advanced = {
          { "Turning", { "turndz" } },
          { "Roomscale: bringing your view back over Chief", { "roomscalerecenterjump", "roomscalerecenterjumptime",
                              "roomscalerecenterstart", "roomscalerecenterstarttime", "roomscalerecenterwalk",
                              "roomscalerecenterwalkspeed" } },
          { "Crouching", { "heightcrouchfrac", "heightstickcrouch" } },
          { "Buttons and gestures", { "rgripswallow", "gripexclusive", "vrmapping", "mapdpadshift" } },
          { "Roomscale", { "roomscalethrottle", "roomscalegain", "roomscalemin", "roomscaledz", "roomscalethrottleysign" } },
          { "The game camera when roomscale is off", { "hmdleashlat", "hmdleashvert" } },
          { "The d-pad by your head", { "dpadheadcm", "dpadheadhyst", "dpadheaddwell" } },
          { "Sticks", { "mapdpaddz", "maprstickdz", "maprstickdown" } },
          { "Which button each action sends", { "rgripmask", "grenadeaction", "bindcapturems", "meleemask", "holsterswapmask",
                              "holsterthrowmask", "holstergswitchmask", "reloadmask", "reloadgrip" } },
          { "Keyboard keys", { "calibkey", "aimcalibkey", "scopecalibkey", "wpncalibkey" } } } },
    { id = "comfort", title = "Comfort",
      blurb = "Your view, your body and cutscenes.",
      sections = {
          { name = "Your view", items = { ACT.recenter, ACT.uevr_world } },
          { name = "Your body", items = { "tpbody" } },
          { name = "Cutscenes", items = { "cutscenestay", "cutscenesize", "cutsceneup" } } },
      advanced = {
          { "Your body", { "tpbodybehindhead", "tpbodybehindheadcrouch" } },
          { "Walls", { "headblock", "headblockradius" } },
          { "Steady hands", { "handsmooth", "handsmoothhands", "handsmoothposmin", "handsmoothposbeta", "handsmoothrotmin", "handsmoothrotbeta",
                                "handsmoothdcut", "handsmoothmelee" } },
          { "Cutscenes", { "cutscenepitch" } },
          { "Main menu", { "menuscreen" } },
          { "Black screens and fades", { "viewfade" } },
} },
    { id = "height", title = "Height",
      blurb = "Your view height, standing or seated. Crouching is on the Controls page.",
      sections = {
          { name = "Height", items = { ACT.height, "heightmode", { key = "heightcap", show = JUMP.height_standing },
                                       { key = "heighttrim", show = JUMP.height_eyes } } } },
      advanced = { { "Height", { "heightcal", "heightsrc", "heightsample", "heightleash", "heightkey" } } } },
    { id = "weapons", title = "Weapons",
      blurb = "Holding, two-handed steadiness, zooming, melee, holsters and grenades.",
      sections = {
          { name = "Two-handed aiming", items = { "twohand" } },
          -- The per-zoom strengths show while hand smoothing and the two-handed line are both on (no new local:
          -- the chunk is at Lua's 200-local limit).
          { name = "Two-handed steadiness", items = {
                { key = "handsmoothlinestrength", show = function() return when_on("handsmooth")() and when_on("handsmoothline")() end },
                { key = "handsmoothlinezoom1strength", show = function() return when_on("handsmooth")() and when_on("handsmoothline")() end },
                { key = "handsmoothlinezoom2strength", show = function() return when_on("handsmooth")() and when_on("handsmoothline")() end } } },
          { name = "Zoom", items = { "scope", { key = "scopehold", show = when_off("scopeframe") }, "scopeframe",
                                     { key = "zoomtaphold", show = when_on("scopeframe") },
                                     { key = "scopeframesize", show = when_on("scopeframe") },
                                     { key = "scopeframestrength", show = when_on("scopeframe") } } },
          { name = "Melee", items = { "meleeswing", { key = "meleegrip", show = when_on("meleeswing") },
                                      { key = "meleeleft", show = when_on("meleeswing") } } },
          { name = "Holsters and grenades", items = { "holster", "holstergren",
                                                      { key = "holstermarkers", show = when_on("holstergren") } } },
          { name = "Taking out a weapon", items = { ACT.equipanim } } },
      advanced = {
          { "Two-handed aiming", { "twohandgrabms", "twohanddeny", "gripoffsets", "gripfixaim" } },
          { "Two-handed steadiness", { "handsmoothline" } },
          { "Two-handed steadiness: let-go speed", { "handsmoothlinebeta", "handsmoothlinezoom1beta", "handsmoothlinezoom2beta" } },
          { "Grip guide", { "grabguidemode", "grabguide", "grabguider", "grabguideg", "grabguideb", "grabguidelabelcm",
                            "grabguidethick", "grabguidemin" } },
          { "Zoom", { "scopeframemono", "zoomtapms", "scopeframehudwidth", "scopethresh", "xrlayerhidescope" } },
          { "Old lens zoom (only with Aim Frame Zoom off)", { "scopezoom", "scoperes", "scopediv", "scopeshape", "scopebright",
                            "scopecamroll", "scopecamlock", "scopeparent", "scopefpdepth", "xrlayerscopereticle",
                            "xrlayerscopereticlesize", "xrlayerscopereticledepth", "scopedist", "scopesize",
                            "scoperight", "scopeup", "scopeoffsets" } },
          { "Melee", { "meleespeed", "meleedisp", "meleefwd", "meleeext", "meleereach", "meleemaxspeed",
                       "meleemaxreach", "meleetau", "meleecooldown", "meleehold", "meleeaimmode", "meleeaimhold",
                       "meleeaimramp" } },
          { "Holsters and grenades", { "holsterradius", "holstergradius", "holsterrs", "holsterls", "holsterrh",
                                       "holsterlc", "holsterrc", "holstergrenhand", "stabilitygrenminthrow",
                                       "holstermarkerscale", "holsteraimhold", "holsterhaptic" } },
          { "Where your gear sits as you turn", { "holsteryawdead", "holsteryawrate", "holsteryawlookdown",
                                                  "holsteryawcatch", "holsterneckdown", "holsterneckback" } },
          { "Arms and weapon fit", { "armdriver", "armhide", "wpnoffsets" } } } },
    { id = "reload", title = "Manual reload",
      blurb = "Drop the magazine, fetch a fresh one, rack the slide. Calibrate each weapon here.",
      draw = function() draw_reload_panel() end },
    { id = "reticle", title = "Crosshair and HUD",
      blurb = "The crosshair, the game's HUD and menus, the notes in front of you, and this window.",
      sections = {
          { name = "Crosshair", items = { "aimreticule", "aimwidgetscale", "aimwidgetgain", "hudhide" } },
          { name = "The game's HUD and menus", items = { ACT.uevr_hud_dist, ACT.uevr_hud_size } },
          { name = "HUD top and bottom apart", items = { "hudtopheight", "hudbottomheight", ACT.hud_together } },
          { name = "Notes in front of you", items = { { key = "xrtextscale", show = when_on("xrtext") } } },
          { name = "This settings window", items = { ACT.uevr_win_dist, ACT.uevr_win_size, ACT.uevr_win_screen } } },
      advanced = {
          { "Drawn by the headset", { "xrlayer", "xrlayernav" } },
          { "Weapon display", { "hudreservescale" } },
          { "Crosshair placement", { "aimreticuletrace", "aimreticulemaxdist", "aimreticulesurfaceoff", "aimreticuledist" } },
          { "Crosshair size", { "aimreticuleminscale", "aimreticuleminscaledist", "aimreticulemaxscale" } },
          { "Crosshair steadiness", { "aimreticulesmoothms", "aimreticulesmoothctrlms" } },
          { "Crosshair art", { "aimwidget", "aimwidgettint" } },
          { "Stand-in ring (when the game's crosshair art cannot be read)", { "xrlayerringradius", "xrlayerringthick",
                                                                            "xrlayerringdot" } },
          { "Aim ring around the crosshair", { "aimmesh", "aimmeshscale", "aimmeshcr", "aimmeshcg", "aimmeshcb", "aimtexfile" } },
          { "Notes", { "xrtext", "xrtextdist", "xrtextup", "xrtextright", "xrtextwidth", "xrtextfadein", "xrtexthold",
                       "xrtextfadeout", "xrtextbg" } } } },
    { id = "vehicles", title = "Vehicles",
      blurb = "Cameras, aiming and buttons in vehicle seats.",
      sections = {
          { name = "Cameras", items = { "vehtp", "vehcamhidebody" } },
          { name = "Aiming", items = { "vehaim", "vehctrlclick", "vehstick", "vehorbitrate" } } },
      advanced = {
          { "Cameras", { "vehcamreadout" } },
          { "Seat buttons", { "vehseatgrip", "vehpassswap", "vehweaponswitch" } },
          { "View", { "vehorbitreturn", "vehcamrecenter", "vehcamrecenterpos", "vehcamresethold" } },
          { "Vehicle aim ring", { "vehmarker", "vehmarkersize", "vehmarkerradius", "vehmarkerthick", "vehmarkerdot", "vehmarkercr",
                                  "vehmarkercg", "vehmarkercb", "vehmarkeralpha" } },
          { "Crosshair in vehicles", { "aimreticuledistveh", "aimreticulescaleveh" } } } },
    { id = "calib", title = "Calibration",
      blurb = "Fit the weapon to your hand, and set the two-handed grip.",
      draw = function() draw_calib() end },
    -- The Troubleshooting page keeps the id "perftips" (the page a player last had open is saved by id). It ends with
    -- the Discord link (ACT.thanks), so "ask here" is one click away.
    { id = "perftips", title = "Troubleshooting", no_reset = true, issues = true,
      blurb = "Frame rate, injection, motion controls, and what to send with a bug report.",
      sections = { { name = "Quick fix", items = { ACT.uevr_oneeye } },
                   { items = { ACT.perftips } }, { name = "Questions and feedback", items = { ACT.thanks } } } },
    { id = "exp", title = "Experimental", blurb_list_only = true,
      blurb = "Features still being tested, each off until you switch it on.",
      draw = function() draw_experimental() end },
    { id = "support", title = "Support",
      blurb = "Where to send feedback, a report file for a bug report, and the Developer page.",
      sections = { { items = { ACT.thanks, ACT.report, ACT.credits } },
                   { name = "Bug reports", items = { "perflog", "mapbtnlog", ACT.devpage } },
                   { name = "Start again", items = { ACT.reset_all } },
                   { name = "UEVR", items = { ACT.uevr_pages } } },
      advanced = { { "Diagnostics", { "rigfast", "stabilityfixes" } } }, leftovers = true },
    { id = "dev", title = "Developer",
      blurb = "Internal research settings.",
      draw = function() draw_dev() end, no_index = true,
      hidden = function() return not mstate.devpage and count_keys(dev_over) == 0 end },
}

local function page_by_id(id)
    for _, p in ipairs(PAGES) do if p.id == id then return p end end
    return nil
end

-- Every key a page draws (sections and Advanced), for "N changed" and for working out the leftovers.
local function page_keys(p)
    local keys = {}
    for _, s in ipairs(p.sections or {}) do
        for _, it in ipairs(s.items) do
            local k = (type(it) == "string") and it or it.key
            if k ~= nil then keys[#keys + 1] = k end
        end
    end
    for _, g in ipairs(p.advanced or {}) do for _, k in ipairs(g[2]) do keys[#keys + 1] = k end end
    return keys
end

-- Catalog keys no page places, no feature tier owns and the Manual reload page does not draw.
local leftovers_cache, leftovers_for = nil, nil
local function leftover_keys()
    if user_catalog == nil then return {} end
    local stamp = tostring(user_catalog) .. tostring(features)
    if leftovers_for == stamp then return leftovers_cache end
    local placed = {}
    for _, p in ipairs(PAGES) do for _, k in ipairs(page_keys(p)) do placed[k] = true end end
    for _, r in ipairs(BIND_ROWS) do placed[r.key] = true end
    local list = {}
    for _, section in ipairs(user_catalog) do
        for _, e in ipairs(section.keys) do
            local k = e.key
            if not placed[k] and not MENU_HIDDEN[k] and not PLAYER_HIDDEN[k] and not owned_by_tier_section(k)
               and not reload_panel_owns(k) and not (HINTS[k] ~= nil and (HINTS[k].hide or HINTS[k].t == "hide")) then
                placed[k] = true
                list[#list + 1] = k
            end
        end
    end
    leftovers_cache, leftovers_for = list, stamp
    return list
end

local function page_advanced(p)
    local groups = {}
    for _, g in ipairs(p.advanced or {}) do groups[#groups + 1] = g end
    if p.leftovers then
        local rest = leftover_keys()
        if #rest > 0 then groups[#groups + 1] = { "Everything else", rest } end
    end
    return groups
end

local function page_changed(p)
    if p.id == "reload" then
        local keys = {}
        for k, _ in pairs(user_over) do if reload_panel_owns(k) then keys[#keys + 1] = k end end
        for k, _ in pairs(pending_user) do if reload_panel_owns(k) and user_over[k] == nil then keys[#keys + 1] = k end end
        return count_changed(keys, "user")
    end
    if p.id == "quick" or p.draw ~= nil then return 0 end
    local keys = {}
    for _, k in ipairs(page_keys(p)) do if not UI.lens.hides(k) then keys[#keys + 1] = k end end
    if p.leftovers then for _, k in ipairs(leftover_keys()) do keys[#keys + 1] = k end end
    return count_changed(keys, "user")
end

-- A custom row (a button, the preset picker): drawn, and found by a search's "Go to" like any setting.
local function draw_item(it)
    local spec = (type(it) == "string") and { key = it } or it
    local why, need = nil, nil
    if spec.show ~= nil and not spec.show() then
        if JUMP.keeps(spec.show) then
            -- A mode's own setting: kept on the page, greyed, naming the mode it belongs to. See when_turn.
            need = JUMP.need_text(spec.show)
        else
            -- Hidden in the current mode, but a search went to it: show it while you stay on the page, and say why it
            -- is usually hidden (the search list shows it either way, so going to it must too).
            local id = spec.key or spec.id
            if not (JUMP.wants(id) or (JUMP.land ~= nil and JUMP.land.id == id)) then return end
            why = JUMP.why_text(spec.show)
        end
    end
    -- A dependency notice goes ABOVE the control, as draw_entry's own "Needs X on" does, so it is read before
    -- the slider is dragged. A search's note stays below the row, where it already was.
    if spec.key ~= nil then
        local e = find_entry(spec.key)
        if e ~= nil then
            if need ~= nil then warn_block(need) end
            local dis = begin_disabled(need ~= nil)
            draw_entry(e, "user")                    -- draw_entry answers a jump itself
            end_disabled(dis)
        end
        if why ~= nil then dim_block(why) end
        return
    end
    if need ~= nil then warn_block(need) end
    local dis = begin_disabled(need ~= nil)
    JUMP.before(spec.id)
    local p0 = imgui.get_cursor_screen_pos()
    imgui.push_id(spec.id)
    if spec.draw ~= nil then spec.draw() end
    imgui.pop_id()
    JUMP.after(spec.id, p0)
    end_disabled(dis)
end

local function section_title(name)
    imgui.spacing()
    UI.line(name, C.accent_text)
    local p = imgui.get_cursor_screen_pos()
    stroke(p.x, p.y - 2 * UI.s, p.x + avail_w(), p.y - 2 * UI.s, C.hairline, 1)
end

local function draw_advanced(p)
    local groups = page_advanced(p)
    if #groups == 0 then return end
    imgui.spacing()
    for _, g in ipairs(groups) do JUMP.open_if(g[2]) end
    if imgui.tree_node("Advanced settings##adv_" .. p.id) then
        dim_block("Fine tuning, rarely needed. The defaults are what the mod is tested with; hover a setting for what it does.")
        for _, g in ipairs(groups) do
            local any = false
            for _, k in ipairs(g[2]) do any = any or not UI.lens.hides(k) end
            if any then
                section_title(g[1])
                for _, k in ipairs(g[2]) do
                    local e = find_entry(k)
                    if e ~= nil then draw_entry(e, "user", { no_help = true }) end
                end
            end
        end
        imgui.tree_pop()
    end
end

-- Back to the defaults for one page: every setting it shows, Advanced included, loses your line. Two steps, so a
-- stray click costs nothing; calibration is never touched (it is not a page's setting).
local reset_ask = nil   -- page id whose reset is waiting for its second click
local function draw_page_reset(p)
    if p.no_reset or p.sections == nil then return end
    local keys = page_keys(p)
    if p.id == "controls" then for _, r in ipairs(BIND_ROWS) do keys[#keys + 1] = r.key end end
    if p.leftovers then for _, k in ipairs(leftover_keys()) do keys[#keys + 1] = k end end
    local mine = {}
    for _, k in ipairs(keys) do
        local pend = pending_user[k]
        if not UI.lens.hides(k) and ((pend ~= nil and pend ~= false) or (pend == nil and user_over[k] ~= nil)) then
            mine[#mine + 1] = k
        end
    end
    imgui.spacing()
    if #mine == 0 then
        if reset_ask == p.id then reset_ask = nil end
        imgui.text_colored("Everything on this page is at its default.", C.dim)
        return
    end
    if reset_ask ~= p.id then
        push_col(COL.Button, C.clear)
        push_col(COL.Text, C.dim)
        if imgui.button("Reset this page to defaults...##reset_" .. p.id) then reset_ask = p.id end
        pop_col(2)
    else
        push_col(COL.Button, C.armed)
        if imgui.button("Yes: reset " .. #mine .. (#mine == 1 and " setting##resetyes_" or " settings##resetyes_") .. p.id) then
            for _, k in ipairs(mine) do pending_user[k] = false end
            write_commands()
            reset_ask = nil
        end
        pop_col(1)
        imgui.same_line()
        if imgui.button("Cancel##resetno_" .. p.id) then reset_ask = nil end
    end
end

local function draw_page_content(p)
    if p.issues then issues.draw() end
    heading(p.title)
    if p.blurb and not p.blurb_list_only then dim_block(p.blurb) end
    if p.draw ~= nil then p.draw() end
    for _, s in ipairs(p.sections or {}) do
        -- A section whose every row is hidden right now has no title either.
        local any = false
        for _, it in ipairs(s.items) do
            local id = (type(it) == "table") and (it.key or it.id) or it
            any = any or (not UI.lens.hides(id) and (type(it) ~= "table" or it.show == nil or it.show() or
                          JUMP.keeps(it.show) or JUMP.wants(id) or (JUMP.land ~= nil and JUMP.land.id == id)))
        end
        if any and s.name then section_title(s.name) end
        for _, it in ipairs(s.items) do draw_item(it) end
    end
    draw_advanced(p)
    draw_page_reset(p)
    -- After a search's "Go to": a screen of room under the page, so a row near its end can still sit at the top.
    if JUMP.land ~= nil and JUMP.land.page == p.id then
        local c = imgui.get_cursor_screen_pos()
        imgui.item_size({ c.x, c.y }, { c.x + 1, c.y + imgui.get_window_size().y }, nil)
    end
end

-- ---------------------------------------------------------------- SEARCH
-- As MCC VR does it (the way Unreal's Open Asset dialog searches): the box is always at the top; every word must be
-- found, in any order, as part of a setting's name, its section, its page or its help; "quotes" keep words together,
-- -word (or !word) leaves one out, OR (or |) finds either side, +word is a whole name, word... starts one and ...word
-- ends one. AND is ignored. Results replace the page until the box is emptied or a page is chosen, in page order under
-- a "Page > Section" line, each the live setting itself -- change it right there -- with a "Go to" that opens its page,
-- scrolls to it and washes it in the accent. The first 40 show. The Developer page and Quick setup's duplicates are
-- not searched. (Typing needs a keyboard: the menu shows on the desktop window too, and types from there.)
local search = { query = "", index = nil, stamp = nil, matched = nil, matched_q = nil }
local nav_cur, nav_home = "quick", true   -- the page shown, and (narrow layout) whether the page list shows instead

local draw_search_results = (function()
local function parse_query(q)
    local groups, cur = {}, {}
    local function close_group() if #cur > 0 then groups[#groups + 1] = cur end; cur = {} end
    local function add(text, quoted, exclude)
        if text == nil or text == "" then return end
        local up = text:upper()
        if not quoted and (up == "AND" or text == "&&") then return end
        if not quoted and (up == "OR" or text == "|") then close_group(); return end
        local t = { exclude = exclude or false, compare = "partial" }
        if not quoted then
            local c = text:sub(1, 1)
            if (c == "-" or c == "!") and #text > 1 then t.exclude = true; text = text:sub(2) end
            if text:sub(1, 1) == "+" and #text > 1 then
                t.compare = "exact"; text = text:sub(2)
            elseif #text > 6 and text:sub(-3) == "..." then
                t.compare = "starts"; text = text:sub(1, -4)
            elseif #text > 6 and text:sub(1, 3) == "..." then
                t.compare = "ends"; text = text:sub(4)
            end
        end
        t.text = text:lower()
        if t.text ~= "" then cur[#cur + 1] = t end
    end
    local i, n = 1, #q
    while i <= n do
        local c = q:sub(i, i)
        if c == " " then
            i = i + 1
        elseif c == '"' or ((c == "-" or c == "!") and q:sub(i + 1, i + 1) == '"') then
            local excl = (c ~= '"')
            local open = excl and i + 1 or i
            local j = q:find('"', open + 1, true) or (n + 1)
            add(q:sub(open + 1, j - 1), true, excl)
            i = j + 1
        else
            local j = i
            while j <= n and q:sub(j, j) ~= " " do j = j + 1 end
            add(q:sub(i, j - 1), false, false)
            i = j
        end
    end
    close_group()
    return groups
end

-- One letter off: added, missing, changed, or two neighbours swapped (only for the close-match pass).
local function one_off(a, b)
    local la, lb = #a, #b
    if math.abs(la - lb) > 1 or a == b then return a == b end
    if la == lb then
        local diff = {}
        for i = 1, la do if a:sub(i, i) ~= b:sub(i, i) then diff[#diff + 1] = i; if #diff > 2 then return false end end end
        if #diff == 1 then return true end
        return #diff == 2 and diff[2] == diff[1] + 1 and a:sub(diff[1], diff[1]) == b:sub(diff[2], diff[2])
               and a:sub(diff[2], diff[2]) == b:sub(diff[1], diff[1])
    end
    if la > lb then a, b, la, lb = b, a, lb, la end
    local i = 1
    while i <= la and a:sub(i, i) == b:sub(i, i) do i = i + 1 end
    return a:sub(i) == b:sub(i + 1)
end
local function near_hit(text, field)
    for w in field:gmatch("[%w%-']+") do
        if #w >= #text - 1 and (one_off(text, w) or (#w > #text and one_off(text, w:sub(1, #text)))) then return true end
    end
    return false
end

local function term_hits(t, fields)
    for _, f in ipairs(fields) do
        if f ~= "" then
            if t.compare == "partial" then
                if f:find(t.text, 1, true) then return true end
                if t.near and near_hit(t.text, f) then return true end
            elseif t.compare == "exact" then
                if f == t.text then return true end
            elseif t.compare == "starts" then
                if f:sub(1, #t.text) == t.text then return true end
            elseif #f >= #t.text and f:sub(-#t.text) == t.text then
                return true
            end
        end
    end
    return false
end

local function query_matches(groups, fields)
    for _, g in ipairs(groups) do
        if #g > 0 then
            local ok = true
            for _, t in ipairs(g) do
                if term_hits(t, fields) == t.exclude then ok = false; break end
            end
            if ok then return true end
        end
    end
    return false
end

local function first_sentence(s)
    if s == nil or s == "" then return "" end
    s = s:gsub("\n", " ")
    local cut = s:find("%. ")
    if cut ~= nil then s = s:sub(1, cut) end
    return s
end

-- The calibration buttons, for search only (each "Go to" opens the page that has the button).
local CALIB_ACTIONS = {
    { "calib", "Weapon in your hand", "Calibrate weapon pose", "How the weapon sits in your hand, for every weapon.",
      "gun position sits wrong hold angle fit offset" },
    { "calib", "Weapon in your hand", "Calibrate weapon pose: this weapon only", "When one gun sits wrong and the rest are fine." },
    { "calib", "Weapon in your hand", "Capture this weapon's barrel line", "For a weapon that shoots off its barrel (or Page Down in game)." },
    { "calib", "Older zoom lens", "Place the zoom lens: this weapon only", "Place the zoom lens for the weapon in your hand only." },
    { "calib", "Older zoom lens", "Place the zoom lens: every weapon", "Place the zoom lens for every weapon." },
    { "calib", "Two-handed grip", "Calibrate support grip zone", "Where your other hand grabs the weapon to hold it two-handed." },
    { "calib", "Two-handed grip", "Calibrate support hand", "Where your other hand sits inside its controller." },
    { "calib", "Start over", "Use shipped calibration for everything", "Remove your calibration and go back to the mod's own fit.",
      "undo reset restore default defaults gun position" },
    { "reload", "Calibration", "Calibrate belt magazine spot", "Where your spare magazines hang on your belt." },
    { "reload", "Calibration", "Calibrate magazine hold", "How your hand holds this weapon's magazine." },
    { "reload", "Calibration", "Calibrate receiver zone", "How near a magazine must come to the gun to go in." },
    { "reload", "Calibration", "Calibrate charge handle grab zone", "Where your hand grabs the slide, pump or handle." },
    { "reload", "Calibration", "Calibrate charge handle grip and animation", "How your hand works the slide, pump or handle." },
    { "reload", "Calibration", "Calibrate magazine animations", "Eject, unlock, pull-out, push-in and insert animations." },
    { "reload", "Calibration", "Choose reload sounds", "The unlock, grab and insert sounds of the weapon in your hand." },
    { "reload", "Calibration", "Create reload entry for held weapon", "Give a weapon with no manual reload one of its own." },
}

local function index_stamp()
    return tostring(user_catalog) .. tostring(features) .. tostring(UI.lens.used()) ..
           tostring(user_over.bindscope) .. tostring(pending_user.bindscope)
end

-- Everyday words a player searches with that a setting's own text does not use ("bigger crosshair", "fps").
-- Found like its name, never shown. (MCC VR has no such list; a player typing what they want is the point.)
local KEYWORDS = {
    ["act:credits"] = "credits thanks contributors contributor authors author people who made made by",
    ["act:report"] = "bug report a bug problem issue broken crash crashed crashes log logs log file send logs attach zip " ..
                     "diagnose dump developer contact email not working help support file",
    ["act:thanks"] = "discord flat2vr feedback bug report bugs report a bug help contact developer logs log file where",
    turnmode = "rotate rotation spin comfort motion sickness nausea dizzy queasy smooth turning snap turn speed right stick " ..
               "speed turning speed turn sensitivity", snapdeg = "rotate rotation smaller steps snap turn speed angle",
    smoothdps = "rotate rotation faster slower smooth turning speed right stick speed turn sensitivity snap turn speed",
    ["act:perftips"] = "fps frame rate framerate performance slow lag laggy stutter smooth virtual desktop vd vdxr " ..
                       "godlike ultra quality dlss upscaling upscaler lumen megalights resolution afw alternate frame warping mono rendering method ssw " ..
                       "synchronous spacewarp space warp reprojection motion smoothing steamvr judder jitter " ..
                       "virtual desktop fix troubleshooting troubleshoot help problem fix hang hangs freeze " ..
                       "frozen inject injection one eye black eye controllers not working hands frozen log logs " ..
                       "bug report resolution scale steam link alvr no headset nothing in headset blank black screen " ..
                       "openxr runtime default runtime meta oculus horizon link quest link air link microsoft store " ..
                       "game pass xbox app dlss frame gen frame generation lumen nanite graphics card gpu foveated flicker " ..
                       "flickering shimmer shimmering low res lower res administrator admin 6dof arms not moving " ..
                       "arm fixed which uevr",
    roomscale = "walk walking physical room movement play space furniture bump bumping",
    movedir = "walk walking move movement direction head hand controller forward strafe locomotion head-relative hand-relative off hand",
    headblock = "clip clipping lean wall",
    hmdleash = "leash recenter", handsmooth = "jitter jittery shake shaking shaky wobble wobbly stabilise stabilize smoothing aim sensitivity " ..
                                         "sensitive overshoot unstable hover hovers hovering steadier precise",
    handsmoothposmin = "shake shaky jitter wobble sensitivity sensitive overshoot unstable hovers",
    handsmoothrotmin = "shake shaky jitter wobble aim sensitivity sensitive overshoot unstable hovers",
    handsmoothlinestrength = "aim sensitivity sensitive overshoot unstable hovers shaky wobble two hands",
    cutscenesize = "movie video cinema far away distance close big huge", cutsceneup = "movie video",
    menupointer = "point click laser pointer mouse cursor main menu pause menu select trigger hand",
    viewfade = "black screen fade to black loading screen death respawn rectangle dark whole view surround",
    hudtopheight = "visor helmet hud height top bottom apart split spread grenades ammo shield tracker radar objective raise higher",
    hudbottomheight = "visor helmet hud height top bottom apart split spread grenades ammo shield tracker radar weapon lower",
    ["act:hudtogether"] = "visor helmet hud height top bottom apart split spread grenades ammo shield tracker radar reset join",
    menuscreen = "main menu title screen follow head locked fixed still virtual screen",
    tpbody = "torso chest legs feet full body third person avatar look down see myself",
    tpbodybehindhead = "torso body legs position offset forward back",
    tpbodybehindheadcrouch = "torso body legs crouch position offset forward back",
    cutscenestay = "movie video cinema locked to headset follows my head decouple fixed still stay in place look around stuck to face",
    heightcal = "tall short floor",
    heightmode = "sit sitting chair couch sofa standing stand wheelchair", heighttrim = "taller shorter offset raise lower too low too high view height",
    heightcap = "taller shorter too short too low raise lower view height eye level real height limit tall",
    heightcrouch = "duck ducking", aimwidgetscale = "bigger smaller larger reticle reticule dot",
    aimwidgetgain = "bright dim dark visible see glow reticle", aimreticule = "crosshair reticle dot",
    xrlayer = "crisp sharp blurry dim crosshair reticle", hudhide = "hud screen reticle",
    xrlayernav = "objective marker navpoint waypoints", xrtext = "notification notifications message popup popups notice notices",
    twohand = "both hands two hands stock support", scope = "sniper aim", scopehold = "toggle sniper",
    zoomtaphold = "toggle tap hold sniper second zoom level", handsmoothline = "shake shaky jitter wobble two hands zoom sniper",
    scopeframe = "scope sniper aim left trigger", meleeswing = "punch hit bash", holster = "shoulder swap stow switch weapon",
    holstergren = "throw chest", reloadvr = "magazine mag ammo", vehtp = "warthog ghost banshee scorpion tank",
    vehaim = "steer drive turret warthog thumbstick stick", vehorbitrate = "faster slower camera",
    vehseatgrip = "switch seat change seat", vehcamhidebody = "chief body master",
    cullfix = "pop popping pop-in popin disappear vanish lod fps performance cull",
    lumensoftware = "lumen ray tracing raytracing rtx lighting light gi global illumination fps performance frame rate faster",
    culldist = "view distance fps performance lod", perflog = "stutter lag fps choppy slow framerate frame rate performance hitch logs log file where",
    mapbtnlog = "controller buttons report logs log file where",
    dpadhead = "dpad d-pad grenade switch", scorehead = "score board tab view back", voicehead = "mic microphone push to talk chat", pausehead = "start menu", pausechord = "start menu y b chord", maprstickup = "run sprint invert inverted pitch look up down aim up",
    maprstickdown = "crouch invert inverted pitch look up down aim down",
    gripexclusive = "grenade", hmdleashlat = "leash", armdriver = "ik elbows",
    ["act:equipanim"] = "equip draw ready take out pull out put away switch weapon animation",
    ["act:presets"] = "layout scheme profile default defaults restore reset factory couch sofa load share friend",
    ["act:binds"] = "undo rebind unbind restore button buttons", ["act:devpage"] = "debug developer dev tools",
    roomscalerecenterjump = "drift slide recenter recentre", roomscalerecenterstart = "drift slide recenter recentre",
    roomscalerecenterwalk = "drift slide recenter recentre", hudreservescale = "bullets spare reserve ammo count counter tiny small",
    reloadpresspartial = "chambered chamber round fire shoot reloading while", reloadholdfire = "chambered fire shoot trigger reloading while",
    reloadringscale = "smaller bigger", reloadhintstyle = "ghost outline glow", reloadhaptic = "vibration vibrate rumble haptics", handsmoothlinezoom2strength = "sniper wobble steady",
    aimmesh = "colour color circle", aimmeshcr = "colour color", aimmeshcg = "colour color", aimmeshcb = "colour color",
    vehmarkercr = "colour color", vehmarkercg = "colour color", vehmarkercb = "colour color",
    grabguider = "colour color", grabguideg = "colour color", grabguideb = "colour color",
    scopeframesize = "bigger scope sniper fov field view", scopeframestrength = "magnification scope sniper",
    meleegrip = "fist", meleeleft = "left hand punch", reloadvr = "magazine mag ammo manual",
    ["act:recenter"] = "recentre re-center center centre face forward straight crooked sideways turned reset view uevr",
    ["uevr:VR_RenderingMethod"] = "fps frame rate framerate performance slow lag stutter afw alternate frame warping mono " ..
                                  "native stereo synchronized sequential afr uevr flicker flickering shimmer double doubled reticle " ..
                                  "dlss graphics card gpu",
    ["uevr:OpenXR_ResolutionScale"] = "fps frame rate framerate performance blurry sharp sharper pixels supersampling render uevr " ..
                                      "low res lower res sharpness image quality clarity",
    ["uevr:VR_GhostingFix"] = "ghost ghosting smear smearing trails squares blocky artifacts afw uevr",
    ["uevr:VR_NativeStereoFix"] = "one eye black eye blank eye single eye native stereo fix uevr",
    ["uevr:VR_WorldScale"] = "world scale size giant tiny small big tall short too big too small uevr",
    ["uevr:UI_Distance"] = "hud menu pause menu too close far near distance ui uevr",
    ["uevr:UI_Size"] = "hud menu pause menu too big too small bigger smaller ui uevr",
    ["uevr:UI_Framework_Distance"] = "settings window menu too close far near uevr overlay",
    ["uevr:FrameworkConfig_L3R3RecenterView"] = "recenter recentre reset view facing forward thumbsticks l3 r3 menu open",
    ["uevr:UI_Framework_Size"] = "settings window menu too small bigger smaller text uevr overlay",
    ["uevr:FrameworkConfig_MenuScreenScale"] = "settings window menu too small tiny hard to read bigger text font monitor " ..
                                               "flat screen desktop 4k 1440p dpi scale uevr",
    ["uevr:FrameworkConfig_L3R3LongPress"] = "open menu by accident accidentally thumbsticks sticks l3 r3 long press hold toggle",
    ["uevr:FrameworkConfig_ShowUEVRSettings"] = "uevr advanced power user own menu pages cvars console compatibility",
    ["act:resetall"] = "reset everything all defaults factory restore start over start again undo",
}

local function build_index()
    local idx, seen = {}, {}
    local function add(e)
        if e.id ~= nil then
            if seen[e.id] then return end
            seen[e.id] = true
        end
        -- What is found: the name, the section, the page, the help, the key, the choices a dropdown offers
        -- ("Smooth turn"), and the everyday words above.
        local choices = ""
        local h = e.key ~= nil and (HINTS[e.key] or (e.entry and infer_hint(e.entry))) or nil
        if h ~= nil then choices = table.concat(h.names or h.items or {}, " ") end
        e.fields = { (e.label or ""):lower(), (e.section or ""):lower(), (e.page and e.page.title or ""):lower(),
                     (e.notes or ""):lower(), (e.key or ""):lower(), choices:lower(),
                     (KEYWORDS[e.key or ""] or KEYWORDS[e.id or ""] or e.tags or "") }
        idx[#idx + 1] = e
    end
    local function add_key(p, section, k, help)
        if MENU_HIDDEN[k] or UI.lens.hides(k) then return end
        local en = find_entry(k)
        if en == nil then return end
        add({ page = p, section = section, id = k, key = k, entry = en, label = label_for(en),
              notes = HELP[k] or help or first_sentence(en.desc) })
    end
    for _, p in ipairs(PAGES) do
        if not p.no_index then
            for _, s in ipairs(p.sections or {}) do
                for _, it in ipairs(s.items) do
                    local spec = (type(it) == "string") and { key = it } or it
                    if spec.key ~= nil then
                        add_key(p, s.name or p.title, spec.key)
                    elseif spec.label ~= nil then
                        add({ page = p, section = s.name or p.title, id = spec.id, label = spec.label,
                              notes = spec.notes, draw = spec.draw, live = (spec.live ~= false) })
                    end
                end
            end
            for _, g in ipairs(page_advanced(p)) do
                for _, k in ipairs(g[2]) do add_key(p, "Advanced: " .. g[1], k) end
            end
            if p.id == "controls" then
                for _, r in ipairs(UI.lens.bind_rows(BIND_ROWS, bind_value)) do
                    add({ page = p, section = "Action buttons", id = "bind:" .. r.key, key = r.key, label = r.name,
                          notes = r.note, bind = r })
                end
            elseif p.id == "reload" then
                local fr, fs2 = feature_by_key["reloadvr"], feature_by_key["slidevr"]
                for _, f in ipairs({ fr, fs2 }) do
                    if f ~= nil then
                        add({ page = p, section = "Manual reload", id = "feat:" .. f.key, label = f.name, notes = f.desc,
                              feature = f })
                    end
                end
                for _, k in ipairs(RELOAD_BASICS) do add_key(p, "Manual reload", k) end
                for _, k in ipairs(RELOAD_MARKERS) do add_key(p, "Calibration", k) end
                for _, g in ipairs(RELOAD_ADVANCED) do
                    for _, k in ipairs(g[2]) do add_key(p, "Advanced: " .. g[1], k) end
                end
            elseif p.id == "exp" and features ~= nil then
                for _, f in ipairs(features) do
                    local in_tier = false
                    for _, t in ipairs(TIER_ORDER) do if f.tier == t then in_tier = true end end
                    if in_tier and not MENU_HIDDEN[f.key] then
                        add({ page = p, section = (f.group ~= nil and f.group ~= "") and f.group or TIER_WORD[f.tier],
                              id = "feat:" .. f.key, label = f.name, notes = f.desc, feature = f })
                    end
                end
            end
            for _, a in ipairs(CALIB_ACTIONS) do
                if a[1] == p.id and (a[2] ~= "Older zoom lens" or UI.lens.used()) then
                    add({ page = p, section = a[2], id = "calibact:" .. a[3], label = a[3], notes = a[4], live = false,
                          tags = a[5] })
                end
            end
        end
    end
    return idx
end

local function go_to(e)
    search.query = ""
    nav_cur = e.page.id
    nav_home = false
    mstate.page = nav_cur
    save_state()
    UI.host.go(nav_cur)
    -- This window is the one the page draws in: start it at the top, so a jump that never lands still opens the
    -- page at its top rather than where the search list had been scrolled.
    pcall(function() imgui.set_scroll_y(0) end)
    local id = e.id                                       -- a setting, a custom row, or "feat:<key>" for a switch
    if e.bind ~= nil then id = "act:binds" end            -- an action button: the Action buttons row
    if tostring(e.id):find("^calibact:") then             -- a calibration button: its section
        id = (e.page.id == "reload") and "reload:calibration" or ("head:" .. e.section)
    end
    jump = { id = id, page = e.page.id, wait = 0, armed = false }
    JUMP.land = nil
end

local function draw_search_results()
    heading("Search")
    if user_catalog == nil then
        dim_block("The settings are still loading.")
        return
    end
    local stamp = index_stamp()
    if search.index == nil or search.stamp ~= stamp then
        search.index, search.stamp, search.matched_q = build_index(), stamp, nil
    end
    if search.matched_q ~= search.query then
        local groups = parse_query(search.query)
        local list = {}
        for _, e in ipairs(search.index) do
            if query_matches(groups, e.fields) then list[#list + 1] = e end
        end
        -- NOTHING FOUND: a slip of the finger ("crosshiar", "reloda") should not end the search. Each plain word of
        -- four letters or more may then match a word of the text that is one letter off (one added, missing, changed
        -- or two swapped). Only when the exact search finds nothing, so a correct word is never crowded out.
        search.close = false
        if #list == 0 then
            for _, g in ipairs(groups) do
                for _, t in ipairs(g) do
                    if t.compare == "partial" and not t.exclude and #t.text >= 4 then t.near = true end
                end
            end
            for _, e in ipairs(search.index) do
                if query_matches(groups, e.fields) then list[#list + 1] = e end
            end
            search.close = (#list > 0)
        end
        -- Page order, as MCC VR lists them -- but the settings a page shows up front come before any page's
        -- Advanced ones, so "crosshair" opens on the crosshair rather than on the zoom lens's internals.
        -- ...and within each, a setting whose NAME holds every word comes before one found by its help or section.
        local function named(e)
            for _, g in ipairs(groups) do
                local all = (#g > 0)
                for _, t in ipairs(g) do
                    if not t.exclude and not term_hits(t, { e.fields[1], e.fields[7] }) then all = false end
                end
                if all then return true end
            end
            return false
        end
        local tiers = { {}, {}, {}, {} }
        for _, e in ipairs(list) do
            local adv = (e.section or ""):find("^Advanced") ~= nil
            local t = (adv and 3 or 1) + (named(e) and 0 or 1)
            tiers[t][#tiers[t] + 1] = e
        end
        local ordered = {}
        for _, t in ipairs(tiers) do for _, e in ipairs(t) do ordered[#ordered + 1] = e end end
        search.matched, search.matched_q = ordered, search.query
    end
    local matched = search.matched
    if #matched == 0 then
        dim_block("No setting matches.")
    elseif search.close then
        dim_block("Nothing matches exactly. Close matches:")
    else
        dim_block(#matched == 1 and "1 setting matches. Change it here, or Go to its page."
                  or (#matched .. " settings match. Change them here, or Go to one's page."))
    end
    local last = nil
    for i, e in ipairs(matched) do
        if i > 40 then break end
        local grp = (e.section == e.page.title) and e.page.title or (e.page.title .. "  " .. RAQUO .. "  " .. e.section)
        if grp ~= last then
            imgui.spacing()
            UI.line(grp, C.accent_text)
            last = grp
        end
        imgui.push_id("hit" .. i)
        push_col(COL.Button, C.wash)
        if imgui.button("Go to") then go_to(e) end
        pop_col(1)
        if imgui.is_item_hovered() then imgui.set_tooltip("Go to " .. grp) end
        imgui.same_line()
        if e.entry ~= nil then
            draw_entry(e.entry, "user")
            if HELP[e.key] == nil and e.notes ~= nil and e.notes ~= "" then dim_block(e.notes) end
        elseif e.feature ~= nil then
            draw_feature(e.feature, "master")
            dim_block(e.notes)
        elseif e.bind ~= nil then
            print_text_block(e.label .. ":  " .. mask_label(bind_value(e.bind), e.bind.dest and e.bind or nil))
            dim_block(e.notes)
        elseif e.draw ~= nil and e.live then
            imgui.new_line()
            e.draw()
        else
            print_text_block(e.label)
            if e.notes ~= nil and e.notes ~= "" then dim_block(e.notes) end
        end
        imgui.pop_id()
    end
    if #matched > 40 then
        dim_block((#matched - 40) .. " more match. Add a word to narrow the search.")
    end
    imgui.spacing()
    dim_block('Words can come in any order. "Quotes" keep words together, -word leaves one out, and OR finds either.')
end
-- The offline test (Scripts\Test-SettingsMenu.lua) sets this table to try "Go to" on every result. UEVR never does.
if HALO_VR_MENU_TEST ~= nil then
    HALO_VR_MENU_TEST.index = build_index
    HALO_VR_MENU_TEST.go_to = go_to
    HALO_VR_MENU_TEST.jump = function() return jump, JUMP.land end
end
return draw_search_results
end)()

-- ---------------------------------------------------------------- the page
-- THE HALO VR PAGE: a header (title, the mod's state, the search box) over a body that scrolls on its own. In UEVR's
-- usual menu size the body is a list of pages, then a page with a way back; dragged wider (or on the desktop window),
-- the list stands as a column beside the page. UEVR gives a script a page of its own in the menu's left column
-- (uevr.lua.add_script_panel); without that, the same page draws in Script UI at a fixed height.
nav_cur = page_by_id(mstate.page or "") and mstate.page or "quick"
local header_h = nil   -- measured each frame; the header is sized from the last measurement
local nav_last_page = nil

local function visible_pages()
    local list = {}
    for _, p in ipairs(PAGES) do
        if p.hidden == nil or not p.hidden() then list[#list + 1] = p end
    end
    return list
end

local function any_calib_armed()
    return calib_mode ~= 0 or scope_arm ~= 0 or scope_base_arm ~= 0 or grip_arm ~= 0 or reload_cal ~= 0
end

-- The note at a page row's right: what is waiting on you there, else how many settings you changed.
local function page_note(p)
    if p.id == "calib" and any_calib_armed() then return "armed", C.warn end
    if p.id == "controls" and bind_capture ~= 0 then return "armed", C.warn end
    if p.id == "dev" then
        local n = count_keys(dev_over)
        if n > 0 then return n .. " on", C.warn end
        return nil
    end
    local n = page_changed(p)
    if n > 0 then return n .. " changed", C.accent_text end
    return nil
end

local function fit_text(s, w)
    if s == nil then return "" end
    local tw = imgui.calc_text_size(s).x
    if tw <= w then return s end
    local keep = math.max(4, math.floor(#s * w / tw) - 3)
    return s:sub(1, keep):gsub("%s+%S*$", "") .. "..."
end

-- A row of the page list in the narrow layout: the page's name over its one-line summary.
local function home_row(p, w)
    local h = math.floor(UI.base * 3.3 + 0.5)
    local p0 = imgui.get_cursor_screen_pos()
    push_col(COL.Button, C.clear)
    push_col(COL.ButtonHovered, C.frame_hover)
    push_col(COL.ButtonActive, C.frame_held)
    local clicked = imgui.button("##home_" .. p.id, { w, h })
    local hovered = imgui.is_item_hovered()
    pop_col(3)
    if hovered then stroke(p0.x + 2 * UI.s, p0.y, p0.x + 2 * UI.s, p0.y + h, C.hairline_bright, 4 * UI.s) end
    local after = imgui.get_cursor_screen_pos()
    local note, ncol = page_note(p)
    local note_w = note and (imgui.calc_text_size(note).x + UI.pad_x * 2) or 0
    imgui.set_cursor_screen_pos({ p0.x + UI.pad_x * 2, p0.y + UI.pad_y })
    imgui.text(p.title)
    imgui.set_cursor_screen_pos({ p0.x + UI.pad_x * 2, p0.y + UI.pad_y + UI.base * 1.35 })
    imgui.text_colored(fit_text(p.blurb or "", w - UI.pad_x * 4 - note_w), C.dim)
    if note ~= nil then
        imgui.set_cursor_screen_pos({ p0.x + w - note_w, p0.y + UI.pad_y })
        imgui.text_colored(note, ncol)
    end
    imgui.set_cursor_screen_pos({ after.x, after.y })
    return clicked
end

local function open_page(id)
    if id ~= nav_cur then
        nav_cur = id
        mstate.page = id
        save_state()
    end
    nav_home = false
    search.query = ""
    UI.host.go(id)
end

-- See UI.host, above. go: ask UEVR's list to select a page of ours. sync: hand UEVR the list when it changes, and
-- follow the page the player picked in it.
UI.host.go = function(id)
    if not UI.host.on then return end
    for i, p in ipairs(visible_pages()) do
        if p.id == id then pcall(function() uevr.lua.set_panel_page("Halo VR", i) end) end
    end
end
UI.host.sync = function(pages)
    if UI.host.tried and not UI.host.on then return end
    local titles = {}
    for i, p in ipairs(pages) do titles[i] = p.title end
    local stamp = table.concat(titles, "|")
    if UI.host.sent ~= stamp then
        UI.host.tried = true
        UI.host.on = pcall(function() uevr.lua.set_panel_pages("Halo VR", titles) end)
        if not UI.host.on then return end
        UI.host.sent = stamp
        UI.host.go(nav_cur)   -- the page last left open; UEVR's list answers from the next frame
        return
    end
    local ok, i = pcall(function() return uevr.lua.get_panel_page("Halo VR") end)
    if ok and type(i) == "number" and pages[i] ~= nil and pages[i].id ~= nav_cur then
        nav_cur = pages[i].id
        mstate.page = nav_cur
        save_state()
        search.query = ""
    end
end

local function draw_header(w)
    -- The brand's blue piece, cut on the 45-degree line, ahead of the title: the header's one accent.
    push_font(fonts and fonts.title)
    local t0 = imgui.get_cursor_screen_pos()
    local th = imgui.calc_text_size("H").y
    local tick = th * 0.62
    stroke(t0.x + 2 * UI.s, t0.y + th * 0.81, t0.x + 2 * UI.s + tick, t0.y + th * 0.81 - tick, C.accent, 5 * UI.s)
    imgui.set_cursor_screen_pos({ t0.x + tick + 12 * UI.s, t0.y })
    imgui.text_colored("HALO VR", C.text)
    pop_font(fonts and fonts.title)
    imgui.same_line()
    imgui.text_colored("Campaign Evolved", C.dim)

    -- The mod's state, in one line: running or not, something armed, unsaved changes, how many settings you changed.
    local state, color
    if user_catalog == nil and ref_missing ~= 0 then
        state, color = "Installation incomplete", C.warn
    elseif not status_seen then
        state, color = "Mod not running", C.warn
    else
        state, color = "Mod running", C.good
    end
    imgui.text_colored(state, color)
    local extra = {}
    if any_calib_armed() then extra[#extra + 1] = "a calibration is armed: close this menu" end
    if bind_capture ~= 0 then extra[#extra + 1] = "a rebind is armed: close this menu" end
    if next(pending_user) ~= nil or next(pending_dev) ~= nil or #once_cmds > 0 then extra[#extra + 1] = "saving..." end
    local changed = count_keys(user_over)
    if changed > 0 then extra[#extra + 1] = changed .. (changed == 1 and " setting changed" or " settings changed") end
    if #extra > 0 then
        imgui.same_line()
        imgui.text_colored(MIDDOT .. "  " .. table.concat(extra, "  " .. MIDDOT .. "  "),
                           (bind_capture ~= 0 or any_calib_armed()) and C.warn or C.dim)
    end

    -- The search box, always there.
    imgui.spacing()
    local clear_w = imgui.calc_text_size("Clear").x + UI.pad_x * 2
    local box_w = math.max(80, w - ((search.query ~= "") and (clear_w + UI.gap_x) or 0))
    local p = imgui.get_cursor_screen_pos()
    imgui.set_next_item_width(box_w)
    local ch, q = imgui.input_text("##search", search.query, 0)
    if ch and type(q) == "string" then search.query = q end
    local typing = imgui.is_item_active()
    if search.query == "" and not typing then
        local after = imgui.get_cursor_screen_pos()
        imgui.set_cursor_screen_pos({ p.x + UI.pad_x, p.y + UI.pad_y })
        imgui.text_colored("Search settings  (type on your keyboard)", C.dim)
        imgui.set_cursor_screen_pos({ after.x, after.y })
    end
    if search.query ~= "" then
        imgui.same_line()
        push_col(COL.Button, C.clear)
        if imgui.button("Clear##search") then search.query = "" end
        pop_col(1)
    end
end

local function draw_body()
    local w = avail_w()
    local pages = visible_pages()
    if UI.host.page then UI.host.sync(pages) end
    local searching = trim(search.query) ~= ""
    local page = page_by_id(nav_cur)
    if page == nil or (page.hidden ~= nil and page.hidden()) then page = pages[1]; nav_cur = page.id end
    local wide = w >= 760 * UI.s
    -- A search's "Go to" arms here, the frame after its click (see jump_wants). A jump whose row never draws (its
    -- page changed under it) gives up after a few frames, so the page's scroll-to-top is never held off for good.
    if jump ~= nil and not jump.scrolled then
        if not jump.armed then jump.armed = true else jump.wait = jump.wait + 1 end
        if jump.wait > 30 then jump = nil end
    end
    -- Leaving the page, or searching again, ends what a landed jump kept (the room under the page, a hidden row).
    if JUMP.land ~= nil and (searching or JUMP.land.page ~= page.id or nav_home) then JUMP.land = nil end

    -- UEVR's left column lists the pages: no list of our own, only the page (or the search's results).
    if UI.host.page and UI.host.on then
        nav_home = false
        local shown = searching and "search" or page.id
        if nav_last_page ~= nil and nav_last_page ~= shown and jump == nil then imgui.set_scroll_y(0) end
        nav_last_page = shown
        if searching then draw_search_results(); return end
        if not page.issues then issues.draw() end
        draw_page_content(page)
        return
    end

    if not wide then
        local shown = searching and "search" or (nav_home and "" or page.id)
        if nav_last_page ~= nil and nav_last_page ~= shown and jump == nil then imgui.set_scroll_y(0) end
        nav_last_page = shown
        if searching then draw_search_results(); return end
        if nav_home then
            imgui.spacing()
            issues.draw()
            for _, p in ipairs(pages) do
                if home_row(p, w) then open_page(p.id) end
            end
            return
        end
        if nav_row("navback", LAQUO .. "  All pages", false, nil, w) then nav_home = true end
        draw_page_content(page)
        return
    end

    -- the column is widened by the scrollbar it may grow, and the rows keep clear of it
    local col_w = math.floor(240 * UI.s) + UI.scroll_w
    push_col(COL.ChildBg, C.column)
    begin_child("##nav", col_w, 0, WF_PADDING)
    local rw = col_w - UI.win_pad * 2 - UI.scroll_w
    for _, p in ipairs(pages) do
        local note, ncol = page_note(p)
        if nav_row("nav_" .. p.id, p.title, (not searching) and p == page, note, rw, ncol) then open_page(p.id) end
    end
    end_child()
    pop_col(1)
    imgui.same_line()
    begin_child("##page", 0, 0, WF_PADDING)
    local shown = searching and "search" or page.id
    if nav_last_page ~= shown and jump == nil then imgui.set_scroll_y(0) end
    nav_last_page = shown
    if searching then draw_search_results() else draw_page_content(page) end
    end_child()
end

-- body_h: 0 = fill the page (UEVR's own page); a height = a fixed block (inside Script UI, beside other scripts).
local function draw_page(body_h)
    local depth = #ui_stack
    local ok, err = pcall(function()
        refresh()
        ensure_fonts()
        if UI.live_fonts == nil then   -- asked once: nil on stock UEVR, where the function does not exist
            local ok, safe = pcall(function() return imgui.font_reload_is_safe() end)
            UI.live_fonts = ok and safe == true
        end
        if UI.live_fonts and (fonts == nil or fonts.size ~= UI.base) then UI.load_fonts(UI.base) end
        push_theme()
        push_font(fonts and fonts.body)   -- the whole page and the credits panel; ui_unwind pops it
        if body_h == 0 then UI.credits.window() else UI.credits.shown = false end   -- beside UEVR's window: our own page only
        UI.host.page = (body_h == 0)   -- UEVR's left column can list our pages only for our own page, not in Script UI
        UI.host.title()
        UI.uevr.flush()
        local w = avail_w() + UI.scroll_w   -- the header never scrolls
        push_col(COL.ChildBg, C.panel)
        begin_child("##halovr_header", 0, header_h or math.floor(UI.base * 6.5), WF_NO_SCROLLBAR + WF_NO_SCROLL_MOUSE + WF_PADDING)
        local y0 = imgui.get_cursor_pos().y
        draw_header(w - UI.win_pad * 2)
        local y1 = imgui.get_cursor_pos().y
        accent_rule(w - UI.win_pad * 2)
        header_h = math.floor(y1 - y0 + 4 * UI.s + UI.gap_y + 12 * UI.s * 2 + 0.5)
        end_child()
        pop_col(1)
        begin_child("##halovr_body", 0, body_h or 0, WF_PADDING)
        draw_body()
        end_child()
    end)
    ui_unwind(depth)
    if not ok then
        imgui.text_colored("halo_vr_settings.lua error: " .. tostring(err), C.warn)
    end
end

-- Its own page in UEVR's left column when this UEVR can give it one (every build our players use can); otherwise the
-- same page draws under Script UI. Never both: the old Script UI entry is gone.
local page_registered = false
do
    local ok = pcall(function()
        uevr.lua.add_script_panel("Halo VR", function() draw_page(0) end)
    end)
    page_registered = ok
    -- The page UEVR's menu opens on. Only the mod's own UEVR build has this call; on any other the pcall fails quietly
    -- and the player picks "Halo VR" in the left column.
    if ok then pcall(function() uevr.lua.set_opening_panel("Halo VR") end) end
    if ok then UI.host.title() end
end

if not page_registered then
    uevr.sdk.callbacks.on_draw_ui(function()
        draw_page(math.floor(560 * UI.s))
    end)
end

-- THE FONT LOADER (see UI.load_fonts): from the game tick, only after UEVR's menu has been off screen for
-- FONT_CLOSED_TICKS ticks in a row, so no frame still on the GPU was drawing the menu when UEVR frees the old atlas.
-- A UEVR that cannot say whether its menu is open gets no extra fonts at all: the menu works in UEVR's own font.
;(function()   -- a function, not a do-block: its locals must not count against the main chunk's 200
    local FONT_CLOSED_TICKS = 90
    local closed = 0
    pcall(ensure_fonts)   -- the size to load at, before the page is ever drawn
    pcall(function()
        uevr.sdk.callbacks.on_pre_engine_tick(function()
            local want = UI.want_font_size
            if want == nil or (fonts ~= nil and fonts.size == want) then return end
            local ok, drawing = pcall(function() return uevr.params.functions.is_drawing_ui() end)
            if not ok or drawing ~= false then closed = 0; return end
            closed = closed + 1
            if closed >= FONT_CLOSED_TICKS then
                closed = 0
                UI.load_fonts(want)
            end
        end)
    end)
end)()
