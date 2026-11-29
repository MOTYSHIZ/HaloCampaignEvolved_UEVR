-- halo_vr_settings.lua -- in-game settings menus for the Halo: Campaign Evolved VR mod.
--
-- Five panels in the UEVR overlay (Script UI section), drawn in this order: "Halo VR Controls
-- (rebinding)", "Halo VR User Settings", "Halo VR DEV Settings", "Halo VR Calibration" and
-- "Halo VR Experimental". The three original ones:
--   "Halo VR User Settings"  every player-facing setting, grouped like the catalog; saves to
--                            halo_vr_user.cfg, so changes survive updates and apply in ~2 s.
--   "Halo VR DEV Settings"   the internal/research knobs from halo_vr_dev.cfg. Big warning:
--                            these can break things; updates overwrite that file on purpose.
--   "Halo VR Calibration"    buttons for the three calibration gestures + resets to the shipped
--                            fit. Arming a gesture hands the finish to the TRIGGERS (see below).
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

local REF_FILE    = "halo_vr_user_reference.txt"
local USER_FILE   = "halo_vr_user_mirror.cfg"
local DEV_FILE    = "halo_vr_dev_mirror.cfg"
local CALIB_FILE  = "halo_vr_calib_mirror.cfg"
local STATUS_FILE = "halo_vr_status.txt"
local CMD_FILE    = "halo_vr_menu_set.txt"
local EFF_FILE    = "halo_vr_effective.txt"
local FEAT_FILE   = "halo_vr_features.txt"

-- NOT DRAWN. The fork's weapon placement driver (palettewpn, armdriver 3) is deprecated in favour of
-- the base mod's own arms: its switch, its two capture keys and its calibration resets are left out
-- of every panel. The keys still work from a cfg file. Deleting the driver starts with this list.
local MENU_HIDDEN = { palettewpn = true, palettecalibkey = true, palettewpncalibkey = true, reloadhintlook = true }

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
    reloadhintstyle   = { t = "enum", items = { "words", "an outline on the thing", "both" }, values = { 0, 1, 2 } },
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
    reloadpresspartial   = { t = "enum", items = { "at the seat", "at the drop", "when the fresh magazine leaves the belt" }, values = { 0, 1, 2 } },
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
    -- The parser's own range (10000..1e8, Config.cpp): below 10000 it clamped silently while the row
    -- kept showing the written value, and a documented 9999999 was pulled down to the old 200000 cap.
    culldist       = { t = "drag", min = 10000, max = 10000000, int = true, needs = { "cullfix" } },
    perflog        = { t = "bool" },
    rigfast        = { t = "bool" },
}

