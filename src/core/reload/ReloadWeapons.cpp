#include "core/reload/ReloadWeapons.hpp"
#include <algorithm>

#include "core/JsonLite.hpp"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace halo::reloadweapons {

namespace {

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

Weapon weapon(const char* name, const char* part) {
    Weapon w;
    w.name = name;
    w.match.push_back(name);
    if (part != nullptr && part[0] != 0) w.rack.parts.push_back(part);
    return w;
}

// Built-in values in the file's own units, so an entry reads as the calibration that produced it.
void set3(float dst[3], float a, float b, float c) { dst[0] = a; dst[1] = b; dst[2] = c; }
void set7(float dst[7], const float (&src)[7]) { for (int i = 0; i < 7; ++i) dst[i] = src[i]; }
// chargeHandle.grabOffset: cm forward, right, up from the part (the Rack keeps metres, back positive).
void grab_cm(Rack& r, float fwd, float right, float up) { r.zone_back = -fwd / 100.0f; r.zone_right = right / 100.0f; r.zone_up = up / 100.0f; }
// A reload hint's place as the menu's hint calibration saves it: offset (right, up, back, cm), size, chevron
// (-1 = the hint's own, 0 down, 1 right, 2 up, 3 left) and, when turned with the gun, its rotation (pitch, yaw, roll).
PromptAdj hint(float r, float u, float b, float scale, int dir = -1) {
    PromptAdj a;
    set3(a.off, r, u, b);
    a.scale = scale;
    a.dir = dir;
    return a;
}
PromptAdj hint(float r, float u, float b, float scale, int dir, float pitch, float yaw, float roll) {
    PromptAdj a = hint(r, u, b, scale, dir);
    a.has_rot = true;
    set3(a.rot, pitch, yaw, roll);
    return a;
}
constexpr int kChevronOwn = -1, kChevronDown = 0, kChevronRight = 1;
// The controller hold a magazine-hold calibration saves with the arms drawn: the reloadhandoff / reloadhandrot defaults
// (3 cm forward, 3 right, 3 down, pitched 90 degrees), pinned per weapon.
constexpr float kCtrlHoldDrawn[7] = {3.0f, 3.0f, -3.0f, 0.0f, 0.7071f, 0.0f, 0.7071f};

// FNV-1a, 32 bit: the stamp of a generated file.
uint32_t fnv1a(const std::string& s) {
    uint32_t h = 2166136261u;
    for (unsigned char c : s) { h ^= c; h *= 16777619u; }
    return h;
}

constexpr const char* kStampKey = "\"_generated\": \"";

// The text with its "_generated" line taken out, and that line's value.
std::string strip_stamp(const std::string& text, std::string* value) {
    const std::size_t at = text.find(kStampKey);
    if (at == std::string::npos) return text;
    std::size_t line0 = text.rfind('\n', at);
    line0 = (line0 == std::string::npos) ? 0 : line0 + 1;
    std::size_t line1 = text.find('\n', at);
    line1 = (line1 == std::string::npos) ? text.size() : line1 + 1;
    const std::size_t v0 = at + std::strlen(kStampKey);
    const std::size_t v1 = text.find('"', v0);
    if (value != nullptr && v1 != std::string::npos && v1 < line1) *value = text.substr(v0, v1 - v0);
    return text.substr(0, line0) + text.substr(line1);
}

std::string esc(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += c; }
        else if (static_cast<unsigned char>(c) < 0x20) { char b[8]; std::snprintf(b, sizeof(b), "\\u%04x", c); o += b; }
        else o += c;
    }
    return o;
}

std::string num(float v) {
    char b[32];
    std::snprintf(b, sizeof(b), "%.4f", static_cast<double>(v));
    std::string s(b);
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    if (s == "-0") s = "0";
    return s;
}

std::string str_list(const std::vector<std::string>& v) {
    if (v.size() == 1) return "\"" + esc(v[0]) + "\"";
    std::string o = "[";
    for (std::size_t i = 0; i < v.size(); ++i) o += (i ? ", \"" : "\"") + esc(v[i]) + "\"";
    return o + "]";
}

// A hold: null, or 7 numbers (cm, then a quaternion).
std::string hold_json(const char* key, bool have, const float h[7]) {
    std::string o = std::string("      \"") + key + "\": ";
    if (!have) return o + "null,\n";
    o += "[";
    for (int i = 0; i < 7; ++i) o += (i ? ", " : "") + num(h[i]);
    return o + "],\n";
}

std::string range_json(const AnimRange& r) {
    if (r.anim.empty()) return "null";
    return "{ \"anim\": \"" + esc(r.anim) + "\", \"from\": " + num(r.from) + ", \"to\": " + num(r.to) + ", \"rate\": " + num(r.rate) + " }";
}
std::string vec3_json(bool have, const float v[3]) {
    if (!have) return "null";
    return "[" + num(v[0]) + ", " + num(v[1]) + ", " + num(v[2]) + "]";
}
std::string mag_json(const MagAnim& m) {
    std::string o = "{\n";
    o += "        \"ejectButton\": \"" + std::string(eject_button_name(m.eject_button)) + "\",\n";
    o += "        \"ejectAnim\": " + range_json(m.eject) + ",\n";
    o += "        \"hideOnEjectEnd\": " + (m.hide_on_eject_end.empty() ? std::string("[]") : str_list(m.hide_on_eject_end)) + ",\n";
    o += "        \"ammoParts\": " + (m.ammo_parts.empty() ? std::string("[]") : str_list(m.ammo_parts)) + ",\n";
    o += "        \"ammoShowAt\": " + (m.ammo_show_at < 0.0f ? std::string("null") : num(m.ammo_show_at)) + ",\n";
    o += "        \"unlockAnim\": " + range_json(m.unlock) + ",\n";
    o += "        \"unlockSound\": " + (m.unlock_sound.empty() ? std::string("null") : "\"" + esc(m.unlock_sound) + "\"") + ",\n";
    o += std::string("        \"pullNeedsRelease\": ") + (m.pull_needs_release ? "true" : "false") + ",\n";
    o += std::string("        \"gripInWell\": ") + (m.grip_in_well ? "true" : "false") + ",\n";
    o += "        \"pullOutAnim\": " + range_json(m.pull_out) + ",\n";
    o += "        \"pullOutAnimFull\": " + range_json(m.pull_out_full) + ",\n";
    o += "        \"pullOut\": " + vec3_json(m.have_pull, m.pull) + ",\n";
    o += "        \"pushInAnimEmpty\": " + range_json(m.push_in) + ",\n";
    o += "        \"pushInAnimFull\": " + range_json(m.push_in_full) + ",\n";
    o += "        \"insertAnimEmpty\": " + range_json(m.insert) + ",\n";
    o += "        \"insertAnimFull\": " + range_json(m.insert_full) + ",\n";
    o += "        \"grabOffset\": " + vec3_json(true, m.grab_off) + ",\n";
    o += "        \"grabRadius\": " + (m.grab_radius < 0.0f ? std::string("null") : num(m.grab_radius)) + "\n";
    o += "      }";
    return o;
}

// One entry, every field written, so the file is the whole table and nothing in it is hidden.
std::string prompts_json(const PromptAdj p[kPromptKinds]);   // below, with its reader
std::string weapon_json(const Weapon& w, bool fallback) {
    std::string o = "{\n";
    if (!fallback) o += "      \"match\": " + str_list(w.match) + ",\n";
    if (!fallback) o += std::string("      \"enabled\": ") + (w.enabled ? "true" : "false") + ",\n";
    o += std::string("      \"useChargeHandle\": ") + (w.use_charge_handle ? "true" : "false") + ",\n";
    o += std::string("      \"twoHandNeedsMagazine\": ") + (w.two_hand_needs_mag ? "true" : "false") + ",\n";
    o += std::string("      \"loadGripHolds\": ") + (w.load_grip_holds ? "true" : "false") + ",\n";
    o += std::string("      \"chamber\": ") + (w.chamber ? "true" : "false") + ",\n";
    o += "      \"chamberRounds\": " + std::to_string(w.chamber_rounds) + ",\n";
    o += std::string("      \"feed\": \"") + feed_name(w.feed) + "\",\n";
    o += std::string("      \"reloadButton\": ") + (w.reload_button ? "true" : "false") + ",\n";
    o += "      \"pouchPart\": \"" + esc(w.pouch_part) + "\",\n";
    o += "      \"magInsert\": " + (w.mag_insert < 0.0f ? std::string("null") : num(w.mag_insert)) + ",\n";
    o += hold_json("handHold", w.have_hold, w.hold);
    o += hold_json("handHoldInsert", w.have_hold_insert, w.hold_insert);
    o += "      \"handHoldOffset\": ";
    if (!w.have_hand_hold_off) o += "null,\n";
    else { o += "["; for (int i = 0; i < 3; ++i) o += (i ? ", " : "") + num(w.hand_hold_off[i]); o += "],\n"; }
    o += hold_json("controllerHold", w.have_ctrl_hold, w.ctrl_hold);
    o += hold_json("handOffset", w.have_hand_off, w.hand_off);
    o += std::string("      \"handShape\": \"") + shape_name(w.shape) + "\",\n";
    o += "      \"handPose\": " + (w.hand_pose.empty() ? std::string("null") : "\"" + esc(w.hand_pose) + "\"") + ",\n";
    o += "      \"handPoseOverride\": " + (w.hand_pose_override.empty() ? std::string("null") : "\"" + esc(w.hand_pose_override) + "\"") + ",\n";
    o += "      \"grabSound\": " + (w.grab_sound.empty() ? std::string("null") : "\"" + esc(w.grab_sound) + "\"") + ",\n";
    o += "      \"seatRadius\": " + (w.seat_radius < 0.0f ? std::string("null") : num(w.seat_radius)) + ",\n";
    o += "      \"insertSound\": " + (w.insert_sound.empty() ? std::string("null") : "\"" + esc(w.insert_sound) + "\"") + ",\n";
    o += "      \"prompts\": " + prompts_json(w.prompt) + ",\n";
    o += "      \"bodyBone\": " + (w.body_bone.empty() ? std::string("null") : "\"" + esc(w.body_bone) + "\"") + ",\n";
    o += "      \"hideGameDrop\": " + (w.hide_game_drop.empty() ? std::string("null") : "\"" + esc(w.hide_game_drop) + "\"") + ",\n";
    o += "      \"shotAnimTrimMs\": " + (w.shot_anim_trim_ms < 0 ? std::string("null") : std::to_string(w.shot_anim_trim_ms)) + ",\n";
    o += "      \"shotAnimReturnMs\": " + (w.shot_anim_return_ms < 0 ? std::string("null") : std::to_string(w.shot_anim_return_ms)) + ",\n";
    o += "      \"loadPort\": ";
    if (!w.have_port) o += "null,\n";
    else { o += "["; for (int i = 0; i < 10; ++i) o += (i ? ", " : "") + num(w.port[i]); o += "],\n"; }
    o += "      \"loadPushMs\": " + (w.load_push_ms < 0 ? std::string("null") : std::to_string(w.load_push_ms)) + ",\n";
    o += "      \"loadHoldMs\": " + (w.load_hold_ms < 0 ? std::string("null") : std::to_string(w.load_hold_ms)) + ",\n";
    o += "      \"magazine\": " + mag_json(w.mag) + ",\n";
    const Rack& r = w.rack;
    o += "      \"chargeHandle\": {\n";
    o += "        \"part\": " + (r.parts.empty() ? std::string("\"\"") : str_list(r.parts)) + ",\n";
    o += std::string("        \"motion\": \"") + motion_name(r.motion) + "\",\n";
    o += std::string("        \"hinge\": ") + (r.hinge ? "true" : "false") + ",\n";
    o += std::string("        \"afterEveryShot\": ") + (r.after_every_shot ? "true" : "false") + ",\n";
    o += std::string("        \"onlyWhenNeeded\": ") + (r.only_when_needed ? "true" : "false") + ",\n";
    o += std::string("        \"supportGripRacks\": ") + (r.support_grip_racks ? "true" : "false") + ",\n";
    o += std::string("        \"holdStill\": ") + (r.hold_still ? "true" : "false") + ",\n";
    o += std::string("        \"absolute\": ") + (r.absolute ? "true" : "false") + ",\n";
    o += std::string("        \"hand\": \"") + hand_name(r.hand) + "\",\n";
    // Unreal's axes and units: cm forward, right, up (the gun's frame), from the part to where it is gripped.
    o += "        \"grabOffset\": [" + num(-r.zone_back * 100.0f) + ", " + num(r.zone_right * 100.0f) + ", " + num(r.zone_up * 100.0f) + "],\n";
    o += "        \"lockedPull\": " + (r.locked_pull < 0.0f ? std::string("null") : num(r.locked_pull)) + ",\n";
    o += std::string("        \"releaseButton\": ") + (r.release_button ? "true" : "false") + ",\n";
    o += "        \"lockBack\": " + (r.lock_back < 0.0f ? std::string("null") : num(r.lock_back)) + ",\n";
    o += "        \"grabRadius\": " + (r.zone_radius < 0.0f ? std::string("null") : num(r.zone_radius * 100.0f)) + ",\n";
    o += "        \"ejectRound\": " + (r.eject_round.empty() ? std::string("null") : "\"" + esc(r.eject_round) + "\"") + ",\n";
    o += "        \"ejectRoundScale\": " + num(r.eject_round_scale) + ",\n";
    o += "        \"coverGrabSound\": " + (r.cover_grab_sound.empty() ? std::string("null") : "\"" + esc(r.cover_grab_sound) + "\"") + ",\n";
    o += "        \"coverOpenSound\": " + (r.cover_open_sound.empty() ? std::string("null") : "\"" + esc(r.cover_open_sound) + "\"") + ",\n";
    o += "        \"coverCloseSound\": " + (r.cover_close_sound.empty() ? std::string("null") : "\"" + esc(r.cover_close_sound) + "\"") + ",\n";
    o += "        \"ejectFrom\": " + (r.have_eject ? "[" + num(r.eject_from[0]) + ", " + num(r.eject_from[1]) + ", " + num(r.eject_from[2]) + "]" : std::string("null")) + ",\n";
    o += "        \"ejectDir\": [" + num(r.eject_dir[0]) + ", " + num(r.eject_dir[1]) + ", " + num(r.eject_dir[2]) + "],\n";
    o += "        \"ejectSpeed\": " + num(r.eject_speed) + ",\n";
    o += std::string("        \"ejectsLiveRound\": ") + (r.ejects_live ? "true" : "false") + ",\n";
    o += "        \"chamberRound\": " + (r.have_chamber_round
             ? "{ \"at\": [" + num(r.chamber_at[0]) + ", " + num(r.chamber_at[1]) + ", " + num(r.chamber_at[2]) + "], \"rot\": [" +
               num(r.chamber_rot[0]) + ", " + num(r.chamber_rot[1]) + ", " + num(r.chamber_rot[2]) + "], \"scale\": " + num(r.chamber_scale) + " }"
             : std::string("null")) + ",\n";
    o += "        \"chamberLift\": " + num(r.chamber_lift) + ",\n";
    o += "        \"handGrip\": ";
    if (!r.have_hand_grip) o += "null,\n";
    else { o += "["; for (int i = 0; i < 7; ++i) o += (i ? ", " : "") + num(r.hand_grip[i]); o += "],\n"; }
    o += "        \"handPoseOffset\": ";
    if (!r.have_hand_pose_off) o += "null,\n";
    else { o += "["; for (int i = 0; i < 3; ++i) o += (i ? ", " : "") + num(r.hand_pose_off[i]); o += "],\n"; }
    o += "        \"handPoseOverride\": " + (r.hand_pose_override.empty() ? std::string("null") : "\"" + esc(r.hand_pose_override) + "\"") + ",\n";
    o += "        \"anim\": " + range_json(r.anim) + ",\n";
    o += "        \"coverCloseAnim\": " + range_json(r.cover_close) + ",\n";
    o += "        \"coverTravel\": " + num(r.cover_travel) + ",\n";
    o += "        \"handPose\": " + (r.hand_pose.empty() ? std::string("null") : "\"" + esc(r.hand_pose) + "\"") + "\n";
    o += "      }\n    }";
    return o;
}

