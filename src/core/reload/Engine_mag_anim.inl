// core reload engine: THE MAGAZINE BY ANIMATION (halo_vr_reloads.json "magazine"; user 2026-11-13).
// Textual fragment, included by core/reload/ReloadEngine.cpp at namespace halo scope after the drawn hand's placement
// (hand_follow_publish); its functions live in the file's anonymous namespace and are declared near its top.
//
// Some magazines do not just leave the gun and arrive. The Needle Rifle throws its spent magazine up out of the top; the
// Fuel Rod's rods are lifted out by hand and dropped back in; the Spike Rifle's magazine IS its support grip and comes off
// downwards. Each is a stretch of the weapon's own reload animation, so the gun mesh is posed from that animation:
//
//   PLAYED by itself: the eject (the gun stays where it ends -- the port open -- until a magazine is in), the unlock (the
//     magazine pops out a little and waits for the hand), the insert (as a magazine seats), and the pull-out itself when
//     the eject button is pressed with the hand elsewhere (the magazine then falls).
//   SCRUBBED by the hand: the pull-out (the hand on the magazine, its motion projected onto the weapon's pull direction)
//     and the push-in (a magazine brought to where the pull ended is pushed back along it). Let go part way and it goes
//     back in, locked (user 2026-11-13); a push let go part way finishes and seats.
//
// THE MAGAZINE IN THE HAND RIDES THE ANIMATION while it is on the gun: the gun's own magazine part is hidden (as it is
// whenever the magazine is out), the hand's progress along the pull's line (gun frame) picks the animation time, the drawn
// magazine sits exactly where the animation has its part, and the drawn hand follows it. So a pulled magazine is, from the first touch, the reload machine's MagHeld -- a spent one (the count
// remembers what it held, and it goes back in as it was).
//
// HOW THE GUN IS POSED: the weapon's skeletal mesh ("Default", whose bones every visible part rides) is put in single-node
// mode on the sequence, play rate 0, and its time set each tick (the dev key animseqset did the same). Handing it back
// re-creates its animation blueprint. Only the local first-person gun is touched: nothing reaches the game simulation, so
// co-op partners see an ordinary reload.