-- Plain-language names for the User Settings panel, which never shows a raw key. The DEV panel keeps
-- the keys: it is the developers' view.
local LABELS = {
    turnmode = "Turning", snapdeg = "Snap turn angle", smoothdps = "Smooth turn speed",
    turndz = "Turn stick dead zone", mapdpadshift = "Right stick up turns the left stick into a d-pad",
    mapdpaddz = "D-pad stick threshold", maprstickdz = "Right stick gesture threshold",
    maprstickdown = "Right stick down presses", mapfrom = "Rebind this button", mapto = "...so it sends this button",
    mapmenuback = "Back button in menus", mapbtnlog = "Log button presses", menusuppress = "Pause remaps in menus",
    menudetect = "Detect menus", calibkey = "Weapon pose calibration key", aimcalibkey = "Aim calibration key",
    palettecalibkey = "Weapon placement calibration key", palettewpncalibkey = "This weapon's placement calibration key",
    hmdleash = "Keep the game camera with you", hmdleashlat = "Free movement sideways",
    hmdleashvert = "Free movement up and down", cutscenesize = "Cutscene screen size",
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
    reloadpresspartial = "Round chambered: when the game reloads",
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
    xrtextdist = "Notice distance", xrtextup = "Notice height", xrtextright = "Notice sideways",
    xrtextwidth = "Notice width", xrtextfadein = "Notice fade in", xrtexthold = "Notice hold",
    xrtextfadeout = "Notice fade out", xrtextbg = "Notice backing", xrtextscale = "Notice text size",
    vehstick = "Right stick in a vehicle", vehorbitrate = "View turn speed", vehorbitreturn = "View turn return",
    roomscale = "Roomscale: your steps move the Spartan", heightcal = "Auto height",
    headblock = "Keep my head out of walls", stabilityfixes = "Stability fixes",
    roomscalethrottle = "How your steps move you", heightmode = "Height fit", heightsrc = "Height source",
    heightsample = "When your height is measured", heighttrim = "Height nudge",
    heightkey = "Height keyboard key", headblockradius = "Head clearance",
    heightcrouch = "Crouch when you duck", heightcrouchfrac = "Crouch line (share of your height, 0 = auto)",
    heightleash = "Lowest view (cm below Chief's eyes, -1 off)",
    heightstickcrouch = "Stick crouch lowers your view",
    handsmooth = "Steady my hands", handsmoothhands = "Hands to steady", handsmoothposmin = "Still-hand position steadiness",
    handsmoothposbeta = "Position follow speed", handsmoothrotmin = "Still-hand angle steadiness",
    handsmoothrotbeta = "Angle follow speed", handsmoothdcut = "Speed estimate smoothing",
    handsmoothmelee = "Melee uses the steadied hands",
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
-- Prerequisites that are not player features.
local NEED_TEXT = { blamangles = "the aim hook (a developer setting)" }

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
local height_status = nil  -- plugin-reported `height=` status line (auto height), shown verbatim
local reload_cal = 0       -- plugin-reported reload calibration: 0 none, 1 magazine hold, 2 belt spot
local reload_cal_tgt = 0   -- which animation range mode 7 calibrates
local reload_wpn = 0       -- the weapon in hand: 0 none, 1 no entry, 2 entry off, 3 on
local reload_wpn_name = ""
-- What the weapon in hand has (one table: the main chunk is near Lua's 200-local limit): a cover (the rocket launcher),
-- and a magazine the hand pulls out of the gun.
local reload_has = { cover = false, pullmag = false, chamber = false, maggrip = false, magbutton = true, absok = false, absolute = false }
local reload_engine = 0    -- 1: manual reload runs, so the support grip zone has its live calibration
local features     = nil   -- feature registry rows, from data/halo_vr_features.txt (plugin-generated)
local tier_state   = {}    -- tier name -> { on, source }
local feature_by_key = {}  -- master key -> feature row
local subkey_owner = {}    -- sub-setting key -> row of the feature it belongs to
local frame       = 0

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
        out[#out + 1] = (f ~= nil and f.name) or LABELS[k] or NEED_TEXT[k] or "another setting"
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
    for line in text:gmatch("[^\r\n]+") do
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
    fs.write(CMD_FILE, table.concat(lines, "\n") .. "\n")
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
    if (next(pending_user) ~= nil or next(pending_dev) ~= nil) and fs.read(CMD_FILE) == "" then
        pending_user = {}
        pending_dev = {}
    end
    local _
    _, user_over  = parse_file(fs.read(USER_FILE))
    _, calib_over = parse_file(fs.read(CALIB_FILE))
    dev_catalog, dev_over = parse_file(fs.read(DEV_FILE))
    if dev_catalog ~= nil and #dev_catalog == 0 then dev_catalog = nil end
    if user_catalog == nil then
        local s = parse_file(fs.read(REF_FILE))
        if #s > 0 then user_catalog = s end
    end
    _, eff_vals = parse_file(fs.read(EFF_FILE))
    local status = fs.read(STATUS_FILE)
    status_seen = (status ~= nil and status ~= "")
    calib_mode = tonumber(status:match("calibmode=(%d+)") or "0") or 0
    -- The plugin is the authority on this too: the arm is CONSUMED by the capture, so a button
    -- tracking its own click would keep claiming "armed" after the gesture had already spent it.
    scope_arm  = tonumber(status:match("scopearm=(%d+)") or "0") or 0
    -- Same authority rule as scope_arm: the plugin owns it, because the capture consumes the arm.
    grip_arm   = tonumber(status:match("griparm=(%d+)") or "0") or 0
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
    -- The feature registry lives in the plugin; the menu only draws what it publishes.
    local ftext = fs.read(FEAT_FILE)
    if ftext ~= nil and ftext ~= "" then
        local list, tl, byk, subs = {}, {}, {}, {}
        for line in ftext:gmatch("[^\r\n]+") do
            local p = {}
            for field in (line .. "|"):gmatch("([^|]*)|") do p[#p + 1] = field end
            if p[1] == "tier" and #p >= 4 then
                tl[p[2]] = { on = tonumber(p[3]) or 0, source = p[4] }
            elseif p[1] == "feature" and #p >= 11 then
                local f = { key = p[2], on = p[3], tier = p[4], group = p[5], name = p[6], desc = p[7],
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
-- soft-wrapped at word boundaries with a two-space hanging indent.
local char_w = nil
local function avail_cols()
    if char_w == nil then
        local ok, w = pcall(function()
            local probe = "The quick brown fox jumps over the lazy dog, 0123456789 -- (measure)"
            return imgui.calc_text_size(probe).x / 69
        end)
        char_w = (ok and w ~= nil and w > 0) and w or 8
    end
    local ok, cols = pcall(function()
        local avail = imgui.get_window_size().x - imgui.get_cursor_pos().x - 24
        return math.floor(avail / char_w)
    end)
    if not ok or cols == nil or cols < 24 then return 24 end
    return cols
end

-- Lines that must keep their own line: indented text, numbered/dashed list items, banners.
local function is_verbatim(line)
    return line:match("^%s") ~= nil or line:match("^%d+%s*[=%.%)]") ~= nil
        or line:match("^[-%*>]") ~= nil
end

local function print_text_block(s)
    if s == nil or s == "" then return end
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

    local cols = avail_cols()
    for _, unit in ipairs(units) do
        local line = unit
        -- continuation lines hang under a list item's text, not under its number
        local lead = line:match("^(%s*%d+[%.%)=]%s)") or line:match("^(%s*[-*]%s)")
        local hang = lead ~= nil and string.rep(" ", #lead) or "  "
        while #line > cols do
            local cut = nil
            for i = cols, math.max(1, cols - 40), -1 do
                if line:sub(i, i) == " " then cut = i break end
            end
            if cut == nil or cut < 8 then cut = cols end
            imgui.text(line:sub(1, cut))
            line = hang .. trim(line:sub(cut + 1))
            if trim(line) == "" then line = "" end
        end
        if #line > 0 and trim(line) ~= "" then imgui.text(line) end
    end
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
    return entry.default
end

local function draw_entry(entry, layer)
    if MENU_HIDDEN[entry.key] then return end
    local key = entry.key
    local hint = HINTS[key]
    if layer == "dev" then hint = nil end   -- dev knobs render generically; hints are player UX

    imgui.push_id(layer .. ":" .. key)

    if hint ~= nil and hint.hide then
        imgui.pop_id()
        return
    end
    if hint ~= nil and hint.textdesc then
        print_text_block(entry.desc)
    end

    local cur, overridden = effective(entry, layer)
    local num = tonumber(cur)
    local lbl = (layer == "dev") and key or label_for(entry)

    -- DEPENDENCIES. A switch whose prerequisite is off is greyed out and says which one, instead
    -- of accepting a change that would silently do nothing.
    local missing = (layer ~= "dev") and unmet_needs(hint) or nil
    if missing ~= nil then
        imgui.text("  (needs " .. need_names(missing) .. " on)")
    end
    local disabled = begin_disabled(missing ~= nil)

    if hint ~= nil and hint.t == "bool" then
        local changed, v = imgui.checkbox(lbl, (num or 0) ~= 0)
        if changed then queue(layer, key, v and "1" or "0") end
    elseif hint ~= nil and hint.t == "slider" and hint.int then
        local changed, v = imgui.slider_int(lbl, math.floor((num or 0) + 0.5), hint.min, hint.max)
        if changed then queue(layer, key, fmt_num(v, true)) end
    elseif hint ~= nil and hint.t == "slider" then
        local changed, v = imgui.slider_float(lbl, num or 0, hint.min, hint.max)
        if changed then queue(layer, key, fmt_num(v, false)) end
    elseif hint ~= nil and hint.t == "drag" and hint.int then
        local changed, v = imgui.drag_int(lbl, math.floor((num or 0) + 0.5), 1, hint.min, hint.max)
        if changed then queue(layer, key, fmt_num(v, true)) end
    elseif hint ~= nil and hint.t == "drag" then
        local speed = hint.speed or ((hint.max - hint.min) / 250)
        local changed, v = imgui.drag_float(lbl, num or 0, speed, hint.min, hint.max)
        if changed then queue(layer, key, fmt_num(v, false)) end
    elseif hint ~= nil and hint.t == "enum" then
        local idx = 1
        for i, val in ipairs(hint.values) do
            if val == math.floor((num or 0) + 0.5) then idx = i end
        end
        local changed, sel = imgui.combo(lbl, idx, hint.items)
        if changed and hint.values[sel] ~= nil then queue(layer, key, fmt_num(hint.values[sel], true)) end
    elseif hint ~= nil and hint.t == "choice" then
        local idx = 1
        for i, s in ipairs(hint.items) do
            if s == cur then idx = i end
        end
        local changed, sel = imgui.combo(lbl, idx, hint.items)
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
        local changed, sel = imgui.combo(lbl, idx, items)
        if changed and list[sel] ~= nil then
            queue(layer, key, string.format("0x%04X", list[sel][1]))
        end
    elseif (hint ~= nil and (hint.t == "hex" or hint.t == "text")) or num == nil then
        -- buffered text: commit with the Set button so half-typed values never reach the file
        local bkey = layer .. ":" .. key
        local buf = editbuf[bkey]
        if buf == nil then buf = cur end
        local changed, v = imgui.input_text(lbl, buf, 0)
        if changed then editbuf[bkey] = v end
        imgui.same_line()
        if imgui.small_button("set") then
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
            local changed, v = imgui.drag_int(lbl, math.floor(num + 0.5), 1, -1000000, 1000000)
            if changed then queue(layer, key, fmt_num(v, true)) end
        else
            local changed, v = imgui.drag_float(lbl, num, 0.01, -1000000.0, 1000000.0)
            if changed then queue(layer, key, fmt_num(v, false)) end
        end
    end

    end_disabled(disabled)

    if not (hint ~= nil and hint.textdesc) and imgui.is_item_hovered() then
        local tip = entry.desc
        if tip == nil or tip == "" then tip = lbl end
        if hint ~= nil and hint.needs ~= nil then
            tip = tip .. "\n\nneeds: " .. need_names(hint.needs)
        end
        imgui.set_tooltip(tip .. "\n\ndefault: " .. default_label(entry, hint))
    end

    if overridden then
        imgui.same_line()
        if imgui.small_button("x") then
            queue(layer, key, false)
            editbuf[layer .. ":" .. key] = nil
        end
        if imgui.is_item_hovered() then
            imgui.set_tooltip("Remove this override -> back to the default (" ..
                default_label(entry, hint) .. ")")
        end
    end

    imgui.pop_id()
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
        imgui.text("Height: " .. height_status)
    else
        imgui.text("Height: no reading yet (this version of the mod may not support the button yet)")
    end
    imgui.pop_id()
end

-- ---------------------------------------------------------------- MANUAL RELOAD
-- Manual reload and Rack the slide have their own section in User Settings (on by default since the manual reload
-- rework, 2026-11-17): the two switches, a few BASICS, then CALIBRATION in the order a player sets a weapon up, then
-- ADVANCED grouped by what each setting is about. Every key listed here, and every other setting the plugin lists
-- under either feature, is drawn there and nowhere else; a setting of theirs not listed lands in Advanced > Other,
-- so a key added later is never lost from the menu.
local RELOAD_BASICS  = { "reloadring", "reloadhaptic", "reloadhapticamp", "reloadholdfire", "rackeject", "rackejectlose", "reloadprompts", "reloadhintstyle", "reloadhintturn", "reloadhidearms" }
local RELOAD_MARKERS = { "slidemarker", "gripzonemarker", "slidemarkeralpha" }
local RELOAD_ADVANCED = {
    { "Magazine", { "reloadseat", "reloadalign", "reloadlift", "reloadslidems", "reloadslidekeep", "reloadmagpick",
                    "reloadwellmarker", "reloadhandoff", "reloadhandrot" } },
    { "Belt", { "reloadmagbelt", "reloadmagbeltrot", "reloadmagoffw", "reloadmagrad", "reloadroomanchor" } },
    { "Charge handle (slide, pump, cover)", { "chargehandleradius", "slidetravel", "shotpumpwait", "coverbuttonhand", "slideoff",
                    "slidezoneback", "slidepartrotaxis", "slidefire", "slidefireback", "slidefireentry" } },
    { "Prompts", { "reloadpromptdelay", "reloadinsertdelay", "reloadpromptwidth", "reloadpromptlift", "reloadpromptalpha", "reloadpromptfade",
                   "reloadpromptfont", "reloadhintthick", "reloadhintalpha", "reloadhintglow", "reloadhintcolor" } },
    { "Feel and sound", { "shotkick", "reloadhapticms", "reloadpumphapticms", "reloadrumblemute", "reloadringscale",
                    "reloadringthick", "reloadringalpha", "reloadakmute", "reloadakmimic" } },
    { "The game's reload underneath", { "reloadpresspartial", "reloadposefreeze", "reloadgunhold", "reloadgunholdms",
                    "reloadgunholdramp", "reloadanimrate", "reloadresetholds" } },
    { "Each weapon's reload state", { "reloadstate", "reloadstatesave", "reloadstatehide", "reloadstatewaitms",
                    "reloadstatedrop", "reloadstatedeath", "reloadstatelevel" } },
    { "Reload button and grip", { "reloadhold", "reloadwithhold", "gripexclusive", "zonesnap" } },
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
local function draw_catalog(catalog, layer)
    local reload_drawn = false
    for _, section in ipairs(catalog) do
        -- Manual reload sits with the weapon handling, just ahead of it.
        if layer == "user" and not reload_drawn and section.name:match("^VR WEAPON HANDLING") then
            draw_reload_panel()
            reload_drawn = true
        end
        local visible = {}
        for _, entry in ipairs(section.keys) do
            if layer ~= "user" or (not owned_by_tier_section(entry.key) and not reload_panel_owns(entry.key)) then
                visible[#visible + 1] = entry
            end
        end
        if #visible > 0 and imgui.collapsing_header(section.name) then
            imgui.indent(8)
            print_text_block(section.text)
            for _, entry in ipairs(visible) do
                draw_entry(entry, layer)
                if layer == "user" and entry.key == "heightcal" then draw_height_calibration() end
            end
            imgui.unindent(8)
            imgui.spacing()
        end
    end
    if layer == "user" and not reload_drawn then draw_reload_panel() end
end

-- ---------------------------------------------------------------- feature tiers
-- Every switchable feature, from the plugin's registry, in a section per tier. The tier decides the
-- default; the player's own switch always wins, and the 'x' puts a feature back on its default.
local function find_entry(key)
    if user_catalog == nil then return nil end
    for _, section in ipairs(user_catalog) do
        for _, e in ipairs(section.keys) do
            if e.key == key then return e end
        end
    end
    return nil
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
        if imgui.small_button("x") then queue("user", key, false) end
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
        local missing = unmet_needs(f)
        if missing ~= nil then imgui.text("  (needs " .. need_names(missing) .. " on)") end
        -- Greyed only while off: a feature whose prerequisite went away can still be switched off.
        local dis = begin_disabled(missing ~= nil and not on)
        local changed, v = imgui.checkbox(f.name, on)
        if changed then queue("user", f.key, v and f.on or "0") end
        end_disabled(dis)
        if imgui.is_item_hovered() then imgui.set_tooltip(f.desc) end
        imgui.same_line()
        imgui.text("(" .. feature_source_text(f, on) .. ")")
        if user_over[f.key] ~= nil and p == nil then
            imgui.same_line()
            if imgui.small_button("x") then queue("user", f.key, false) end
            if imgui.is_item_hovered() then imgui.set_tooltip("Back to this feature's default") end
        end
    end
    if part ~= "master" and #f.subkeys > 0 then
        if part == "subs" then imgui.text(f.name .. " settings") end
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
        if armed then imgui.push_style_color(21, 0xFF2288DD) end
        if imgui.button(armed and armed_label or label) then fire(armed and "reloadcal:off" or cmd) end
        if armed then imgui.pop_style_color(1) end
        if imgui.is_item_hovered() then imgui.set_tooltip(tip) end
        imgui.same_line()
        if imgui.button("X##clr" .. clear) then fire("reloadcal:clear:" .. clear) end
        if imgui.is_item_hovered() then imgui.set_tooltip(clear_tip) end
        if armed then
            imgui.same_line()
            imgui.text_colored("<-- ARMED: close this menu", 0xFF2288DD)
        end
    end
    local function one(mode, label, armed_label, tip)
        local armed = (reload_cal == mode) and (mode ~= 2 or reload_cal_tgt == 0)   -- mode 2 target 1 is the weapon-only belt row
        if armed then imgui.push_style_color(21, 0xFF2288DD) end
        if imgui.button(armed and armed_label or label) then
            local arm = ({[1] = "reloadcal:hold", [2] = "reloadcal:belt", [3] = "reloadcal:grip", [5] = "reloadcal:capture", [6] = "reloadcal:item"})[mode]
            fire(armed and "reloadcal:off" or arm)
        end
        if armed then imgui.pop_style_color(1) end
        if imgui.is_item_hovered() then imgui.set_tooltip(tip) end
        if armed then
            imgui.same_line()
            imgui.text_colored("<-- ARMED: close this menu", 0xFF2288DD)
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
        imgui.text_colored("A calibration is armed: close this menu to do it.", 0xFF2288DD)
        imgui.same_line()
        if imgui.button("Cancel it") then fire("reloadcal:off") end
    end
    -- THE WEAPON IN HAND (halo_vr_reloads.json): a weapon with no entry of its own reloads the game's way.
    if reload_wpn == 0 then
        imgui.text("Weapon in hand: none")
    elseif reload_wpn == 1 then
        imgui.text("Weapon in hand: " .. reload_wpn_name .. " (no reload entry: the game's own reload)")
        if imgui.button("Create reload entry for held weapon") then fire("reloadweapon:create") end
        if imgui.is_item_hovered() then
            imgui.set_tooltip("Adds an entry for the weapon in your hand to halo_vr_reloads.json, named after it, with the\n" ..
                              "default magazine behaviour. Manual reload stays OFF for it until you switch it on here, so a\n" ..
                              "weapon you are still setting up can never trap you in a reload it cannot finish.")
        end
    else
        local on = (reload_wpn == 3)
        imgui.text("Weapon in hand: " .. reload_wpn_name .. (on and " (manual reload on)" or " (manual reload OFF)"))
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
        if imgui.button("X##clearitem") then fire("reloadcal:clearitem") end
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

-- THE MANUAL RELOAD SECTION of User Settings: the switches, the basics, then Calibration and Advanced.
draw_reload_panel = function()
    if not imgui.collapsing_header("Manual reload") then return end
    imgui.indent(8)
    imgui.push_id("reloadpanel")
    local fr, fs = feature_by_key["reloadvr"], feature_by_key["slidevr"]
    if fr ~= nil then draw_feature(fr, "master") end
    if fs ~= nil then draw_feature(fs, "master") end
    if fr == nil and status_seen then print_text_block("The reload switches are loading.") end
    local on = feature_on(fr)
    if not on then print_text_block("Manual reload is off: the settings below do nothing until you switch it on.") end
    local function rows(keys)
        local dis = begin_disabled(not on)
        for _, k in ipairs(keys) do
            local e = find_entry(k)
            if e ~= nil then draw_entry(e, "user") end
        end
        end_disabled(dis)
    end
    rows(RELOAD_BASICS)
    imgui.spacing()
    if imgui.tree_node("Calibration") then
        draw_reload_calibration()
        imgui.tree_pop()
    end
    if imgui.tree_node("Advanced") then
        print_text_block("Fine tuning. The defaults are what the mod is tested with; each setting's tooltip says what it does.")
        for _, g in ipairs(RELOAD_ADVANCED) do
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
    imgui.unindent(8)
    imgui.spacing()
end

local function draw_tier_sections(order)
    if features == nil then
        if status_seen then print_text_block("The list of features is loading.") end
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
            imgui.spacing()
            if imgui.collapsing_header(TIER_WORD[tier] .. " features") then
                imgui.indent(8)
                imgui.push_id("tier:" .. tier)
                print_text_block(TIER_TEXT[tier])
                tier_switch_row(tier)
                imgui.spacing()
                for _, g in ipairs(order) do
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
                imgui.unindent(8)
            end
        end
    end
end

-- ---------------------------------------------------------------- panels
local function draw_user()
    if user_catalog == nil then
        if ref_missing ~= 0 then
            print_text_block("Part of the mod's installation is missing, so the settings cannot be shown. " ..
                             "Reinstall the mod from its release package.")
        elseif status_seen then
            print_text_block("The mod is running and is loading its settings. This takes a couple of seconds.")
        else
            print_text_block("The Halo VR mod is not running, so its settings cannot be shown. Start the " ..
                             "game with the mod installed, then open this menu again.")
        end
        return
    end
    print_text_block("Changes save automatically and apply within about two seconds. A setting you " ..
                     "changed shows an 'x' button: press it to go back to the default.")
    imgui.spacing()
    draw_catalog(user_catalog, "user")
end

local function draw_dev()
    print_text_block("*** WARNING *** These are internal research and debugging knobs, primarily " ..
                     "for development. Wrong values can tank framerate (nausea), break aim, or " ..
                     "invalidate a calibration. Change something only if you know exactly what you " ..
                     "are doing, or troubleshooting asked you to. Changes save to halo_vr_dev.cfg, " ..
                     "which mod updates OVERWRITE -- deliberately, so experiments cannot linger. " ..
                     "Keys tagged [dev build] do nothing on a normal (release) build of the mod.")
    imgui.spacing()
    -- The support hand's drift probe (dev builds only): press as soon as the off hand sits away from its controller.
    if imgui.button("Mark: the support hand drifted") then fire("padrift:mark") end
    if imgui.is_item_hovered() then
        imgui.set_tooltip("[dev build] Press it as soon as you see your off hand sit away from your controller.\n" ..
                          "The log keeps the last 20 seconds of where the hand was and why (PADRIFT lines).")
    end
    imgui.spacing()
    if dev_catalog == nil then
        print_text_block("Waiting for the dev catalog mirror (data/" .. DEV_FILE .. ").")
        return
    end
    draw_catalog(dev_catalog, "dev")
    -- Dev-experimental tier, last in this panel: rows not ready to be offered to players at all.
    -- Drawn here rather than in Halo VR Experimental so a curious player does not meet them first.
    imgui.spacing()
    draw_tier_sections(TIER_ORDER_DEV)
end

local function any_key_active(keys)
    for _, k in ipairs(keys) do
        if calib_over[k] ~= nil then return true end
    end
    return false
end

local function draw_calib()
    print_text_block("The shipped fit was measured on Quest Touch controllers; calibrating " ..
                     "writes YOUR fit to halo_vr_calib.cfg, which overrides it and survives updates.")
    imgui.spacing()
    print_text_block("The buttons below ARM a calibration; the triggers then save it:")
    print_text_block("  1. Press a Calibrate button, then CLOSE this menu -- controller input " ..
                     "does not reach the game (or the mod) while the UEVR menu is open.\n" ..
                     "  2. Align: pose match = hold your controller on the on-screen weapon; " ..
                     "support hand = put your real off hand where the frozen one is.\n" ..
                     "  3. RIGHT trigger = save & finish. LEFT trigger = save & re-arm on " ..
                     "release, for consecutive passes. Triggers will not fire your weapon while " ..
                     "armed.")
    print_text_block("The mode STAYS ARMED until a right-trigger save or Cancel -- if you get " ..
                     "distracted, check back here for the ARMED banner.")
    imgui.spacing()

    local ARMED_NAME = {
        [1] = "WEAPON POSE (hold controller on the weapon)",
        [2] = "AIM RAY (point at the frozen reticle)",
        [3] = "SUPPORT HAND (put your real hand where the frozen one is)",
    }
    if calib_mode ~= 0 then
        print_text_block(">>> ARMED: " .. (ARMED_NAME[calib_mode] or "UNKNOWN") ..
                         "\n>>> Close this menu, align, then use the triggers.")
        if imgui.button("Cancel calibration mode") then fire("calib:off") end
        imgui.spacing()
    end

    if imgui.button("Use shipped calibration for EVERYTHING") then fire("calibreset:all") end
    if imgui.is_item_hovered() then
        imgui.set_tooltip("Deletes halo_vr_calib.cfg (this hand) -- the shipped Quest Touch fit\n" ..
                          "applies again within ~2 s. That is everything in it at once: weapon\n" ..
                          "pose, captured barrel lines, the global scope placement and the\n" ..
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

    -- ARMED STATE COMES FROM THE PLUGIN for every one of these: the mode is cleared by a RIGHT
    -- trigger save, so a button tracking its own click would keep claiming "armed" after the
    -- gesture had finished. calib_mode is the single arming authority now -- see the note at the
    -- grip button below for what that bought.
    imgui.push_id("calpose")
    local pose_on = (calib_mode == 1)
    if pose_on then imgui.push_style_color(21, 0xFF2288DD) end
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
        if imgui.small_button("x") then fire("calibreset:pose") end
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
    if wpose_on then imgui.push_style_color(21, 0xFF2288DD) end
    if imgui.button(wpose_on and "ARMED: this weapon's pose -- RIGHT trigger saves"
                              or  "Calibrate weapon pose -- THIS WEAPON only") then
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
    if imgui.small_button("x") then fire("calibreset:wpnpose") end
    if imgui.is_item_hovered() then
        imgui.set_tooltip("Clear the per-weapon pose for the weapon IN YOUR HANDS RIGHT NOW ->\n" ..
                          "back to the global fit. If it has none, this does nothing and says so.")
    end
    imgui.pop_id()

    imgui.push_id("calaim")
    if imgui.button("Capture this weapon's barrel line (Page Down)") then fire("calib:aim") end
    if imgui.is_item_hovered() then
        imgui.set_tooltip("Where shots go relative to the weapon. Aim needs no calibration unless a\n" ..
                          "weapon shoots off its barrel. The capture happens the moment you press\n" ..
                          "this, with the weapon as you are holding it -- so the Page Down key,\n" ..
                          "tapped while you hold the weapon steady in game, is the easier way.")
    end
    if any_key_active(AIM_KEYS) then
        imgui.same_line()
        if imgui.small_button("x") then fire("calibreset:aim") end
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
    imgui.push_id("calwpnscope")
    -- ARMED STATE COMES FROM THE PLUGIN, not from our own click -- the capture consumes the arm, so
    -- a locally-tracked flag would keep saying "armed" after the gesture had spent it.
    -- ImGuiCol_Button = 21, read from the imgui the injected UEVR build actually ships. Colour is
    -- packed ABGR (0xAABBGGRR), so 0xFF2288DD is an amber that reads as "waiting on you".
    local armed = (scope_arm == 1)
    if armed then imgui.push_style_color(21, 0xFF2288DD) end
    local label = armed and "ARMED -- now do the scope calibration" or "Arm per-weapon scope trim"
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
        imgui.text_colored("<-- pane held open", 0xFF2288DD)
    end
    -- RESET THIS WEAPON'S TRIM. Shown UNCONDITIONALLY, unlike the 'x' rows built on
    -- any_key_active(): those read the calibration FILE, and per-weapon trims do not live there --
    -- they are rows in the machine-owned halo_vr_weapons.cfg, keyed by a weapon the menu cannot
    -- see. Rather than guess, the plugin answers: with nothing to clear it logs why and does
    -- nothing, which is the same outcome as a hidden button and does not require the menu to
    -- track weapon state it has no access to.
    imgui.same_line()
    if imgui.small_button("x") then fire("calibreset:wpnscope") end
    if imgui.is_item_hovered() then
        imgui.set_tooltip("Clear the scope trim for the weapon IN YOUR HANDS RIGHT NOW ->\n" ..
                          "back to the global fit. Other weapons keep theirs.\n" ..
                          "Takes effect immediately, no reload. If that weapon has no trim\n" ..
                          "(or nothing is equipped) this does nothing and says so in the log.")
    end
    imgui.pop_id()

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
        if garmed then imgui.push_style_color(21, 0xFF2288DD) end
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
            imgui.text_colored("<-- ARMED: close this menu", 0xFF2288DD)
        end
    else
        local garmed = (grip_arm == 1)
        if garmed then imgui.push_style_color(21, 0xFF2288DD) end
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
            imgui.text_colored("<-- hand on the handle, then click", 0xFF2288DD)
        end
    end
    imgui.same_line()
    if imgui.small_button("x") then fire("reloadcal:clear:gripzone") end
    if imgui.is_item_hovered() then
        imgui.set_tooltip("Forget the support grip zone of the weapon IN YOUR HANDS RIGHT NOW: it goes back to its\n" ..
                          "built-in handle (if it has one) and the global zone. Other weapons keep theirs.")
    end
    imgui.pop_id()
    -- ---- BASE (GLOBAL) SCOPE CALIBRATION ------------------------------------------------------
    -- Its own button rather than "just press the key": the key alone no longer holds the pane open
    -- (the pane closes with the scope), so there was nothing on screen to place. Arming is what
    -- keeps it visible. The capture DESTINATION is unchanged -- with the per-weapon arm clear a
    -- capture has always written the global fit -- so this adds a way in, not a new write path.
    imgui.push_id("scopebase")
    local base_armed = (scope_base_arm == 1)
    if base_armed then imgui.push_style_color(21, 0xFF2288DD) end
    local base_label = base_armed and "ARMED -- now do the BASE scope calibration"
                                   or "Arm BASE scope calibration (all weapons)"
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
        imgui.text_colored("<-- pane held open", 0xFF2288DD)
    end
    -- RESET THE GLOBAL FIT. Same 'x' idiom as the pose and aim rows above, and shown on the same
    -- condition: only when a stored calibration is actually overriding the built-in fit, so the
    -- control never appears offering to undo something that is not there.
    if any_key_active(SCOPE_KEYS) then
        imgui.same_line()
        if imgui.small_button("x") then fire("calibreset:scope") end
        if imgui.is_item_hovered() then
            imgui.set_tooltip("Your global scope placement is active. Remove it -> back to the\n" ..
                              "shipped fit. Per-weapon trims are kept; they are offsets on top of\n" ..
                              "this, so they follow the fit back.")
        end
    end
    imgui.pop_id()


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
            if imgui.button("Calibrate support hand (menu only)") then fire("calib:hand") end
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
            if imgui.small_button("x") then fire("calibreset:hand") end
            if imgui.is_item_hovered() then
                imgui.set_tooltip("Your support-hand calibration is active. Remove it -> the hand\n" ..
                                  "goes back on the plain controller pose (the built-in default).")
            end
        end
        imgui.pop_id()
    end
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
local BIND_ROWS = {
    { key = "bindcrouch",    name = "Crouch",           def = "0x0000",
      note = "Unbound = crouch is on RIGHT STICK DOWN (the shipped default)." },
    { key = "bindmelee",     name = "Melee",            def = "0x0000",
      note = "Unbound = melee is RIGHT STICK CLICK, plus the swing gesture." },
    { key = "bindreload",    name = "Reload",           def = "0x0000",
      note = "Unbound = reload is the game's own button (right B), or the magazine gesture\n" ..
             "while Manual reload is on (the default)." },
    { key = "bindscope",     name = "Scope toggle",     def = "0x0000",
      note = "Unbound = the scope is on the LEFT TRIGGER. Binding a button keeps the trigger too." },
    { key = "binddpadshift", name = "D-pad shift",      def = "0x0000",
      note = "Hold to turn the left stick into the d-pad.\n" ..
             "Unbound = the shift is RIGHT STICK UP. Binding a button REPLACES the stick gesture." },
    { key = "mapfrom",       name = "Rebind: from",     def = "0x2000",
      note = "Press this button..." },
    { key = "mapto",         name = "Rebind: to",       def = "0x0200",
      note = "...and the game receives this one instead. Shipped: left X (which arrives as the\n" ..
             "crouch button) becomes equipment, since crouch moved onto the right stick." },
    { key = "mapmenuback",   name = "Menu: Back",       def = "0x4000",
      note = "Acts as Back while a menu is open. Gameplay binds pause automatically there." },
    { key = "grenadefrom",   name = "Grenade",          def = "0x0000",
      note = "The left grip belongs to the mod (the two-handed hold), so grenades moved.\n" ..
             "Unbound = grenades are on the LEFT TRIGGER whenever you are not gripping two-handed." },
}

-- Catalog lookup, so this panel shows the same defaults and tooltips as the main settings list
-- rather than a second copy that can drift out of step with the shipped catalog.
local function find_entry(key)
    if user_catalog == nil then return nil end
    for _, section in ipairs(user_catalog) do
        for _, e in ipairs(section.keys) do
            if e.key == key then return e end
        end
    end
    return nil
end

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

local function mask_label(v)
    local n = tonumber(v)
    if n == nil then return tostring(v) .. " (unreadable)" end
    n = math.floor(n)
    if n == 0 then return "not bound" end
    local nm = named_lookup(BTN_NAMES, n)
    if nm ~= nil then return string.format("%s  (0x%04X)", nm, n) end
    return string.format("0x%04X  (no standard name)", n)
end

local function draw_controls()
    print_text_block("Bind the mod's own actions to whatever buttons suit you. Changes save to " ..
                     "halo_vr_user.cfg and survive updates.")
    imgui.spacing()
    print_text_block("HOW TO REBIND:\n" ..
                     "  1. Press Rebind on a row.\n" ..
                     "  2. CLOSE THIS MENU -- controller input does not reach the mod while the " ..
                     "UEVR overlay is open, so nothing can be captured until you do.\n" ..
                     "  3. Press the button you want. It is recorded and does NOT fire in game.\n" ..
                     "  4. Reopen this menu to see it. An arm you never use expires on its own.")
    print_text_block("Captured rather than picked from a list on purpose: button names differ " ..
                     "between runtimes (on Quest the right controller's B arrives as 'X'), so " ..
                     "capturing what your controller really sends is the only reliable way.")
    imgui.spacing()

    if bind_capture ~= 0 then
        local waiting = bind_key
        for _, row in ipairs(BIND_ROWS) do
            if row.key == bind_key then waiting = row.name end
        end
        print_text_block(">>> ARMED: waiting for a button for \"" .. tostring(waiting) .. "\".\n" ..
                         ">>> CLOSE THIS MENU, then press the button you want.")
        if imgui.button("Cancel rebind") then
            fire("bind:capture=off")
            bind_capture = 0
        end
        imgui.spacing()
    end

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

    for _, row in ipairs(BIND_ROWS) do
        imgui.push_id("bind:" .. row.key)
        local cur = bind_value(row)
        local n = tonumber(cur)
        local warn = (n ~= nil and clash[math.floor(n)]) and "   [!] shared with another action" or ""
        imgui.text(string.format("%-16s %s%s", row.name, mask_label(cur), warn))
        if imgui.is_item_hovered() then
            local entry = find_entry(row.key)
            local tip = row.note
            if entry ~= nil and entry.desc ~= nil and entry.desc ~= "" then tip = entry.desc end
            imgui.set_tooltip(tip .. "\n\ncfg key: " .. row.key)
        end

        if imgui.small_button("Rebind") then
            fire("bind:capture=" .. row.key)
            bind_capture = 1
            bind_key = row.key
        end
        if imgui.is_item_hovered() then
            imgui.set_tooltip("Arm capture for " .. row.name ..
                              ".\nClose this menu, then press the button you want.")
        end

        imgui.same_line()
        if imgui.small_button("Unbind") then queue("user", row.key, "0x0000") end
        if imgui.is_item_hovered() then
            imgui.set_tooltip("Set this action to no button.\n" .. row.note)
        end

        if user_over[row.key] ~= nil or pending_user[row.key] ~= nil then
            imgui.same_line()
            if imgui.small_button("default") then queue("user", row.key, false) end
            if imgui.is_item_hovered() then
                imgui.set_tooltip("Back to the shipped binding (" .. mask_label(row.def) .. ")")
            end
        end
        imgui.spacing()
        imgui.pop_id()
    end

    imgui.spacing()
    print_text_block("Not sure what your controller sends? Turn on 'mapbtnlog' under Support " ..
                     "Diagnostics and every press is written to the UEVR log by mask.")
end

uevr.sdk.callbacks.on_draw_ui(function()
    local ok, err = pcall(function()
        refresh()
        -- Controls first: it is the panel a player comes looking for, and the one with a flow
        -- (arm -> close -> press) that should not be buried under two catalogs.
        if imgui.collapsing_header("Halo VR Controls (rebinding)") then
            imgui.indent(4)
            draw_controls()
            imgui.unindent(4)
        end
        if imgui.collapsing_header("Halo VR User Settings") then
            imgui.indent(4)
            draw_user()
            imgui.unindent(4)
        end
        if imgui.collapsing_header("Halo VR DEV Settings") then
            imgui.indent(4)
            draw_dev()
            imgui.unindent(4)
        end
        if imgui.collapsing_header("Halo VR Calibration") then
            imgui.indent(4)
            draw_calib()
            imgui.unindent(4)
        end        -- Experimental LAST, and top level rather than buried in User Settings. These features are
        -- off by default and change between releases, so they are a place you go deliberately --
        -- not something to scroll past while looking for a normal setting. Last because a player
        -- should meet the settled panels first.
        if imgui.collapsing_header("Halo VR Experimental") then
            imgui.indent(4)
            -- The panel's own warning, before any tier. Colour rather than weight: no bold font is
            -- exposed by this binding.
            --
            -- text_colored, NOT push_style_color around print_text_block. This draw runs inside a
            -- pcall (bottom of the file), and a throw between a push and its pop would be CAUGHT
            -- while the ImGui style stack stayed wound -- one leaked push per frame, which takes
            -- the rest of the overlay with it. text_colored owns no stack, so the hazard cannot
            -- exist. Short lines because it does not wrap.
            --
            -- LATENT, NOT OBSERVED. print_text_block has no throw path anyone has found:
            -- avail_cols() pcalls both its imgui calls and floors at 24 columns, and the wrap loop
            -- forces cut = cols when no space is found, so it always consumes and always
            -- terminates. This was briefly blamed for a 2026-09-20 report of Script UI and UEVR's
            -- own sections missing from the menu; that profile was down to FOUR files and a full
            -- reinstall is what fixed it. Do not re-cite this as a fix for that bug.
            imgui.text_colored("These features are WIP, and they very likely will break", 0xFF2288DD)
            imgui.text_colored("things or feel incomplete. Mainly here if anyone wants", 0xFF2288DD)
            imgui.text_colored("to have a preview.", 0xFF2288DD)
            imgui.spacing()
            draw_tier_sections(TIER_ORDER)
            imgui.unindent(4)
        end
    end)
    if not ok then
        imgui.text("halo_vr_settings.lua error: " .. tostring(err))
    end
end)