// ---- READING
using jsonlite::Value;

struct Ctx {
    const char* text;
    std::string err;
    std::vector<std::string> ignored;
    bool fail(const Value& v, const std::string& what) {
        if (!err.empty()) return false;
        int line = 0, col = 0;
        jsonlite::line_col(text, v.at, line, col);
        char b[64];
        std::snprintf(b, sizeof(b), "line %d col %d: ", line, col);
        err = b + what;
        return false;
    }
};

bool read_bool(Ctx& c, const Value& v, const std::string& where, bool& out) {
    if (v.is_null()) return true;
    if (!v.is_bool()) return c.fail(v, where + " must be true or false");
    out = v.b;
    return true;
}

bool read_num(Ctx& c, const Value& v, const std::string& where, float& out, bool null_is_unset, float unset) {
    if (v.is_null()) { if (null_is_unset) out = unset; return true; }
    if (!v.is_num() || !std::isfinite(v.n)) return c.fail(v, where + " must be a number");
    out = static_cast<float>(v.n);
    return true;
}

bool read_str_list(Ctx& c, const Value& v, const std::string& where, std::vector<std::string>& out) {
    if (v.is_null()) return true;
    std::vector<std::string> r;
    if (v.is_str()) { if (!v.s.empty()) r.push_back(v.s); }
    else if (v.is_arr()) {
        for (const Value& e : v.items) {
            if (!e.is_str()) return c.fail(e, where + " must hold text");
            if (!e.s.empty()) r.push_back(e.s);
        }
    } else return c.fail(v, where + " must be text or a list of text");
    out = r;
    return true;
}

// A pose from the library: null (none) or "<clip>:<frame>". Whether the library has it is the plugin's business (a
// name it does not know is reported there and falls back to the built-in hold); here only the form is checked.
bool read_pose(Ctx& c, const Value& e, const std::string& where, std::string& out) {
    if (e.is_null()) { out.clear(); return true; }
    const char* form = " must be null or a pose name, \"<clip>:<frame>\" (e.g. \"rifle-empty:732\")";
    if (!e.is_str()) return c.fail(e, where + form);
    const std::size_t colon = e.s.rfind(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 >= e.s.size()) return c.fail(e, where + form);
    for (std::size_t j = colon + 1; j < e.s.size(); ++j)
        if (!std::isdigit(static_cast<unsigned char>(e.s[j]))) return c.fail(e, where + form);
    out = e.s;
    return true;
}

bool read_hold(Ctx& c, const Value& e, const std::string& where, bool& have, float out[7]);
bool read_range(Ctx& c, const Value& e, const std::string& where, AnimRange& r);
bool read_vec3(Ctx& c, const Value& e, const std::string& where, bool& have, float out[3], const char* what);
// "prompts": { "pull": { "offset": [right, up, back], "scale": x, "chevron": "down", "rotation": [p, y, r] }, "mag": ...,
// "shell": ..., "insert": ... }, or null. "chevron" (down / right / up / left) and "rotation" are optional.
const char* const kChevron[4] = {"down", "right", "up", "left"};
bool read_prompts(Ctx& c, const Value& v, const std::string& where, PromptAdj out[kPromptKinds]) {
    if (v.is_null()) { for (int i = 0; i < kPromptKinds; ++i) out[i] = PromptAdj{}; return true; }
    if (!v.is_obj()) return c.fail(v, where + " must be null or an object with pull / mag / shell / insert");
    for (std::size_t i = 0; i < v.keys.size(); ++i) {
        const std::string& k = v.keys[i];
        if (!k.empty() && k[0] == '_') continue;
        const int idx = k == "pull" ? 0 : k == "mag" ? 1 : k == "shell" ? 2 : k == "insert" ? 3 : -1;
        if (idx < 0) return c.fail(v.items[i], where + "." + k + ": only pull, mag, shell and insert");
        const Value& e = v.items[i];
        PromptAdj a{};
        if (!e.is_null()) {
            if (!e.is_obj()) return c.fail(e, where + "." + k + " must be null or { offset, scale }");
            for (std::size_t j = 0; j < e.keys.size(); ++j) {
                const std::string& f = e.keys[j];
                const std::string w = where + "." + k + "." + f;
                if (f == "offset") { bool have = false; if (!read_vec3(c, e.items[j], w, have, a.off, "right, up, back (cm)")) return false;
                                     for (float& o : a.off) o = std::clamp(o, -100.0f, 100.0f); }
                else if (f == "scale") { if (!read_num(c, e.items[j], w, a.scale, true, 1.0f)) return false;
                                         if (!(a.scale >= 0.1f && a.scale <= 10.0f)) a.scale = 1.0f; }
                else if (f == "chevron") {
                    const Value& cv = e.items[j];
                    if (cv.is_null()) { a.dir = -1; continue; }
                    if (!cv.is_str()) return c.fail(cv, w + " must be \"down\", \"right\", \"up\" or \"left\"");
                    a.dir = -1;
                    for (int d = 0; d < 4; ++d) if (lower(cv.s) == kChevron[d]) a.dir = d;
                    if (a.dir < 0) return c.fail(cv, w + " must be \"down\", \"right\", \"up\" or \"left\"");
                }
                else if (f == "rotation") { if (!read_vec3(c, e.items[j], w, a.has_rot, a.rot, "pitch, yaw, roll (degrees, in the gun's frame)")) return false; }
            }
        }
        out[idx] = a;
    }
    return true;
}
std::string prompts_json(const PromptAdj p[kPromptKinds]) {
    bool any = false;
    for (int i = 0; i < kPromptKinds; ++i) if (!p[i].is_default()) any = true;
    if (!any) return "null";
    std::string o = "{";
    const char* names[kPromptKinds] = {"pull", "mag", "shell", "insert"};
    for (int i = 0; i < kPromptKinds; ++i) {
        o += std::string(i ? ", " : " ") + "\"" + names[i] + "\": { \"offset\": [" + num(p[i].off[0]) + ", " + num(p[i].off[1]) + ", " +
             num(p[i].off[2]) + "], \"scale\": " + num(p[i].scale);
        if (p[i].dir >= 0 && p[i].dir < 4) o += std::string(", \"chevron\": \"") + kChevron[p[i].dir] + "\"";
        if (p[i].has_rot) o += ", \"rotation\": [" + num(p[i].rot[0]) + ", " + num(p[i].rot[1]) + ", " + num(p[i].rot[2]) + "]";
        o += " }";
    }
    return o + " }";
}
bool read_rack(Ctx& c, const Value& v, const std::string& where, Rack& r) {
    if (v.is_null()) return true;
    if (!v.is_obj()) return c.fail(v, where + " must be an object");
    for (std::size_t i = 0; i < v.keys.size(); ++i) {
        const std::string& k = v.keys[i];
        const Value& e = v.items[i];
        const std::string w = where + "." + k;
        if (!k.empty() && k[0] == '_') continue;
        if (k == "part") { if (!read_str_list(c, e, w, r.parts)) return false; }
        else if (k == "motion") {
            if (e.is_null()) continue;
            if (!e.is_str()) return c.fail(e, w + " must be \"slide\", \"pump\" or \"pulldown\"");
            const std::string m = lower(e.s);
            if (m == "slide") r.motion = Motion::Slide;
            else if (m == "pump") r.motion = Motion::Pump;
            else if (m == "pulldown") r.motion = Motion::PullDown;
            else return c.fail(e, w + " must be \"slide\", \"pump\" or \"pulldown\"");
        }
        else if (k == "hinge") { if (!read_bool(c, e, w, r.hinge)) return false; }
        else if (k == "afterEveryShot") { if (!read_bool(c, e, w, r.after_every_shot)) return false; }
        else if (k == "onlyWhenNeeded") { if (!read_bool(c, e, w, r.only_when_needed)) return false; }
        else if (k == "supportGripRacks") { if (!read_bool(c, e, w, r.support_grip_racks)) return false; }
        else if (k == "holdStill") { if (!read_bool(c, e, w, r.hold_still)) return false; }
        else if (k == "absolute") { if (!read_bool(c, e, w, r.absolute)) return false; }
        else if (k == "hand") {
            if (e.is_null()) continue;
            if (!e.is_str()) return c.fail(e, w + " must be \"free\", \"pump\" or \"handle\"");
            const std::string h = lower(e.s);
            if (h == "free") r.hand = Hand::Free;
            else if (h == "pump") r.hand = Hand::Pump;
            else if (h == "handle") r.hand = Hand::Handle;
            else return c.fail(e, w + " must be \"free\", \"pump\" or \"handle\"");
        }
        else if (k == "zoneBack") { if (!read_num(c, e, w, r.zone_back, true, 0.0f)) return false; }
        else if (k == "zoneUp") { if (!read_num(c, e, w, r.zone_up, true, 0.0f)) return false; }
        else if (k == "zoneRight") { if (!read_num(c, e, w, r.zone_right, true, 0.0f)) return false; }
        else if (k == "lockedPull") { if (!read_num(c, e, w, r.locked_pull, true, -1.0f)) return false; }
        else if (k == "releaseButton") { if (!read_bool(c, e, w, r.release_button)) return false; }
        else if (k == "lockBack") { if (!read_num(c, e, w, r.lock_back, true, -1.0f)) return false; if (r.lock_back > 20.0f) r.lock_back = 20.0f; }
        else if (k == "zoneRadius") { if (!read_num(c, e, w, r.zone_radius, true, -1.0f)) return false; }
        // chargeHandle's own names (2026-11-13): cm, Unreal's axes. zoneBack/Up/Right and zoneRadius (metres) still read.
        else if (k == "grabRadius") {
            float cm = -1.0f;
            if (!read_num(c, e, w, cm, true, -1.0f)) return false;
            r.zone_radius = cm < 0.0f ? -1.0f : cm / 100.0f;
        }
        else if (k == "grabOffset") {
            if (e.is_null()) { r.zone_back = r.zone_up = r.zone_right = 0.0f; continue; }
            if (!e.is_arr() || e.items.size() != 3) return c.fail(e, w + " must be null or 3 numbers: forward, right, up (cm)");
            float g[3];
            for (std::size_t j = 0; j < 3; ++j) {
                if (!e.items[j].is_num() || !std::isfinite(e.items[j].n)) return c.fail(e.items[j], w + " must hold numbers");
                g[j] = static_cast<float>(e.items[j].n);
            }
            r.zone_back = -g[0] / 100.0f; r.zone_right = g[1] / 100.0f; r.zone_up = g[2] / 100.0f;
        }
        else if (k == "handPose") { if (!read_pose(c, e, w, r.hand_pose)) return false; }
        else if (k == "ejectRound") {
            if (e.is_null()) { r.eject_round.clear(); continue; }
            if (!e.is_str() || e.s.size() < 2 || e.s[0] != '/' || e.s.size() > 255)
                return c.fail(e, w + " must be null or a StaticMesh object path starting with / (e.g. /Game/.../SM_X.SM_X)");
            r.eject_round = e.s;
        }
        else if (k == "chamberRound") {
            if (e.is_null()) { r.have_chamber_round = false; continue; }
            if (!e.is_obj()) return c.fail(e, w + " must be null or { at, rot, scale }");
            r.have_chamber_round = true;
            for (std::size_t j = 0; j < e.keys.size(); ++j) {
                const std::string& f = e.keys[j];
                bool have = false;
                if (f == "at") { if (!read_vec3(c, e.items[j], w + ".at", have, r.chamber_at, "forward, right, up (cm)")) return false; }
                else if (f == "rot") { if (!read_vec3(c, e.items[j], w + ".rot", have, r.chamber_rot, "pitch, yaw, roll (degrees)")) return false; }
                else if (f == "scale") { if (!read_num(c, e.items[j], w + ".scale", r.chamber_scale, true, 1.0f)) return false;
                                         if (!(r.chamber_scale >= 0.1f && r.chamber_scale <= 10.0f)) r.chamber_scale = 1.0f; }
            }
        }
        else if (k == "ejectsLiveRound") { if (!read_bool(c, e, w, r.ejects_live)) return false; }
        else if (k == "chamberLift") { if (!read_num(c, e, w, r.chamber_lift, true, 0.0f)) return false;
                                       if (!(r.chamber_lift >= 0.0f && r.chamber_lift <= 10.0f)) r.chamber_lift = 0.0f; }
        else if (k == "ejectFrom") { if (!read_vec3(c, e, w, r.have_eject, r.eject_from, "forward, right, up (cm)")) return false; }
        else if (k == "ejectDir") {
            bool have = false; float d[3] = {0.0f, 0.0f, 0.0f};
            if (!read_vec3(c, e, w, have, d, "forward, right, up")) return false;
            const float n = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            if (have && n > 1e-4f) for (int j = 0; j < 3; ++j) r.eject_dir[j] = d[j] / n;
        }
        else if (k == "ejectSpeed") {
            if (!read_num(c, e, w, r.eject_speed, true, 2.0f)) return false;
            if (!(r.eject_speed >= 0.1f && r.eject_speed <= 10.0f)) r.eject_speed = 2.0f;
        }
        else if (k == "coverGrabSound" || k == "coverOpenSound" || k == "coverCloseSound") {
            std::string& dst = k == "coverGrabSound" ? r.cover_grab_sound : k == "coverOpenSound" ? r.cover_open_sound : r.cover_close_sound;
            if (e.is_null()) { dst.clear(); continue; }
            if (!e.is_str() || e.s.empty() || e.s.size() > 255) return c.fail(e, w + " must be null or a sound (a Wwise event's name)");
            dst = e.s;
        }
        else if (k == "ejectRoundScale") {
            if (!read_num(c, e, w, r.eject_round_scale, true, 1.0f)) return false;
            if (!(r.eject_round_scale > 0.05f && r.eject_round_scale < 20.0f)) r.eject_round_scale = 1.0f;
        }
        else if (k == "anim") { if (!read_range(c, e, w, r.anim)) return false; }
        else if (k == "coverCloseAnim") { if (!read_range(c, e, w, r.cover_close)) return false; }
        else if (k == "coverTravel") { if (!read_num(c, e, w, r.cover_travel, true, 12.0f)) return false; if (!(r.cover_travel > 1.0f)) r.cover_travel = 12.0f; }
        else if (k == "handGrip") { if (!read_hold(c, e, w, r.have_hand_grip, r.hand_grip)) return false; }
        else if (k == "handPoseOverride") {
            if (e.is_null()) { r.hand_pose_override.clear(); continue; }
            if (!e.is_str() || e.s.empty() || e.s.size() > 47) return c.fail(e, w + " must be null or the name of a pose in halo_vr_handposes.json (1-47 characters)");
            r.hand_pose_override = e.s;
        }
        else if (k == "handPoseOffset") {
            if (e.is_null()) { r.have_hand_pose_off = false; continue; }
            if (!e.is_arr() || e.items.size() != 3) return c.fail(e, w + " must be null or 3 numbers: x, y, z (cm)");
            for (std::size_t j = 0; j < 3; ++j) {
                if (!e.items[j].is_num() || !std::isfinite(e.items[j].n)) return c.fail(e.items[j], w + " must hold numbers");
                r.hand_pose_off[j] = static_cast<float>(e.items[j].n);
            }
            r.have_hand_pose_off = true;
        }
        else c.ignored.push_back(w);
    }
    return true;
}

