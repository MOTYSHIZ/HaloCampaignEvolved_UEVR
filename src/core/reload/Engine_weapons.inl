// core reload engine (runs while reloadvr or slidevr is on): how each weapon reloads by hand.
// Textual fragment, included by core/reload/ReloadEngine.cpp in its anonymous namespace, before the magazine block.
//
// THE PER-WEAPON TABLE (halo_vr_reloads.json, pure format in core/reload/ReloadWeapons). One entry per
// weapon: what it is loaded with (a magazine, or shells one at a time), whether the reload button
// drops its magazine, what the belt holds for it, its rack part and how that moves, and whether the
// support hand on the gun racks it by moving or the player grips the part. Read on the config poll
// (one stat a poll, the file only when it changed); game thread only, like everything that reads it.

namespace rw = halo::reloadweapons;

rw::Table          s_rw_table = rw::default_table();
uint32_t           s_rw_rev = 1;               // bumped whenever the table changes: the held entry is matched again
char               s_rw_path[MAX_PATH] = {0};
unsigned long long s_rw_stamp = 0;

unsigned long long rw_file_stamp(const char* path) {
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fa)) return 0;   // 0 = absent
    return (static_cast<unsigned long long>(fa.ftLastWriteTime.dwHighDateTime) << 32) | fa.ftLastWriteTime.dwLowDateTime;
}

bool rw_read_file(const char* path, std::string& text) {
    FILE* f = nullptr;
    if (fopen_s(&f, path, "rb") != 0 || f == nullptr) return false;
    char buf[4096];
    size_t n = 0;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0 && text.size() < (256u << 10)) text.append(buf, n);
    fclose(f);
    return true;
}

// The whole file replaced in one step: written beside it, then moved over it. Never truncated in
// place, so a failure leaves the old file as it was.
bool rw_replace_file(const char* path, const std::string& text) {
    char tmp[MAX_PATH] = {0};
    sprintf_s(tmp, sizeof(tmp), "%s.tmp", path);
    FILE* f = nullptr;
    if (fopen_s(&f, tmp, "wb") != 0 || f == nullptr) return false;
    const bool wrote = fwrite(text.data(), 1, text.size(), f) == text.size();
    fclose(f);
    if (!wrote || !MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING)) { DeleteFileA(tmp); return false; }
    return true;
}

void rw_poll() {
    if (s_rw_path[0] == 0) return;
    const unsigned long long stamp = rw_file_stamp(s_rw_path);
    if (stamp == s_rw_stamp) return;
    s_rw_stamp = stamp;
    if (stamp == 0) {
        s_rw_table = rw::default_table();
        ++s_rw_rev;
        API::get()->log_info("[Halo-CampE-UEVR] RELOAD weapons: no %s -- using the built-in table", s_rw_path);
        return;
    }
    std::string text;
    if (!rw_read_file(s_rw_path, text)) { s_rw_stamp = ~0ull; return; }   // an editor may hold it mid-save
    rw::Table t;
    const rw::ParseResult r = rw::table_from_json(text.data(), text.size(), t);
    if (!r.ok) {
        // Keep what is running: a half-typed edit must not change how your guns reload.
        API::get()->log_info("[Halo-CampE-UEVR] RELOAD weapons: %s NOT applied -- %s. The previous table stays in use "
                             "until the file reads cleanly.", s_rw_path, r.error.c_str());
        return;
    }
    // AN UNTOUCHED FILE FOLLOWS THE BUILD. Its stamp still matches its text, so nobody has edited it:
    // when this build's table differs, the file is rewritten with it. An edited file is never touched.
    if (r.untouched) {
        const std::string now = rw::table_to_json(rw::default_table(), true);
        if (now != text) {
            if (rw_replace_file(s_rw_path, now)) {
                s_rw_stamp = rw_file_stamp(s_rw_path);
                API::get()->log_info("[Halo-CampE-UEVR] RELOAD weapons: %s was never edited -- rewritten with this "
                                     "build's table", s_rw_path);
            }
            t = rw::default_table();
        }
    }
    s_rw_table = std::move(t);
    ++s_rw_rev;
    std::string ign;
    for (const std::string& k : r.ignored) { if (!ign.empty()) ign += ", "; ign += k; }
    API::get()->log_info("[Halo-CampE-UEVR] RELOAD weapons: %d weapon(s) from %s%s%s", (int)s_rw_table.weapons.size(),
                         s_rw_path, ign.empty() ? "" : " -- IGNORED (no such setting): ", ign.c_str());
}