namespace {

// ---- THE GUN'S SEQUENCES, BY NAME. One walk of the object array per name per session (a few ms), a miss retried after
// 30 s; a weapon's names are looked up when it comes into the hand, so the walk never lands in the middle of a reload.
struct MaSeq { std::string name; TrackedObject obj; float len = 0.0f; long long miss_at = 0; bool found = false; };
MaSeq s_ma_seqs[24];
int   s_ma_nseqs = 0;

// DEV: THE SEQUENCE'S OWN EVENTS (UAnimSequenceBase.Notifies), once when it is first found: time, name, the notify's class.
// The Needle Rifle's needles come out of their holes on effects the insert animation fires (user 2026-11-15), and their
// time is what ammoShowAt wants -- read off the game's data rather than by eye. Read-only reflection.
#if HALO_VR_DEV
API::FProperty* ma_prop_in(API::UStruct* s, const wchar_t* n) {
    for (int hop = 0; s != nullptr && hop < 8; s = s->get_super_struct(), ++hop) if (auto* p = s->find_property(n)) return p;
    return nullptr;
}
void ma_log_notifies(API::UObject* seq, const std::string& name) {
    if (!g_cfg.reload_vr_log || seq == nullptr) return;
    auto* prop = ma_prop_in(seq->get_class(), L"Notifies");
    if (prop == nullptr || prop->get_class() == nullptr || prop->get_class()->get_name() != L"ArrayProperty") return;
    auto* inner = static_cast<API::FArrayProperty*>(prop)->get_inner();
    if (inner == nullptr || inner->get_class() == nullptr || inner->get_class()->get_name() != L"StructProperty") return;
    auto* st = static_cast<API::FStructProperty*>(inner)->get_struct();
    if (st == nullptr) return;
    const int32_t stride = st->get_struct_size();
    auto* pt = ma_prop_in(st, L"LinkValue"); auto* pn = ma_prop_in(st, L"NotifyName");
    auto* po = ma_prop_in(st, L"Notify"); auto* ps = ma_prop_in(st, L"NotifyStateClass"); auto* pd = ma_prop_in(st, L"Duration");
    struct TArr { uint8_t* data; int32_t num; int32_t max; };
    const auto* a = reinterpret_cast<const TArr*>(reinterpret_cast<uint8_t*>(seq) + prop->get_offset());
    if (stride <= 0 || a->data == nullptr || a->num <= 0 || a->num > 256 || IsBadReadPtr(a->data, (size_t)a->num * (size_t)stride)) {
        API::get()->log_info("[Halo-CampE-UEVR] MAGANIM events of '%s': none", name.c_str());
        return;
    }
    for (int32_t i = 0; i < a->num; ++i) {
        const uint8_t* e = a->data + (size_t)i * (size_t)stride;
        const float t = pt ? *reinterpret_cast<const float*>(e + pt->get_offset()) : -1.0f;
        const float d = pd ? *reinterpret_cast<const float*>(e + pd->get_offset()) : 0.0f;
        std::wstring nm = pn ? reinterpret_cast<const API::FName*>(e + pn->get_offset())->to_string() : L"";
        std::wstring cls;
        for (auto* pp : {po, ps}) {
            if (pp == nullptr) continue;
            auto* obj = *reinterpret_cast<API::UObject* const*>(e + pp->get_offset());
            if (obj == nullptr || IsBadReadPtr(obj, sizeof(void*))) continue;
            auto* oc = (pp == ps) ? obj : static_cast<API::UObject*>(obj->get_class());
            if (oc != nullptr && oc->get_fname() != nullptr) cls += (cls.empty() ? L"" : L"/") + oc->get_fname()->to_string();
        }
        API::get()->log_info("[Halo-CampE-UEVR] MAGANIM event of '%s' at %.3f s (frame %d), %.3f s long: %ls [%ls]",
                             name.c_str(), t, (int)std::lround(t * 30.0f), d, nm.c_str(), cls.c_str());
    }
}
#else
void ma_log_notifies(API::UObject*, const std::string&) {}
#endif

API::UObject* ma_seq(const std::string& name, float* len) {
    if (len != nullptr) *len = 0.0f;
    if (name.empty()) return nullptr;
    const long long nowt = now_ticks();
    MaSeq* slot = nullptr;
    for (int i = 0; i < s_ma_nseqs; ++i) if (_stricmp(s_ma_seqs[i].name.c_str(), name.c_str()) == 0) { slot = &s_ma_seqs[i]; break; }
    if (slot != nullptr) {
        if (slot->found) { if (auto* o = slot->obj.get()) { if (len != nullptr) *len = slot->len; return o; } }
        else if (nowt - slot->miss_at < ms_to_ticks(30000)) return nullptr;
    } else {
        slot = &s_ma_seqs[s_ma_nseqs < 24 ? s_ma_nseqs++ : 23];
        *slot = MaSeq{};
        slot->name = name;
    }
    slot->found = false; slot->miss_at = nowt; slot->obj = TrackedObject{};
    auto* arr = API::get()->get_uobject_array();
    if (arr == nullptr) return nullptr;
    std::wstring want(name.begin(), name.end());
    for (auto& ch : want) ch = (wchar_t)towlower(ch);
    const auto t0 = std::chrono::steady_clock::now();
    const int32_t nn = arr->get_object_count();
    for (int32_t i = 0; i < nn; ++i) {
        auto* o = static_cast<API::UObject*>(arr->get_object(i));
        if (o == nullptr || IsBadReadPtr(o, sizeof(void*))) continue;
        if (!walk_is(o, s_wc_anim_seq)) continue;
        const auto* fn = o->get_fname();
        if (fn == nullptr) continue;
        std::wstring nm = fn->to_string();
        for (auto& ch : nm) ch = (wchar_t)towlower(ch);
        if (nm != want) continue;
        slot->obj.set_at(o, i); slot->found = true;
        if (auto* pl = o->get_property_data<float>(L"SequenceLength")) if (!IsBadReadPtr(pl, sizeof(float))) slot->len = *pl;
        API::get()->log_info("[Halo-CampE-UEVR] MAGANIM sequence '%s' found (%.2f s long) in %.1f ms", name.c_str(), slot->len, walk_ms_since(t0));
        ma_log_notifies(o, name);
        if (len != nullptr) *len = slot->len;
        return o;
    }
    API::get()->log_info("[Halo-CampE-UEVR] MAGANIM sequence '%s' is not loaded (%.1f ms): that part of this weapon's magazine "
                         "plays nothing until it is", name.c_str(), walk_ms_since(t0));
    return nullptr;
}

// ---- POSING THE GUN
TrackedObject s_ma_comp, s_ma_cur;
bool    s_ma_posed = false;
bool    s_rk_on = false;        // the gun is posed for the charge handle (chargeHandle.anim), not the magazine
uint8_t s_ma_tick_opt = 0xFF;   // the mesh's VisibilityBasedAnimTickOption before it was taken (0xFF = unread)
float   s_ma_t = 0.0f;          // the time it is posed at now

void ma_set_mode(API::UObject* comp, uint8_t mode) {
    auto* fn = comp->get_class() ? comp->get_class()->find_function(L"SetAnimationMode") : nullptr;
    if (fn == nullptr) return;
    alignas(16) uint8_t p[64] = {0};
    bool ok = true; const bool force = true;
    sm_put(fn, p, sizeof(p), L"InAnimationMode", &mode, 1, &ok);
    if (fn->find_property(L"bForceInitAnimScriptInstance") != nullptr) sm_put(fn, p, sizeof(p), L"bForceInitAnimScriptInstance", &force, 1, &ok);
    if (ok) fn->call(comp, p);
}

// THE GAME'S RELOAD, HELD OFF ACROSS THE HAND-BACK. Handing the gun back builds it a NEW animation instance, and the state
// hold (FirstPersonState held at idle while the game reloads underneath) was holding the old one: it ended "instance gone",
// or never began at all because the press came while the gun was posed ("no FirstPersonState on AnimSingleNodeInstance").
// So a magazine put back in quickly showed the rest of the game's reload (user 2026-11-14). The hold moves to the new
// instance, or begins now if the game is still reloading.
void ma_hold_after_release() {
    auto* animbp = reload_weapon_anim_instance();
    if (animbp == nullptr) return;
    if (s_sh_until != 0) {
        if (s_sh_inst.get() != animbp) {
            s_sh_inst.set(animbp);
            if (g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] MAGANIM the reload hold moves to the gun's new animation instance");
        }
        return;
    }
    if (am_game_reloading()) {
        if (g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] MAGANIM the game is still reloading as the gun is handed back: holding it off");
        reload_state_hold_begin();
    }
}
// THE AMMUNITION POSE ACROSS THE HAND-BACK. The new instance starts with PrimaryAmmunition_ExplicitFrame at 0 -- an empty
// gun -- and the game writes it only when its count changes, so after an insert the Needle Rifle showed no needles until
// the next shot (user 2026-11-14: "they all disappear once I've inserted the new mag"). Read on the old instance as the gun
// is first posed: on the Needle Rifle the frame IS the round count (FA: frame 15 at 15 rounds, each shot one less); on the
// pistols it is two-state (0 slide back, anything else forward). So the new instance is given what the game would write:
// the count shown now where the frame was the count, else the frame it had.
int32_t s_ma_frame_before = -1;   // the frame as the gun was first posed (-1 = none)
int     s_ma_rounds_before = -1;  // ...and the count shown then
int32_t* ma_ammo_frame_ptr() {
    auto* animbp = reload_weapon_anim_instance();
    if (animbp == nullptr) return nullptr;
    auto* p = animbp->get_property_data<int32_t>(L"PrimaryAmmunition_ExplicitFrame");
    return (p == nullptr || IsBadWritePtr(p, sizeof(int32_t))) ? nullptr : p;
}
int32_t ma_ammo_frame() { const int32_t* p = ma_ammo_frame_ptr(); return p != nullptr ? *p : -1; }
int ma_shown_rounds() { return s_am_have ? s_am.loaded() : held_rounds(); }
void ma_ammo_frame_restore() {
    int32_t* p = ma_ammo_frame_ptr();
    if (p == nullptr || *p != 0 || s_ma_frame_before < 0 || s_true_empty) return;
    // A SLIDE LOCKED BACK waiting for its rack owns this value (0 = back, slide_update writes it every tick). Taken for a count
    // -- the empty Magnum read frame 0 at 0 rounds -- the seated count closed the slide for a tick and the lock threw it
    // back open (user 2026-11-15: "after the Insert on Empty anim plays, the slide blips closed for a frame or so").
    if (s_sl_lock_pending && !s_sl_rack_done && !s_sl_fwd_empty) return;
    const bool counts = s_ma_frame_before == s_ma_rounds_before;
    const int now = ma_shown_rounds();
    const int32_t f = counts ? (int32_t)now : s_ma_frame_before;
    if (f <= 0) return;
    *p = f;
    if (g_cfg.reload_vr_log)
        API::get()->log_info("[Halo-CampE-UEVR] MAGANIM ammunition frame %d on the new animation (%s; it was %d at %d rounds)",
                             (int)f, counts ? "the count" : "as it was", (int)s_ma_frame_before, s_ma_rounds_before);
}
#if HALO_VR_DEV
long long s_ma_frame_watch_until = 0;
int32_t s_ma_frame_last = -2;
#endif

// ---- THE GUN'S BODY HELD IN THE HAND (halo_vr_reloads.json bodyBone). Posed from a raw animation the gun loses what its
// animation blueprint does to it, and the Magnum sank ~7 cm in the hand the moment a push began, coming back only when the
// gun was handed back (user 2026-11-15): in the game its mesh rides 6.49 cm up from the weapon marker (FPANIM findings;
// not in its skeleton, mesh or Blueprint), and its reload moves the body 2.5 cm more. So the named bone is read as the
// game's animation has it the moment the gun is first posed, and every posed tick the mesh is moved (its relative
// transform, about its parent) so that bone is back there: D = rest * inverse(posed), in the component's frame. The parts
// keep moving relative to the body exactly as the animation has them.
// THE FIRST TICK OF A POSE (user 2026-11-15: "the one-tick dip still does show"): the posed bone lands a tick after its
// animation and time are set, so the tick that poses the gun reads the OLD pose and measured D as identity -- and that
// frame drew the gun sunk. A tick that has just set a new animation does not measure: it applies the D last measured for
// this weapon and animation (kept for the session), or holds the D it already has. Only the first pose of a weapon's
// animation in a session can still dip -- and since the measurements are kept on disk too (halo_vr_bodylock.txt, user
// 2026-11-15: "make it persist between launches"), only the very first pose of a weapon's animation ever can.
// Everything that reads the gun's component as "the gun's frame" (the magazine's line and rest, the hand on the
// magazine, the rack grip) takes D back out, so their frame is the one the gun had before it was posed.
API::FName s_mb_bone{};
bool   s_mb_on = false, s_mb_d_ok = false, s_mb_said = false;
XformD s_mb_rest{};
double s_mb_r0_loc[3] = {0.0, 0.0, 0.0}, s_mb_r0_rot[3] = {0.0, 0.0, 0.0};
QD     s_mb_dq{0.0, 0.0, 0.0, 1.0};
double s_mb_dt[3] = {0.0, 0.0, 0.0};
int    s_mb_stale = 0;              // ticks left before the bones show the animation just set (they lag; 2 to be sure)
int    s_mb_settle = 0;             // ticks left after a hand-back for the bones to return before the mesh goes back
TrackedObject s_mb_settle_comp;     // the mesh handed back, while it settles
uint64_t s_mb_ticked = ~0ull;       // s_engine_tick of the lock's last tick: once an engine tick
int    s_mb_logged = 0;             // dev: the first measurements of a posing, logged
std::string s_mb_key;               // weapon/animation the lock is measured for now
struct MbSeen { std::string key; QD dq; double dt[3]; };
MbSeen s_mb_seen[16];
int    s_mb_nseen = 0;
// ON DISK: halo_vr_bodylock.txt beside halo_vr_reloads.json, a cache the mod writes, not a setting. Read once, the first
// time the lock needs it; written when a posing ends with a measurement that changed (never per tick). A stale entry (a
// game update moved the bone) costs one tick: the next tick measures and the file is rewritten. Deleting it is safe.
bool   s_mb_loaded = false, s_mb_dirty = false;
void mb_seen_path(char* out, size_t n) {
    out[0] = 0;
    if (s_rw_path[0] == 0) return;
    strncpy_s(out, n, s_rw_path, _TRUNCATE);
    char* slash = strrchr(out, '\\');
    if (slash == nullptr) { out[0] = 0; return; }
    *(slash + 1) = 0;
    strncat_s(out, n, "halo_vr_bodylock.txt", _TRUNCATE);
}
void mb_seen_load() {
    if (s_mb_loaded) return;
    s_mb_loaded = true;
    char path[MAX_PATH]; mb_seen_path(path, sizeof(path));
    std::string text;
    if (path[0] == 0 || !rw_read_file(path, text)) return;
    // Files written before "bodylock v2" kept each range's LAST measurement, the wrong one (see s_mb_kept): ignored, and
    // rewritten at the next hand-back.
    if (text.find("bodylock v2") == std::string::npos) { s_mb_dirty = true; return; }
    std::size_t at = 0;
    int n = 0;
    while (at < text.size() && s_mb_nseen < 16) {
        std::size_t nl = text.find('\n', at); if (nl == std::string::npos) nl = text.size();
        const std::string line = text.substr(at, nl - at);
        at = nl + 1;
        if (line.empty() || line[0] == '#') continue;
        char key[256] = {0};
        double v[7];
        if (sscanf_s(line.c_str(), "%255s %lf %lf %lf %lf %lf %lf %lf", key, (unsigned)sizeof(key), &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6]) != 8) continue;
        bool ok = true; for (double x : v) if (!std::isfinite(x)) ok = false;
        if (!ok) continue;
        MbSeen& e = s_mb_seen[s_mb_nseen++];
        e.key = key; e.dq = QD{v[0], v[1], v[2], v[3]}; e.dt[0] = v[4]; e.dt[1] = v[5]; e.dt[2] = v[6];
        ++n;
    }
    if (g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] MAGANIM body lock: %d correction(s) from the last launches", n);
}
void mb_seen_save() {
    if (!s_mb_dirty) return;
    s_mb_dirty = false;
    char path[MAX_PATH]; mb_seen_path(path, sizeof(path));
    if (path[0] == 0) return;
    std::string o = "# halo_vr_bodylock.txt -- written by the mod, NOT a setting: how far each gun is moved to keep its body\r\n"
                    "# in the hand while posed from its own animation (bodyBone). Safe to delete; it is measured again.\r\n"
                    "# bodylock v2: the first measurement of each posing.\r\n";
    char b[400];
    for (int i = 0; i < s_mb_nseen; ++i) {
        const MbSeen& e = s_mb_seen[i];
        sprintf_s(b, sizeof(b), "%s %.6f %.6f %.6f %.6f %.4f %.4f %.4f\r\n", e.key.c_str(), e.dq.x, e.dq.y, e.dq.z, e.dq.w, e.dt[0], e.dt[1], e.dt[2]);
        o += b;
    }
    if (!rw_replace_file(path, o)) API::get()->log_info("[Halo-CampE-UEVR] MAGANIM body lock: could not write %s", path);
}
// This weapon and animation, else another animation of the same weapon: most of the Magnum's D is its blueprint's
// constant lift, so a sibling's is far nearer than nothing.
const MbSeen* mb_seen_find(const std::string& k) {
    mb_seen_load();
    for (int i = 0; i < s_mb_nseen; ++i) if (s_mb_seen[i].key == k) return &s_mb_seen[i];
    const std::size_t slash = k.find('/');
    if (slash == std::string::npos) return nullptr;
    for (int i = s_mb_nseen - 1; i >= 0; --i)
        if (s_mb_seen[i].key.compare(0, slash + 1, k, 0, slash + 1) == 0) return &s_mb_seen[i];
    return nullptr;
}
void mb_seen_keep(const std::string& k, const QD& dq, const double dt[3]) {
    mb_seen_load();
    MbSeen* e = nullptr;
    for (int i = 0; i < s_mb_nseen; ++i) if (s_mb_seen[i].key == k) e = &s_mb_seen[i];
    if (e == nullptr) { e = &s_mb_seen[s_mb_nseen < 16 ? s_mb_nseen++ : 15]; e->key.clear(); }
    // Changed enough to be worth the disk: new, or 0.1 cm / ~0.1 deg from what is kept (the start of a range measures a
    // little differently each time; a write per reload for that would be noise).
    const bool changed = e->key != k || std::fabs(e->dt[0] - dt[0]) > 0.1 || std::fabs(e->dt[1] - dt[1]) > 0.1 ||
                         std::fabs(e->dt[2] - dt[2]) > 0.1 || std::fabs(e->dq.x * dq.x + e->dq.y * dq.y + e->dq.z * dq.z + e->dq.w * dq.w) < 0.999999;
    if (changed) s_mb_dirty = true;
    e->key = k; e->dq = dq; for (int i = 0; i < 3; ++i) e->dt[i] = dt[i];
}
// The animation just set (ma_pose): the next lock tick applies what is known rather than measuring a stale bone.
// TWO TICKS, NOT ONE (user 2026-11-15, after the first-tick fix: "a jitter when it starts, where the pistol might be going
// back instead of down for a frame"): the freshly made single-node instance may not show the new animation on the first
// tick after it either, and a measurement taken then moved the gun by a wrong correction for a tick.
// THE CACHE HOLDS A POSING'S FIRST MEASUREMENT, because the stale ticks it covers are a posing's first ticks. It used
// to be overwritten every tick, so it ended up holding the correction at the END of the range -- on the Magnum's empty
// reload ~2.5 cm away from the start's (mostly back), applied for the two stale ticks of the next push: the "back for a
// frame" jitter.
bool s_mb_kept = false;
void ma_body_new_anim(const std::string& anim) { s_mb_stale = 2; s_mb_kept = false; s_mb_key = weapon_key() + "/" + anim; s_mb_ticked = ~0ull; }
// The mesh's relative transform R0 * D (its relative scale is 1 on these guns).
void ma_body_apply_d(API::UObject* comp, const QD& dq, const double dt[3]) {
    // Unchanged (a still pull, a held frame): the mesh already sits there, so no engine call. 0.005 cm / ~0.01 deg.
    if (s_mb_d_ok && std::fabs(s_mb_dt[0] - dt[0]) < 0.005 && std::fabs(s_mb_dt[1] - dt[1]) < 0.005 && std::fabs(s_mb_dt[2] - dt[2]) < 0.005 &&
        std::fabs(s_mb_dq.x * dq.x + s_mb_dq.y * dq.y + s_mb_dq.z * dq.z + s_mb_dq.w * dq.w) > 0.99999998)
        return;
    const QD q0 = rot_to_qd(s_mb_r0_rot);
    const QD q = qd_mul(q0, dq);
    double o[3]; qd_rot(q0, dt, o);
    const double loc[3] = {s_mb_r0_loc[0] + o[0], s_mb_r0_loc[1] + o[1], s_mb_r0_loc[2] + o[2]};
    float pd = 0.0f, yd = 0.0f, rd = 0.0f;
    quat_to_rotator((float)q.x, (float)q.y, (float)q.z, (float)q.w, &pd, &yd, &rd);
    const double rot[3] = {pd, yd, rd};
    np_set_rel(comp, loc, rot);
    s_mb_dq = dq; for (int i = 0; i < 3; ++i) s_mb_dt[i] = dt[i];
    s_mb_d_ok = true;
}
// The body bone's correction for the bones as they are now: D = rest * inverse(now).
bool mb_measure(API::UObject* comp, QD* dq, double dt[3], XformD* bone) {
    XformD p{};
    if (!sp_socket_component(comp, s_mb_bone, &p)) return false;
    const QD qr{s_mb_rest.qx, s_mb_rest.qy, s_mb_rest.qz, s_mb_rest.qw}, qp{p.qx, p.qy, p.qz, p.qw};
    *dq = qd_mul(qr, qd_conj(qp));
    const double tp[3] = {p.tx, p.ty, p.tz};
    double rt[3]; qd_rot(*dq, tp, rt);
    const double rest_t[3] = {s_mb_rest.tx, s_mb_rest.ty, s_mb_rest.tz};
    for (int i = 0; i < 3; ++i) { dt[i] = rest_t[i] - rt[i]; if (!std::isfinite(dt[i])) return false; }
    if (bone != nullptr) *bone = p;
    return true;
}
// The bone where the game's own animation had it when the posing began: the bones have not taken the new animation yet
// (or have already gone back to the game's), so the drawn gun needs no correction this frame. 0.2 cm / ~0.5 deg.
bool mb_at_rest(const XformD& p) {
    const double dx = p.tx - s_mb_rest.tx, dy = p.ty - s_mb_rest.ty, dz = p.tz - s_mb_rest.tz;
    const double dot = std::fabs(p.qx * s_mb_rest.qx + p.qy * s_mb_rest.qy + p.qz * s_mb_rest.qz + p.qw * s_mb_rest.qw);
    return dx * dx + dy * dy + dz * dz < 0.04 && dot > 0.99999;
}
// The mesh back where it sat, now: the end of a settle, or a new posing that must read its rest from the mesh unmoved.
void mb_settle_finish() {
    if (auto* c = s_mb_settle_comp.get()) np_set_rel(c, s_mb_r0_loc, s_mb_r0_rot);
    s_mb_settle = 0; s_mb_settle_comp = TrackedObject{}; s_mb_d_ok = false;
}
void ma_body_begin(API::UObject* comp) {
    mb_settle_finish();
    s_mb_on = false; s_mb_d_ok = false; s_mb_said = false; s_mb_logged = 0;
    for (int i = 0; i < 3; ++i) s_mb_dt[i] = 0.0;
    const std::string& b = rw_held().body_bone;
    if (b.empty() || comp == nullptr) return;
    const std::wstring wb(b.begin(), b.end());
    s_mb_bone = make_fname(wb.c_str());
    auto* pl = comp->get_property_data<double>(L"RelativeLocation");
    auto* pr = comp->get_property_data<double>(L"RelativeRotation");
    if (pl == nullptr || pr == nullptr || IsBadReadPtr(pl, 24) || IsBadReadPtr(pr, 24)) return;
    if (!sp_socket_component(comp, s_mb_bone, &s_mb_rest)) {
        API::get()->log_info("[Halo-CampE-UEVR] MAGANIM body lock: no bone '%s' on this gun -- bodyBone names the wrong bone", b.c_str());
        return;
    }
    for (int i = 0; i < 3; ++i) { s_mb_r0_loc[i] = pl[i]; s_mb_r0_rot[i] = pr[i]; }
    s_mb_on = true;
}
// ONCE AN ENGINE TICK while the gun is posed (ma_tick), not only when a pose time is set: the bones take a new animation a
// tick or two after it is set, and a magazine gripped and held still sets no time, so the lock has to follow them anyway.
void ma_body_tick(API::UObject* comp) {
    if (!s_mb_on || comp == nullptr) return;
    if (s_mb_ticked == (uint64_t)s_engine_tick) return;
    s_mb_ticked = (uint64_t)s_engine_tick;
    if (s_mb_stale > 0) {
        --s_mb_stale;
        // THE BONES STILL SHOW THE GAME'S POSE on the tick the animation is set: the known correction applied then moved
        // the whole gun ~7 cm for a frame (the Magnum: its magazine drawn off the well as it was grabbed, and the copy in
        // the hand placed from there the frame after; user 2026-11-28, "a magazine flashing visible ... 1 frame, probably
        // 2"). No correction until the bone has left where the game had it.
        XformD now{}; QD mdq{}; double mdt[3];
        if (mb_measure(comp, &mdq, mdt, &now) && mb_at_rest(now)) {
            const QD id{0.0, 0.0, 0.0, 1.0}; const double zero[3] = {0.0, 0.0, 0.0};
            ma_body_apply_d(comp, id, zero);
            return;
        }
        if (const MbSeen* e = mb_seen_find(s_mb_key)) ma_body_apply_d(comp, e->dq, e->dt);
        return;   // nothing known: the D it has (identity on a first pose) stands for these ticks
    }
    QD dq{}; double dt[3];
    if (!mb_measure(comp, &dq, dt, nullptr)) return;
#if HALO_VR_DEV
    // The first measurements of a posing against what was applied before them: a correction that jumps here is the jitter.
    if (g_cfg.reload_vr_log && s_mb_logged < 4) {
        ++s_mb_logged;
        API::get()->log_info("[Halo-CampE-UEVR] MAGANIM body lock measured (%.2f %.2f %.2f) cm, applied before (%.2f %.2f %.2f) [%s]",
                             dt[0], dt[1], dt[2], s_mb_dt[0], s_mb_dt[1], s_mb_dt[2], s_mb_key.c_str());
    }
#endif
    ma_body_apply_d(comp, dq, dt);
    if (!s_mb_kept) { s_mb_kept = true; mb_seen_keep(s_mb_key, dq, dt); }
    const double cm = std::sqrt(dt[0] * dt[0] + dt[1] * dt[1] + dt[2] * dt[2]);
    if (!s_mb_said && g_cfg.reload_vr_log && cm > 0.05) {
        s_mb_said = true;
        const double deg = 2.0 * std::acos((std::min)(1.0, std::fabs(dq.w))) * 57.29578;
        API::get()->log_info("[Halo-CampE-UEVR] MAGANIM body lock: the gun moved %.1f cm and %.0f deg to keep %s where the game's animation had it",
                             cm, deg, rw_held().body_bone.c_str());
    }
}
// HANDED BACK: the bones keep the posed pose for a tick or two, so putting the mesh back at once drew the gun ~7 cm off
// for a frame, the other way (and with the hand's magazine copy still drawn in the well: two magazines, one off it). The
// correction follows the bones until the body bone is back where the game had it, three ticks at most (ma_body_settle_tick).
void ma_body_end(API::UObject* comp) {
    if (s_mb_on && comp != nullptr) {
        if (s_mb_d_ok) { s_mb_settle = 3; s_mb_settle_comp.set(comp); }
        else np_set_rel(comp, s_mb_r0_loc, s_mb_r0_rot);
    }
    s_mb_on = false;
    if (s_mb_settle == 0) s_mb_d_ok = false;
    mb_seen_save();   // once a posing, and only if a measurement changed
}
void ma_body_settle_tick() {
    if (s_mb_settle <= 0) return;
    auto* comp = s_mb_settle_comp.get();
    --s_mb_settle;
    XformD now{}; QD dq{}; double dt[3];
    // Out of ticks, another weapon in the hand, or the bone back where the game had it: the mesh goes back now.
    if (comp == nullptr || comp != reload_weapon_default_comp() || s_mb_settle == 0 || !mb_measure(comp, &dq, dt, &now) || mb_at_rest(now)) {
        mb_settle_finish();
        return;
    }
    ma_body_apply_d(comp, dq, dt);
}
// THE LOCK AGAIN AT DRAW TIME (reload_body_frame, from the stereo view callback). Everything above runs in the engine's
// pre-tick, BEFORE the world ticks and the gun's animation is evaluated, so the bones it reads are the previous frame's.
// The frame that first shows the new animation (or the game's again, after a hand-back) was therefore always drawn with a
// correction one frame old: the gun jumped for a frame on the grab and on the let-go (user 2026-11-28, headset video:
// "the pistol itself jitters and lowers for a frame, and then when I let go it does the same thing again"). The headless
// trace that passed the pre-tick fix sampled in the same pre-tick, so it could not see this. Here the bones are the
// ones about to be drawn, so the measured D is exact: identity while they still show the game's pose, the full
// correction from the frame they take the new one, and back to identity as they return. reloadbodyrender=0: off.
void ma_body_render_frame() {
    if (g_cfg.reload_body_render == 0) return;
    API::UObject* comp = nullptr;
    if (s_mb_on && s_ma_posed) comp = s_ma_comp.get();
    else if (s_mb_settle > 0) comp = s_mb_settle_comp.get();
    if (comp == nullptr) return;
    XformD now{}; QD dq{}; double dt[3];
    if (!mb_measure(comp, &dq, dt, &now)) return;
    if (!s_mb_on && mb_at_rest(now)) { mb_settle_finish(); return; }   // handed back and the bones are home
    ma_body_apply_d(comp, dq, dt);
}
// The gun's world frame as it was before the lock moved it: gx * inverse(D).
void ma_body_uncomp(XformD* gx) {
    if (!s_mb_d_ok || gx == nullptr) return;
    const QD di = qd_conj(s_mb_dq);
    double ti[3]; qd_rot(di, s_mb_dt, ti);
    const QD gq{gx->qx, gx->qy, gx->qz, gx->qw};
    const double sc = gx->sx > 1e-6 ? gx->sx : 1.0;
    const double l[3] = {-ti[0] * sc, -ti[1] * sc, -ti[2] * sc};
    double o[3]; qd_rot(gq, l, o);
    gx->tx += o[0]; gx->ty += o[1]; gx->tz += o[2];
    const QD q = qd_mul(gq, di);
    gx->qx = q.x; gx->qy = q.y; gx->qz = q.z; gx->qw = q.w;
}
// A point of the posed mesh (component space) in that same frame: D * p.
void ma_body_apply_point(double p[3]) {
    if (!s_mb_d_ok) return;
    double r[3]; qd_rot(s_mb_dq, p, r);
    for (int i = 0; i < 3; ++i) p[i] = r[i] + s_mb_dt[i];
}