// A hold: null (unset), or 7 numbers -- x, y, z in cm, then a quaternion, normalised here (all zero refused).
bool read_hold(Ctx& c, const Value& e, const std::string& where, bool& have, float out[7]) {
    if (e.is_null()) { have = false; return true; }
    if (!e.is_arr() || e.items.size() != 7) return c.fail(e, where + " must be null or 7 numbers: x, y, z (cm), then a quaternion x, y, z, w");
    float h[7];
    for (std::size_t j = 0; j < 7; ++j) {
        if (!e.items[j].is_num() || !std::isfinite(e.items[j].n)) return c.fail(e.items[j], where + " must hold numbers");
        h[j] = static_cast<float>(e.items[j].n);
    }
    const float qn = std::sqrt(h[3] * h[3] + h[4] * h[4] + h[5] * h[5] + h[6] * h[6]);
    if (!(qn > 1e-4f)) return c.fail(e, where + ": the rotation must not be all zero");
    for (int j = 3; j < 7; ++j) h[j] /= qn;
    for (int j = 0; j < 7; ++j) out[j] = h[j];
    have = true;
    return true;
}

bool read_range(Ctx& c, const Value& e, const std::string& where, AnimRange& r) {
    if (e.is_null()) { r = AnimRange{}; return true; }
    if (!e.is_obj()) return c.fail(e, where + " must be null or { \"anim\": name, \"from\": seconds, \"to\": seconds }");
    AnimRange o;
    for (std::size_t i = 0; i < e.keys.size(); ++i) {
        const std::string& k = e.keys[i];
        const Value& x = e.items[i];
        const std::string w = where + "." + k;
        if (!k.empty() && k[0] == '_') continue;
        if (k == "anim") {
            if (x.is_null()) { o.anim.clear(); continue; }
            if (!x.is_str()) return c.fail(x, w + " must be a name");
            o.anim = x.s;
        }
        else if (k == "from" || k == "to" || k == "rate") {
            if (!x.is_num() || !std::isfinite(x.n) || x.n < 0.0 || x.n > 600.0) return c.fail(x, w + " must be a number of seconds (0 to 600)");
            (k == "from" ? o.from : k == "to" ? o.to : o.rate) = static_cast<float>(x.n);
        }
        else c.ignored.push_back(w);
    }
    if (!(o.rate > 0.0f)) o.rate = 1.0f;
    r = o;
    return true;
}
bool read_vec3(Ctx& c, const Value& e, const std::string& where, bool& have, float out[3], const char* what) {
    if (e.is_null()) { have = false; out[0] = out[1] = out[2] = 0.0f; return true; }
    if (!e.is_arr() || e.items.size() != 3) return c.fail(e, where + " must be null or 3 numbers: " + what);
    float v[3];
    for (std::size_t j = 0; j < 3; ++j) {
        if (!e.items[j].is_num() || !std::isfinite(e.items[j].n)) return c.fail(e.items[j], where + " must hold numbers");
        v[j] = static_cast<float>(e.items[j].n);
    }
    have = true;
    for (int j = 0; j < 3; ++j) out[j] = v[j];
    return true;
}
bool read_mag(Ctx& c, const Value& v, const std::string& where, MagAnim& m) {
    if (v.is_null()) { m = MagAnim{}; return true; }
    if (!v.is_obj()) return c.fail(v, where + " must be an object");
    bool seen_well = false, grip_before = false;   // gripBeforeRelease: this key's name for one day (2026-11-24)
    for (std::size_t i = 0; i < v.keys.size(); ++i) {
        const std::string& k = v.keys[i];
        const Value& e = v.items[i];
        const std::string w = where + "." + k;
        if (!k.empty() && k[0] == '_') continue;
        if (k == "ejectAnim") { if (!read_range(c, e, w, m.eject)) return false; }
        else if (k == "unlockAnim") { if (!read_range(c, e, w, m.unlock)) return false; }
        else if (k == "insertAnim" || k == "insertAnimEmpty") { if (!read_range(c, e, w, m.insert)) return false; }   // insertAnim: before 2026-11-15
        else if (k == "insertAnimFull") { if (!read_range(c, e, w, m.insert_full)) return false; }
        else if (k == "pullOutAnim" || k == "pullOutAnimEmpty") { if (!read_range(c, e, w, m.pull_out)) return false; }
        else if (k == "pullOutAnimFull") { if (!read_range(c, e, w, m.pull_out_full)) return false; }
        else if (k == "pushInAnim" || k == "pushInAnimEmpty") { if (!read_range(c, e, w, m.push_in)) return false; }   // pushInAnim: before 2026-11-15
        else if (k == "pushInAnimFull") { if (!read_range(c, e, w, m.push_in_full)) return false; }
        else if (k == "ejectButton") {
            if (!e.is_str()) return c.fail(e, w + " must be \"drop\" or \"unlock\"");
            const std::string s = lower(e.s);
            if (s == "drop") m.eject_button = EjectButton::Drop;
            else if (s == "unlock") m.eject_button = EjectButton::Unlock;
            else return c.fail(e, w + " must be \"drop\" or \"unlock\"");
        }
        else if (k == "pullNeedsRelease") { if (!read_bool(c, e, w, m.pull_needs_release)) return false; }
        else if (k == "gripInWell") { if (!read_bool(c, e, w, m.grip_in_well)) return false; seen_well = true; }
        else if (k == "gripBeforeRelease") { if (!read_bool(c, e, w, grip_before)) return false; }
        else if (k == "pullOut") { if (!read_vec3(c, e, w, m.have_pull, m.pull, "forward, right, up (cm)")) return false; }
        else if (k == "grabOffset") {
            bool have = false;
            if (!read_vec3(c, e, w, have, m.grab_off, "forward, right, up (cm)")) return false;
        }
        else if (k == "grabRadius") { if (!read_num(c, e, w, m.grab_radius, true, -1.0f)) return false; }
        else if (k == "hideOnEjectEnd") { if (!read_str_list(c, e, w, m.hide_on_eject_end)) return false; }
        else if (k == "ammoParts") { if (!read_str_list(c, e, w, m.ammo_parts)) return false; }
        else if (k == "ammoShowAt") { if (!read_num(c, e, w, m.ammo_show_at, true, -1.0f)) return false; }
        else if (k == "unlockSound") {
            if (e.is_null()) { m.unlock_sound.clear(); continue; }
            if (!e.is_str()) return c.fail(e, w + " must be null or a sound's name");
            m.unlock_sound = e.s;
        }
        else c.ignored.push_back(w);
    }
    // No gripInWell: a magazine pulled without the button was always taken by a grab in the gun.
    if (!seen_well) m.grip_in_well = grip_before || !m.pull_needs_release;
    return true;
}

