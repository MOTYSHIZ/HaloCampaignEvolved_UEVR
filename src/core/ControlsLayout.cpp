#include "core/ControlsLayout.hpp"
#include "core/ControlsLayoutLogic.hpp"

#include "Config.hpp"
#include "DevTools.hpp"            // HALO_VR_DEV
#include "MotionAimControl.hpp"    // g_frontend_active
#include "uevr/API.hpp"

#include <Windows.h>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

// WHERE THE LAYOUT COMES FROM
//   DEFAULT  the game's default preset asset, IMC_BlamDefaultMapping, its own Mappings list. Every
//            pad mask in this mod was chosen for it, so it defines what each pad bit MEANS. Read once.
//   CURRENT  the player's PlayerInput.EnhancedActionMappings: what Enhanced Input applied after the
//            preset the player picked and their own swaps. This, not the settings save, is what the
//            game reacts to, so none of the game's preset/override logic is re-modelled here.
//            Folded into a table merged over every read (Table::merge), because a load or a vehicle's
//            contexts can leave actions out of one read.
//
// BUILD-AGNOSTIC BY CONSTRUCTION: property names, the struct sizes reflection reports, and TArray's
// header. No offset is measured from a binary, so the Game Pass build reads it the same way, and a
// name that does not resolve fails closed to "no translation" (today's behaviour) with one log line.
//
// COST: the config poll (~2 s). A poll with nothing changed walks the applied array comparing two
// words per mapping; a changed one reads names (strings) once and rebuilds. Nothing here runs per
// frame; the hook only copies the published translation.

using namespace uevr;