void ma_freeze_ammo_parts(const std::vector<std::string>& names, API::UObject* mesh);   // the parts that show the rounds (below)
void ma_unfreeze_ammo_parts(const char* why);
long long s_ma_released_tick = -100;   // s_engine_tick of the last hand-back: a new posing waits for the bones to catch up
void ma_release(const char* why) {
    if (!s_ma_posed) return;
    s_ma_released_tick = (long long)s_engine_tick;
    ma_body_end(s_ma_comp.get());   // the mesh back where it sat
    if (auto* c = s_ma_comp.get()) {
        ma_set_mode(c, 0);   // EAnimationMode::AnimationBlueprint: the game's own again
        if (s_ma_tick_opt != 0xFF) { alignas(16) uint8_t p[64] = {0}; p[0] = s_ma_tick_opt; c->call_function(L"SetVisibilityBasedAnimTickOption", p); }
        // Both act on the gun IN THE HAND (reload_weapon_anim_instance). After a swap that is another weapon: its draw
        // would be held off and the old gun's ammunition pose written onto it (an empty pistol's slide driven forward).
        if (reload_weapon_default_comp() == c) {
            if (!s_ma_switching_off) ma_hold_after_release();
            ma_ammo_frame_restore();
        }
#if HALO_VR_DEV
        if (g_cfg.reload_vr_log) { s_ma_frame_watch_until = now_ticks() + ms_to_ticks(4000); s_ma_frame_last = -2; }
#endif
    }
    ma_unfreeze_ammo_parts("the gun went back to its own animation");   // which shows the count again
    s_ma_posed = false; s_ma_comp = TrackedObject{}; s_ma_cur = TrackedObject{}; s_ma_tick_opt = 0xFF;
    s_ma_frame_before = -1; s_ma_rounds_before = -1;   // belongs to this posing only
    if (g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] MAGANIM gun handed back to its animation (%s)", why);
}

bool ma_pose(const rw::AnimRange& r, float t) {
    float len = 0.0f;
    auto* seq = ma_seq(r.anim, &len);
    auto* comp = reload_weapon_default_comp();
    if (seq == nullptr || comp == nullptr) return false;
    if (len > 0.0f) t = std::clamp(t, 0.0f, len);
    if (s_ma_posed && s_ma_comp.get() != comp) ma_release("the weapon's mesh changed");
    if (!s_ma_posed || s_ma_cur.get() != seq) {
        if (!s_ma_posed) {
            s_ma_frame_before = ma_ammo_frame(); s_ma_rounds_before = ma_shown_rounds();
            if (!s_rk_on) ma_freeze_ammo_parts(rw_held().mag.ammo_parts, comp);   // as the game shows them now; a rack leaves them
            auto* po = comp->get_property_data<uint8_t>(L"VisibilityBasedAnimTickOption");
            s_ma_tick_opt = (po != nullptr && !IsBadReadPtr(po, 1)) ? *po : 0xFF;
            // Posed whether or not the mesh itself is drawn: the visible parts ride its bones.
            { alignas(16) uint8_t p[64] = {0}; p[0] = 0; comp->call_function(L"SetVisibilityBasedAnimTickOption", p); }
            ma_body_begin(comp);    // the body as the game's animation has it, before that animation is taken away
            ma_set_mode(comp, 1);   // EAnimationMode::AnimationSingleNode
        }
        { alignas(16) uint8_t p[64] = {0}; *reinterpret_cast<API::UObject**>(p) = seq; comp->call_function(L"SetAnimation", p); }
        { alignas(16) uint8_t p[64] = {0}; comp->call_function(L"SetPlayRate", p); }   // 0: the time is ours
        ma_body_new_anim(r.anim);
        s_ma_comp.set(comp); s_ma_cur.set(seq); s_ma_posed = true;
        if (g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] MAGANIM gun posed from '%s' (%.2f s long)", r.anim.c_str(), len);
    }
    alignas(16) uint8_t p[64] = {0};
    *reinterpret_cast<float*>(p) = t;
    p[4] = 0;   // bFireNotifies: no; the game's reload sounds come from its simulation, not from notifies
    comp->call_function(L"SetPosition", p);
    s_ma_t = t;
    ma_body_tick(comp);
    return true;
}

// ---- THE MAGAZINE PART AND THE GUN'S FRAME
// The weapon's own magazine component (the one the out-of-gun hide takes), found by the same name rule, memoised per
// weapon actor.
API::UObject* ma_mag_comp() {
    if (auto* h = s_mag_hidden.get()) return h;
    static API::UObject* s_actor = nullptr; static TrackedObject s_comp; static long long s_at = 0;
    auto* actor = fp_weapon_actor();
    if (actor == nullptr || g_cfg.mag_hide_name[0] == 0) return nullptr;
    const long long nowt = now_ticks();
    if (actor == s_actor) { if (auto* c = s_comp.get()) return c; if (nowt - s_at < ms_to_ticks(1000)) return nullptr; }
    s_actor = actor; s_at = nowt; s_comp = TrackedObject{};
    std::wstring want;
    for (const char* q = g_cfg.mag_hide_name; *q != 0; ++q) want.push_back((wchar_t)towlower((unsigned char)*q));
    weapon_components([&](API::UObject* c) {
        const auto* fn = c->get_fname();
        std::wstring nm = (fn != nullptr) ? fn->to_string() : L"";
        std::wstring cl = class_name_of(c);
        for (auto& ch : nm) ch = (wchar_t)towlower(ch);
        for (auto& ch : cl) ch = (wchar_t)towlower(ch);
        const std::wstring mesh = comp_mesh_lname(c);
        const bool mega = (want == L"magazine") && mesh.find(L"megazine") != std::wstring::npos;
        if (cl.find(want) == std::wstring::npos && nm.find(want) == std::wstring::npos && mesh.find(want) == std::wstring::npos && !mega) return true;
        s_comp.set(c);
        return false;
    });
    return s_comp.get();
}
bool ma_mag_world(Vec3* p, Quat* q) {
    auto* mc = ma_mag_comp();
    if (mc == nullptr) return false;
    Vec3 r{};
    if (!call_ret_vec3(mc, L"K2_GetComponentLocation", p)) return false;
    if (q != nullptr) { if (!call_ret_vec3(mc, L"K2_GetComponentRotation", &r)) return false; *q = rotator_to_quat(r.x, r.y, r.z); }
    return true;
}
bool ma_gun_world(XformD* gx) {
    auto* g = reload_weapon_default_comp();
    if (g == nullptr || !sc_component_world(g, gx)) return false;
    ma_body_uncomp(gx);   // the frame the gun had before the body lock moved it
    return true;
}
Vec3 ma_gun_vec(const XformD& gx, const float v[3]) {   // cm in the gun's frame -> world
    const double sc = gx.sx > 1e-6 ? gx.sx : 1.0;
    const double l[3] = {v[0] * sc, v[1] * sc, v[2] * sc};
    double o[3]; qd_rot(QD{gx.qx, gx.qy, gx.qz, gx.qw}, l, o);
    return Vec3{(float)o[0], (float)o[1], (float)o[2]};
}

// THE MAGAZINE AT REST, in the gun's frame: taken before the gun is first posed, so the well (and the mouth a pushed
// magazine starts from) stays where the magazine sits in a loaded gun while the animation throws the part elsewhere.
bool   s_ma_rest_ok = false;
double s_ma_rest_p[3] = {0.0, 0.0, 0.0};
QD     s_ma_rest_q{0.0, 0.0, 0.0, 1.0};
std::string s_ma_rest_weapon;
bool ma_capture_rest() {
    XformD gx{}; Vec3 mp{}; Quat mq{};
    if (!ma_gun_world(&gx) || !ma_mag_world(&mp, &mq)) return false;
    const QD gq{gx.qx, gx.qy, gx.qz, gx.qw}, gi = qd_conj(gq);
    const double sc = gx.sx > 1e-6 ? gx.sx : 1.0;
    const double d[3] = {mp.x - gx.tx, mp.y - gx.ty, mp.z - gx.tz};
    double l[3]; qd_rot(gi, d, l);
    for (int i = 0; i < 3; ++i) s_ma_rest_p[i] = l[i] / sc;
    s_ma_rest_q = qd_mul(gi, QD{mq.x, mq.y, mq.z, mq.w});
    s_ma_rest_ok = true; s_ma_rest_weapon = weapon_key();
    return true;
}
bool ma_rest_world(Vec3* p, Quat* q) {
    XformD gx{};
    if (!s_ma_rest_ok || !ma_gun_world(&gx)) return false;
    const float l[3] = {(float)s_ma_rest_p[0], (float)s_ma_rest_p[1], (float)s_ma_rest_p[2]};
    const Vec3 o = ma_gun_vec(gx, l);
    *p = Vec3{(float)gx.tx + o.x, (float)gx.ty + o.y, (float)gx.tz + o.z};
    if (q != nullptr) { const QD w = qd_mul(QD{gx.qx, gx.qy, gx.qz, gx.qw}, s_ma_rest_q); *q = Quat{(float)w.x, (float)w.y, (float)w.z, (float)w.w}; }
    return true;
}

// A world point in the gun's frame (unscaled cm, as pullOut and the rest) and back. Everything the hand does to a magazine
// still on the gun is measured here, not in the world: the gun hand moves while the other pulls, and a world line taken as
// the pull began was out of true by however far the gun had turned since ("iffy projection", user 2026-11-14).
bool ma_world_to_gun(const Vec3& w, double l[3]) {
    XformD gx{};
    if (!ma_gun_world(&gx)) return false;
    const QD gi = qd_conj(QD{gx.qx, gx.qy, gx.qz, gx.qw});
    const double sc = gx.sx > 1e-6 ? gx.sx : 1.0;
    const double d[3] = {w.x - gx.tx, w.y - gx.ty, w.z - gx.tz};
    qd_rot(gi, d, l);
    for (int i = 0; i < 3; ++i) l[i] /= sc;
    return true;
}
bool ma_gun_to_world(const double l[3], Vec3* w) {
    XformD gx{};
    if (!ma_gun_world(&gx)) return false;
    const float f[3] = {(float)l[0], (float)l[1], (float)l[2]};
    const Vec3 o = ma_gun_vec(gx, f);
    *w = Vec3{(float)gx.tx + o.x, (float)gx.ty + o.y, (float)gx.tz + o.z};
    return true;
}

// ---- PARTS HIDDEN AT THE EJECT'S END (hideOnEjectEnd): the components riding those sockets.
TrackedObject s_ma_hid[8];
int s_ma_nhid = 0;
// Hides the components riding the named sockets into `slots` (cap entries); the number hidden.
int ma_hide_by_socket(const std::vector<std::string>& names, TrackedObject* slots, int cap, int* used) {
    int n = 0;
    weapon_components([&](API::UObject* c) {
        if (*used >= cap) return false;
        auto* sock = c->get_property_data<API::FName>(L"AttachSocketName");
        if (sock == nullptr || IsBadReadPtr(sock, sizeof(API::FName))) return true;
        const std::wstring s = sock->to_string();
        for (const std::string& want : names) {
            const std::wstring w(want.begin(), want.end());
            if (_wcsicmp(s.c_str(), w.c_str()) != 0) continue;
            mag_set_visible(c, false);
            slots[(*used)++].set(c); ++n;
            break;
        }
        return true;
    });
    return n;
}
// ---- THE PARTS THAT SHOW THE ROUNDS (ammoParts): FROZEN as the game showed them while the gun is posed. Each is taken off
// its socket onto the mesh itself, keeping its world transform (so whatever the ammunition pose did to it -- a spent
// needle gone -- stays), and the raw animation can no longer bring it back. Put back on its socket, with the relative
// transform it had there, at the insert's ammoShowAt or when the gun goes back to its own animation.
// (A weapon with a bodyBone too would carry them by the body lock's move; none has both.)
struct MaFrozen { TrackedObject c, parent; API::FName socket{}; double loc[3], rot[3], scl[3]; };
MaFrozen s_ma_frz[24];
int s_ma_nfrz = 0;
bool s_ma_frz_fresh = false;   // the magazine going in is a fresh one: its parts come back at the insert's effects
void ma_set_rel_scale(API::UObject* c, const double s[3]) {
    for (const wchar_t* fn : {L"SetRelativeScale3D", L"K2_SetRelativeScale3D"}) {
        if (auto* f = sc_fn(c, fn)) {
            alignas(16) uint8_t p[RIG_PARAM_BUF] = {0}; bool ok = true;
            sm_put(f, p, sizeof(p), L"NewScale3D", s, 24, &ok);
            if (ok) { f->call(c, p); return; }
        }
    }
}
void ma_freeze_ammo_parts(const std::vector<std::string>& names, API::UObject* mesh) {
    if (names.empty() || s_ma_nfrz > 0 || mesh == nullptr) return;
    int n = 0;
    weapon_components([&](API::UObject* c) {
        if (s_ma_nfrz >= 24) return false;
        auto* sock = c->get_property_data<API::FName>(L"AttachSocketName");
        auto** par = c->get_property_data<API::UObject*>(L"AttachParent");
        auto* pl = c->get_property_data<double>(L"RelativeLocation");
        auto* pr = c->get_property_data<double>(L"RelativeRotation");
        auto* ps = c->get_property_data<double>(L"RelativeScale3D");
        if (sock == nullptr || par == nullptr || pl == nullptr || pr == nullptr || ps == nullptr ||
            IsBadReadPtr(sock, sizeof(API::FName)) || IsBadReadPtr(par, sizeof(void*)) || IsBadReadPtr(pl, 24) || IsBadReadPtr(pr, 24) || IsBadReadPtr(ps, 24))
            return true;
        const std::wstring s = sock->to_string();
        for (const std::string& want : names) {
            const std::wstring w(want.begin(), want.end());
            if (_wcsicmp(s.c_str(), w.c_str()) != 0) continue;
            MaFrozen& f = s_ma_frz[s_ma_nfrz++];
            f.c.set(c); f.parent.set(*par); f.socket = *sock;
            for (int i = 0; i < 3; ++i) { f.loc[i] = pl[i]; f.rot[i] = pr[i]; f.scl[i] = ps[i]; }
            sp_attach(c, mesh, make_fname(L"None"), 1);   // KeepWorld: it stays exactly as it is shown
            ++n;
            break;
        }
        return true;
    });
    if (g_cfg.reload_vr_log || n == 0)
        API::get()->log_info("[Halo-CampE-UEVR] MAGANIM the parts that show the rounds: %d held as shown of %d named while the gun is posed%s",
                             n, (int)names.size(), n == 0 ? " -- none rides those sockets, so ammoParts names the wrong parts" : "");
}
void ma_unfreeze_ammo_parts(const char* why) {
    if (s_ma_nfrz == 0) return;
    int n = 0;
    for (int i = 0; i < s_ma_nfrz; ++i) {
        MaFrozen& f = s_ma_frz[i];
        auto* c = f.c.get(); auto* parent = f.parent.get();
        if (c != nullptr && parent != nullptr) {
            sp_attach(c, parent, f.socket, 0);   // KeepRelative, then the relative transform it had on the socket
            np_set_rel(c, f.loc, f.rot);
            ma_set_rel_scale(c, f.scl);
            ++n;
        }
        f = MaFrozen{};
    }
    s_ma_nfrz = 0;
    if (g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] MAGANIM the parts that show the rounds back on their sockets (%d, %s)", n, why);
}
void ma_hide_parts(const std::vector<std::string>& names) {
    if (names.empty()) return;
    const int n = ma_hide_by_socket(names, s_ma_hid, 8, &s_ma_nhid);
    if (g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] MAGANIM eject ended: %d part(s) hidden of %d named", n, (int)names.size());
}
void ma_unhide_parts() {
    for (int i = 0; i < s_ma_nhid; ++i) { if (auto* c = s_ma_hid[i].get()) mag_set_visible(c, true); s_ma_hid[i] = TrackedObject{}; }
    s_ma_nhid = 0;
}