bool read_weapon(Ctx& c, const Value& v, const std::string& name, Weapon& w) {
    if (!v.is_obj()) return c.fail(v, name + " must be an object");
    for (std::size_t i = 0; i < v.keys.size(); ++i) {
        const std::string& k = v.keys[i];
        const Value& e = v.items[i];
        const std::string where = name + "." + k;
        if (!k.empty() && k[0] == '_') continue;
        if (k == "match") { if (!read_str_list(c, e, where, w.match)) return false; }
        else if (k == "enabled") { if (!read_bool(c, e, where, w.enabled)) return false; }
        else if (k == "useChargeHandle") { if (!read_bool(c, e, where, w.use_charge_handle)) return false; }
        else if (k == "twoHandNeedsMagazine") { if (!read_bool(c, e, where, w.two_hand_needs_mag)) return false; }
        else if (k == "loadGripHolds") { if (!read_bool(c, e, where, w.load_grip_holds)) return false; }
        else if (k == "chamber") { if (!read_bool(c, e, where, w.chamber)) return false; }
        else if (k == "chamberRounds") {
            if (e.is_null()) continue;
            if (!e.is_num() || !std::isfinite(e.n) || e.n < 1.0 || e.n > 10.0) return c.fail(e, where + " must be a number of rounds from 1 to 10");
            w.chamber_rounds = static_cast<int>(e.n + 0.5);
        }
        else if (k == "magazine") { if (!read_mag(c, e, where, w.mag)) return false; }
        else if (k == "feed") {
            if (e.is_null()) continue;
            if (!e.is_str()) return c.fail(e, where + " must be \"magazine\" or \"shell\"");
            const std::string f = lower(e.s);
            if (f == "magazine") w.feed = Feed::Magazine;
            else if (f == "shell") w.feed = Feed::Shell;
            else return c.fail(e, where + " must be \"magazine\" or \"shell\"");
        }
        else if (k == "reloadButton") { if (!read_bool(c, e, where, w.reload_button)) return false; }
        else if (k == "pouchPart") {
            if (e.is_null()) continue;
            if (!e.is_str()) return c.fail(e, where + " must be text");
            w.pouch_part = e.s;
        }
        else if (k == "magInsert") { if (!read_num(c, e, where, w.mag_insert, true, -1.0f)) return false; }
        else if (k == "handHold") { if (!read_hold(c, e, where, w.have_hold, w.hold)) return false; }
        else if (k == "handHoldInsert") { if (!read_hold(c, e, where, w.have_hold_insert, w.hold_insert)) return false; }
        else if (k == "handHoldOffset") {
            if (e.is_null()) { w.have_hand_hold_off = false; continue; }
            if (!e.is_arr() || e.items.size() != 3) return c.fail(e, where + " must be null or 3 numbers: x, y, z (cm, the wrist's frame)");
            for (std::size_t j = 0; j < 3; ++j) {
                if (!e.items[j].is_num() || !std::isfinite(e.items[j].n)) return c.fail(e.items[j], where + " must hold numbers");
                w.hand_hold_off[j] = static_cast<float>(e.items[j].n);
            }
            w.have_hand_hold_off = true;
        }
        else if (k == "controllerHold") { if (!read_hold(c, e, where, w.have_ctrl_hold, w.ctrl_hold)) return false; }
        else if (k == "handOffset") { if (!read_hold(c, e, where, w.have_hand_off, w.hand_off)) return false; }
        else if (k == "handShape") {
            if (e.is_null()) { w.shape = HandShape::Auto; continue; }
            if (!e.is_str()) return c.fail(e, where + " must be \"auto\", \"magazine\", \"pinch\" or \"fist\"");
            const std::string h = lower(e.s);
            if (h == "auto") w.shape = HandShape::Auto;
            else if (h == "magazine") w.shape = HandShape::Magazine;
            else if (h == "pinch") w.shape = HandShape::Pinch;
            else if (h == "fist") w.shape = HandShape::Fist;
            else return c.fail(e, where + " must be \"auto\", \"magazine\", \"pinch\" or \"fist\"");
        }
        else if (k == "handPose") { if (!read_pose(c, e, where, w.hand_pose)) return false; }
        else if (k == "handPoseOverride") {
            if (e.is_null()) { w.hand_pose_override.clear(); continue; }
            if (!e.is_str() || e.s.empty() || e.s.size() > 47) return c.fail(e, where + " must be null or the name of a pose in halo_vr_handposes.json (1-47 characters)");
            w.hand_pose_override = e.s;
        }
        else if (k == "bodyBone") {
            if (e.is_null()) { w.body_bone.clear(); continue; }
            if (!e.is_str()) return c.fail(e, where + " must be null or a bone's name");
            w.body_bone = e.s;
        }
        else if (k == "hideGameDrop") {
            if (e.is_null()) { w.hide_game_drop.clear(); continue; }
            if (!e.is_str() || e.s.empty() || e.s.size() > 95) return c.fail(e, where + " must be null or an actor class's name (1-95 characters)");
            w.hide_game_drop = e.s;
        }
        else if (k == "prompts") { if (!read_prompts(c, e, where + ".prompts", w.prompt)) return false; }
        else if (k == "insertSound") {
            if (e.is_null()) { w.insert_sound.clear(); continue; }
            if (!e.is_str()) return c.fail(e, where + " must be null or a sound's name");
            w.insert_sound = e.s;
        }
        else if (k == "stowRadius") {}   // a per-weapon stow reach for one day (2026-11-24): the stow zone is reloadstow* now
        else if (k == "seatRadius") { if (!read_num(c, e, where + ".seatRadius", w.seat_radius, true, -1.0f)) return false; if (w.seat_radius > 60.0f) w.seat_radius = 60.0f; }
        else if (k == "grabSound") {
            if (e.is_null()) { w.grab_sound.clear(); continue; }
            if (!e.is_str()) return c.fail(e, where + " must be null or a sound's name");
            w.grab_sound = e.s;
        }
        else if (k == "shotAnimTrimMs" || k == "shotAnimReturnMs") {
            int& out = (k == "shotAnimTrimMs") ? w.shot_anim_trim_ms : w.shot_anim_return_ms;
            if (e.is_null()) { out = -1; continue; }
            if (!e.is_num() || !std::isfinite(e.n) || e.n > 5000.0) return c.fail(e, where + " must be null or a number of milliseconds");
            out = e.n < 0.0 ? -1 : static_cast<int>(e.n + 0.5);
        }
        else if (k == "loadPort") {
            if (e.is_null()) { w.have_port = false; continue; }
            if (!e.is_arr() || e.items.size() != 10)
                return c.fail(e, where + " must be null or 10 numbers: the mouth x, y, z and home x, y, z (cm), then the rotation at the mouth x, y, z, w");
            float p[10];
            for (std::size_t j = 0; j < 10; ++j) {
                if (!e.items[j].is_num() || !std::isfinite(e.items[j].n)) return c.fail(e.items[j], where + " must hold numbers");
                p[j] = static_cast<float>(e.items[j].n);
            }
            const float qn = std::sqrt(p[6] * p[6] + p[7] * p[7] + p[8] * p[8] + p[9] * p[9]);
            if (!(qn > 1e-4f)) return c.fail(e, where + ": the rotation must not be all zero");
            for (int j = 6; j < 10; ++j) p[j] /= qn;
            for (int j = 0; j < 10; ++j) w.port[j] = p[j];
            w.have_port = true;
        }
        else if (k == "loadPushMs" || k == "loadHoldMs") {
            int& out = (k == "loadPushMs") ? w.load_push_ms : w.load_hold_ms;
            if (e.is_null()) { out = -1; continue; }
            if (!e.is_num() || !std::isfinite(e.n) || e.n > 5000.0) return c.fail(e, where + " must be null or a number of milliseconds");
            out = e.n < 0.0 ? -1 : static_cast<int>(e.n + 0.5);
        }
        else if (k == "chargeHandle" || k == "rack") { if (!read_rack(c, e, where, w.rack)) return false; }   // "rack" before 2026-11-13
        else c.ignored.push_back(where);
    }
    return true;
}

} // namespace

const char* feed_name(Feed f) { return f == Feed::Shell ? "shell" : "magazine"; }
const char* eject_button_name(EjectButton b) { return b == EjectButton::Unlock ? "unlock" : "drop"; }

const char* hand_name(Hand h) {
    switch (h) {
        case Hand::Pump: return "pump";
        case Hand::Handle: return "handle";
        default: return "free";
    }
}

const char* shape_name(HandShape s) {
    switch (s) {
        case HandShape::Magazine: return "magazine";
        case HandShape::Pinch: return "pinch";
        case HandShape::Fist: return "fist";
        default: return "auto";
    }
}

const char* motion_name(Motion m) {
    switch (m) {
        case Motion::Pump: return "pump";
        case Motion::PullDown: return "pulldown";
        default: return "slide";
    }
}