namespace halo {

API::UObject* load_asset_by_path(const char* path);   // Reticule.cpp

namespace {

using layout::Table;
using layout::Translation;
using layout::Slot;
using layout::kPadSlots;

constexpr char kDefaultMappingPath[] =
    "/Game/Input/DefaultMappings/IMC_BlamDefaultMapping.IMC_BlamDefaultMapping";
constexpr char kMoveAction[] = "IA_BlamMoveForward";   // which stick moves, for the stick-preset note

struct RawArray { const uint8_t* data; int32_t num; int32_t max; };

// Where the action and the key's name sit inside one FEnhancedActionKeyMapping.
struct MapLayout {
    bool    ok      = false;
    int32_t elem    = 0;
    int32_t action  = -1;   // TObjectPtr<const UInputAction>
    int32_t keyname = -1;   // FKey::KeyName, relative to the element
};

std::wstring field_class(API::FField* f) {
    auto* c = (f != nullptr) ? f->get_class() : nullptr;
    return (c != nullptr) ? c->get_name() : std::wstring();
}

std::string narrow(const std::wstring& w) {
    std::string s;
    s.reserve(w.size());
    for (wchar_t c : w) s.push_back((c > 0 && c < 128) ? (char)c : '?');
    return s;
}

bool resolve_map_layout(API::FProperty* arr, MapLayout& out, const char** why) {
    out = MapLayout{};
    if (arr == nullptr) { *why = "the mapping list was not found"; return false; }
    if (field_class(arr) != L"ArrayProperty") { *why = "the mapping list is not an array"; return false; }
    auto* inner = reinterpret_cast<API::FArrayProperty*>(arr)->get_inner();
    if (inner == nullptr || field_class(inner) != L"StructProperty") { *why = "the mapping entries are not structs"; return false; }
    auto* st = reinterpret_cast<API::FStructProperty*>(inner)->get_struct();
    if (st == nullptr) { *why = "the mapping struct did not resolve"; return false; }
    auto* pa = st->find_property(L"Action");
    auto* pk = st->find_property(L"Key");
    // A TObjectPtr field reports as ObjectProperty or, on some engine versions, ObjectPtrProperty.
    const std::wstring pa_class = field_class(pa);
    const bool pa_object = pa_class == L"ObjectProperty" || pa_class == L"ObjectPtrProperty";
    if (pa == nullptr || pk == nullptr || !pa_object || field_class(pk) != L"StructProperty") {
        *why = "a mapping has no Action/Key";
        return false;
    }
    auto* key_st = reinterpret_cast<API::FStructProperty*>(pk)->get_struct();
    auto* pn = (key_st != nullptr) ? key_st->find_property(L"KeyName") : nullptr;
    if (pn == nullptr || field_class(pn) != L"NameProperty") { *why = "a key has no KeyName"; return false; }
    out.elem    = st->get_struct_size();
    out.action  = pa->get_offset();
    out.keyname = pk->get_offset() + pn->get_offset();
    if (out.elem <= 0 || out.action < 0 || out.keyname < 0 ||
        out.action + (int32_t)sizeof(void*) > out.elem || out.keyname + 8 > out.elem) {
        *why = "the mapping layout is out of range";
        return false;
    }
    out.ok = true;
    return true;
}

const RawArray* array_at(const void* base, int32_t offset, const MapLayout& L) {
    const auto* a = reinterpret_cast<const RawArray*>(reinterpret_cast<const uint8_t*>(base) + offset);
    if (a->num < 0 || a->num > 4096 || a->num > a->max) return nullptr;
    if (a->num > 0 && (a->data == nullptr || IsBadReadPtr(a->data, (size_t)a->num * (size_t)L.elem))) return nullptr;
    return a;
}

// Cheap identity of an array's contents: action pointers and key name indices, no strings.
uint64_t fingerprint(const RawArray* a, const MapLayout& L) {
    uint64_t h = 1469598103934665603ull ^ (uint64_t)(uint32_t)a->num;
    for (int32_t i = 0; i < a->num; ++i) {
        const uint8_t* e = a->data + (size_t)i * (size_t)L.elem;
        uint64_t v[2];
        std::memcpy(&v[0], e + L.action, sizeof(uint64_t));
        std::memcpy(&v[1], e + L.keyname, sizeof(uint64_t));
        for (uint64_t x : v) { h ^= x; h *= 1099511628211ull; }
    }
    return h;
}

// Names, read once per change. `move_keys` collects every key of kMoveAction (stick or not).
void read_table(const RawArray* a, const MapLayout& L, Table& out, std::string& move_keys) {
    out.clear();
    move_keys.clear();
    for (int32_t i = 0; i < a->num; ++i) {
        const uint8_t* e = a->data + (size_t)i * (size_t)L.elem;
        auto* action = *reinterpret_cast<API::UObject* const*>(e + L.action);
        if (action == nullptr) continue;
        auto* an = action->get_fname();
        if (an == nullptr) continue;
        const std::string aname = narrow(an->to_string());
        const std::string kname = narrow(reinterpret_cast<const API::FName*>(e + L.keyname)->to_string());
        if (aname == kMoveAction && kname.rfind("Gamepad_", 0) == 0) {
            if (!move_keys.empty()) move_keys += ",";
            move_keys += kname;
        }
        out.add(aname.c_str(), layout::pad_for_key(kname.c_str()));
    }
}

// ---- Publication to the hook thread: a sequence lock over atomics, so a translation is never
// read half-written and nothing is a data race.
struct AtomicTranslation {
    std::atomic<uint32_t> active{0};
    std::atomic<uint32_t> handled{0};
    std::atomic<uint32_t> out[kPadSlots];
};
std::atomic<uint32_t> g_seq{0};
AtomicTranslation     g_pub[2];   // [0] on foot, [1] seated

void store(AtomicTranslation& d, const Translation& s) {
    d.active.store(s.active ? 1u : 0u, std::memory_order_relaxed);
    d.handled.store(s.handled, std::memory_order_relaxed);
    for (int i = 0; i < kPadSlots; ++i) d.out[i].store(s.out[i], std::memory_order_relaxed);
}

void publish(const Translation& foot, const Translation& seat) {
    g_seq.fetch_add(1, std::memory_order_acq_rel);   // odd: writing
    store(g_pub[0], foot);
    store(g_pub[1], seat);
    g_seq.fetch_add(1, std::memory_order_release);   // even: stable
}

bool load(int ctx, Translation& t) {
    for (int tries = 0; tries < 4; ++tries) {
        const uint32_t s1 = g_seq.load(std::memory_order_acquire);
        if ((s1 & 1u) != 0) continue;
        const AtomicTranslation& p = g_pub[ctx];
        t.active  = p.active.load(std::memory_order_relaxed) != 0;
        t.handled = p.handled.load(std::memory_order_relaxed);
        for (int i = 0; i < kPadSlots; ++i) t.out[i] = p.out[i].load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (g_seq.load(std::memory_order_relaxed) == s1) return true;
    }
    return false;   // a write in progress four times running: skip this poll, try the next
}

// ---- Player-facing words.
std::string friendly(const char* action) {
    struct N { const char* ia; const char* name; };
    static const N names[] = {
        { "IA_BlamCrouch", "Crouch" },               { "IA_BlamMeleeAttack", "Melee" },
        { "IA_BlamReload", "Reload" },               { "IA_BlamContextPrimary", "Use / interact" },
        { "IA_BlamThrowGrenade", "Throw grenade" },  { "IA_BlamCurrentEquipment", "Equipment" },
        { "IA_BlamJump", "Jump" },                   { "IA_BlamSwitchWeapon", "Switch weapon" },
        { "IA_BlamSwitchGrenade", "Switch grenade" },{ "IA_BlamFirePrimary", "Fire" },
        { "IA_BlamFireSecondary", "Fire (secondary)" }, { "IA_BlamScopeZoom", "Zoom" },
        { "IA_BlamSneak", "Sneak" },                 { "IA_BlamDropWeapon", "Drop weapon" },
        { "IA_BlamShowScoreboard", "Scoreboard" },   { "IA_BlamSeatSwitch", "Switch seat" },
        { "IA_BlamVehicleTrickPrimary", "Vehicle trick" }, { "IA_BlamVehicleTrickSecondary", "Vehicle trick 2" },
    };
    for (const auto& n : names) if (std::strcmp(n.ia, action) == 0) return n.name;
    std::string s = action;
    if (s.rfind("IA_Blam", 0) == 0) s = s.substr(7);
    else if (s.rfind("IA_", 0) == 0) s = s.substr(3);
    return s;
}

std::string pads_text(uint32_t pads) {
    std::string s;
    for (int i = 0; i < kPadSlots; ++i) {
        if ((pads & (1u << i)) == 0) continue;
        if (!s.empty()) s += " + ";
        s += layout::pad_name(1u << i);
    }
    return s.empty() ? std::string("nothing") : s;
}

std::string slot_actions(const Table& def, uint32_t bit) {
    std::string s;
    for (int r = 0; r < def.count; ++r) {
        if ((def.rows[r].pad & bit) == 0 || layout::is_seat_only_action(def.rows[r].action)) continue;
        const std::string n = friendly(def.rows[r].action);
        if (s.find(n) != std::string::npos) continue;
        if (!s.empty()) s += " / ";
        s += n;
    }
    return s;
}

void write_layout_file(const std::string& text) {
    if (g_data_dir[0] == 0) return;
    char path[MAX_PATH], tmp[MAX_PATH];
    sprintf_s(path, MAX_PATH, "%s\\halo_vr_layout.txt", g_data_dir);
    sprintf_s(tmp, MAX_PATH, "%s.tmp", path);
    FILE* f = nullptr;
    if (fopen_s(&f, tmp, "wb") != 0 || f == nullptr) return;
    fwrite(text.data(), 1, text.size(), f);
    fclose(f);
    MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING);
}

// ---- State (game thread only).
Table       g_def;                 // the default preset, read once
Table       g_known;               // the current layout, merged over every read
Table       g_fresh;               // scratch for one read
bool        g_def_ok = false;
std::string g_def_move;            // kMoveAction's pad keys on the default layout
std::string g_cur_move;            // ...and in the last read that listed any
uint64_t    g_last_fp = 0;
bool        g_have_fp = false;
std::string g_last_text;           // what halo_vr_layout.txt holds
std::string g_last_fail;           // the last failure logged, so each is logged once

void fail(const char* why) {
    if (g_last_fail != why) {
        g_last_fail = why;
        API::get()->log_info("[Halo-CampE-UEVR] CONTROLS: could not read the game's controller layout (%s). "
                             "VR buttons follow the game's own layout until it can be read.", why);
    }
    publish(Translation{}, Translation{});
    g_have_fp = false;   // the next good read rebuilds and republishes, even if nothing changed
    const std::string text = std::string("state=unread\r\nnote=Could not read the game's controller layout (") + why +
                             "). Your VR buttons press the game's default-layout buttons for now.\r\n";
    if (text != g_last_text) { g_last_text = text; write_layout_file(text); }
}

bool read_default_once() {
    API::UObject* imc = load_asset_by_path(kDefaultMappingPath);
    if (imc == nullptr) { fail("the default layout asset did not load"); return false; }
    auto* cls = imc->get_class();
    if (cls == nullptr) { fail("the default layout asset has no class"); return false; }
    // UE 5.5 keeps the list as Mappings; later engines nest it in DefaultKeyMappings.Mappings.
    API::FProperty* arr = cls->find_property(L"Mappings");
    int32_t base = 0;
    if (arr == nullptr) {
        auto* dk = cls->find_property(L"DefaultKeyMappings");
        auto* dst = (dk != nullptr && field_class(dk) == L"StructProperty")
                        ? reinterpret_cast<API::FStructProperty*>(dk)->get_struct() : nullptr;
        arr = (dst != nullptr) ? dst->find_property(L"Mappings") : nullptr;
        if (arr != nullptr) base = dk->get_offset();
    }
    MapLayout L;
    const char* why = "";
    if (!resolve_map_layout(arr, L, &why)) { fail(why); return false; }
    const RawArray* a = array_at(imc, base + arr->get_offset(), L);
    if (a == nullptr || a->num == 0) { fail("the default layout list is empty or unreadable"); return false; }
    read_table(a, L, g_def, g_def_move);
    if (g_def.count == 0) { fail("the default layout has no gamepad buttons"); return false; }
    g_def_ok = true;
    API::get()->log_info("[Halo-CampE-UEVR] CONTROLS: default controller layout read: %d gamepad mappings from %d entries",
                         g_def.count, a->num);
#if HALO_VR_DEV
    if (g_cfg.layout_log) {
        for (int i = 0; i < g_def.count; ++i)
            API::get()->log_info("[Halo-CampE-UEVR] CONTROLS:   default %-34s %s", g_def.rows[i].action,
                                 layout::pad_name(g_def.rows[i].pad));
    }
#endif
    return true;
}

// A failed read is retried with a growing wait (5 s, doubling to 2 min), not on every poll: the load is a
// blocking asset load, and a build where the asset moved or changed shape would otherwise pay it every 2 s.
bool read_default() {
    if (g_def_ok) return true;
    static std::chrono::steady_clock::time_point s_retry_at{};
    static int s_failures = 0;
    const auto now = std::chrono::steady_clock::now();
    if (s_failures > 0 && now < s_retry_at) return false;
    if (read_default_once()) { s_failures = 0; return true; }
    s_failures = s_failures < 6 ? s_failures + 1 : 6;
    const int wait_s = 5 << (s_failures - 1);
    s_retry_at = now + std::chrono::seconds(wait_s < 120 ? wait_s : 120);
    return false;
}

void rebuild_and_report() {
    Slot foot_info[kPadSlots];
    const Translation foot = layout::build(g_def, g_known, false, foot_info);
    const Translation seat = layout::build(g_def, g_known, true);
    publish(foot, seat);

    std::string text;
    std::string log_moves;
    const bool moved = foot.active || seat.active;
    text += moved ? "state=moved\r\n" : "state=default\r\n";
    // What each pad mask MEANS (the default layout's on-foot actions), so the menu can name the action
    // a mask sends -- "Equipment" rather than "RB" -- which stays true on any layout the game is set to.
    for (int i = 0; i < kPadSlots; ++i) {
        const uint32_t bit = 1u << i;
        if (bit > 0xFFFFu) break;   // the triggers have no mask in the config
        const std::string what = slot_actions(g_def, bit);
        if (what.empty()) continue;
        char line[160];
        sprintf_s(line, sizeof(line), "action=0x%04X|%s\r\n", (unsigned)bit, what.c_str());
        text += line;
    }
    if (moved) {
        for (int i = 0; i < kPadSlots; ++i) {
            const uint32_t bit = 1u << i;
            const Slot& s = foot_info[i];
            if (!s.handled) continue;
            const std::string what = slot_actions(g_def, bit);
            if (what.empty()) continue;
            if (s.out != bit) {
                text += "note=" + what + ": " + layout::pad_name(bit) + " on the default layout, " +
                        pads_text(s.out) + " in yours. The mod presses " + pads_text(s.out) + " for it.\r\n";
                log_moves += " " + what + " " + layout::pad_name(bit) + "->" + pads_text(s.out) + ";";
            }
            if (s.shared) {
                text += "note=" + pads_text(s.out) + " also does something else in your layout, so the VR control for " +
                        what + " does that too.\r\n";
                log_moves += " [" + pads_text(s.out) + " shared]";
            }
            if (s.unknown) {
                text += "note=" + what + " was not found in your layout yet, so the mod sends its default button (" +
                        layout::pad_name(bit) + ").\r\n";
            }
        }
        if (seat.active && !foot.active) {
            text += "note=Only the vehicle controls differ from the default layout.\r\n";
            log_moves += " (vehicle controls only)";
        }
    }
    const bool sticks_moved = !g_cur_move.empty() && !g_def_move.empty() && g_cur_move != g_def_move;
    if (sticks_moved) {
        text += "sticks=changed\r\nnote=Your game's thumbstick layout is not the default one. The mod's stick controls "
                "(moving where you point, the right stick's turn, crouch and sprint) assume the default sticks, so set "
                "the game's thumbstick layout back to Default for VR.\r\n";
    }
    if (text == g_last_text) return;
    g_last_text = text;
    write_layout_file(text);
    g_last_fail.clear();
    if (moved) {
        API::get()->log_info("[Halo-CampE-UEVR] CONTROLS: the game's controller layout differs from the default; "
                             "VR controls keep their meaning (on foot:%s)", log_moves.empty() ? " unchanged" : log_moves.c_str());
    } else {
        API::get()->log_info("[Halo-CampE-UEVR] CONTROLS: the game's controller layout is the default one; VR buttons unchanged");
    }
    if (sticks_moved) {
        API::get()->log_info("[Halo-CampE-UEVR] CONTROLS: the game's thumbstick layout is not the default "
                             "(move on %s, default %s); stick controls are not translated", g_cur_move.c_str(), g_def_move.c_str());
    }
}

} // namespace