// ---- THE STATE
// Cover: the hand is on a cover (chargeHandle.coverCloseAnim), lifting it open or pushing it shut. Unlocked doubles as
// "the cover is open" on such a weapon, with the magazine in or not.
enum class Ma : uint8_t { None, Play, Open, Unlocked, Pull, Push, Cover };
enum class MaWhy : uint8_t { Eject, AutoPull, Unlock, Insert, Return, Finish, CoverClose, CoverBack };
const char* ma_name(Ma s) {
    switch (s) { case Ma::Play: return "playing"; case Ma::Open: return "open"; case Ma::Unlocked: return "unlocked";
                 case Ma::Pull: return "pulling"; case Ma::Push: return "pushing"; case Ma::Cover: return "on the cover"; default: return "none"; }
}
const char* ma_why_name(MaWhy w) {
    switch (w) { case MaWhy::Eject: return "eject"; case MaWhy::AutoPull: return "pull-out"; case MaWhy::Unlock: return "unlock";
                 case MaWhy::Insert: return "insert"; case MaWhy::Return: return "back in"; case MaWhy::CoverClose: return "cover shut";
                 case MaWhy::CoverBack: return "cover back open"; default: return "push home"; }
}
Ma    s_ma = Ma::None;
MaWhy s_ma_why = MaWhy::Eject;
std::string s_ma_weapon;              // the weapon key all of this belongs to
rw::AnimRange s_ma_range;             // the range the gun is posed in now
float s_ma_p0 = 0.0f, s_ma_p1 = 0.0f, s_ma_rate = 1.0f;   // a play: from, to, speed
long long s_ma_play_at = 0;
float s_ma_lock_t = 0.0f;             // where the gun is "in and locked" for a return
// THE LINE THE HAND MOVES THE MAGAZINE ALONG (pull or push), in the gun's frame: where it starts and ends, and the hand
// where it began. The drawn magazine sits ON this line where the hand has it, and the animation is scrubbed to match:
// placed where the animation had its part instead, the magazine (and the drawn hand following it) ran ahead of the real
// hand, 21 cm of travel for the 13 cm the hand was asked for, and a tick behind the gun besides (user 2026-11-14: "the
// gripping arm sometimes wigs out and doesn't stay attached to the mag").
double s_ma_ls[3] = {0.0, 0.0, 0.0}, s_ma_le[3] = {0.0, 0.0, 0.0}, s_ma_h0[3] = {0.0, 0.0, 0.0};
float s_ma_t0 = 0.0f, s_ma_t1 = 0.0f;   // the animation range the line maps onto (a finishing push reads its place off it)
float s_ma_u = 0.0f;
bool  s_ma_zone_hot = false;          // the off hand is in the grab zone of a magazine it may take: no two-handed grip there
// A magazine just pulled out ends AT the mouth, so the push took it straight back the next tick and the hand had to drag
// it ~7 cm further, often twice, to get it free ("hard to reach the end of the slide out path"). The push waits until
// the magazine has left the mouth once.
bool  s_ma_mouth_armed = true;
// A PUSH LET GO OF re-arms sooner: also 700 ms after, or as soon as the magazine is offered a quarter of the way in. Waiting
// for it to leave the whole reach left it ignored for seconds while the hand stayed near the gun (log 2026-11-24, 5.6 s;
// user: "circling around the mag zone ... it's not accepting it"). A magazine pulled or taken off keeps the strict rule.
bool      s_ma_rearm_soft = false;
long long s_ma_disarm_at = 0;
long long s_ma_gpress_at = 0;         // the off hand's grip last closed (a grab may land just after it, see ma_tick_body)
const char* s_ma_check_what = nullptr;   // the pull's end, measured two ticks on (the pose lands a tick after it is set)
unsigned s_ma_check_tick = 0;
constexpr float kMaDone = 0.9f;       // this far along, a pull is out and a push is home
bool  s_ma_spent = false;             // the magazine in the hand is the one that came out of the gun
long long s_ma_blend_at = 0;          // the drawn magazine eases from the hand onto the gun (push) ...
long long s_ma_unblend_at = 0;        // ... or off it into the hand (a finished pull)
// Where it last was on the gun, in the frame of the controller carrying it (the same tick's carried place): the ease back
// into the hand starts there and moves with the hand. Kept as a world point, the start stayed where the gun had been
// while the player moved, so the magazine was pulled toward it and jumped as the ease ended (user 2026-11-30: the Spike
// Rifle and Fuel Rod magazines jitter "when the mag switches from pull-out to held").
Vec3  s_ma_last_rel_p{}; Quat s_ma_last_rel_q{0.0f, 0.0f, 0.0f, 1.0f};
bool  s_ma_grip_prev = false;
float s_ma_disarm_umin = 2.0f;        // the shallowest the magazine has been along the insertion path since it was let go
// THE HAND ON THE MAGAZINE, NOT YET RELEASED (magazine.gripInWell with pullNeedsRelease): the pull is begun at its first
// frame and held there; the eject button releases it (ma_grip_release) and the pull goes on.
bool  s_ma_grip_lock = false;
// Released with the hand already well off the magazine: the pull catches up to the hand from here, quickly (ma_held).
long long s_ma_catch_at = 0;

const rw::MagAnim& ma_w() { return rw_held().mag; }

void ma_set(Ma s, const char* why) {
    if (s == s_ma) return;
    if (g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] MAGANIM %s -> %s (%s)", ma_name(s_ma), ma_name(s), why);
    s_ma = s;
}

// Everything back: the gun to the game, hidden parts shown, the state cleared.
void ma_reset(const char* why) {
    ma_unhide_parts();
    ma_release(why);
    if (s_ma != Ma::None && g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] MAGANIM reset from %s (%s)", ma_name(s_ma), why);
    s_ma = Ma::None; s_ma_spent = false; s_ma_blend_at = 0; s_ma_unblend_at = 0; s_ma_grip_lock = false; s_ma_catch_at = 0;
    s_ma_rest_ok = false; s_ma_weapon.clear(); s_ma_zone_hot = false; s_ma_check_what = nullptr; s_ma_mouth_armed = true;
    s_rk_on = false;   // the release above handed back a rack's posing too: rk_posed() must not keep zeroing the hand's pull
}

bool ma_play(const rw::AnimRange& r, float from, float to, MaWhy why) {
    if (!ma_pose(r, from)) return false;
    s_ma_range = r; s_ma_p0 = from; s_ma_p1 = to; s_ma_rate = r.rate > 0.0f ? r.rate : 1.0f;
    s_ma_play_at = now_ticks(); s_ma_why = why;
    s_ma_weapon = weapon_key();
    ma_set(Ma::Play, ma_why_name(why));
    return true;
}

// The motion the hand makes: the weapon's pull, in the world, now.
// THE MAGAZINE'S OWN PATH (user 2026-11-24: "follow the path"). The drawn magazine rides the pull-out animation, but the
// hand was measured along the calibrated pullOut, and the two were far apart (the SMG's 35-40 deg, the Sniper's 28-137 deg
// over five calibrations): the hand went one way and the magazine, with the drawn hand on it, another -- which read as a
// pull that ignored the gun's roll. The animation's own travel, rest to the range's end in the gun's frame, is measured
// two ticks after a pull reaches the end (ma_check_pull_end) and is the pull's direction from then on; the calibrated end
// only sets how far the hand goes. Kept by weapon, animation and range in halo_vr_magpaths.txt beside the reload table, a
// cache the mod writes (safe to delete: the next pull measures it again), so only a weapon's first pull ever uses pullOut's
// own direction.
struct MpSeen { std::string key; float v[3]; };
MpSeen s_mp_seen[24];
int    s_mp_n = 0;
bool   s_mp_loaded = false;
void mp_path(char* out, size_t n) {
    out[0] = 0;
    if (s_rw_path[0] == 0) return;
    strncpy_s(out, n, s_rw_path, _TRUNCATE);
    char* slash = strrchr(out, '\\');
    if (slash == nullptr) { out[0] = 0; return; }
    *(slash + 1) = 0;
    strncat_s(out, n, "halo_vr_magpaths.txt", _TRUNCATE);
}
void mp_load() {
    if (s_mp_loaded) return;
    s_mp_loaded = true;
    char path[MAX_PATH]; mp_path(path, sizeof(path));
    std::string text;
    if (path[0] == 0 || !rw_read_file(path, text)) return;
    std::size_t at = 0;
    while (at < text.size() && s_mp_n < 24) {
        std::size_t nl = text.find('\n', at); if (nl == std::string::npos) nl = text.size();
        const std::string line = text.substr(at, nl - at);
        at = nl + 1;
        if (line.empty() || line[0] == '#') continue;
        char key[256] = {0};
        float v[3];
        if (sscanf_s(line.c_str(), "%255s %f %f %f", key, (unsigned)sizeof(key), &v[0], &v[1], &v[2]) != 4) continue;
        if (!std::isfinite(v[0]) || !std::isfinite(v[1]) || !std::isfinite(v[2])) continue;
        MpSeen& e = s_mp_seen[s_mp_n++];
        e.key = key; for (int i = 0; i < 3; ++i) e.v[i] = v[i];
    }
}
void mp_save() {
    char path[MAX_PATH]; mp_path(path, sizeof(path));
    if (path[0] == 0) return;
    std::string o = "# halo_vr_magpaths.txt -- written by the mod, NOT a setting: the way each gun's pull-out animation moves its\r\n"
                    "# magazine (cm in the gun's frame), which a magazine pulled by hand follows. Safe to delete; measured again.\r\n";
    char b[400];
    for (int i = 0; i < s_mp_n; ++i) {
        sprintf_s(b, sizeof(b), "%s %.3f %.3f %.3f\r\n", s_mp_seen[i].key.c_str(), s_mp_seen[i].v[0], s_mp_seen[i].v[1], s_mp_seen[i].v[2]);
        o += b;
    }
    if (!rw_replace_file(path, o)) API::get()->log_info("[Halo-CampE-UEVR] MAGANIM could not write %s", path);
}
// weapon/animation@from-to of a pull-out range of the held weapon, remade only when the weapon, the table or the range
// changes (asked every tick).
const std::string& mp_key(const rw::AnimRange& r) {
    static std::string s_k, s_anim; static API::UObject* s_actor = nullptr; static uint32_t s_rev = 0; static float s_f = -1.0f, s_t = -1.0f;
    auto* actor = fp_weapon_actor();
    if (actor != s_actor || s_rw_rev != s_rev || r.from != s_f || r.to != s_t || r.anim != s_anim) {
        s_actor = actor; s_rev = s_rw_rev; s_f = r.from; s_t = r.to; s_anim = r.anim;
        char b[48]; sprintf_s(b, sizeof(b), "@%.3f-%.3f", r.from, r.to);
        s_k = weapon_key() + "/" + r.anim + b;
        for (char& c : s_k) if (c == ' ' || c == '\t') c = '_';
    }
    return s_k;
}
// THE PULL-OUT FOR THE GUN AS IT IS (pullOutAnim empty, pullOutAnimFull with a round in it), and the one a pull now under
// way began with (kept from the grab until the reload ends, so a round fired meanwhile cannot change the line).
rw::AnimRange s_ma_pull_rng;
const rw::AnimRange& ma_pull_out_now() { return ma_w().pull_out_for(weapon_empty_now()); }
// In a reload, the range its pull began with; a reload begun some other way (the button's drop) has none
// (ma_on_state clears it), and takes the pull-out for the gun as it was when its magazine left.
const rw::AnimRange& ma_pull_out_used() {
    if (s_reload == ReloadState::Idle) return ma_pull_out_now();
    if (s_ma_pull_rng.set()) return s_ma_pull_rng;
    return ma_w().pull_out_for(slide_back_for_anim());
}
const float* mp_find(const std::string& k) {
    mp_load();
    for (int i = 0; i < s_mp_n; ++i) if (s_mp_seen[i].key == k) return s_mp_seen[i].v;
    return nullptr;
}
// Kept when new or 0.3 cm from what is kept; WRITTEN (on the game thread, at a pull's end) only when new or 2 cm off, so
// a range whose end measures a little differently each time is not a file write on every pull.
void mp_keep(const std::string& k, const float v[3]) {
    mp_load();
    MpSeen* e = nullptr;
    bool write = false;
    for (int i = 0; i < s_mp_n; ++i) if (s_mp_seen[i].key == k) e = &s_mp_seen[i];
    if (e != nullptr) {
        const float dx = e->v[0] - v[0], dy = e->v[1] - v[1], dz = e->v[2] - v[2];
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 < 0.09f) return;
        write = d2 > 4.0f;
    } else {
        e = &s_mp_seen[s_mp_n < 24 ? s_mp_n++ : 23];
        e->key = k;
        write = true;
    }
    for (int i = 0; i < 3; ++i) e->v[i] = v[i];
    if (write) mp_save();
}
void ma_pull_local(float v[3]);
bool ma_pull_dir(Vec3* dir, float* len) {
    XformD gx{};
    if (!ma_gun_world(&gx)) return false;
    float v[3]; ma_pull_local(v);
    const Vec3 w = ma_gun_vec(gx, v);
    const float n = std::sqrt(w.x * w.x + w.y * w.y + w.z * w.z);
    if (!(n > 1.0f)) return false;
    *dir = Vec3{w.x / n, w.y / n, w.z / n}; *len = n;
    return true;
}
bool ma_off_hand_world(Vec3* out) {
    if (!s_snap.poses_ok) return false;
    *out = reload_hand_world(s_snap.off, s_snap.head);
    return true;
}
// The weapon's pull, gun frame cm: the direction the pull-out animation moves the magazine once measured (mp_*), as far
// as pullOut reaches (else the animation's own travel, at least 3 cm); before that pullOut; straight up 15 cm with neither.
void ma_pull_local(float v[3]) {
    const auto& m = ma_w();
    v[0] = 0.0f; v[1] = 0.0f; v[2] = 15.0f;
    if (m.have_pull) for (int i = 0; i < 3; ++i) v[i] = m.pull[i];
    const rw::AnimRange& po = ma_pull_out_used();
    if (!po.set()) return;
    const float* p = mp_find(mp_key(po));
    if (p == nullptr) return;
    const float pl = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
    if (pl < 0.5f) return;
    float len = pl;
    if (m.have_pull) { const float cl = std::sqrt(m.pull[0] * m.pull[0] + m.pull[1] * m.pull[1] + m.pull[2] * m.pull[2]); if (cl > 1.0f) len = cl; }
    if (len < 3.0f) len = 3.0f;
    for (int i = 0; i < 3; ++i) v[i] = p[i] / pl * len;
}
// THE MOUTH: the magazine's rest plus the pull -- the end of the line a magazine is pulled along, and so where one is put
// back on. The animation's own end can lie elsewhere (the Spike Rifle's moves 21 cm); the line is what the hand was given.
bool ma_mouth_world(Vec3* out) {
    if (!s_ma_rest_ok) return false;
    float v[3]; ma_pull_local(v);
    const double l[3] = {s_ma_rest_p[0] + v[0], s_ma_rest_p[1] + v[1], s_ma_rest_p[2] + v[2]};
    return ma_gun_to_world(l, out);
}
// u0: how far along the line the hand starts (a push entered part way along its path); the hand's progress reads u0 now.
bool ma_line_begin(const double s[3], const double e[3], const Vec3& hand_w, float t0, float t1, float u0 = 0.0f) {
    double h[3];
    if (!ma_world_to_gun(hand_w, h)) return false;
    double L2 = 0.0;
    for (int i = 0; i < 3; ++i) L2 += (e[i] - s[i]) * (e[i] - s[i]);
    if (!(L2 > 1.0)) return false;   // under a centimetre: no line to move along
    for (int i = 0; i < 3; ++i) { s_ma_ls[i] = s[i]; s_ma_le[i] = e[i]; s_ma_h0[i] = h[i] - (e[i] - s[i]) * u0; }
    s_ma_t0 = t0; s_ma_t1 = t1; s_ma_u = u0;
    return true;
}
// How far along the line the hand has gone since it began (0 = the start, 1 = the end; not clamped), in the gun's frame.
bool ma_line_progress(const Vec3& hand_w, float* u) {
    double h[3];
    if (!ma_world_to_gun(hand_w, h)) return false;
    double d = 0.0, L2 = 0.0;
    for (int i = 0; i < 3; ++i) { const double a = s_ma_le[i] - s_ma_ls[i]; d += (h[i] - s_ma_h0[i]) * a; L2 += a * a; }
    if (!(L2 > 1.0)) return false;
    *u = (float)(d / L2);
    return true;
}
// The line's length (gun-frame cm).
float ma_line_len_cm() {
    double L2 = 0.0;
    for (int i = 0; i < 3; ++i) { const double a = s_ma_le[i] - s_ma_ls[i]; L2 += a * a; }
    return (float)std::sqrt(L2);
}
// The deepest the hand has taken the magazine in this push (fraction of the line).
float s_ma_push_dmax = 0.0f;
// How far the hand is from the line at the point it has reached (gun-frame cm): what the projection above throws away.
bool ma_line_offset(const Vec3& hand_w, float u, float* off_cm) {
    double h[3];
    if (!ma_world_to_gun(hand_w, h)) return false;
    double o2 = 0.0;
    for (int i = 0; i < 3; ++i) { const double c = h[i] - (s_ma_h0[i] + (s_ma_le[i] - s_ma_ls[i]) * u); o2 += c * c; }
    *off_cm = (float)std::sqrt(o2);
    return true;
}
bool ma_line_point(float u, Vec3* w) {
    double l[3];
    for (int i = 0; i < 3; ++i) l[i] = s_ma_ls[i] + (s_ma_le[i] - s_ma_ls[i]) * u;
    return ma_gun_to_world(l, w);
}