// THE BUILT-IN TABLE. The rack parts and their zones are the shipped rack table as it stood (the pak's own
// part names, measured in the headset 2026-09-04..06); what is new is the feed, the reload button, the
// belt item and whether the support grip racks.
Table default_table() {
    Table t;
    t.fallback.name = "default";
    t.fallback.feed = Feed::Magazine;
    t.fallback.reload_button = true;
    // A charging handle or a slide is a part of its own: the support hand holding the gun does not work
    // it by moving, the player grips the part. The shotgun's pump IS its foregrip, so it says otherwise.
    t.fallback.rack.support_grip_racks = false;
    // Where every weapon's PULL and MAG hints sit before a weapon's own adds to them (the tester's calibration, 2026-11-29).
    t.prompt_base[0] = hint(-0.9098f, -2.7615f, -1.7551f, 1.0f, kChevronRight, 5.4167f, -3.0598f, 4.1059f);
    t.prompt_base[1] = hint(-7.9667f, -6.9133f, -8.7533f, 1.9129f);

    Weapon magnum = weapon("Magnum", "Slide_M");
    magnum.body_bone = "Body_M";      // posed from its own animation it sank ~7 cm in the hand without this
    // Locked back after the last round, the slide is already back: the release is a short pull and let go
    // (user 2026-11-12: a full pull from there took it twice as far back as a slide can go).
    magnum.rack.locked_pull = 0.015f;
    // A RACK THROWS THE GUN'S OWN ROUND PART (no ejectRound): two rounds in one section, which no material parameter can
    // cut down to one, but a live round, as the player chose over the empty casing tried first (user 2026-11-23: "Maybe
    // 2-bullets isn't so bad compared to having an empty casing come out").
    // A press check shows the gun's own round, lifted as its draw animation lifts it with the slide locked back
    // (A_Magnum_first_person_ready_initial: Bullet_M rises 2.14 cm along its own up; user 2026-11-23: "That extra is the
    // one that I want to be visible").
    magnum.rack.chamber_lift = 2.14f;
    // The game never puts the left hand on this slide (its empty reload drops the slide by itself), so the grip
    // is the assault rifle's charging-handle grip, carried onto the slide (user 2026-11-12).
    magnum.rack.hand = Hand::Handle;
    magnum.mag_insert = 0.20f;
    // Calibrated in the headset (user 2026-11-13): the magazine in the drawn hand, on the controller for undrawn
    // arms, the hand closed round it, and the slide gripped as the rifle's empty reload grips its handle.
    magnum.have_hold = true;
    { const float h[7] = {28.4216f, 14.3702f, -10.6304f, 0.3366f, 0.7348f, 0.3789f, 0.4508f}; for (int i = 0; i < 7; ++i) magnum.hold[i] = h[i]; }
    magnum.have_ctrl_hold = true;
    { const float h[7] = {1.3199f, 25.9681f, 2.2809f, -0.7129f, 0.2327f, 0.2054f, 0.6289f}; for (int i = 0; i < 7; ++i) magnum.ctrl_hold[i] = h[i]; }
    magnum.shape = HandShape::Magazine;
    // The tester's calibration (2026-11-29), shipped as the built-in entry: the slide gripped as the draw animation
    // grips it, the magazine taken in the well and pulled out by its own animations (empty and full), the hints placed.
    magnum.rack.hand_pose = "magnum-draw:16";
    grab_cm(magnum.rack, -7.1242f, 0.6587f, 5.6737f);
    magnum.rack.zone_radius = 0.111654f;   // tighter than the 16 cm default, which reached the support hand cupping the grip
    magnum.grab_sound = "Play_006_chm_ge_weaanim_player_magnum_reloadmagout";
    magnum.insert_sound = "Play_Magnum_NonPlayer_ReloadEmptyMagIn";
    magnum.seat_radius = 14.1198f;
    set3(magnum.mag.grab_off, -8.6197f, 0.0f, -28.6778f);
    magnum.mag.grab_radius = 12.0f;
    magnum.mag.grip_in_well = true;
    magnum.mag.have_pull = true;
    set3(magnum.mag.pull, -8.35f, -1.2345f, -41.8472f);
    magnum.mag.pull_out = AnimRange{"A_Magnum_first_person_reload_empty", 0.2f, 0.3333f, 1.0f};
    magnum.mag.pull_out_full = AnimRange{"A_Magnum_first_person_reload_full", 0.2f, 0.3333f, 1.0f};
    magnum.mag.push_in = AnimRange{"A_Magnum_first_person_reload_empty", 0.6f, 1.0333f, 1.0f};
    magnum.mag.push_in_full = AnimRange{"A_Magnum_first_person_reload_full", 0.6f, 1.0333f, 1.0f};
    magnum.mag.insert = AnimRange{"A_Magnum_first_person_reload_empty", 1.0333f, 1.1333f, 1.0f};
    magnum.mag.insert_full = AnimRange{"A_Magnum_first_person_reload_full", 1.0333f, 1.3f, 1.0f};
    magnum.prompt[0] = hint(0.7828f, 3.9244f, 3.8601f, 1.0f, kChevronDown);
    magnum.prompt[3] = hint(0.5661f, -17.1926f, 0.2238f, 1.5502f, kChevronOwn, -3.9103f, 84.1534f, -1.4682f);
    t.weapons.push_back(magnum);

    Weapon shotgun = weapon("Shotgun", "PumpJnt_M");
    shotgun.feed = Feed::Shell;
    shotgun.reload_button = false;   // no magazine to drop: shells go in by hand
    shotgun.pouch_part = "ShellJnt_M";   // the shell the game's own reload holds (its part SM_Shotgun_ShellJnt_M_Default)
    shotgun.rack.motion = Motion::Pump;
    shotgun.rack.after_every_shot = true;
    shotgun.rack.only_when_needed = true;
    shotgun.rack.support_grip_racks = true;
    shotgun.load_grip_holds = false;   // shells one at a time: a grip held past a shell must not latch the two-handed hold
    shotgun.rack.hold_still = true;  // its shot plays a pump; the hand does the pump (user 2026-11-12: two pumps a shot)
    shotgun.rack.hand = Hand::Pump;
    // The shell PINCHED between thumb and fingers on its way up (the recording's tightest pinch, six frames
    // before the push), then where it sits half way into the port (three loads, within 2 cm of each other).
    shotgun.have_hold = true;
    { const float h[7] = {10.80f, 12.60f, -5.97f, 0.0114f, -0.7922f, -0.0668f, 0.6065f}; for (int i = 0; i < 7; ++i) shotgun.hold[i] = h[i]; }
    shotgun.have_hold_insert = true;
    { const float h[7] = {6.97f, 11.57f, -7.92f, -0.0877f, -0.4865f, 0.1247f, 0.8603f}; for (int i = 0; i < 7; ++i) shotgun.hold_insert[i] = h[i]; }
    // The shell door on TOP of the gun (user 2026-11-12: "the shell sits lower than it ought to"): where the game's
    // own load takes the shell -- in at the door 3.8 cm along the barrel, nose down 14 deg, pushed forward to its
    // rest 19.4 cm along (the part recorder, three loads within 2 cm of each other).
    // Its shot animation carries the pump the hand now does: only the recoil plays (user 2026-11-12: "the shotgun
    // rides up with the pump that is no longer visible, and a shell is thrown out after the shot").
    // 600 ms keeps the kick; the gun eases back to rest over the next 200 (user 2026-11-13).
    shotgun.shot_anim_trim_ms = 600;
    shotgun.shot_anim_return_ms = 200;
    shotgun.have_port = true;
    { const float p[10] = {3.81f, -0.26f, 20.42f, 19.40f, 0.0f, 17.53f, -0.0036f, 0.1262f, 0.0131f, 0.9919f}; for (int i = 0; i < 10; ++i) shotgun.port[i] = p[i]; }
    // Quicker than the game's own load (170 ms, the part recorder: 60 onto the door, 110 home), and the hand
    // leaves the door almost at once (user 2026-11-13: "the left arm lingers just a bit too long").
    shotgun.load_push_ms = 100;
    shotgun.load_hold_ms = 30;
    // The tester's calibration (2026-11-29): the shell pinched as the game's own shell load holds it, the hand on the
    // controller, a wider reach for the shell door, the hints placed.
    shotgun.have_ctrl_hold = true;
    set7(shotgun.ctrl_hold, {11.793f, 12.9363f, -5.1829f, 0.5186f, 0.4077f, -0.7337f, 0.163f});
    shotgun.have_hand_off = true;
    set7(shotgun.hand_off, {-2.2689f, 0.0745f, 7.2877f, 0.7391f, -0.4196f, -0.4984f, 0.1711f});
    shotgun.shape = HandShape::Pinch;
    shotgun.hand_pose = "shotgun-shell:10";
    shotgun.grab_sound = "Play_WEP_FOL_Shotgun_Reload_ShellIn_1P";
    shotgun.seat_radius = 15.1537f;
    shotgun.prompt[0] = hint(-3.2158f, 0.4289f, -0.0998f, 1.9668f, kChevronOwn, 5.0341f, -3.6624f, 6.2369f);
    shotgun.prompt[3] = hint(0.2007f, -2.9372f, -6.1614f, 1.5674f, kChevronOwn, -4.926f, 89.2843f, -0.1765f);
    t.weapons.push_back(shotgun);

    // Its own empty reload works the operating handle by hand (recorded 2026-11-13): the grip is that reload's.
    Weapon br = weapon("BattleRifle", "Ophandle_M");
    br.chamber_rounds = 3;           // a 3-round burst: the burst is in the gun with the magazine out
    br.rack.hand = Hand::Handle;
    // The tester's calibration (2026-11-29): the handle placed absolutely and held back 9 cm while empty, the round
    // thrown from the port, the magazine taken in the well and pulled out by the empty reload, the hints placed.
    br.rack.hand_pose = "br-handle:11907";
    br.rack.absolute = true;
    br.rack.lock_back = 8.972f;
    br.rack.have_eject = true;
    set3(br.rack.eject_from, 0.8959f, 2.2919f, 18.5196f);
    set3(br.rack.eject_dir, -0.1156f, 0.9476f, 0.2977f);
    br.rack.eject_speed = 2.3454f;
    br.have_ctrl_hold = true;
    set7(br.ctrl_hold, kCtrlHoldDrawn);
    br.shape = HandShape::Magazine;
    br.hand_pose = "br-empty:29";
    br.grab_sound = "Play_006_chm_ge_weaanim_nonplayer_br_reloadmagoutb";
    set3(br.mag.grab_off, 0.0f, 0.0f, -3.8375f);
    br.mag.grab_radius = 13.6915f;
    br.mag.grip_in_well = true;
    br.mag.have_pull = true;
    set3(br.mag.pull, -0.7578f, 0.1885f, -20.0159f);
    br.mag.pull_out = AnimRange{"A_BattleRifle_first_person_reload_empty", 0.4333f, 0.4667f, 1.0f};
    br.prompt[0] = hint(-1.5543f, 0.9716f, -2.3602f, 1.455f, kChevronOwn, -10.282f, 2.9917f, -1.6861f);
    br.prompt[1] = hint(1.0165f, -17.7586f, 1.5836f, 1.0f);
    t.weapons.push_back(br);
    // THE FUEL ROD (user 2026-11-13): nothing racks; the rods are taken out of the top and put back by hand. Read off its
    // own empty reload (decoded off disk, 30 frames a second): the pack lifts out of its slot over frames 23-26, ~21 cm up
    // and to the left (Magazine_M (-40, 0, 31) -> (-42, -10.5, 49) in the gun's frame), and a fresh one drops back in over
    // frames 53-62. The eject button with the hand elsewhere plays that lift and lets the pack fall.
    Weapon fuel = weapon("FuelRodCannon", "Slider_M");
    fuel.match = {"FuelRod"};        // BP_FP_FlakCannon renders it: the mesh stem says fuelrodcannon
    fuel.use_charge_handle = false;
    // The tester's ranges (2026-11-30): one pull-out for an empty or a full gun (each falls back to the other), a full
    // gun's push-in from the late part of the fresh pack's drop, and one insert for both (the empty gun falls back to it,
    // after its own longer push-in).
    fuel.mag.pull_out_full = AnimRange{"A_FuelRod_first_person_reload_empty", 0.7667f, 0.8333f, 1.0f};
    fuel.mag.push_in = AnimRange{"A_FuelRod_first_person_reload_empty", 1.767f, 2.067f, 1.0f};
    fuel.mag.push_in_full = AnimRange{"A_FuelRod_first_person_reload_empty", 1.9667f, 2.0667f, 1.0f};
    fuel.mag.insert_full = AnimRange{"A_FuelRod_first_person_reload_empty", 2.1f, 2.2333f, 1.0f};
    fuel.mag.have_pull = true;
    // The decoded travel is the game's: in the headset the range moved the magazine 19-20 cm along this line (2 deg off).
    // A headless reading of 12.9 cm had been taken in the same tick as the pose, which lands a tick later.
    { const float p[3] = {-2.3f, -10.5f, 18.0f}; for (int i = 0; i < 3; ++i) fuel.mag.pull[i] = p[i]; }
    fuel.mag.pull_needs_release = false;
    fuel.mag.grip_in_well = true;
    fuel.mag.grab_radius = 14.0f;
    fuel.chamber = false;
    // The tester's calibration (2026-11-29): the rod held as the empty reload holds it, its sounds, the insert hint placed.
    fuel.have_ctrl_hold = true;
    set7(fuel.ctrl_hold, kCtrlHoldDrawn);
    fuel.shape = HandShape::Magazine;
    fuel.hand_pose = "fuelrod-empty:21";
    fuel.grab_sound = "Play_WEP_FOL_FuelRodGun_Ready_Initial_B_nonplayer";
    fuel.insert_sound = "Play_WEP_FOL_FuelRodGun_Reload_Empty_B";
    fuel.mag.unlock_sound = "Play_WEP_FOL_FuelRodGun_Reload_Empty_B_nonplayer";
    fuel.prompt[3] = hint(-1.2985f, 2.6415f, 0.1565f, 2.166f, kChevronDown, 0.6029f, 4.616f, 15.5042f);
    t.weapons.push_back(fuel);
    Weapon ar = weapon("AssaultRifle", "Ejector_L");
    ar.rack.hand = Hand::Handle;     // its empty reload pulls this handle: the grip is read off that animation
    // The magazine as the game's own reload pulls it out of the well (the hand closed round it).
    ar.have_hold = true;
    { const float h[7] = {13.21f, 10.95f, -5.67f, -0.1125f, -0.8072f, -0.3201f, -0.4831f}; for (int i = 0; i < 7; ++i) ar.hold[i] = h[i]; }
    // As the Magnum (user 2026-11-23): its round part is several rounds, drawn untextured once copied; one BR round instead.
    ar.rack.eject_round = "/Game/weapons/Rifle/BattleRifle/Default/Mesh/Nanite/SM_BattleRifle_Bullet0_M_Default.SM_BattleRifle_Bullet0_M_Default";
    ar.rack.eject_round_scale = 0.9f;
    // The tester's calibration (2026-11-29): the handle held back 6 cm while empty, the round thrown from the port, the
    // magazine taken in the well and pulled out and pushed in by the empty reload, the hints placed.
    ar.rack.lock_back = 6.3059f;
    ar.rack.zone_radius = 0.16f;
    ar.rack.have_eject = true;
    set3(ar.rack.eject_from, -18.2463f, 2.9012f, 17.4513f);
    set3(ar.rack.eject_dir, -0.1768f, 0.9784f, 0.1069f);
    ar.rack.eject_speed = 1.8674f;
    ar.have_ctrl_hold = true;
    set7(ar.ctrl_hold, kCtrlHoldDrawn);
    ar.shape = HandShape::Magazine;
    ar.hand_pose = "rifle-partial:28";
    ar.grab_sound = "Play_006_CHM_GE_WeaAnim_NonPlayer_AR_ReloadMagHit";
    set3(ar.mag.grab_off, -3.1056f, 0.0f, -9.9949f);
    ar.mag.grab_radius = 14.3109f;
    ar.mag.grip_in_well = true;
    ar.mag.have_pull = true;
    set3(ar.mag.pull, -2.902f, 2.1097f, -20.4155f);
    ar.mag.pull_out = AnimRange{"A_AssaultRifle_first_person_reload_empty", 0.2f, 0.3667f, 1.0f};
    ar.mag.push_in = AnimRange{"A_AssaultRifle_first_person_reload_empty", 0.9f, 0.9667f, 1.0f};
    ar.prompt[0] = hint(-0.3517f, 0.9752f, 3.3125f, 1.083f, kChevronOwn, -82.034f, -83.3048f, 76.8028f);
    ar.prompt[3] = hint(1.1353f, -7.7571f, 1.3144f, 1.2468f, kChevronOwn, -4.3167f, 89.9696f, -10.8794f);
    t.weapons.push_back(ar);
    // As the Battle Rifle: its empty reload pulls the charging handle by hand (recorded 2026-11-13).
    Weapon sniper = weapon("SniperRifle", "Ejector_L");
    sniper.rack.hand = Hand::Handle;
    // The tester's calibration (2026-11-29): the bolt grip and its reach, held back 14 cm while empty, the round thrown
    // from the port, the magazine taken in the well and pulled out by the empty reload, the pull hint placed.
    sniper.rack.hand_pose = "sniper-handle:13895";
    grab_cm(sniper.rack, 2.2522f, -6.1087f, 1.2021f);
    sniper.rack.zone_radius = 0.085477f;
    sniper.rack.lock_back = 14.3666f;
    sniper.rack.have_eject = true;
    set3(sniper.rack.eject_from, 25.696f, -1.885f, 15.1793f);
    set3(sniper.rack.eject_dir, -0.5679f, 0.8231f, 0.0027f);
    sniper.rack.eject_speed = 2.9728f;
    sniper.have_ctrl_hold = true;
    set7(sniper.ctrl_hold, kCtrlHoldDrawn);
    sniper.shape = HandShape::Magazine;
    sniper.hand_pose = "sniper-partial:16";
    sniper.grab_sound = "Play_006_chm_ge_weaanim_nonplayer_sniperrifle_reloadmagin";
    set3(sniper.mag.grab_off, -1.5597f, 0.0f, -7.1359f);
    sniper.mag.grab_radius = 13.395f;
    sniper.mag.grip_in_well = true;
    sniper.mag.have_pull = true;
    set3(sniper.mag.pull, 0.8108f, 5.4789f, -4.3116f);
    sniper.mag.pull_out = AnimRange{"A_SniperRifle_FP_first_person_reload_empty", 1.1f, 1.0333f, 1.0f};
    sniper.prompt[0] = hint(-3.543f, 5.1225f, 7.05f, 1.62f, kChevronOwn, 9.1301f, -168.7446f, -175.7533f);
    // No round part on the gun (its rounds are in the magazine mesh) and no sniper round in the game's files: the Battle
    // Rifle's live round, scaled toward a 14.5 mm cartridge. The scale is a guess, not checked in the headset.
    sniper.rack.eject_round = "/Game/weapons/Rifle/BattleRifle/Default/Mesh/Nanite/SM_BattleRifle_Bullet0_M_Default.SM_BattleRifle_Bullet0_M_Default";
    sniper.rack.eject_round_scale = 1.8f;
    t.weapons.push_back(sniper);
    Weapon smg = weapon("SMG", "EjectorJnt_R");
    // No ejection port (user 2026-11-23): the M7 fires caseless rounds and throws nothing out when it fires, so a rack
    // leaves the chambered round in.
    smg.rack.ejects_live = false;
    // Calibrated in the headset (user 2026-11-13): held as the rifle's empty reload holds its magazine, the hand
    // where the controller puts it, and the handle gripped as the rifle's.
    smg.have_ctrl_hold = true;
    { const float h[7] = {1.7959f, 5.2886f, -13.8837f, -0.2128f, 0.7766f, 0.2033f, 0.557f}; for (int i = 0; i < 7; ++i) smg.ctrl_hold[i] = h[i]; }
    smg.have_hand_off = true;
    { const float h[7] = {-9.8314f, 2.7464f, -4.3345f, -0.6935f, 0.6121f, 0.3768f, 0.0496f}; for (int i = 0; i < 7; ++i) smg.hand_off[i] = h[i]; }
    smg.shape = HandShape::Magazine;
    smg.rack.hand = Hand::Handle;
    // The tester's calibration (2026-11-29): its own reload's magazine hold and handle grip (not the rifle's), held back
    // 4 cm while empty, the magazine pulled straight out of the well by a grab (no eject button) along its own empty
    // reload, pushed in by the empty and full reloads, the hints placed.
    smg.hand_pose = "smg-empty:15";
    smg.rack.hand_pose = "smg-handle:12972";
    grab_cm(smg.rack, 1.7618f, 0.0f, 0.0345f);
    smg.rack.zone_radius = 0.103797f;
    smg.rack.lock_back = 3.889f;
    smg.grab_sound = "Play_006_CHM_GE_WeaAnim_NonPlayer_AR_ReloadMagHit";
    set3(smg.mag.grab_off, -24.3478f, 0.0f, 0.0f);
    smg.mag.grab_radius = 12.0f;
    smg.mag.pull_needs_release = false;
    smg.mag.grip_in_well = true;
    smg.mag.have_pull = true;
    set3(smg.mag.pull, -5.198f, -10.5842f, -6.4458f);
    smg.mag.pull_out = AnimRange{"A_SMG_first_person_reload_empty", 1.2f, 1.0667f, 1.0f};
    smg.mag.push_in = AnimRange{"A_SMG_first_person_reload_empty", 1.0667f, 1.2f, 1.0f};
    smg.mag.push_in_full = AnimRange{"A_SMG_first_person_reload_full", 1.0333f, 1.2f, 1.0f};
    smg.prompt[0] = hint(0.4299f, 3.0131f, -0.3208f, 1.0f, kChevronDown, 6.0022f, -11.83f, -140.1938f);
    smg.prompt[3] = hint(0.4861f, -1.7572f, 0.2501f, 1.2541f, kChevronRight, -5.1496f, -12.5743f, 6.1511f);
    t.weapons.push_back(smg);
    // THE SPIKE RIFLE (user 2026-11-13): its support grip IS the magazine, under the gun. The eject button unlocks it (its
    // empty reload's frames 19-21: it drops ~3 cm) and the hand on it pulls it out down and to the left (frames 21-23,
    // Magazine_M (21.6, -0.7, -9.1) -> (21.8, -14.6, -23)); the fresh one swings back in over frames 49-52. Pressed while
    // two-handing, the support hand takes the magazine at once. With it out there is nothing to grip two-handed.
    Weapon spiker = weapon("SpikeRifle", "Hammer_M");
    spiker.rack.parts.push_back("HammerPin_M");
    spiker.two_hand_needs_mag = true;
    spiker.mag.unlock = AnimRange{"A_SpikeRifle_first_person_reload_empty", 0.633f, 0.700f, 1.0f};
    spiker.mag.have_pull = true;
    spiker.mag.grab_radius = 14.0f;
    // The tester's calibration (2026-11-29), which changes how it reloads: it has a chamber, racked at the hammer with
    // the handle grip; the eject button DROPS the magazine (its unlock range stays for a file that says "unlock"); the
    // magazine is pulled out along its empty reload from the start of the unlock and pushed in by the same reload,
    // empty or full; the hold, the sounds and the hints placed.
    spiker.chamber = true;
    spiker.rack.hand = Hand::Handle;
    spiker.rack.hand_pose = "spike-hammer:62";
    spiker.mag.eject_button = EjectButton::Drop;
    set3(spiker.mag.pull, -7.2722f, -8.0133f, -13.9899f);
    spiker.mag.pull_out = AnimRange{"A_SpikeRifle_first_person_reload_empty", 0.1f, 0.7333f, 1.0f};
    spiker.mag.pull_out_full = AnimRange{"A_SpikeRifle_first_person_reload_empty", 0.0667f, 0.7333f, 1.0f};
    spiker.mag.push_in = AnimRange{"A_SpikeRifle_first_person_reload_empty", 1.6663f, 1.7333f, 1.0f};
    spiker.mag.push_in_full = AnimRange{"A_SpikeRifle_first_person_reload_empty", 1.6667f, 1.7333f, 1.0f};
    spiker.have_ctrl_hold = true;
    set7(spiker.ctrl_hold, kCtrlHoldDrawn);
    spiker.shape = HandShape::Magazine;
    spiker.hand_pose = "spike-reload:19";
    spiker.grab_sound = "Play_WEP_SpikeRifle_Reload_MagOut_1P";
    spiker.insert_sound = "Play_WEP_SpikeRifle_Reload_MagIn_1P";
    spiker.prompt[0] = hint(-0.0725f, 4.0552f, 1.7478f, 1.1913f, kChevronDown, 62.1421f, -83.2728f, 6.9296f);
    spiker.prompt[3] = hint(1.5173f, -6.0222f, -0.0183f, 1.5848f, kChevronOwn, -2.5868f, 97.7524f, -1.4188f);
    t.weapons.push_back(spiker);
    // Its hinges, not EnergyRotatorJnt_M, which never moves in any of its animations (decoded off disk 2026-11-13): the
    // game swings the three hinges open together, 64 deg about each part's own roll axis -- the axis and direction the
    // rocket's top uses, and the 60 deg default open angle within 4 -- and the left hand pushes them shut from above.
    // The grab zone is where the decoded hand meets the open hinge: 2 cm forward of its pivot, 5 cm left, 11 cm up.
    // Unchecked in the game: whether the hinges are separate parts the rack can move (the SLIDEPART line says).
    Weapon needle = weapon("NeedleRifle", "hinge2Jnt_M");
    needle.rack.parts.push_back("hinge1Jnt_M");
    needle.rack.parts.push_back("hinge3Jnt_M");
    needle.rack.hinge = true;
    needle.rack.motion = Motion::PullDown;
    needle.rack.only_when_needed = true;
    needle.rack.zone_back = -0.02f;
    needle.rack.zone_up = 0.11f;
    needle.rack.zone_right = -0.05f;
    // ITS SPENT MAGAZINE EJECTS BY ANIMATION (user 2026-11-13): its empty reload swings the hinges open (frames 0-6) and
    // throws the magazine up out of the top (7-10), where it floats above the gun off screen; so the eject button plays
    // frames 0-10, the gun stays open, and the floating magazine is hidden. A fresh one seats over frames 37-50 and the
    // hinges close (54-56): that plays as it goes in. The animation opens and shuts the hinges itself, so the charge handle
    // (the hinges by hand, a 60 degree open of its own on top) is not used.
    needle.use_charge_handle = false;
    needle.chamber = false;
    needle.mag.eject = AnimRange{"A_NeedleRifle_first_person_reload_empty", 0.0f, 0.333f, 1.0f};
    needle.mag.hide_on_eject_end = {"magazineJnt_M"};
    // The needles along its top show the rounds; the raw reload animation has them all out.
    // They come back as the magazine seats, where the insert begins. The insert animation carries no event for the effects
    // on their holes (its only one is NeedleRifle_MagazineEject, 0.163 s), so those effects are the weapon's own, fired
    // as its count goes up -- which is the seat.
    needle.mag.ammo_show_at = 1.2f;
    needle.mag.ammo_parts = {"Needle01Jnt_L", "Needle02Jnt_L", "Needle03Jnt_L", "Needle04Jnt_L", "Needle05Jnt_L", "Needle06Jnt_L",
                             "Needle01Jnt_R", "Needle02Jnt_R", "Needle03Jnt_R", "Needle04Jnt_R", "Needle05Jnt_R", "Needle06Jnt_R"};
    // The tester's calibration (2026-11-29): the insert from 1.2 s to 3 s (past the seat, through the hinges closing), a
    // push in along the FULL reload's seat, a wider reach for the well, the hold, the sounds and the insert hint placed.
    needle.mag.insert = AnimRange{"A_NeedleRifle_first_person_reload_empty", 1.1997f, 3.0f, 1.0f};
    needle.mag.push_in = AnimRange{"A_NeedleRifle_first_person_reload_full", 1.1667f, 1.2f, 1.0f};
    needle.seat_radius = 23.9079f;
    needle.have_ctrl_hold = true;
    set7(needle.ctrl_hold, kCtrlHoldDrawn);
    needle.shape = HandShape::Magazine;
    needle.hand_pose = "needle-empty:35";
    needle.grab_sound = "Play_WEP_Needler_Ammo_PickUp";
    needle.insert_sound = "Play_006_CHM_GE_WeaAnim_NonPlayer_Needler_ReloadEmpty_Start";
    needle.prompt[3] = hint(-3.9425f, 5.3176f, -0.6013f, 1.737f, kChevronDown, -8.4257f, 90.6813f, -2.3408f);
    t.weapons.push_back(needle);
    // THE ROCKET LAUNCHER'S COVER (user 2026-11-16): the top (Upperpart_R) is not racked after the seat; it is lifted open,
    // the rockets come out and a fresh pack goes in, and it is pushed shut. No chamber. Its empty and full reloads move the
    // parts identically (decoded off disk 2026-11-16, seconds): the cover lifts 0 -> 87 deg over 0.33-0.50 and settles at
    // ~67 by 0.67; the pack (Magazine_M) rises and goes out up and to the right over 0.67-0.93 (25 cm by 0.90: forward
    // -6.2, right 21.8, up 10.9); the fresh pack drops in from above over 1.63-1.73; the cover holds ~65 deg until 2.03 and
    // closes to 0 by 2.27. The cover is at the same angle at 0.67 and 2.03, so open -> out -> in -> close join up.
    // The eject button opens it (as the hand does); pressed again with the cover open it drops the pack.
    Weapon rocket = weapon("RocketLauncher", "Upperpart_R");
    rocket.rack.hinge = true;
    rocket.rack.motion = Motion::PullDown;
    rocket.chamber = false;
    // The game's own name for it ends in "2" (the pak inventory has A_RocketLauncher_first_person_reload_empty2 and _full, no
    // plain _empty): the decode took the "2" and this name did not, so the cover never posed (user 2026-11-22: "the receiver
    // just didn't seem to be taking the new rockets").
    const char* kRocketReload = "A_RocketLauncher_first_person_reload_empty2";
    // The close: the hand pushes the cover from ~68 deg shut (frames 64-68, decoded). The UNLOCK is that range BACKWARDS
    // (to < from), the hand lifting the cover as it shuts it: the reload's own opening, 0.333-0.667, is a flick that pops
    // it, which a lift by the hand does not match. The eject button plays it the same way.
    rocket.rack.cover_close = AnimRange{kRocketReload, 2.133f, 2.2663f, 1.0f};
    rocket.mag.eject_button = EjectButton::Unlock;
    rocket.mag.unlock = AnimRange{kRocketReload, 2.2667f, 2.1333f, 1.0f};
    // The old pack is taken off the gun by a plain grab (user 2026-11-22: "I don't want an animation range for that"): no
    // pullOutAnim, and no pull line either (the tester's calibration, 2026-11-29).
    rocket.mag.push_in = AnimRange{kRocketReload, 1.633f, 1.733f, 1.0f};
    rocket.mag.insert = AnimRange{kRocketReload, 1.733f, 2.033f, 1.0f};
    // The tester's calibration (2026-11-29): the cover gripped from above with a wider reach, the pack taken nearer its
    // middle, the hold and the sounds.
    grab_cm(rocket.rack, 0.0f, -5.0f, 8.8164f);
    rocket.rack.zone_radius = 0.16f;
    set3(rocket.mag.grab_off, 0.0f, -2.6068f, -4.9528f);
    rocket.mag.grab_radius = 16.9749f;   // a pack of two big tubes
    rocket.have_ctrl_hold = true;
    set7(rocket.ctrl_hold, kCtrlHoldDrawn);
    rocket.shape = HandShape::Magazine;
    rocket.hand_pose = "rocket-empty:52";
    rocket.grab_sound = "Play_006_chm_ge_weaanim_nonplayer_spnker_rocket_launcher_chambereject";
    rocket.insert_sound = "Play_006_chm_ge_weaanim_nonplayer_spnker_rocket_launcher_chamberinsert";
    rocket.mag.unlock_sound = "spnker_rocket_launcher_hatchopen";   // the step table's "open" for it: the eject button's opening
    rocket.rack.cover_open_sound = "spnker_rocket_launcher_hatchopen";    // ...and the hand's, as the cover reaches open
    rocket.rack.cover_close_sound = "spnker_rocket_launcher_hatchclose";  // the step table's "rack" for it, as it reaches shut
    rocket.hide_game_drop = "BP_RocketLauncherTube_C";   // the game's spent tube, dropped by its own (hidden) reload
    t.weapons.push_back(rocket);
    return t;
}