std::string weapon_stem_lc_for(const std::string& key);   // Engine_rack.inl

bool cal_running();          // a reload calibration runs (ReloadEngine.cpp)
void ma_weapon_arrived();    // the magazine by animation looks up the new weapon's sequences (Engine_mag_anim.inl)
bool s_rw_on = false;        // the weapon in hand has an entry of its own, enabled
bool s_rw_has_key = false;   // there is a weapon in hand

// THE ENTRY FOR THE WEAPON IN HAND, whatever its switch says (a calibration writes into it before it is switched on),
// matched again only when the weapon or the table changes.
const rw::Weapon& rw_held_entry() {
    static std::string s_key, s_stem;
    static uint32_t s_rev = 0;
    static const rw::Weapon* s_w = nullptr;
    const std::string key = weapon_key();
    const std::string stem = key.empty() ? std::string() : weapon_stem_lc_for(key);
    if (s_w == nullptr || s_rev != s_rw_rev || key != s_key || stem != s_stem) {
        const bool weapon_changed = key != s_key;
        s_key = key; s_stem = stem; s_rev = s_rw_rev;
        s_w = &rw::match_weapon(s_rw_table, key, stem);
        s_rw_on = rw::manual_on(s_rw_table, *s_w);
        s_rw_has_key = !key.empty();
        if (!key.empty() && (weapon_changed || g_cfg.reload_vr_log))
            API::get()->log_info("[Halo-CampE-UEVR] RELOAD weapons: %s -> %s", key.c_str(),
                                 s_rw_on ? "manual reload ON (its own entry)"
                                         : (s_w == &s_rw_table.fallback ? "manual reload OFF (no entry of its own: the game's reload)"
                                                                        : "manual reload OFF (its entry says \"enabled\": false)"));
        if (s_rw_on) ma_weapon_arrived();
        if (g_cfg.reload_vr_log && !key.empty())
            API::get()->log_info("[Halo-CampE-UEVR] RELOAD weapons: %s (%s) -> entry '%s': feed %s, reload button %s, "
                                 "rack %s%s", key.c_str(), stem.c_str(), s_w->name.c_str(), rw::feed_name(s_w->feed),
                                 s_w->reload_button ? "drops the magazine" : "does nothing",
                                 rw::rack_spec(*s_w).empty() ? "(none)" : rw::rack_spec(*s_w).c_str(),
                                 s_w->rack.support_grip_racks ? ", the support grip racks it" : "");
    }
    return *s_w;
}

// MANUAL RELOAD FOR THE WEAPON IN HAND (user 2026-11-13): only a weapon with an entry of its own, switched on. Off, the
// weapon reloads the game's own way: the button goes straight to the game, the count and the counters are the game's,
// and nothing racks, drops or hides.
bool rw_manual_on()  { rw_held_entry(); return s_rw_on; }
bool rw_manual_off() { rw_held_entry(); return s_rw_has_key && !s_rw_on; }

// THE ENTRY THE RELOAD READS: the weapon's own while its manual reload runs (or a calibration works on it), else
// "default" -- which racks nothing and has no port and no animation.
const rw::Weapon& rw_held() {
    const rw::Weapon& w = rw_held_entry();
    return (s_rw_on || cal_running()) ? w : s_rw_table.fallback;
}

// The held weapon takes shells one at a time (and the manual reload runs).
bool rw_shell_feed() { return reload_manual_available() && rw_held().feed == rw::Feed::Shell; }