// The grab point: the magazine part (where it is now) plus grabOffset, and its reach.
bool ma_grab_point(Vec3* p, float* radius) {
    const auto& m = ma_w();
    XformD gx{}; Vec3 mp{};
    if (!ma_gun_world(&gx) || !ma_mag_world(&mp, nullptr)) return false;
    float off[3] = {m.grab_off[0], m.grab_off[1], m.grab_off[2]};
    float rad = m.grab_radius > 0.0f ? m.grab_radius : 12.0f;
    cal_zone_mag(off, &rad);   // the zone calibration's copy while it runs
    const Vec3 o = ma_gun_vec(gx, off);
    *p = Vec3{mp.x + o.x, mp.y + o.y, mp.z + o.z};
    const double sc = gx.sx > 1e-6 ? gx.sx : 1.0;
    *radius = (float)(rad * sc);
    return true;
}

// THE PULL BEGINS: the hand has the magazine. It is out as far as the reload is concerned (MagHeld, the count's magazine
// out); the drawn magazine rides the animation until the pull is done.
// locked: the hand only grips it (magazine.gripInWell with pullNeedsRelease). The magazine stays where the pull's first frame has it, and
// what makes it the one that came out -- the press, "spent" -- waits for the button (ma_grip_release). from < 0: the start
// of the pull-out range for the gun as it is.
bool ma_pull_begin(const Vec3& hand_w, float from, const char* why, bool locked = false) {
    const auto& m = ma_w();
    const rw::AnimRange po = ma_pull_out_now();
    if (!po.set()) return false;
    if (from < 0.0f) from = po.from;
    if (s_ma == Ma::None && !ma_capture_rest()) return false;
    s_ma_pull_rng = po;
    // The line starts where the magazine is (unlocked, it has already dropped out a little) and runs the pull from there.
    double s[3] = {s_ma_rest_p[0], s_ma_rest_p[1], s_ma_rest_p[2]};
    { Vec3 mp{}; double l[3]; if (s_ma != Ma::None && ma_mag_world(&mp, nullptr) && ma_world_to_gun(mp, l)) for (int i = 0; i < 3; ++i) s[i] = l[i]; }
    float v[3]; ma_pull_local(v);
    const double e[3] = {s[0] + v[0], s[1] + v[1], s[2] + v[2]};
    if (!ma_line_begin(s, e, hand_w, from, po.to)) return false;
    if (!ma_pose(po, from)) return false;
    s_ma_range = po; s_ma_p0 = from; s_ma_p1 = po.to;
    s_ma_lock_t = (s_ma == Ma::Unlocked && _stricmp(m.unlock.anim.c_str(), po.anim.c_str()) == 0) ? m.unlock.from : po.from;
    s_ma_weapon = weapon_key();
    if (two_hand_latched()) two_hand_reset("magazine pulled");
    slide_drop_hold("the hand took the magazine");
    if (!locked) reload_engine_press_accepted();   // whose magazine, and whether the gun was empty as it left
    s_grab_pos = s_snap.off; s_grab_live = true;
    s_ma_spent = !locked; s_ma_blend_at = 0; s_ma_unblend_at = 0;
    s_ma_grip_lock = locked; s_ma_catch_at = 0;
    if (!rw_held().grab_sound.empty()) ak_post_event_named(rw_held().grab_sound, "grab");   // as one taken from the belt
    ma_set(Ma::Pull, why);
    set_state(ReloadState::MagHeld, why);
    return true;
}

// ---- THE COVER BY HAND (chargeHandle.coverCloseAnim; user 2026-11-16, the rocket launcher). Called from the rack's tick
// with the charge handle's zone (so its grab zone, calibration and "Show grab zones" are the cover's), all in room
// metres. Closed, a grip in the zone lifts it: the hand's travel up the gun picks the time in the magazine's unlockAnim.
// Open (Unlocked), a grip pushes it down through coverCloseAnim. Let go past half way, it plays on to the end (open:
// Unlocked; shut: the gun back to its own animation); short of it, back where it was. True = this weapon has a cover:
// the rack does nothing more with the part.
Vec3  s_cov_grab{};
// The cover's grab zone as the rack last handed it over (room metres) and when: the magazine's grab asks it which is nearer.
Vec3     s_cov_zone{};
float    s_cov_zone_r = 0.0f;
uint32_t s_cov_zone_tick = 0;
bool  s_cov_closing = false;
float s_cov_frac = 0.0f;
bool  s_cov_far = false;   // within this grab the cover has reached the far end of its travel (and not come back)
// THE COVER'S SOUNDS (chargeHandle.cover*Sound): open falls back to the magazine's unlock sound, as the button plays it.
void cover_sound(int which) {
    const auto& rk = rw_held().rack;
    const std::string& ev = which == 0 ? rk.cover_grab_sound
                          : which == 1 ? (rk.cover_open_sound.empty() ? ma_w().unlock_sound : rk.cover_open_sound)
                                       : rk.cover_close_sound;
    if (!ev.empty()) ak_post_event_named(ev, which == 0 ? "cover grab" : which == 1 ? "cover open" : "cover close");
}
// THE HAND ON THE COVER (user 2026-11-22: "the hand doesn't go to the cover's proper grip when I am lifting or closing
// it"): while the hand lifts or shuts it, the drawn hand rides the cover's grip point as the gun is posed from the range,
// as a charge handle posed from its animation does (reload_hand_publish, place 2). The cover HINGES (~87 deg), so the grab
// point's offset from the part (chargeHandle.grabOffset, set with the cover shut) turns with it: the cover's rotation from
// shut to now is taken from its socket, against the socket as it was when it was last lifted from shut.
QD          s_cov_rest_q{0.0, 0.0, 0.0, 1.0};
bool        s_cov_rest_ok = false;
std::string s_cov_rest_w;
void cover_rest_note() {
    s_cov_rest_ok = false;
    if (!s_np_have || s_np_count <= 0) return;
    auto* src = s_np_src.get();
    XformD x{};
    if (src == nullptr || !sp_socket_component(src, s_np_parts[0].bone, &x)) return;
    const double n = std::sqrt(x.qx * x.qx + x.qy * x.qy + x.qz * x.qz + x.qw * x.qw);
    if (!(n > 0.5)) return;
    s_cov_rest_q = QD{x.qx / n, x.qy / n, x.qz / n, x.qw / n};
    s_cov_rest_ok = true;
    s_cov_rest_w = weapon_key();
}
// OPENED BY THE EJECT BUTTON (not the hand): while the cover pops open the left hand can play the game's own push-up
// (coverbuttonhand, off by default: the hand stays on the controller). Set by each eject-button press from whether the
// held weapon has a cover, and forgotten on a weapon swap, so another weapon's unlock (the Spike Rifle's) never takes it.
bool s_cov_button = false;
bool ma_cover_hand() {
    return s_ma == Ma::Cover || (g_cfg.cover_button_hand && s_ma == Ma::Play && s_ma_why == MaWhy::Unlock && s_cov_button &&
                                 rw_held().rack.cover_close.set());
}
// THE GAME'S OWN HAND ON THE COVER, frame by frame (user 2026-11-22: "it looks like it's using the AR's hand animation"):
// the cover is posed from a stretch of the weapon's reload, and the pose library holds that reload's grip frames
// (rocket-cover-open / -shut, decoded at 30 frames/s, `src` the frame). The frame for the time the gun is posed at now --
// the nearest within 2 frames, of this weapon's own grip clips -- gives the wrist on the cover and the fingers, so the
// hand moves with the cover exactly as the game's animation has it. -1 = none (the weapon's chosen grip, as before).
// BETWEEN FRAMES (a hand moving through a 30-frames-a-second animation must not step from frame to frame): where
// the posed time falls between two frames of a clip, the earlier one is returned with the next in *second and how far
// toward it in *blend; the arm blends the wrist and the fingers. Past either end of a clip, the nearest frame alone.
int cover_grip_pose(const rw::Weapon& w, int* second, float* blend) {
    *second = -1; *blend = 0.0f;
    const float want = s_ma_t * 30.0f;
    int best = -1; float bd = 2.5f;
    for (int c = 0; c < palettearm::pose_clip_count(); ++c) {
        if (palettearm::pose_clip_kind(c) != palettearm::PoseKind::Grip || _stricmp(palettearm::pose_clip_weapon(c), w.name.c_str()) != 0) continue;
        for (int i = palettearm::pose_clip_first(c); i >= 0 && palettearm::pose_clip_of(i) == c; ++i) {
            const auto* f = palettearm::pose_at(i);
            if (f == nullptr) break;
            const auto* n = palettearm::pose_clip_of(i + 1) == c ? palettearm::pose_at(i + 1) : nullptr;
            if (n != nullptr && n->src == f->src + 1 && want >= (float)f->src && want < (float)n->src) {
                *second = i + 1; *blend = want - (float)f->src;
                return i;
            }
            const float d = std::fabs((float)f->src - want);
            if (d < bd) { bd = d; best = i; }
        }
    }
    return best;
}
// rack_grip_anchor with the grab offset turned with the cover (without a shut rotation for this weapon: unturned).
bool cover_grip_anchor(const rw::Weapon& w, float out[3], bool with_zone) {
    if (!s_cov_rest_ok || s_cov_rest_w != weapon_key()) return rack_grip_anchor(w, out, with_zone);
    if (!s_np_have || s_np_count <= 0) return false;
    auto* src = s_np_src.get();
    if (src == nullptr) return false;
    XformD x{};
    if (!sp_socket_component(src, s_np_parts[0].bone, &x)) return false;
    const QD q{x.qx, x.qy, x.qz, x.qw};
    double o[3];
    qd_rot(q, s_np_parts[0].orig, o);
    double p[3] = {x.tx + o[0], x.ty + o[1], x.tz + o[2]};
    ma_body_apply_point(p);
    if (with_zone) {
        const double z[3] = {-(double)w.rack.zone_back * 100.0, (double)w.rack.zone_right * 100.0, (double)w.rack.zone_up * 100.0};
        const QD inv{-s_cov_rest_q.x, -s_cov_rest_q.y, -s_cov_rest_q.z, s_cov_rest_q.w};
        double zl[3], zr[3];
        qd_rot(inv, z, zl);   // into the part's frame as it was, shut
        qd_rot(q, zl, zr);    // and out with the part as it is now
        for (int i = 0; i < 3; ++i) p[i] += zr[i];
    }
    if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) return false;
    out[0] = (float)(p[1] / 304.8); out[1] = (float)(p[0] / 304.8); out[2] = (float)(p[2] / 304.8);
    return true;
}

bool cover_tick(const Vec3& hand, const Vec3& zone, float zone_r, const Vec3& up, bool grip, bool pressed) {
    const auto& cl = rw_held().rack.cover_close;
    const auto& m = ma_w();
    if (!cl.set() || !m.unlock.set()) return false;
    s_cov_zone = zone; s_cov_zone_r = zone_r; s_cov_zone_tick = s_engine_tick;
    // LIFTED BY THE HAND it plays the unlock range, which may run BACKWARDS (to < from): the rocket launcher's is its close
    // range reversed, because the game's own opening is a flick that pops the cover and a lift the hand drives did not
    // match it, while the close is the hand on the cover throughout. Set by calibrating a start after its end, so the same
    // choice can be made for any other weapon.
    if (s_ma == Ma::Cover) {
        const rw::AnimRange& r = s_cov_closing ? cl : m.unlock;
        const float travel = (std::max)(rw_held().rack.cover_travel, 1.0f) / 100.0f;
        const float du = (hand.x - s_cov_grab.x) * up.x + (hand.y - s_cov_grab.y) * up.y + (hand.z - s_cov_grab.z) * up.z;
        const float frac = std::clamp((s_cov_closing ? -du : du) / travel, 0.0f, 1.0f);
        const float t = r.from + (r.to - r.from) * frac;
        if (std::fabs(frac - s_cov_frac) > 1e-3f) ma_pose(r, t);
        s_cov_frac = frac;
        // ITS SOUND FOLLOWS THE COVER (user 2026-11-23: "it seems like it's defined at grip time"): reaching the far end
        // sounds as that end (open for a lift, shut for a push), and coming all the way back within the same grab sounds
        // as the end it started from.
        const int far_snd = s_cov_closing ? 2 : 1, near_snd = s_cov_closing ? 1 : 2;
        if (frac >= 0.95f && !s_cov_far) { s_cov_far = true; cover_sound(far_snd); }
        else if (frac <= 0.05f && s_cov_far) { s_cov_far = false; cover_sound(near_snd); }
        if (grip) return true;
        const bool through = frac >= 0.5f;
        if (through && !s_cov_far) cover_sound(far_snd);         // let go: it plays on to the far end...
        else if (!through && s_cov_far) cover_sound(near_snd);   // ...or back to where it started
        const int sup = reload_gun_hand() ? 1 : 2;
        if (s_cov_closing) {
            if (through) { reload_haptic_step("cover shut", sup, 0.05f, 0.7f); ma_play(r, t, r.to, MaWhy::CoverClose); }
            else ma_play(r, t, r.from, MaWhy::CoverBack);
        } else {
            if (through) { reload_haptic_step("cover open", sup, 0.04f, 0.5f); ma_play(r, t, r.to, MaWhy::Unlock); }
            else ma_play(r, t, r.from, MaWhy::Return);
        }
        if (g_cfg.reload_vr_log)
            API::get()->log_info("[Halo-CampE-UEVR] COVER let go %.0f%% %s: %s", frac * 100.0f, s_cov_closing ? "shut" : "open",
                                 through ? "it goes on" : "it goes back");
        return true;
    }
    if (!pressed || two_hand_latched() || s_reload != ReloadState::Idle || s_cal_mode != 0) return true;
    if (s_ma != Ma::None && s_ma != Ma::Unlocked) return true;   // busy with the magazine, or open with it out
    const float dx = hand.x - zone.x, dy = hand.y - zone.y, dz = hand.z - zone.z;
    const float dc2 = dx * dx + dy * dy + dz * dz;
    if (dc2 > zone_r * zone_r) return true;
    // OPEN WITH THE MAGAZINE IN, THE NEARER ONE TAKES THE GRIP: the rocket pack's grab point is ~11 cm from the cover's,
    // inside each other's reach, so a grip on one must not shut (or pull) the other. The magazine's grab (ma_tick) takes it
    // when the hand is nearer the magazine. Its point is in the world, the cover's in the room: compared in real metres.
    if (s_ma == Ma::Unlocked) {
        Vec3 hw{}, gp{}; float rad = 0.0f;
        if (ma_off_hand_world(&hw) && ma_grab_point(&gp, &rad)) {
            const float mx = hw.x - gp.x, my = hw.y - gp.y, mz = hw.z - gp.z;
            const float cmpm = uevr_cm_per_metre();
            const float dm2 = (mx * mx + my * my + mz * mz) / (cmpm * cmpm);
            if (dm2 < dc2) return true;
        }
    }
    s_cov_closing = s_ma == Ma::Unlocked;
    if (!s_cov_closing) {
        cover_rest_note();   // the cover shut, before the gun is posed: its grip offset turns from here
        s_cov_button = false;
        if (!ma_capture_rest()) return true;
        if (!ma_pose(m.unlock, m.unlock.from)) return true;
    } else if (!ma_pose(cl, cl.from)) {
        // A COVER THAT CANNOT BE DRAWN SHUTTING still shuts: open, the trigger is dead, so a missing close animation would
        // keep the gun from firing for good. The gun goes back to its own animation, closed.
        if (ma_seq(cl.anim, nullptr) == nullptr) {
            if (g_cfg.reload_vr_log)
                API::get()->log_info("[Halo-CampE-UEVR] COVER the close animation '%s' is not loaded: the cover is shut without it", cl.anim.c_str());
            reload_haptic_step("cover shut", reload_gun_hand() ? 1 : 2, 0.05f, 0.7f);
            cover_sound(0); cover_sound(2);
            ma_release("the cover is shut (no animation)"); ma_set(Ma::None, "the cover is shut"); s_ma_rest_ok = false;
        }
        return true;
    }
    s_cov_grab = hand;
    s_cov_frac = 0.0f;
    s_cov_far = false;
    cover_sound(0);
    s_ma_weapon = weapon_key();
    ma_set(Ma::Cover, s_cov_closing ? "the hand pushes the cover down" : "the hand lifts the cover");
    return true;
}