void controls_layout_tick() {
    if (!g_cfg.vr_mapping) {
        const std::string text = "state=off\r\n";
        if (text != g_last_text) {
            g_last_text = text;
            publish(Translation{}, Translation{});
            write_layout_file(text);
            g_have_fp = false;   // read afresh when switched back on
            API::get()->log_info("[Halo-CampE-UEVR] CONTROLS: vrmapping=0 -- VR buttons follow the game's own controller layout");
        }
        return;
    }
    if (g_last_text.empty()) {
        g_last_text = "state=waiting\r\n";
        write_layout_file(g_last_text);
    }
    if (g_frontend_active.load(std::memory_order_relaxed)) return;   // no gameplay PlayerInput yet

    auto* pc = API::get()->get_player_controller(0);
    if (pc == nullptr) return;
    auto** ppi = pc->get_property_data<API::UObject*>(L"PlayerInput");
    API::UObject* pi = (ppi != nullptr) ? *ppi : nullptr;
    if (pi == nullptr) return;   // between levels; not a failure

    static API::UClass* s_class = nullptr;
    static MapLayout    s_layout;
    static int32_t      s_offset = -1;
    auto* cls = pi->get_class();
    if (cls == nullptr) return;
    if (cls != s_class) {
        s_class = cls;
        s_offset = -1;
        auto* prop = cls->find_property(L"EnhancedActionMappings");
        const char* why = "";
        if (!resolve_map_layout(prop, s_layout, &why)) { fail(why); return; }
        s_offset = prop->get_offset();
    }
    if (s_offset < 0 || !s_layout.ok) return;   // failed for this class: already logged

    const RawArray* a = array_at(pi, s_offset, s_layout);
    if (a == nullptr) { fail("the applied mapping list is unreadable"); return; }
    const uint64_t fp = fingerprint(a, s_layout);
    if (g_have_fp && fp == g_last_fp && g_def_ok) return;   // nothing changed

    if (!read_default()) return;
    std::string move_keys;
    read_table(a, s_layout, g_fresh, move_keys);
    g_last_fp = fp;
    g_have_fp = true;
    if (g_fresh.count == 0) return;   // a load in progress: nothing to fold in
    g_known.merge(g_fresh);
    if (!move_keys.empty()) g_cur_move = move_keys;
#if HALO_VR_DEV
    if (g_cfg.layout_log) {
        API::get()->log_info("[Halo-CampE-UEVR] CONTROLS: applied mappings changed: %d entries, %d on gamepad buttons",
                             a->num, g_fresh.count);
        for (int i = 0; i < g_fresh.count; ++i)
            API::get()->log_info("[Halo-CampE-UEVR] CONTROLS:   applied %-34s %s", g_fresh.rows[i].action,
                                 layout::pad_name(g_fresh.rows[i].pad));
    }
#endif
    rebuild_and_report();
}

void controls_layout_apply(bool seated, uint16_t& buttons, uint8_t& left_trigger, uint8_t& right_trigger) {
    if (!g_cfg.vr_mapping) return;
    Translation t;
    if (!load(seated ? 1 : 0, t)) return;
    layout::apply(t, buttons, left_trigger, right_trigger);
}

} // namespace halo