std::string table_to_json(const Table& t, bool stamp) {
    std::string o = "{\n";
    o += "  \"version\": 8,\n";
    o += "  \"_about\": \"How each weapon reloads by hand. A weapon takes the entry with the longest 'match' found in its "
         "name; 'default' takes the rest, and a field an entry leaves out comes from 'default'. feed: magazine or shell "
         "(one at a time, no magazine). reloadButton: the reload button drops the magazine. pouchPart: the part you take "
         "from your belt (empty = the magazine). magInsert: metres below the well the magazine starts going in "
         "(null = the setting reloadinsert). chargeHandle.part: the part that racks ('' = none). chargeHandle.motion: slide (back, "
         "let go), pump (back, then forward) or pulldown. chargeHandle.hinge: it swings rather than slides. "
         "chargeHandle.afterEveryShot: each shot needs a chargeHandle. chargeHandle.onlyWhenNeeded: the charge handle works only while there is work "
         "for it. chargeHandle.supportGripRacks: your support hand on the gun racks it by moving; false = grip the part "
         "itself. chargeHandle.holdStill: the game's own animation and sounds never work the part, only your hand does. "
         "chargeHandle.absolute: the part sits only where your hand or the locked-back position puts it, measured from its "
         "rest, whatever the game's animation does to it (its sounds still play); false = added on top of the animation. "
         "A weapon whose part locks back only by the game's animation needs lockBack too. "
         "chargeHandle.hand: where your drawn hand goes while it works the rack: free (stays where your hand is), pump "
         "(rides the foregrip) or handle (the game's own charging-handle grip). handHold: where the magazine or "
         "shell sits in your drawn hand, from the game's own reload (cm along the wrist bone, then a quaternion); "
         "null = placed from the controller. handHoldInsert: where it sits as your hand pushes it home (null = it "
         "does not move in the hand). controllerHold: the same on the controller, for when the arms are not drawn "
         "(null = the settings reloadhandoff / reloadhandrot). handShape: how the fingers hold it: auto (magazine "
         "or pinch by the feed), magazine, pinch or fist. handOffset: where your drawn hand sits on the controller "
         "while it holds this weapon's magazine or shell (cm along the controller's forward, left and up, then a "
         "quaternion); null = where the controller puts it. loadPort: a port the item is pushed along instead of a "
         "well (the shotgun's shell door): mouth x, y, z and home x, y, z in cm in the gun's frame, then the item's "
         "rotation at the mouth; null = the well. loadPushMs: milliseconds the shell takes from the port's mouth to home "
         "once it is there (lower is faster; null = 170, the game's own); loadHoldMs: milliseconds your hand stays on the "
         "port after it is home (null = 250, 0 = let go at once). chargeHandle.lockedPull: metres the part may still be pulled once it "
         "shows locked back (the Magnum's slide release); null = the whole travel. chargeHandle.releaseButton: with a "
         "magazine that has rounds seated and the part locked back waiting for its rack, the reload button releases it "
         "(the bolt release); any other time the button reloads as always; false = it always reloads. chargeHandle.lockBack: "
         "cm the part is held back while the gun is empty (from the last shot, or an empty gun's magazine coming out, until "
         "the rack), as an out-of-ammo sign; the menu's Calibrate locked-back position; null = never. shotAnimTrimMs: milliseconds of "
         "the game's shot animation that play before it stops, for a weapon whose shot carries an action your hand "
         "does now (the shotgun's pump); null = the whole animation. shotAnimReturnMs: milliseconds the gun takes to ease back to rest "
         "once the trimmed shot stops (null = 60). chargeHandle.grabRadius: cm your hand may be from "
         "the grip point to grab the part (null = the setting chargehandleradius); slidemarker=1 shows it. chargeHandle.ejectRound: the StaticMesh "
         "(object path) a rack throws out for a gun with no round part of its own, e.g. the Sniper Rifle; null = the gun's own "
         "round part, or nothing; chargeHandle.ejectRoundScale multiplies its size. An older file is read with the fields it lacks "
         "from the built-in entry of the same name. handPose: a moment of the game's own reload your drawn hand holds "
         "the magazine or shell as ('<clip>:<frame>', e.g. 'rifle-empty:732'), in place of handHold and handShape; null = those. "
         "chargeHandle.handPose: the same for your hand on the charge handle (e.g. 'rifle-handle:792'); null = the built-in grip. "
         "chargeHandle.handGrip: where your own hand grips the charge handle, from Calibrate slide grab's 'your own hand' (cm from the "
         "part's grip point in the gun's marker frame, then a quaternion); used when chargeHandle.handPose is null. "
         "chargeHandle.handPoseOffset: cm the hand is nudged from where chargeHandle.handPose (or the built-in grip) puts it, in the gun's "
         "marker frame; set by Calibrate slide grab while holding the grip. handPoseOverride / chargeHandle.handPoseOverride: a "
         "pose by name from halo_vr_handposes.json (one of yours, e.g. made by Capture a hand pose, or a tuned one such as "
         "'fist') over the fingers holding the magazine or shell / working the part; where the hand sits is unchanged; "
         "null = none. seatRadius: cm a held magazine must come to the well, or a shell to the load port, to go in (the menu's "
         "Calibrate receiver zone); null = the setting reloadseat. "
         "grabSound: a sound (a Wwise event's name) as a magazine or shell is taken from your belt, chosen with "
         "the menu's Choose magazine grab sound; null = none (the grab still pulses your hand). insertSound: a sound as a "
         "magazine or shell goes home, chosen with Choose magazine insert sound; it replaces the automatic seat sound; null = "
         "the automatic one. bodyBone: while the gun is posed "
         "from one of its own animations, the bone kept where the game's animation had it, so the gun does not shift in your "
         "hand (the Magnum's Body_M); null = the gun is not moved; a file without the key takes the built-in entry's. "
         "hideGameDrop: the class of an actor the game drops as it reloads this weapon (the rocket launcher's spent tube, "
         "BP_RocketLauncherTube_C), hidden near you while the manual reload runs, since your hands drop their own; null = "
         "none; a file without the key takes the built-in entry's. "
         "The menu's Calibrate magazine hold writes handOffset, controllerHold, handShape and handPose for the weapon in your "
         "hand, its stick scrubbing through the reload; Calibrate slide grab writes chargeHandle.handPose. "
         "chargeHandle.anim: null, or { anim, from, to, rate } -- while your hand works the part the whole gun is posed from that "
         "stretch of its own animation, your pull choosing the time (from = the part at rest, to = fully worked), so everything "
         "the gun moves with it stays in step; let go and it plays back to from at rate. null = the part is moved by the pull "
         "(and the offsets) as before. The menu's Calibrate charge handle animation sets it. "
         "chargeHandle.coverCloseAnim: null, or { anim, from, to, rate } -- the part is a COVER (the rocket launcher): not racked; "
         "lift it in its grab zone (or press the eject button) and it opens through magazine.unlockAnim, the magazine comes out "
         "(by hand, or the button again) and a fresh one goes in with the cover held open, then push the cover down and it shuts "
         "through this range. chargeHandle.coverGrabSound / coverOpenSound / coverCloseSound: sounds (Wwise event names) as "
         "the hand takes the cover, as it reaches open and as it reaches shut, chosen in the menu's Sounds step; null = none "
         "(an empty open sound plays magazine.unlockSound). chargeHandle.ejectFrom / ejectDir / ejectSpeed: where a racked "
         "round is thrown from (cm forward, right, up on the gun), which way (the same axes) and how fast (m/s), set with the "
         "menu's Calibrate round eject; ejectFrom null = the default throw, from the charging handle out to the right and up. "
         "chargeHandle.chamberRound: null, or { at: [forward, right, up] cm, rot: [pitch, yaw, roll], scale } -- a copy of "
         "ejectRound shown in the chamber while a round is chambered (a press check), set by the menu's Place chambered round. "
         "chargeHandle.chamberLift: cm the gun's own round part rises into the port as the slide comes back with a round "
         "chambered (the Magnum: 2.14, as its draw animation does); 0 = never. "
         "chargeHandle.ejectsLiveRound: false = a rack leaves a chambered round in (a gun with no ejection port: the SMG). "
         "chargeHandle.coverTravel: cm your hand moves, up or down, for the whole open or shut (null = 12). "
         "chargeHandle.grabOffset: [forward, right, up], cm from the part to where you grip it (Unreal's axes). Files written before 2026-11-13 call chargeHandle 'rack' and use zoneBack/Up/Right and zoneRadius in metres; both still read. "
         "handHoldOffset: cm the magazine or shell sits from where its hold puts it, in the wrist's frame, on top of any hold or "
         "pose override; set by Calibrate magazine hand offset (its X clears it); null = none. "
         "enabled: manual reload runs for this weapon (a weapon with no entry of its own, or one with false, reloads the game's "
         "own way; the menu's 'Create reload entry for held weapon' adds one, switched off, and its toggle switches it on). "
         "useChargeHandle: false = no rack whatever chargeHandle says. twoHandNeedsMagazine: no two-handed grip while the "
         "magazine is out. loadGripHolds: true = a hand still closed as the magazine or shell goes in may become the "
         "two-handed grip; false = the grip must open first (the shotgun). magazine: the magazine by the weapon's own animation -- each *Anim is null or { anim: the "
         "AnimSequence's name, from, to: seconds into it, rate }. ejectButton: drop (ejectAnim plays, else pullOutAnim plays "
         "and the magazine falls, else it just drops) or unlock (unlockAnim plays and unlockSound sounds; the hand pulls it "
         "out). hideOnEjectEnd: parts hidden when ejectAnim ends, shown again when a magazine goes in. ammoParts: parts that "
         "show the rounds (the Needle Rifle's needles), held as the game showed them while one of these animations has the gun, "
         "and put back at ammoShowAt (seconds into the insert animation, where its effects show them coming out; null = when "
         "the gun goes back to its own animation), set by Calibrate needles' return; a file without the keys takes the built-in "
         "entry's. pullNeedsRelease: the "
         "magazine comes out only on the eject button (false = a grab on it pulls it straight out). gripInWell: your hand may "
         "take the magazine while it is in the gun, in its grab zone (needs pullOutAnim): with pullNeedsRelease it only grips "
         "it, held where it is until the eject button releases it (let go first and it stays in); without, the grab pulls it "
         "out; false = the zone takes nothing (two-handed, the eject button still hands it over when pullNeedsRelease). pullOutAnim: "
         "scrubbed by the hand pulling the magazine out, along pullOut ([forward, right, up] cm in the gun's frame, set by "
         "Calibrate magazine pull-out end); pullOutAnimFull: the same for a gun that still had a round in it (unset takes "
         "pullOutAnim, and the other way round); once a pull has measured the way the animation moves the magazine, the hand pulls "
         "along that instead and pullOut only sets how far (kept in halo_vr_magpaths.txt). pushInAnimEmpty / pushInAnimFull: scrubbed by the hand pushing one in from the end of "
         "the pull, into a gun that was empty / still had a round in it when its magazine came out (one unset takes the other; "
         "both null = pullOutAnim backwards; pushInAnim in older files is the empty one). insertAnimEmpty / insertAnimFull: plays "
         "as a magazine seats, the same way (insertAnim in older files is the empty one). grabOffset / grabRadius: where the hand takes the "
         "magazine, cm from its part (null radius = 12). The menu's Calibrate ... animation buttons scrub the gun's own "
         "animations and save these. "
         "prompts (at the top, and in a weapon's entry): where the reload hints sit -- pull over the charging handle, mag "
         "and shell over the belt -- as { offset: [right, up, back] cm, scale }, set by the menu's hint calibration; the top "
         "one is the base for every weapon, a weapon's own adds to it. PULL's offset is in the aim controller's frame, MAG's and "
         "SHELL's in the body's at the belt. "
         "Delete this file to get the built-in table back.\",\n";
    o += "  \"prompts\": " + prompts_json(t.prompt_base) + ",\n";
    o += "  \"weapons\": {\n";
    for (const Weapon& w : t.weapons) o += "    \"" + esc(w.name) + "\": " + weapon_json(w, false) + ",\n";
    o += "    \"default\": " + weapon_json(t.fallback, true) + "\n";
    o += "  }\n}\n";
    if (!stamp) return o;
    char b[16];
    std::snprintf(b, sizeof(b), "%08x", fnv1a(o));
    // Second line, so a reader that strips it gets back exactly the text that was hashed.
    const std::size_t nl = o.find('\n');
    return o.substr(0, nl + 1) + "  " + kStampKey + b + "\",\n" + o.substr(nl + 1);
}