// THE EJECT BUTTON (reload_engine_press_ignored, the machine in Idle). True = taken here: the machine stays Idle.
bool ma_press() {
    const auto& m = ma_w();
    if (!m.any()) return false;
    if (s_ma == Ma::Play || s_ma == Ma::Pull || s_ma == Ma::Push || s_ma == Ma::Cover) return true;   // already busy with the magazine
    // A COVER OPEN (user 2026-11-16: the rockets come out by hand, or on the button): the press drops the magazine through
    // the machine's own path, the gun staying posed with the cover open; the cover is shut only by hand.
    if (s_ma == Ma::Unlocked && rw_held().rack.cover_close.set()) {
        ma_set(Ma::Open, "dropped from under the open cover");
        return false;
    }
    if (s_ma == Ma::Unlocked) {   // a second press locks it back in
        if (m.unlock.set() && ma_play(m.unlock, s_ma_t, m.unlock.from, MaWhy::Return)) return true;
        ma_reset("locked again");
        return true;
    }
    // THE SUPPORT HAND IS ON IT (the Spike Rifle): two-handing and the button = the hand takes the magazine at once.
    if (two_hand_latched() && m.pull_any() && m.pull_needs_release) {
        Vec3 h{};
        if (ma_off_hand_world(&h) && ma_pull_begin(h, -1.0f, "eject pressed with the support hand on the magazine")) return true;
    }
    if (m.eject_button == rw::EjectButton::Unlock && (m.unlock.set() || m.pull_any())) {
        s_cov_button = rw_held().rack.cover_close.set();
        if (s_cov_button) cover_rest_note();   // opened by the button: shut until now
        if (!ma_capture_rest()) return false;
        if (s_cov_button) cover_sound(1);   // a cover's open sound (its unlock sound when it has none of its own)
        else if (!m.unlock_sound.empty()) ak_post_event_named(m.unlock_sound, "unlock");
        if (m.unlock.set()) { if (!ma_play(m.unlock, m.unlock.from, m.unlock.to, MaWhy::Unlock)) return false; }
        else { s_ma_weapon = weapon_key(); ma_set(Ma::Unlocked, "unlocked (no unlock animation)"); }
        reload_haptic_step("unlock", reload_gun_hand() ? 2 : 1, 0.04f, 0.5f);
        return true;
    }
    return false;   // a drop: the machine's own path (the state hook plays the eject)
}

// THE BUTTON RELEASES A GRIPPED MAGAZINE (a reload tap while MagHeld): it is the one coming out now -- pressed, spent.
// The controller still near where it gripped: the pull runs on from the hand, so a hand that drifted a little does not
// jerk the magazine. Already well away (user 2026-11-24: "my left controller is actually out here before I press the
// button ... I have to pull it out even more"): the hand is measured from where it gripped, as the pull always is, and
// the magazine catches up to it at once, eased (s_ma_catch_at). Near = within the grab zone's reach.
bool ma_grip_release() {
    if (s_ma != Ma::Pull || !s_ma_grip_lock) return false;
    s_ma_grip_lock = false;
    Vec3 h{}; double hl[3];
    if (ma_off_hand_world(&h) && ma_world_to_gun(h, hl)) {
        double d2 = 0.0;
        for (int i = 0; i < 3; ++i) d2 += (hl[i] - s_ma_h0[i]) * (hl[i] - s_ma_h0[i]);
        const double reach = ma_w().grab_radius > 0.0f ? ma_w().grab_radius : 12.0f;   // gun-frame cm, as the line
        if (d2 <= reach * reach) {
            const double s[3] = {s_ma_ls[0], s_ma_ls[1], s_ma_ls[2]}, e[3] = {s_ma_le[0], s_ma_le[1], s_ma_le[2]};
            ma_line_begin(s, e, h, s_ma_t0, s_ma_t1);
        } else {
            s_ma_catch_at = now_ticks();
        }
        if (g_cfg.reload_vr_log)
            API::get()->log_info("[Halo-CampE-UEVR] MAGANIM released %.1f cm from where it was gripped (reach %.1f): %s", std::sqrt(d2), reach,
                                 d2 <= reach * reach ? "the pull runs from the hand" : "the magazine catches up to the hand");
    }
    reload_engine_press_accepted();
    am_on_drop();   // only now is it out of the gun as far as the count (and the trigger) is concerned
    s_ma_spent = true;
    const auto& m = ma_w();
    if (!m.unlock_sound.empty()) ak_post_event_named(m.unlock_sound, "unlock");
    reload_haptic_step("unlock", reload_gun_hand() ? 2 : 1, 0.04f, 0.5f);
    return true;
}

// IDLE -> MAG_OUT: the eject (or, pressed with the hand elsewhere, the pull-out by itself) plays instead of the magazine
// simply vanishing; it is hidden (and falls) at the end. False = as before.
bool ma_eject_on_drop() {
    const auto& m = ma_w();
    if (m.eject_button != rw::EjectButton::Drop) return false;
    if (two_hand_latched() && rw_held().two_hand_needs_mag) two_hand_reset("magazine ejected");
    if (m.eject.set()) {
        if (!ma_capture_rest()) return false;
        return ma_play(m.eject, m.eject.from, m.eject.to, MaWhy::Eject);
    }
    if (m.pull_any()) {
        if (!ma_capture_rest()) return false;
        const rw::AnimRange po = ma_pull_out_now();
        s_ma_pull_rng = po;
        return ma_play(po, po.from, po.to, MaWhy::AutoPull);
    }
    return false;
}

// A MAGAZINE SEATS (reload_seat_complete, before the machine goes Idle): the parts come back and the insert plays.
// `spent`: the magazine going in is the one that came out (the caller took the flag with ma_take_spent() first, so it
// cannot be read here: it is already cleared).
void ma_on_seat(bool spent) {
    ma_unhide_parts();
    s_ma_frz_fresh = !spent;   // the spent magazine back in keeps its count until the gun is handed back
    s_ma_blend_at = 0; s_ma_unblend_at = 0;
    const auto& m = ma_w();
    const rw::AnimRange& ins = m.insert_for(slide_back_for_anim());   // the empty gun's insert, or the full one's
    if (ins.set() && ma_play(ins, ins.from, ins.to, MaWhy::Insert)) return;
    ma_release("seated");
    ma_set(Ma::None, "seated");
    s_ma_rest_ok = false;
}

// STOWED (user 2026-11-24): a spent magazine with rounds still in it, let go inside the stow zone at the chest (reloadstow*,
// one for every weapon), is put away -- it vanishes with a sound -- instead of falling. An empty one falls as always.
// Presentation only: its rounds went back to the shown reserve as it came out (ammo::Model::drop_mag), stowed or dropped.
bool mag_stow_try() {
    if (!g_cfg.reload_stow) return false;
    bool fresh = false;
    const bool in = stow_hand_in(&fresh);
    if (!fresh) {   // the hand is measured with the belt magazine (Holster): without it there is nothing to test
        static bool s_said = false;
        if (!s_said) { s_said = true; API::get()->log_info("[Halo-CampE-UEVR] RELOAD stow zone not measured: it needs the belt magazine shown (reloadmag) and the holster on"); }
        return false;
    }
    const int rounds = s_am_have ? s_am.dropped() : -1;
    if (!in || rounds <= 0) {
        if (g_cfg.reload_vr_log && in)
            API::get()->log_info("[Halo-CampE-UEVR] RELOAD magazine let go in the stow zone but %s: it falls", rounds == 0 ? "empty" : "its rounds are unknown");
        return false;
    }
    if (!rw_held().grab_sound.empty()) ak_post_event_named(rw_held().grab_sound, "stow");
    else ak_step_sound("seat");
    reload_haptic_step("stow", reload_gun_hand() ? 1 : 2, 0.05f, 0.6f);
    if (g_cfg.reload_vr_log)
        API::get()->log_info("[Halo-CampE-UEVR] RELOAD magazine stowed (%d rounds)", rounds);
    return true;
}

// THE MACHINE CHANGED STATE (reload_engine_state_set).
void ma_on_state(ReloadState prev, ReloadState next) {
    // A reload that did not begin with a pull (or the pull-out played by the button) keeps no earlier one's range.
    if (prev == ReloadState::Idle && next != ReloadState::Idle && !(s_ma == Ma::Pull || (s_ma == Ma::Play && s_ma_why == MaWhy::AutoPull)))
        s_ma_pull_rng = rw::AnimRange{};
    // A spent magazine let go of falls from the hand.
    if (prev == ReloadState::MagHeld && next == ReloadState::MagOut && s_ma_spent) {
        s_ma_spent = false;
        if (!mag_stow_try()) mag_drop_spawn_at(&s_held_draw, &s_held_draw_q);
    }
    if (next == ReloadState::Idle) {
        const bool keep = s_ma == Ma::None || s_ma == Ma::Unlocked || s_ma == Ma::Cover ||
                          (s_ma == Ma::Play && (s_ma_why == MaWhy::Unlock || s_ma_why == MaWhy::Insert || s_ma_why == MaWhy::Return ||
                                                s_ma_why == MaWhy::CoverClose || s_ma_why == MaWhy::CoverBack));
        if (!keep) ma_reset("the reload ended");
        s_ma_spent = false;
    }
}

// The magazine in the hand is on the gun: pulled, pushed, or finishing a push let go part way.
bool ma_on_gun() { return s_ma == Ma::Pull || s_ma == Ma::Push || (s_ma == Ma::Play && s_ma_why == MaWhy::Finish); }
// The drawn hand is following the magazine (ma_held_place places it): on the gun, or easing back to the hand after.
// While it does, the hand the magazine is measured from must be the controller's, not the drawn wrist the follow moves.
bool ma_hand_follows() { return ma_on_gun() || s_ma_unblend_at != 0; }
// The off hand belongs to a magazine: in the grab zone of one it may take (last tick's test), or on one on the gun or just
// off it. The rack takes no grip then (slide_update).
bool ma_hand_busy() { return s_ma_zone_hot || ma_on_gun() || s_ma == Ma::Open; }

// THE DRAWN MAGAZINE WHILE IT IS ON THE GUN (reload_engine_mag_in_hand): where the animation has the part, eased from or
// to the hand. False = the hand carries it as always.
bool ma_held_place(const Vec3& carried_p, const Quat& carried_q, Vec3* place, Quat* q) {
    const long long nowt = now_ticks();
    auto blend = [](const Vec3& a, const Quat& qa, const Vec3& b, Quat qb, float e, Vec3* p, Quat* r) {
        *p = Vec3{a.x + (b.x - a.x) * e, a.y + (b.y - a.y) * e, a.z + (b.z - a.z) * e};
        if (qa.x * qb.x + qa.y * qb.y + qa.z * qb.z + qa.w * qb.w < 0.0f) qb = Quat{-qb.x, -qb.y, -qb.z, -qb.w};
        Quat m{qa.x + (qb.x - qa.x) * e, qa.y + (qb.y - qa.y) * e, qa.z + (qb.z - qa.z) * e, qa.w + (qb.w - qa.w) * e};
        const float n = std::sqrt(m.x * m.x + m.y * m.y + m.z * m.z + m.w * m.w);
        *r = n > 1e-6f ? Quat{m.x / n, m.y / n, m.z / n, m.w / n} : qa;
    };
    if (ma_on_gun()) {
        // WHERE THE ANIMATION HAS ITS PART, position and turn: the hand only chooses how far along the range it is. The
        // line (rest to rest + pullOut) is the fallback when the part cannot be read; drawing on it put the magazine
        // between the configured ends instead of on the animation's path (user 2026-11-14: "it should be completely
        // driven by the weapon-relative animation"). A push eases onto the part over its first 120 ms (s_ma_blend_at).
        Vec3 mp{}; Quat mq{};
        if (!ma_mag_world(&mp, &mq)) {
            float u = s_ma_u;
            if (s_ma == Ma::Play) {
                const float span = s_ma_t1 - s_ma_t0;
                u = std::fabs(span) > 1e-4f ? std::clamp((s_ma_t - s_ma_t0) / span, 0.0f, 1.0f) : 1.0f;
            }
            if (!ma_line_point(u, &mp)) return false;
            mq = carried_q;
        }
        float e = 1.0f;
        if (s_ma_blend_at != 0) {
            e = (float)(nowt - s_ma_blend_at) / (float)ms_to_ticks(120);
            if (e >= 1.0f) { e = 1.0f; s_ma_blend_at = 0; }
        }
        blend(carried_p, carried_q, mp, mq, e, place, q);
        const Quat ci = quat_conj(carried_q);
        s_ma_last_rel_p = quat_rotate(ci, Vec3{place->x - carried_p.x, place->y - carried_p.y, place->z - carried_p.z});
        s_ma_last_rel_q = quat_mul(ci, *q);
        return true;
    }
    if (s_ma_unblend_at != 0) {
        float e = (float)(nowt - s_ma_unblend_at) / (float)ms_to_ticks(120);
        if (e >= 1.0f) { s_ma_unblend_at = 0; return false; }
        // From the last place on the gun to the hold, both in the carrying controller's frame, so the hand carries the ease.
        Vec3 rp{}; Quat rq{};
        blend(s_ma_last_rel_p, s_ma_last_rel_q, Vec3{0.0f, 0.0f, 0.0f}, Quat{0.0f, 0.0f, 0.0f, 1.0f}, e, &rp, &rq);
        const Vec3 o = quat_rotate(carried_q, rp);
        *place = Vec3{carried_p.x + o.x, carried_p.y + o.y, carried_p.z + o.z};
        *q = quat_mul(carried_q, rq);
        return true;
    }
    return false;
}

// How far the hand has the magazine along its pull or push, now and then (reloadvrlog).
void ma_log_progress(const char* what) {
    if (!g_cfg.reload_vr_log) return;
    static long long s_at = 0;
    if (now_ticks() - s_at < ms_to_ticks(300)) return;
    s_at = now_ticks();
    API::get()->log_info("[Halo-CampE-UEVR] MAGANIM %s %.0f%% (%.2f s of '%s')", what, s_ma_u * 100.0f, s_ma_t, s_ma_range.anim.c_str());
}

// THE PULL'S END, MEASURED (two ticks after the pull-out range is posed at its end: the pose lands a tick late): where the
// animation has taken the magazine from its rest, in the gun's frame, is kept as the pull's path (mp_keep). Logged against
// the calibrated pullOut, the direction the hand was given before.
void ma_check_pull_end(const char* when) {
    if (!s_ma_rest_ok) return;
    const auto& m = ma_w();
    const rw::AnimRange& po = s_ma_pull_rng;
    if (!po.set() || s_ma_range.anim != po.anim || std::fabs(s_ma_p1 - po.to) > 1e-3f) return;
    Vec3 mp{}; double ml[3];
    if (!ma_mag_world(&mp, nullptr) || !ma_world_to_gun(mp, ml)) return;
    const float v[3] = {(float)(ml[0] - s_ma_rest_p[0]), (float)(ml[1] - s_ma_rest_p[1]), (float)(ml[2] - s_ma_rest_p[2])};
    const float an = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (an >= 0.5f) mp_keep(mp_key(po), v);
    if (!g_cfg.reload_vr_log) return;
    float deg = -1.0f;
    if (m.have_pull && an > 1e-3f) {
        const float cl = std::sqrt(m.pull[0] * m.pull[0] + m.pull[1] * m.pull[1] + m.pull[2] * m.pull[2]);
        if (cl > 1e-3f) deg = std::acos(std::clamp((v[0] * m.pull[0] + v[1] * m.pull[1] + v[2] * m.pull[2]) / (an * cl), -1.0f, 1.0f)) * 57.29578f;
    }
    API::get()->log_info("[Halo-CampE-UEVR] MAGANIM %s: the animation moved the magazine %.1f cm (%.1f %.1f %.1f in the gun's frame); "
                         "the pull follows that path%s, the calibrated pullOut %.0f deg off it", when, an, v[0], v[1], v[2],
                         an >= 0.5f ? "" : " NOT (too short to trust)", deg);
}

void ma_seat_now(const char* why) {
    if (g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] MAGANIM magazine home (%s)%s", why, s_ma_spent ? ", the spent one: its rounds as they were" : "");
    ma_set(Ma::Open, "home");   // ma_on_seat (from the seat below) decides what follows
    reload_seat_complete(now_ticks());
}

// THE MAG_HELD HOOK (Gesture.cpp, before the grip-release and the seat): 0 = not ours, 1 = handled this tick, 2 = the
// grip is the machine's as always but the seat is ours (a weapon pushed in along its animation).
int ma_held(bool grip, bool have_left, const Vec3& hand_l) {
    const auto& m = ma_w();
    const bool push_path = m.pull_any() || m.push_in.set() || m.push_in_full.set();
    if (!push_path && s_ma != Ma::Pull && s_ma != Ma::Push && !(s_ma == Ma::Play && s_ma_why == MaWhy::Finish)) return 0;
    Vec3 hw{};
    const bool hand = have_left && s_snap.poses_ok;
    if (hand) hw = reload_hand_world(hand_l, s_snap.head);
    if (s_ma == Ma::Pull) {
        if (!grip) {
            // LET GO PART WAY: back in, locked (user 2026-11-13). The count's magazine goes back in as it was. A grip let go
            // before the button never moved it.
            if (s_ma_grip_lock && g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] MAGANIM let go of the gripped magazine before the release: it stays in");
            s_ma_grip_lock = false;
            const float t = s_ma_t;
            s_ma_spent = false;
            if (ma_play(s_ma_range, t, s_ma_lock_t, MaWhy::Return)) set_state(ReloadState::Idle, "magazine let go part way: back in");
            else { ma_reset("let go part way"); set_state(ReloadState::Idle, "magazine let go part way: back in"); }
            return 1;
        }
        if (s_ma_grip_lock) return 1;   // held at the pull's first frame until the button releases it (the gun still fires)
        float d = 0.0f;
        if (hand && ma_line_progress(hw, &d)) {
            float u = std::clamp(d, 0.0f, 1.0f);
            // CATCHING UP to a hand already out (ma_grip_release): the whole pull in at most 150 ms, then the hand's own.
            if (s_ma_catch_at != 0) {
                const float el = (float)std::chrono::duration<double>(clock_t_::duration(now_ticks() - s_ma_catch_at)).count();
                const float lim = el / 0.15f;
                if (u > lim) u = lim; else s_ma_catch_at = 0;
            }
            s_ma_u = u;
            ma_pose(s_ma_range, s_ma_p0 + (s_ma_p1 - s_ma_p0) * s_ma_u);
            ma_log_progress("pull");
            if (s_ma_u >= kMaDone) {
                s_ma_u = 1.0f;
                ma_pose(s_ma_range, s_ma_p1);
                s_ma_check_what = "pulled out by hand"; s_ma_check_tick = s_engine_tick + 2u;
                s_ma_unblend_at = now_ticks();
                s_ma_mouth_armed = false; s_ma_rearm_soft = false; s_ma_disarm_umin = 2.0f; s_ma_disarm_at = now_ticks();
                ma_set(Ma::Open, "pulled out");
                reload_haptic_step("pulled", reload_gun_hand() ? 2 : 1, 0.05f, 0.6f);
                ak_step_sound("drop");
                reload_drop_press();   // the game's reload goes when the magazine leaves, as for a dropped one
            }
        }
        return 1;
    }
    if (s_ma == Ma::Push) {
        if (!grip) {
            // LET GO PART WAY IN: it finishes going in and seats.
            if (!ma_play(s_ma_range, s_ma_t, s_ma_p1, MaWhy::Finish)) ma_seat_now("let go part way in");
            return 1;
        }
        float d = 0.0f;
        if (hand && ma_line_progress(hw, &d)) {
            // TAKEN BACK OFF THE MOUTH: drawn back behind it, or pulled away from the line in any direction. The progress
            // is a projection onto the line, so a hand taken sideways or out kept the magazine in the well however far it
            // went (user 2026-11-24: "once you start a mag pushing, it's hard to cancel ... my hand is stuck"). Leaving
            // sideways takes half again the reach that put it on (the line moves with the gun, so the gun hand nudging the
            // gun onto the magazine counts as the off hand leaving it: at the reach itself that broke pushes, log
            // 2026-11-24, "I can break the slide by moving the right hand a little");
            // drawing back takes 4 cm past the mouth, or past the deepest point reached if that was behind the mouth.
            // It was a fifth of the path past the mouth, 8.5 cm on the Magnum (user 2026-11-24: "still quite difficult
            // to pull a mag away when the push-in has started").
            float off = 0.0f;
            const float reach = (ma_w().grab_radius > 0.0f ? ma_w().grab_radius : 12.0f) * 1.5f;
            const bool away = ma_line_offset(hw, std::clamp(d, 0.0f, 1.0f), &off) && off > reach;
            s_ma_push_dmax = std::fmax(s_ma_push_dmax, d);
            const float len = ma_line_len_cm();
            const float back = len > 1.0f ? 4.0f / len : 0.1f;
            if (d < std::fmin(s_ma_push_dmax, 0.0f) - back || away) {
                if (g_cfg.reload_vr_log)
                    API::get()->log_info("[Halo-CampE-UEVR] MAGANIM push let go of: the hand %s (%.0f%% along, %.1f cm off the line)",
                                         away ? "left the line" : "drew back off the mouth", d * 100.0f, off);
                s_ma_unblend_at = now_ticks(); s_ma_blend_at = 0;
                ma_pose(s_ma_range, s_ma_p0);
                s_ma_mouth_armed = false; s_ma_rearm_soft = true; s_ma_disarm_at = now_ticks(); s_ma_disarm_umin = 2.0f;
                ma_set(Ma::Open, "taken back off the mouth");
                return 2;
            }
            s_ma_u = std::clamp(d, 0.0f, 1.0f);
            ma_pose(s_ma_range, s_ma_p0 + (s_ma_p1 - s_ma_p0) * s_ma_u);
            ma_log_progress("push");
            if (s_ma_u >= kMaDone) { s_ma_u = 1.0f; ma_seat_now("pushed home"); }
        }
        return 1;
    }
    if (s_ma == Ma::Play && s_ma_why == MaWhy::Finish) return 1;
    // HOLDING A MAGAZINE, the gun open (or at rest): brought to the mouth -- where the pull ended -- it goes on the gun.
    if (!push_path) return 0;
    if (!grip || !hand) return 2;
    if (!s_held_draw_ok || (s_engine_tick - s_held_draw_tick) > 2u) return 2;
    if (!s_ma_rest_ok || s_ma_rest_weapon != weapon_key()) { if (s_ma != Ma::None || !ma_capture_rest()) return 2; }
    // ANYWHERE ALONG THE INSERTION PATH, not only at its start (user 2026-11-14: "if the player brings the mag to
    // anywhere close on the insertion vector, the projection should start from there"): the magazine as drawn, in the
    // gun's frame, against the line from the mouth to the rest. Within reach of that segment (a capsule, the reach its
    // radius), the push begins where the magazine projects onto it, skipping the part of the approach it already made.
    float v[3]; ma_pull_local(v);
    const double ie[3] = {s_ma_rest_p[0], s_ma_rest_p[1], s_ma_rest_p[2]};
    const double is[3] = {ie[0] + v[0], ie[1] + v[1], ie[2] + v[2]};
    double ml[3];
    const Vec3 seen = held_draw_seen();   // as this frame drew it, not as the tick read the wrist
    if (!ma_world_to_gun(seen, ml)) return 2;
    double L2 = 0.0, d = 0.0;
    for (int i = 0; i < 3; ++i) { const double a = ie[i] - is[i]; L2 += a * a; d += (ml[i] - is[i]) * a; }
    const float u0 = L2 > 1.0 ? (float)std::clamp(d / L2, 0.0, 1.0) : 0.0f;
    double off2 = 0.0;
    for (int i = 0; i < 3; ++i) { const double c = is[i] + (ie[i] - is[i]) * u0 - ml[i]; off2 += c * c; }
    const float radius = m.grab_radius > 0.0f ? m.grab_radius : 12.0f;   // gun-frame cm, as the line
    const bool at_mouth = off2 <= (double)radius * radius;
    const double plen = std::sqrt(L2);
    // BEHIND THE MOUTH it does not go on. The reach is a capsule, so its end at the mouth is a ball that takes in a
    // magazine held behind the mouth, while the push lets go 4 cm behind it: held there, the magazine went on and came
    // off about once a second, the hand jumping with it (user 2026-11-25, the Spike Rifle: "the hand jitters a bit and
    // maybe gets a little out of sync with the magazine"). Within 2 cm behind it, so the two never overlap.
    const bool in_front = plen <= 1.0 || d / L2 >= -2.0 / plen;
    if (!s_ma_mouth_armed) {
        const bool soon = s_ma_rearm_soft && (now_ticks() - s_ma_disarm_at >= ms_to_ticks(700) || (at_mouth && u0 >= 0.25f));
        // PUSHED BACK IN ON PURPOSE (user 2026-11-24: pulled just past the end, "I can't reinsert it until I leave ... the
        // zone"): 3 cm along the path toward the well from the shallowest point it has reached since it was let go. Holding
        // it still near the gun never re-arms it, so a magazine just pulled out is not taken again by itself.
        if (at_mouth) s_ma_disarm_umin = std::fmin(s_ma_disarm_umin, u0);
        // Not in the first 400 ms after the let-go: a backswing as the magazine is tossed is not a push.
        const bool pushed_in = at_mouth && plen > 1.0 && u0 >= s_ma_disarm_umin + (float)(3.0 / plen) &&
                               now_ticks() - s_ma_disarm_at >= ms_to_ticks(400);
        // Leaving counts after the same 400 ms: the drawn magazine jumps for a tick as the hand blends back to the
        // controller at the let-go, which read as leaving and put it straight back on (log 2026-11-25, 30 ms later).
        const bool left = !at_mouth && now_ticks() - s_ma_disarm_at >= ms_to_ticks(400);
        if (left || soon || pushed_in) {
            s_ma_mouth_armed = true; s_ma_rearm_soft = false;
            if (g_cfg.reload_vr_log)
                API::get()->log_info("[Halo-CampE-UEVR] MAGANIM the magazine %s: it goes back on when brought back",
                                     left ? "has left the mouth" : pushed_in ? "was pushed back toward the well" :
                                     u0 >= 0.25f ? "is offered deep in the path" : "waited after the let-go");
        }
        return 2;   // armed or not, the push begins on a later tick: never on the one that re-armed it
    }
    if (!at_mouth || !in_front) {
        if (g_cfg.reload_vr_log && !at_mouth) {
            static long long s_at = 0;
            if (now_ticks() - s_at > ms_to_ticks(1000)) {
                s_at = now_ticks();
                const float cx = seen.x - s_held_draw.x, cy = seen.y - s_held_draw.y, cz = seen.z - s_held_draw.z;
                API::get()->log_info("[Halo-CampE-UEVR] MAGANIM magazine %.1f cm from the insertion path (it goes on within %.1f; drawn %.1f cm from the tick's place)",
                                     std::sqrt(off2), radius, std::sqrt(cx * cx + cy * cy + cz * cz));
            }
        }
        return 2;
    }
    const rw::AnimRange& pin = m.push_in_for(slide_back_for_anim());   // the empty gun's push, or the full one's
    const rw::AnimRange& pob = m.pull_out_for(slide_back_for_anim());   // no push of its own: that gun's pull-out backwards
    const rw::AnimRange r = pin.set() ? pin : rw::AnimRange{pob.anim, pob.to, pob.from, pob.rate};
    if (g_cfg.reload_vr_log)
        API::get()->log_info("[Halo-CampE-UEVR] MAGANIM the %s gun's push: '%s' %.2f -> %.2f s", slide_back_for_anim() ? "empty" : "full",
                             r.anim.c_str(), r.from, r.to);
    // THE PUSH'S ANIMATION IS NOT IN MEMORY (a wrong name in the table, or one the game has not loaded): the magazine at the
    // mouth goes home at once rather than being refused every tick for as long as the player tries (user 2026-11-22, the
    // rocket launcher: 463 refusals, the reload never finished). ma_seq remembers a miss for 30 s, so this costs no walk.
    if (ma_seq(r.anim, nullptr) == nullptr) {
        if (g_cfg.reload_vr_log)
            API::get()->log_info("[Halo-CampE-UEVR] MAGANIM the push animation '%s' is not loaded: the magazine goes home without it", r.anim.c_str());
        ma_seat_now("at the mouth, its push animation not loaded");
        return 1;
    }
    // The push runs the line back, from the mouth to the rest where the magazine seats, entered where the magazine is.
    if (!ma_line_begin(is, ie, hw, r.from, r.to, u0)) return 2;
    if (!ma_pose(r, r.from + (r.to - r.from) * u0)) return 2;
    s_ma_range = r; s_ma_p0 = r.from; s_ma_p1 = r.to;
    s_ma_blend_at = now_ticks(); s_ma_unblend_at = 0;
    s_ma_weapon = weapon_key();
    s_ma_push_dmax = u0;
    if (g_cfg.reload_vr_log) API::get()->log_info("[Halo-CampE-UEVR] MAGANIM push entered %.0f%% along the insertion path", u0 * 100.0f);
    ma_set(Ma::Push, s_ma_spent ? "the spent magazine at the mouth" : "a magazine at the mouth");
    reload_haptic_step("mouth", reload_gun_hand() ? 2 : 1, 0.03f, 0.4f);
    return 1;
}

void ma_markers_tick();
// ONCE A GAME TICK (reload_engine_ticks): plays advance, a grab on the magazine in the gun starts a pull.
void ma_tick_body();
void ma_tick() {
    ma_body_settle_tick();
    ma_tick_body();
    if (s_ma_posed) if (auto* c = s_ma_comp.get()) ma_body_tick(c);   // a tick that set no pose time still follows the bones
    ma_markers_tick();
}
bool ma_pulling() { return s_ma == Ma::Pull; }
bool ma_grip_locked() { return s_ma == Ma::Pull && s_ma_grip_lock; }
void ma_tick_body() {
    // The gun's own magazine goes once the drawn one has been placed on a later tick (reload_engine_state_set), or after
    // three ticks whatever happens; left MagHeld first, the state change already showed it again.
    if (s_ma_hide_at != 0) {
        if (s_reload != ReloadState::MagHeld) s_ma_hide_at = 0;
        else if ((s_held_draw_ok && s_held_draw_tick > s_ma_hide_at) || s_engine_tick - s_ma_hide_at > 3u) { mag_hide_apply(true); s_ma_hide_at = 0; }
    }
    const bool grip = reload_engine_grip_held();
    const bool gpress = grip && !s_ma_grip_prev;
    s_ma_grip_prev = grip;
    if (gpress) s_ma_gpress_at = now_ticks();
#if HALO_VR_DEV
    if (s_ma_frame_watch_until != 0) {
        if (now_ticks() > s_ma_frame_watch_until || s_ma_posed) s_ma_frame_watch_until = 0;
        else if (const int32_t f = ma_ammo_frame(); f != s_ma_frame_last) {
            s_ma_frame_last = f;
            API::get()->log_info("[Halo-CampE-UEVR] MAGANIM ammunition frame now %d (rounds %d)", (int)f, held_rounds());
        }
    }
#endif
    if (s_ma_check_what != nullptr && s_engine_tick >= s_ma_check_tick) { ma_check_pull_end(s_ma_check_what); s_ma_check_what = nullptr; }
    if (s_ma != Ma::None) {
        const std::string k = weapon_key();
        if (!k.empty() && !s_ma_weapon.empty() && k != s_ma_weapon) { ma_reset("the weapon changed"); return; }
    }
    if (s_ma == Ma::Play) {
        const float dt = (float)std::chrono::duration<double>(clock_t_::duration(now_ticks() - s_ma_play_at)).count() * s_ma_rate;
        const float span = s_ma_p1 - s_ma_p0;
        const bool done = dt >= std::fabs(span);
        ma_pose(s_ma_range, done ? s_ma_p1 : s_ma_p0 + (span >= 0.0f ? dt : -dt));
        // THE PARTS THAT SHOW THE ROUNDS COME OUT where the insert's own effects show them (ammoShowAt): a fresh magazine's.
        if (s_ma_why == MaWhy::Insert && s_ma_nfrz > 0 && s_ma_frz_fresh) {
            const float at = ma_w().ammo_show_at;
            const float lo = (std::min)(s_ma_p0, s_ma_p1), hi = (std::max)(s_ma_p0, s_ma_p1);
            // A moment before the range (the built-in Needle Rifle's 1.2 against an insert from 1.233) is its first tick.
            if (at >= 0.0f && at <= hi && (at < lo || (span >= 0.0f ? s_ma_t >= at : s_ma_t <= at))) ma_unfreeze_ammo_parts("the insert's effects");
        }
        if (done) {
            switch (s_ma_why) {
            case MaWhy::Eject:
                ma_hide_parts(ma_w().hide_on_eject_end);
                mag_hide_apply(true);
                ma_set(Ma::Open, "ejected");
                break;
            case MaWhy::AutoPull:
                s_ma_check_what = "pulled out by itself"; s_ma_check_tick = s_engine_tick + 2u;
                mag_hide_apply(true);
                if (!slide_parts_mag_drop()) mag_drop_spawn();
                ma_set(Ma::Open, "pulled out by itself, dropped");
                break;
            case MaWhy::Unlock: ma_set(Ma::Unlocked, rw_held().rack.cover_close.set() ? "the cover is open" : "unlocked"); break;
            case MaWhy::Insert:
                // A COVER stays open over the fresh magazine until the hand pushes it shut (the trigger stays dead).
                if (rw_held().rack.cover_close.set()) { ma_set(Ma::Unlocked, "in; the cover is still open"); break; }
                ma_release("inserted"); ma_set(Ma::None, "inserted"); s_ma_rest_ok = false; break;
            case MaWhy::CoverClose: ma_release("the cover is shut"); ma_set(Ma::None, "the cover is shut"); s_ma_rest_ok = false; break;
            case MaWhy::CoverBack: ma_set(Ma::Unlocked, "the cover is still open"); break;
            case MaWhy::Return: ma_release("back in"); ma_set(Ma::None, "back in, locked"); s_ma_rest_ok = false; break;
            case MaWhy::Finish: ma_seat_now("let go part way in"); break;
            }
        }
        return;
    }
    s_ma_zone_hot = false;
    if (s_reload != ReloadState::Idle || s_cal_mode != 0) return;
    // A GRAB ON THE MAGAZINE IN THE GUN: unlocked, or a weapon whose magazine is pulled without the button (the Fuel Rod).
    const auto& m = ma_w();
    const bool may = s_ma == Ma::Unlocked || (s_ma == Ma::None && m.pull_any() && m.grip_in_well);
    // Two-handed already: a grip held there is never a magazine grab, and the zone gates only a NEW two-handed grip.
    // Skipping it here also spares the per-tick component reads for as long as the gun is held in both hands.
    if (!may || two_hand_latched()) return;
    Vec3 hw{}, gp{}; float radius = 0.0f;
    if (!ma_off_hand_world(&hw) || !ma_grab_point(&gp, &radius)) return;
    const float dx = hw.x - gp.x, dy = hw.y - gp.y, dz = hw.z - gp.z;
    // The hand in the zone keeps the two-handed grip from closing there (ma_two_hand_blocked): it took the grip first and
    // the magazine never came (user 2026-11-14: "difficult to grab the mags out").
    s_ma_zone_hot = dx * dx + dy * dy + dz * dz <= radius * radius;
    // OPEN UNDER A COVER, THE NEARER ONE TAKES THE GRIP (user 2026-11-23: "sometimes I accidentally grab the rocket when I
    // mean to grab the cover handle"). The cover already stood aside for a nearer magazine (cover_tick); the magazine
    // now stands aside for a nearer cover, both measured in real metres, so neither wins just by being checked first.
    if (s_ma_zone_hot && s_ma == Ma::Unlocked && rw_held().rack.cover_close.set() && s_snap.poses_ok &&
        s_engine_tick - s_cov_zone_tick <= 2u) {
        const float cx = s_snap.off.x - s_cov_zone.x, cy = s_snap.off.y - s_cov_zone.y, cz = s_snap.off.z - s_cov_zone.z;
        const float dc2 = cx * cx + cy * cy + cz * cz;
        const float cmpm = uevr_cm_per_metre();
        const float dm2 = (dx * dx + dy * dy + dz * dz) / (cmpm * cmpm);
        if (dc2 <= s_cov_zone_r * s_cov_zone_r && dc2 < dm2) s_ma_zone_hot = false;
    }
    // A GRIP THAT TOOK THE RACK IS THE RACK'S until it opens (user 2026-11-27, the SMG: a quick charging handle pull swapped to
    // the magazine with the grip still closed). The rack already refuses a hand on a magazine (ma_hand_busy); this is the
    // other way round. The press is spent: letting go of the handle and re-gripping is a new one.
    if (s_sl_held) { s_ma_gpress_at = 0; return; }
    // A grip closed just before the hand got there still takes it: a hand closes as it arrives, not after.
    const bool fresh = grip && s_ma_gpress_at != 0 && now_ticks() - s_ma_gpress_at < ms_to_ticks(300);
    if (!fresh) return;
    if (!s_ma_zone_hot) {
        if (gpress && g_cfg.reload_vr_log)
            API::get()->log_info("[Halo-CampE-UEVR] MAGANIM grip %.1f cm from the magazine's grab point (reach %.1f): not taken",
                                 std::sqrt(dx * dx + dy * dy + dz * dz), radius);
        return;
    }
    s_ma_gpress_at = 0;
    if (m.pull_any()) {
        const rw::AnimRange& po = ma_pull_out_now();
        float from = -1.0f;
        if (s_ma == Ma::Unlocked && _stricmp(m.unlock.anim.c_str(), po.anim.c_str()) == 0 && m.unlock.set()) {
            const float lo = (std::min)(po.from, po.to), hi = (std::max)(po.from, po.to);
            if (m.unlock.to >= lo && m.unlock.to <= hi) from = m.unlock.to;   // on from where the unlock left it
        }
        const bool lock = s_ma == Ma::None && m.pull_needs_release;
        ma_pull_begin(hw, from, lock ? "the hand gripped the magazine (it comes out on the button)" : "the hand took the magazine", lock);
        return;
    }
    // Unlocked, nothing to pull along: it comes straight off into the hand.
    if (!rw_held().grab_sound.empty()) ak_post_event_named(rw_held().grab_sound, "grab");
    reload_engine_press_accepted();
    s_grab_pos = s_snap.off; s_grab_live = true;
    ma_release("taken off");
    // IT MUST LEAVE THE MOUTH BEFORE IT GOES BACK ON (user 2026-11-22: clearing the rocket launcher's pull "didn't solve
    // it"): taken off right at the mouth, the push saw it there on the same tick and seated it again -- every grab was a
    // take-off and a re-seat in one frame (17 of them in one session). The pull's end re-arms this; the grab must too.
    s_ma_mouth_armed = false; s_ma_rearm_soft = false; s_ma_disarm_umin = 2.0f; s_ma_disarm_at = now_ticks();
    ma_set(Ma::Open, "taken straight off");
    s_ma_spent = true;
    set_state(ReloadState::MagHeld, "magazine taken off the gun");
    reload_drop_press();
}