// AN ANIMATION NAME THAT NEVER EXISTED, written into players' files by a build: the rocket launcher's reload was named
// without the "2" its sequence has in the game (2026-11-16 to 2026-11-22). A file read with it gets the real name, so a
// calibrated file is mended without being rewritten. Exact names only: a name a player chose is never touched.
static void fix_stale_anim_names(Weapon& w) {
    static const char* const kStale[][2] = {
        {"A_RocketLauncher_first_person_reload_empty", "A_RocketLauncher_first_person_reload_empty2"},
    };
    AnimRange* ranges[] = {&w.rack.anim, &w.rack.cover_close, &w.mag.eject, &w.mag.unlock, &w.mag.insert, &w.mag.pull_out,
                           &w.mag.pull_out_full, &w.mag.push_in, &w.mag.insert_full, &w.mag.push_in_full};
    for (AnimRange* r : ranges)
        for (const auto& s : kStale)
            if (r->anim == s[0]) r->anim = s[1];
}

ParseResult table_from_json(const char* text, std::size_t len, Table& out) {
    ParseResult res;
    // Line endings do not count as an edit: the stamp is checked on the text with every CR LF made LF,
    // so a file an editor saved back unchanged (or one written in text mode) still reads as untouched.
    std::string all;
    all.reserve(len);
    for (std::size_t i = 0; i < len; ++i) if (!(text[i] == '\r' && i + 1 < len && text[i + 1] == '\n')) all += text[i];
    {
        std::string value;
        const std::string body = strip_stamp(all, &value);
        if (!value.empty()) {
            char b[16];
            std::snprintf(b, sizeof(b), "%08x", fnv1a(body));
            res.untouched = (value == b);
        }
    }
    Value root;
    std::string perr;
    if (!jsonlite::parse(text, len, root, perr)) { res.error = perr; return res; }
    Ctx c{text, {}, {}};
    if (!root.is_obj()) { c.fail(root, "the file must be one object"); res.error = c.err; return res; }
    const Value* ver = root.get("version");
    if (ver != nullptr && !(ver->is_num() && ver->n >= 1.0 && ver->n <= 8.0 && ver->n == std::floor(ver->n))) { c.fail(*ver, "version must be 1 to 8"); res.error = c.err; return res; }
    const bool before_v8 = ver == nullptr || ver->n < 8.0;
    const bool before_v4 = ver != nullptr && ver->n < 4.0;
    const bool v1 = ver != nullptr && ver->n == 1.0;
    const bool before_v3 = ver != nullptr && ver->n < 3.0;
    const bool before_v7 = ver == nullptr || ver->n < 7.0;
    for (std::size_t i = 0; i < root.keys.size(); ++i) {
        const std::string& k = root.keys[i];
        if (k == "version" || k == "weapons" || k == "prompts" || (!k.empty() && k[0] == '_')) continue;
        res.ignored.push_back(k);
    }
    const Value* ws = root.get("weapons");
    if (ws == nullptr) { c.fail(root, "no \"weapons\""); res.error = c.err; return res; }
    if (!ws->is_obj()) { c.fail(*ws, "\"weapons\" must be an object"); res.error = c.err; return res; }

    Table t;
    const Table builtin = default_table();
    t.fallback = builtin.fallback;
    if (const Value* pv = root.get("prompts")) { if (!read_prompts(c, *pv, "prompts", t.prompt_base)) { res.error = c.err; return res; } }
    if (const Value* d = ws->get("default")) {
        if (!read_weapon(c, *d, "default", t.fallback)) { res.error = c.err; return res; }
        fix_stale_anim_names(t.fallback);
        t.fallback.name = "default";
        t.fallback.match.clear();
    }
    for (std::size_t i = 0; i < ws->keys.size(); ++i) {
        const std::string& k = ws->keys[i];
        if (k == "default" || (!k.empty() && k[0] == '_')) continue;
        Weapon w = t.fallback;
        w.name = k;
        w.match = {k};
        w.enabled = true;   // an entry is on unless it says otherwise; "default" never switches anything on
        // WHAT VERSION 2 ADDED, for a file that predates it (a calibrated file is never rewritten by a build, so
        // without this a player who calibrated once would never get them): the load port and the locked-back pull
        // come from the built-in entry of the same name, and version 1's free Magnum hand becomes the grip.
        const Weapon* b = nullptr;
        for (const Weapon& bw : builtin.weapons) if (bw.name == k) b = &bw;
        if (v1 && b != nullptr) {
            w.have_port = b->have_port;
            for (int j = 0; j < 10; ++j) w.port[j] = b->port[j];
            w.rack.locked_pull = b->rack.locked_pull;
        }
        if (before_v3 && b != nullptr) w.shot_anim_trim_ms = b->shot_anim_trim_ms;
        if (before_v4 && b != nullptr) w.rack.zone_radius = b->rack.zone_radius;
        // WHAT VERSION 7 ADDED (the magazine by animation, the charge handle switch, the two-hand rule): from the built-in
        // entry of the same name, so a calibrated file gets the Covenant weapons' behaviour without being rewritten.
        if (before_v7 && b != nullptr) { w.mag = b->mag; w.use_charge_handle = b->use_charge_handle; w.two_hand_needs_mag = b->two_hand_needs_mag; }
        // "chamber" came after version 7 without a bump: an entry that does not say takes the built-in entry's.
        if (b != nullptr) w.load_grip_holds = b->load_grip_holds;   // came after version 8 without a bump, as "chamber" did
        if (b != nullptr) { w.chamber = b->chamber; w.chamber_rounds = b->chamber_rounds; w.mag.ammo_parts = b->mag.ammo_parts; w.mag.ammo_show_at = b->mag.ammo_show_at; w.body_bone = b->body_bone; w.hide_game_drop = b->hide_game_drop; }
        if (b != nullptr) { w.rack.eject_round = b->rack.eject_round; w.rack.eject_round_scale = b->rack.eject_round_scale;
                            w.rack.cover_grab_sound = b->rack.cover_grab_sound; w.rack.cover_open_sound = b->rack.cover_open_sound;
                            w.rack.cover_close_sound = b->rack.cover_close_sound; w.rack.ejects_live = b->rack.ejects_live;
                            w.rack.have_chamber_round = b->rack.have_chamber_round; w.rack.chamber_scale = b->rack.chamber_scale;
                            for (int j = 0; j < 3; ++j) { w.rack.chamber_at[j] = b->rack.chamber_at[j]; w.rack.chamber_rot[j] = b->rack.chamber_rot[j]; }
                            w.rack.chamber_lift = b->rack.chamber_lift; }   // came after version 8, as above
        if (!read_weapon(c, ws->items[i], k, w)) { res.error = c.err; return res; }
        // A BUILT-IN VALUE A SAVE FROZE INTO THE FILE, since retired: a calibration save writes the whole table, so the
        // Magnum's first ejectRound (the Battle Rifle's round, replaced by its own casing the same day) stayed in the
        // player's file and beat the new built-in one (user 2026-11-23: "still throwing rifle rounds").
        // The same day the casing went too, for the gun's own round part.
        if (b != nullptr && k == "Magnum" && b->rack.eject_round != w.rack.eject_round &&
            (w.rack.eject_round == "/Game/weapons/Rifle/BattleRifle/Default/Mesh/Nanite/SM_BattleRifle_Bullet0_M_Default.SM_BattleRifle_Bullet0_M_Default" ||
             w.rack.eject_round == "/Game/FX/Meshes/weapons/ShellCasings/SM_ShellCasing_Pistol.SM_ShellCasing_Pistol")) {
            w.rack.eject_round = b->rack.eject_round; w.rack.eject_round_scale = b->rack.eject_round_scale;
        }
        // ...and the Magnum's first chambered round, a copy of its casing at the built-in guess, replaced by the gun's own
        // round lifted into the port (user 2026-11-23: the casing was not the round the draw animation shows).
        if (b != nullptr && k == "Magnum" && w.rack.have_chamber_round && !b->rack.have_chamber_round &&
            std::fabs(w.rack.chamber_at[0] - 2.0f) < 0.01f && std::fabs(w.rack.chamber_at[1]) < 0.01f && std::fabs(w.rack.chamber_at[2] - 11.8f) < 0.01f &&
            std::fabs(w.rack.chamber_rot[1] + 90.0f) < 0.01f && std::fabs(w.rack.chamber_scale - 1.0f) < 0.01f) w.rack.have_chamber_round = false;
        fix_stale_anim_names(w);
        if (v1 && b != nullptr && k == "Magnum" && w.rack.hand == Hand::Free) w.rack.hand = b->rack.hand;
        // WHAT VERSION 8 ADDED (the cover, 2026-11-16): an entry whose built-in part is a cover gets the cover's flow -- its
        // close range and travel, the magazine's ranges, the unlock button, no chamber -- over what an older file wrote for
        // it (a file writes every field, so its old rack flow would otherwise stay). What the player set is kept: the
        // magazine's grab zone and unlock sound, every sound, hold, pose and the cover's own grab zone.
        if (before_v8 && b != nullptr && b->rack.cover_close.set() && !w.rack.cover_close.set()) {
            MagAnim m = b->mag;
            for (int j = 0; j < 3; ++j) m.grab_off[j] = w.mag.grab_off[j];
            if (w.mag.grab_radius > 0.0f) m.grab_radius = w.mag.grab_radius;
            if (!w.mag.unlock_sound.empty()) m.unlock_sound = w.mag.unlock_sound;
            w.mag = m;
            w.rack.cover_close = b->rack.cover_close;
            w.rack.cover_travel = b->rack.cover_travel;
            w.chamber = b->chamber;
            w.chamber_rounds = b->chamber_rounds;
        }
        t.weapons.push_back(w);
    }
    for (const std::string& s : c.ignored) res.ignored.push_back(s);
    res.ok = true;
    res.weapons = static_cast<int>(t.weapons.size());
    out = std::move(t);
    return res;
}