// THE MAGAZINE'S ZONES, SHOWN (slidemarker, the menu's "Show grab zones"): where the hand takes the magazine in the gun,
// and the mouth a magazine is pushed back in at -- each the size of its reach, green while the hand (or the magazine in
// it) is inside. For setting magazine.grabOffset / grabRadius and checking pullOut by eye.
void ma_markers_tick() {
    static ZoneSphere s_grab, s_mouth;
    const auto& m = ma_w();
    float czo[3] = {0.0f, 0.0f, 0.0f}, czr = 0.0f;
    const bool cal_mag = cal_zone_mag(czo, &czr);
    const bool on = (g_cfg.slide_marker && s_snap.poses_ok && (m.pull_any() || m.push_in.set() || m.push_in_full.set())) || (cal_mag && s_snap.poses_ok);
    // The grab zone: the magazine is in the gun and the hand may take it (always, while it is being calibrated).
    bool grab_shown = false;
    // Unlocked, the magazine is taken by a grab whether or not it has a pull (taken straight off without one).
    if (on && s_reload == ReloadState::Idle && (s_ma == Ma::None || s_ma == Ma::Unlocked) && (m.pull_any() || cal_mag || s_ma == Ma::Unlocked)) {
        Vec3 gp{}, hw{}; float r = 0.0f;
        if (ma_grab_point(&gp, &r)) {
            bool hot = false;
            if (ma_off_hand_world(&hw)) { const float dx = hw.x - gp.x, dy = hw.y - gp.y, dz = hw.z - gp.z; hot = dx * dx + dy * dy + dz * dz <= r * r; }
            zone_sphere_show(s_grab, reload_world_room(gp, s_snap.head), gp, 2.0f * r / 100.0f, hot, "MAGANIM grab zone");
            grab_shown = true;
        }
    }
    if (!grab_shown) zone_sphere_hide(s_grab);
    // The mouth: a magazine is out (in the hand or at the belt) and goes back along the pull.
    bool mouth_shown = false;
    if (on && (s_reload == ReloadState::MagOut || s_reload == ReloadState::MagHeld) && s_ma != Ma::Pull && s_ma != Ma::Push) {
        Vec3 mouth{};
        if ((s_ma_rest_ok || ma_capture_rest()) && ma_mouth_world(&mouth)) {
            float r = 12.0f;
            { XformD gx{}; if (ma_gun_world(&gx)) r = (float)((m.grab_radius > 0.0f ? m.grab_radius : 12.0f) * (gx.sx > 1e-6 ? gx.sx : 1.0)); }
            bool hot = false;
            if (s_reload == ReloadState::MagHeld && s_held_draw_ok && (s_engine_tick - s_held_draw_tick) <= 2u) {
                const Vec3 seen = held_draw_seen();
                const float dx = seen.x - mouth.x, dy = seen.y - mouth.y, dz = seen.z - mouth.z;
                hot = dx * dx + dy * dy + dz * dz <= r * r;
            }
            zone_sphere_show(s_mouth, reload_world_room(mouth, s_snap.head), mouth, 2.0f * r / 100.0f, hot, "MAGANIM mouth zone");
            mouth_shown = true;
        }
    }
    if (!mouth_shown) zone_sphere_hide(s_mouth);
}

bool ma_fire_blocked() {
    return s_ma == Ma::Unlocked || (s_ma == Ma::Pull && !s_ma_grip_lock) || s_ma == Ma::Push || s_ma == Ma::Cover ||
           (s_ma == Ma::Play && (s_ma_why == MaWhy::Unlock || s_ma_why == MaWhy::Return || s_ma_why == MaWhy::Finish ||
                                 s_ma_why == MaWhy::CoverClose || s_ma_why == MaWhy::CoverBack));
}
// No new two-handed grip: the hand is on the magazine, or the magazine is out of a gun whose grip it is.
bool ma_two_hand_blocked() {
    if (s_ma_zone_hot || s_ma == Ma::Pull || s_ma == Ma::Push || s_ma == Ma::Unlocked || s_ma == Ma::Cover) return true;
    if (s_ma == Ma::Play && s_ma_why != MaWhy::Insert) return true;
    return rw_held().two_hand_needs_mag && (s_reload != ReloadState::Idle || s_ma == Ma::Open);
}
// The well while the animation holds the gun: the magazine's rest, not the part the animation threw elsewhere.
bool ma_well_override(Vec3* loc, Vec3* rot, bool* rot_ok) {
    if (s_ma == Ma::None || !s_ma_rest_ok) return false;
    Quat q{};
    if (!ma_rest_world(loc, &q)) return false;
    if (rot != nullptr && rot_ok != nullptr) {
        float p = 0.0f, y = 0.0f, r = 0.0f;
        quat_to_rotator(q.x, q.y, q.z, q.w, &p, &y, &r);
        *rot = Vec3{p, y, r}; *rot_ok = true;
    }
    return true;
}
// The eject is playing: the magazine is still on show and the per-tick re-hide stands off.
bool ma_owns_mag_hide() { return s_ma == Ma::Play && (s_ma_why == MaWhy::Eject || s_ma_why == MaWhy::AutoPull); }
// The seat being made is the spent magazine going back (its rounds as they were): asked once, by the seat.
bool ma_take_spent() { const bool s = s_ma_spent; s_ma_spent = false; return s; }

// THE WEAPON IN HAND CHANGED: its sequences are looked up now, so no walk lands mid-reload.
void rk_forget_failed();   // below, with the charge handle by animation
void ma_weapon_arrived() {
    rk_forget_failed();   // a sequence that was not loaded yet may be now
    gd_weapon_arrived();  // the class of the game's own drop to hide, looked up now rather than mid-reload
    s_cov_button = false;     // the last weapon's button-opened cover is not this one's
    s_am_eject_said = false;  // nor is its rack eject's evidence line
    const auto& m = ma_w();
    for (const rw::AnimRange* r : {&m.eject, &m.unlock, &m.insert, &m.pull_out, &m.pull_out_full, &m.push_in, &m.insert_full, &m.push_in_full, &rw_held().rack.anim})
        if (r->set()) ma_seq(r->anim, nullptr);
    // The grab and insert sounds too: a first post walks the object array, which belongs here and not at the instant the
    // hand takes a magazine.
    if (!rw_held().grab_sound.empty()) ak_find_event(rw_held().grab_sound);
    if (!rw_held().insert_sound.empty()) ak_find_event(rw_held().insert_sound);
    for (const std::string* ev : {&rw_held().rack.cover_grab_sound, &rw_held().rack.cover_open_sound, &rw_held().rack.cover_close_sound})
        if (!ev->empty()) ak_find_event(*ev);
}

// ---- THE CHARGE HANDLE BY ANIMATION (halo_vr_reloads.json chargeHandle.anim; user 2026-11-15: "turn the slide hand pose
// into a frame range, so it animates according to how far we've pulled the slide ... the entire weapon too"). While the hand
// works the part, the gun is posed from that stretch of its own animation exactly as a magazine on the gun is: the pull
// picks the time, so the slide and everything the animation moves with it (the hammer, the bolt, the ejection port) stay
// in step, and the hand rides the part (its grip anchor is read off the part's socket, which the animation moves). The
// rack itself is decided as before, by the hand's travel; the animation only shows it. Let go, the gun plays from where it
// was back to `from` at the range's rate -- the slide snapping home -- or holds `to` on a slide still locked back, and goes
// back to its own animation (the ammunition pose and any hold of the game's reload carried across, as for a magazine).
// The magazine has the gun first: a rack never takes a gun the magazine is posing, and gives it up if the magazine starts.
std::string s_rk_weapon;
std::string s_rk_failed;        // weapon/animation whose sequence would not load: retried after 30 s or a weapon change
long long   s_rk_failed_at = 0;
float       s_rk_t = 0.0f;      // where in the range the gun is posed now
long long   s_rk_rel_at = 0;    // the hand let go: from here the gun plays to the range's end
float       s_rk_t_rel = 0.0f, s_rk_t_end = 0.0f;

bool rk_posed() { return s_rk_on; }
void rk_forget_failed() { s_rk_failed.clear(); }

void rk_end(const char* why, bool hand_back) {
    if (!s_rk_on) return;
    s_rk_on = false; s_rk_rel_at = 0; s_rk_weapon.clear();
    // Only the animation-range calibration (mode 7) poses the gun itself; any other calibration armed meanwhile leaves it
    // to us, and keeping the pose then left the gun frozen at the rack frame until some magazine action released it.
    const bool back = hand_back && s_ma == Ma::None && s_cal_mode != 7;
    if (back) ma_release(why);
    if (g_cfg.reload_vr_log || g_cfg.slide_log)
        API::get()->log_info("[Halo-CampE-UEVR] RACKANIM ends (%s)%s", why, back ? "" : ", the gun stays with the magazine");
}

void rk_tick() {
    if (!s_rk_on && !s_sl_held) return;   // the idle tick: nothing is read (rw_held() builds strings)
    const auto& rk = rw_held().rack;
    const rw::AnimRange& r = rk.anim;
    if (!s_rk_on && !r.set()) return;
    const bool usable = r.set() && reload_rack_available() && slide_weapon_ok() && s_cal_mode == 0;
    if (!s_rk_on) {
        if (!usable) return;
        if (s_ma != Ma::None || s_ma_posed) return;   // the magazine has the gun
        // Handed back this tick or the last: the gun's bones still show the single-node pose, so the body lock would take
        // its rest from them (the Magnum's lift missing: a gun sunk ~6.5 cm through the whole rack). Two ticks, as the
        // lock's own stale wait.
        if ((long long)s_engine_tick - s_ma_released_tick < 2) return;
        const std::string k = weapon_key();
        if (!s_rk_failed.empty() && now_ticks() - s_rk_failed_at < ms_to_ticks(30000) && s_rk_failed == k + "/" + r.anim) return;
        s_rk_on = true; s_rk_weapon = k; s_rk_rel_at = 0;
        if (g_cfg.reload_vr_log || g_cfg.slide_log)
            API::get()->log_info("[Halo-CampE-UEVR] RACKANIM begins: the gun follows the pull through '%s' %.2f -> %.2f s",
                                 r.anim.c_str(), r.from, r.to);
    }
    if (!usable) { rk_end("unavailable", true); return; }
    if (s_ma != Ma::None) { rk_end("the magazine took the gun", false); return; }
    { const std::string k = weapon_key(); if (!k.empty() && k != s_rk_weapon) { rk_end("the weapon changed", true); return; } }
    const float travel = g_cfg.slide_travel;
    const float frac = travel > 0.0f ? std::clamp(g_slide_pull.load(std::memory_order_relaxed) / travel, 0.0f, 1.0f) : 0.0f;
    // A slide already locked back shows the end of the range: the hand only releases it.
    const bool locked = s_sl_lock_pending && !s_sl_rack_done && !s_sl_fwd_empty;
    float t;
    if (s_sl_held) {
        s_rk_rel_at = 0;
        t = locked ? r.to : r.from + (r.to - r.from) * frac;
    } else {
        if (s_rk_rel_at == 0) { s_rk_rel_at = now_ticks(); s_rk_t_rel = s_rk_t; s_rk_t_end = locked ? r.to : r.from; }
        const float sec = (float)std::chrono::duration<double>(clock_t_::duration(now_ticks() - s_rk_rel_at)).count();
        const float rate = r.rate > 0.01f ? r.rate : 1.0f;
        const float span = s_rk_t_end - s_rk_t_rel;
        const bool done = sec * rate >= std::fabs(span);
        t = done ? s_rk_t_end : s_rk_t_rel + (span >= 0.0f ? sec : -sec) * rate;
        if (done) {
            ma_pose(r, t); s_rk_t = t;
            rk_end(locked ? "let go, still locked back" : "the part is home", true);
            return;
        }
    }
    if (!ma_pose(r, t)) {
        s_rk_failed = s_rk_weapon + "/" + r.anim; s_rk_failed_at = now_ticks();
        rk_end("its animation is not loaded: the part moves by the pull alone on this weapon", true);
        return;
    }
    s_rk_t = t;
}

} // namespace