const Weapon& match_weapon(const Table& t, const std::string& key, const std::string& stem) {
    const std::string lk = lower(key), ls = lower(stem);
    const Weapon* best = nullptr;
    std::size_t best_len = 0;
    for (const Weapon& w : t.weapons) {
        for (const std::string& m : w.match) {
            const std::string lm = lower(m);
            if (lm.empty() || lm.size() <= best_len) continue;
            const bool hit = (!lk.empty() && lk.find(lm) != std::string::npos) ||
                             (!ls.empty() && ls.find(lm) != std::string::npos);
            if (hit) { best = &w; best_len = lm.size(); }
        }
    }
    return best != nullptr ? *best : t.fallback;
}

bool manual_on(const Table& t, const Weapon& w) { return &w != &t.fallback && w.enabled; }

Weapon& entry_for_weapon(Table& t, const std::string& key, const std::string& stem, bool* made) {
    if (made != nullptr) *made = false;
    const Weapon& m = match_weapon(t, key, stem);
    if (&m != &t.fallback) {
        for (Weapon& w : t.weapons) if (&w == &m) return w;
    }
    if (made != nullptr) *made = true;
    // Only the default reaches it: a new entry for this weapon, matched by its own key.
    std::string name = key.empty() ? stem : key;
    if (name.rfind("FP_", 0) == 0) name.erase(0, 3);
    Weapon w = t.fallback;
    w.name = name;
    w.match = {name};
    w.enabled = false;   // off until the player switches it on (user 2026-11-13)
    t.weapons.push_back(w);
    return t.weapons.back();
}

std::string rack_spec(const Weapon& w) {
    const Rack& r = w.rack;
    if (r.parts.empty()) return "";
    std::string s;
    for (std::size_t i = 0; i < r.parts.size(); ++i) s += (i ? "+" : "") + r.parts[i];
    if (r.hinge) s += "@rot";
    if (r.motion == Motion::Pump) s += "@pump";
    if (r.motion == Motion::PullDown) s += "@pulldown";
    if (r.after_every_shot) s += "@everyshot";
    if (r.only_when_needed) s += "@reloadonly";
    if (r.zone_back != 0.0f) s += "@back=" + num(r.zone_back);
    if (r.zone_up != 0.0f) s += "@up=" + num(r.zone_up);
    if (r.zone_right != 0.0f) s += "@right=" + num(r.zone_right);
    if (w.mag_insert >= 0.0f) s += "@insert=" + num(w.mag_insert);
    return s;
}

} // namespace halo::reloadweapons
