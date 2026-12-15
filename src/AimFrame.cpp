// How and why: AimFrame.hpp.
#include "AimFrame.hpp"
#include "AimFrameProj.hpp"
#include "Config.hpp"
#include "DevTools.hpp"
#include "FrameView.hpp"    // frame-exact Mono + zoom on our UEVR build
#include "TransientHeapHold.hpp"   // keeps the engine's transient GPU heaps while one view renders
#include "MotionAimControl.hpp"   // desired_aim_now: the aim the hand asks for at this instant
#include "Rig.hpp"          // RIG_PARAM_BUF, call_ret_vec3
#include "WeaponCalib.hpp"  // weapon_key: does the weapon in hand have a second zoom level
#include "XrLayer.hpp"
#include "core/HandSmooth.hpp"   // hand_smooth_set_zoom_stage: the hands' line filter's settings
#include "core/WorldScale.hpp"
#include "features/vehcam/VehCam.hpp"   // veh_shot_probe (dev builds)
#include "uevr/API.hpp"

#include <Windows.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <string>
#if HALO_VR_DEV
#include "Reticule.hpp"     // reticule_hosted_widget: the crosshair widget probe
#include "UeObject.hpp"     // uobject_slot_valid, class_name_of
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>
#endif

using namespace uevr;

namespace halo {
namespace {

constexpr float kDeg2Rad = 3.14159265f / 180.0f;
constexpr int   kLayerDropAppLayers = 7;     // LayerMain.cpp: mono mode 7
constexpr float kFrameDistM = 20.0f;         // real metres: far enough that both eyes agree on it
constexpr float kFrameHeightOverWidth = 9.0f / 16.0f;
// Of the unzoomed FOV. Two thresholds and a hold, because the game's FOV wanders a few degrees without
// a zoom (seen at 80-81 of 85): one threshold put the frame up and down several times a second.
constexpr float kZoomedBelow = 0.97f;        // goes up below this, held for kZoomedTicks
constexpr float kUnzoomedAbove = 0.99f;      // comes down only above this
constexpr uint32_t kZoomedTicks = 3;
constexpr uint32_t kRayFreshTicks = 4;

Vec3     s_origin{}, s_dir{};
Vec3     s_focus{};
uint32_t s_focus_tick = 0;
bool     s_focus_seen = false;
Vec3     s_sl_dir{};          // the ray the focus trace followed
Vec3     s_sl_eye{};          // the rendered eye when that trace was taken
bool     s_sl_have_eye = false;
uint32_t s_sl_tick = 0;
bool     s_sl_seen = false;
uint32_t s_ray_tick = 0;
bool     s_ray_seen = false;
float    s_base_fov = 0.0f;
uint32_t s_zoomed_ticks = 0;
float    s_applied_tan = 0.0f;

std::atomic<bool>  s_engaged{false};
// The aim in the rig's basis, so the render thread can rebuild it against the rig of its own frame.
std::atomic<float> s_aim_f{1.0f}, s_aim_r{0.0f}, s_aim_u{0.0f};
std::atomic<bool>  s_view_from_rig{true};
std::atomic<float> s_world_x{1.0f}, s_world_y{0.0f}, s_world_z{0.0f};
// THE FRAME FOLLOWS THE HAND AT RENDER RATE. The weapon rig is posed from the hand on the game tick
// (~32 Hz) and only its parent's motion is recomposed per rendered frame, so a frame re-anchored to
// the rig stood still between ticks while the hand moved and then jumped: about 32 steps a second
// whenever the aim moved ("the frame movement is jittery ... how it moves when positioning itself").
// So the tick keeps only what the hand cannot give, the turn from the aim the hand asks for to the
// look at the hit (degrees, yaw and pitch), and every rendered frame rebuilds the look from the hand's
// aim at that instant (desired_aim_now) plus that turn.
std::atomic<float> s_off_yaw{0.0f}, s_off_pitch{0.0f};
std::atomic<bool>  s_off_valid{false};
std::atomic<float> s_frame_dist_atomic{0.0f};   // the frame's distance from the eye, UE cm

float wrap180f(float a) {
    while (a > 180.0f) a -= 360.0f;
    while (a < -180.0f) a += 360.0f;
    return a;
}

#if HALO_VR_DEV
// THE FRAME'S AIM PER TICK, RECORDED (scopeframetrace, with XrLayer's per-frame half): the aim ray, the
// look the frame took and the traced hit's distance, written to aimframe_trace_ticks.csv once the
// per-frame half has filled. Times are steady_clock microseconds, the same clock as the frames file.
struct TickTraceRow {
    int64_t  us;
    uint32_t tick;
    float    dx, dy, dz;   // the aim ray (world)
    float    lx, ly, lz;   // the look the frame took (world)
    float    hit_cm;       // the hit from the eye (0 = no fresh hit)
};
std::vector<TickTraceRow> s_ttrace;

void tick_trace_write(std::vector<TickTraceRow> rows) {
    char path[MAX_PATH] = {0};
    const char* appdata = std::getenv("APPDATA");
    if (appdata == nullptr) return;
    _snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\UnrealVRMod\\HaloCampaignEvolved\\aimframe_trace_ticks.csv",
                appdata);
    FILE* f = nullptr;
    if (fopen_s(&f, path, "w") != 0 || f == nullptr) return;
    std::fprintf(f, "us,tick,dx,dy,dz,lx,ly,lz,hit_cm\n");
    for (const TickTraceRow& r : rows) {
        std::fprintf(f, "%lld,%u,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.1f\n", (long long)r.us, r.tick, r.dx, r.dy, r.dz,
                     r.lx, r.ly, r.lz, r.hit_cm);
    }
    std::fclose(f);
}

// THE CROSSHAIR WIDGET AGAINST THE ZOOM. Hit and kill markers are a child of the hosted crosshair
// (WidgetTree.Hitmarkers) and show everywhere but while the frame is up, while the crosshair's own art
// still does. So something in that widget changes with the zoom: this logs the hosted crosshair's
// widget tree (panels' slots and nested user widgets' trees) with each widget's visibility and opacity,
// whenever any of them or the frame changes. Capped, since animated parts change while firing.
std::string narrow(const std::wstring& w) { return std::string(w.begin(), w.end()); }

API::UObject* retwidget_ptr(API::UObject* o, const wchar_t* name) {
    auto* const* pp = o->get_property_data<API::UObject*>(name);
    if (pp == nullptr || IsBadReadPtr(pp, sizeof(void*))) return nullptr;
    API::UObject* v = *pp;
    return (v != nullptr && uobject_slot_valid(v)) ? v : nullptr;
}

// One widget and, through panel slots and nested user widgets' trees, everything under it. Each entry
// is name(class) visibility opacity; nesting is shown by '>' per level. Bounded by depth and count.
void retwidget_describe(API::UObject* w, int depth, int* budget, std::string* out) {
    if (w == nullptr || depth > 8 || *budget <= 0) return;
    --*budget;
    const auto* fn = w->get_fname();
    const auto* vis = w->get_property_data<uint8_t>(L"Visibility");
    const auto* op = w->get_property_data<float>(L"RenderOpacity");
    char b[200];
    snprintf(b, sizeof(b), " %.*s%s(%s) v%d o%.2f", depth, ">>>>>>>>>", fn != nullptr ? narrow(fn->to_string()).c_str() : "?",
             narrow(class_name_of(w)).c_str(), vis != nullptr ? (int)*vis : -1, op != nullptr ? *op : -1.0f);
    *out += b;
    // HOW THE HIT MARKERS AND THE CROSSHAIR ARE DRAWN: the markers turn visible and time out while the frame
    // is up, yet are not seen in it. Size, scale, offset and colour alpha are what is left to differ.
    {
        const std::string nm = fn != nullptr ? narrow(fn->to_string()) : std::string();
        // The scope layers too: they draw AFTER the markers in the reticle overlay, so a zoomed scope's art
        // covers them -- the sniper shows no markers in the frame where the assault rifle does.
        if (nm.rfind("HitMarker", 0) == 0 || nm.rfind("Hitmarkers", 0) == 0 || nm == "Reticle_Image" ||
            nm == "Scope_Image" || nm == "ScopeSlot" || nm == "HaloUICanvasPanel_0" ||
            nm.rfind("WBP_WeaponAim_Scope", 0) == 0 || nm == "Shared_Overlay") {
            alignas(16) uint8_t q[64] = {0};
            double dsx = -1.0, dsy = -1.0;
            if (auto* cls = w->get_class(); cls != nullptr && cls->find_function(L"GetDesiredSize") != nullptr) {
                w->call_function(L"GetDesiredSize", q);
                dsx = reinterpret_cast<double*>(q)[0];
                dsy = reinterpret_cast<double*>(q)[1];
            }
            // FWidgetTransform: Translation, Scale, Shear (FVector2D, doubles), Angle.
            const auto* rt = w->get_property_data<double>(L"RenderTransform");
            const auto* col = w->get_property_data<float>(L"ColorAndOpacity");   // UImage: FLinearColor
            const auto* wo = w->get_property_data<float>(L"WidthOverride");      // USizeBox
            const auto* ho = w->get_property_data<float>(L"HeightOverride");
            char e[200];
            snprintf(e, sizeof(e), "[ds %.0fx%.0f sc %.2f,%.2f tr %.0f,%.0f a%.2f wo%.0f ho%.0f]", dsx, dsy,
                     rt != nullptr ? rt[2] : -1.0, rt != nullptr ? rt[3] : -1.0, rt != nullptr ? rt[0] : 0.0,
                     rt != nullptr ? rt[1] : 0.0, col != nullptr ? col[3] : -1.0f, wo != nullptr ? *wo : -1.0f,
                     ho != nullptr ? *ho : -1.0f);
            *out += e;
        }
    }
    // A user widget: its own tree.
    if (API::UObject* tree = retwidget_ptr(w, L"WidgetTree")) {
        retwidget_describe(retwidget_ptr(tree, L"RootWidget"), depth + 1, budget, out);
        return;
    }
    // A panel: each slot's content.
    struct RawArray { API::UObject** data; int32_t num; int32_t max; };
    const auto* slots = w->get_property_data<RawArray>(L"Slots");
    if (slots == nullptr || IsBadReadPtr(slots, sizeof(RawArray)) || slots->num <= 0 || slots->num > 64 ||
        IsBadReadPtr(slots->data, sizeof(void*) * (size_t)slots->num)) {
        return;
    }
    for (int32_t i = 0; i < slots->num; ++i) {
        API::UObject* s = slots->data[i];
        if (s == nullptr || !uobject_slot_valid(s)) continue;
        retwidget_describe(retwidget_ptr(s, L"Content"), depth + 1, budget, out);
    }
}

// THE CROSSHAIR'S PICTURE, saved once per case: the widget tree shows the markers identically on the
// weapon that shows them zoomed and the one that does not, so the difference is in what the widget
// actually draws into the render target the layer shows. Saved as a BMP next to the log from one bulk
// readback (UKismetRenderingLibrary::ReadRenderTarget: a GPU flush, a hitch, so at most 8 files a
// session). The first version asked ExportRenderTarget for a PNG, which wrote nothing on this build and
// said nothing; every step that can stop this one now says why.
void retwidget_say(const std::string& tag, const char* why) {
    API::get()->log_info("[Halo-CampE-UEVR] RETWIDGET picture %s NOT saved: %s", tag.c_str(), why);
}

bool write_bmp(const std::string& path, const uint8_t* bgra, int w, int h) {
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "wb") != 0 || f == nullptr) return false;
    const uint32_t img = (uint32_t)w * (uint32_t)h * 4u;
    uint8_t hd[54] = {0};
    hd[0] = 'B'; hd[1] = 'M';
    const uint32_t fsz = 54u + img, off = 54u, dib = 40u, planes_bpp = 1u | (32u << 16);
    std::memcpy(hd + 2, &fsz, 4); std::memcpy(hd + 10, &off, 4); std::memcpy(hd + 14, &dib, 4);
    const int32_t wi = w, hi = -h;   // negative height: rows top to bottom, as the render target stores them
    std::memcpy(hd + 18, &wi, 4); std::memcpy(hd + 22, &hi, 4); std::memcpy(hd + 26, &planes_bpp, 4);
    std::memcpy(hd + 34, &img, 4);
    const bool ok = std::fwrite(hd, 1, 54, f) == 54 && std::fwrite(bgra, 1, img, f) == img;
    std::fclose(f);
    return ok;
}

void retwidget_export(const std::string& tag) {
    static std::vector<std::string> s_done;
    if (s_done.size() >= 12) return;
    for (const std::string& d : s_done) if (d == tag) return;
    s_done.push_back(tag);
    API::UObject* comp = g_ret_widget_comp.get();
    auto* pc = API::get()->get_player_controller(0);
    auto* cls = API::get()->find_uobject<API::UClass>(L"Class /Script/Engine.KismetRenderingLibrary");
    auto* krl = (cls != nullptr) ? cls->get_class_default_object() : nullptr;
    auto* fn = (cls != nullptr) ? cls->find_function(L"ReadRenderTarget") : nullptr;
    const char* appdata = std::getenv("APPDATA");
    if (comp == nullptr) { retwidget_say(tag, "no crosshair component"); return; }
    if (pc == nullptr) { retwidget_say(tag, "no player controller"); return; }
    if (krl == nullptr || fn == nullptr) { retwidget_say(tag, "KismetRenderingLibrary.ReadRenderTarget not found"); return; }
    if (appdata == nullptr) { retwidget_say(tag, "no APPDATA"); return; }
    API::UObject* rt = nullptr;
    {
        alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
        comp->call_function(L"GetRenderTarget", p);
        rt = *reinterpret_cast<API::UObject**>(p);
    }
    if (rt == nullptr || !uobject_slot_valid(rt)) { retwidget_say(tag, "the component has no render target"); return; }
    const auto* sx = rt->get_property_data<int32_t>(L"SizeX");
    const auto* sy = rt->get_property_data<int32_t>(L"SizeY");
    const int w = sx != nullptr ? *sx : 0, h = sy != nullptr ? *sy : 0;
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096) { retwidget_say(tag, "render target size unreadable"); return; }
    auto* p_wc = fn->find_property(L"WorldContextObject");
    auto* p_rt = fn->find_property(L"TextureRenderTarget");
    auto* p_out = fn->find_property(L"OutSamples");
    auto* p_norm = fn->find_property(L"bNormalize");
    auto* p_ret = fn->find_property(L"ReturnValue");
    if (p_wc == nullptr || p_rt == nullptr || p_out == nullptr) { retwidget_say(tag, "ReadRenderTarget's parameters not found"); return; }
    struct RawArray { uint8_t* data; int32_t num; int32_t max; };
    alignas(16) uint8_t q[128] = {0};
    *reinterpret_cast<API::UObject**>(q + p_wc->get_offset()) = pc;
    *reinterpret_cast<API::UObject**>(q + p_rt->get_offset()) = rt;
    if (p_norm != nullptr) q[p_norm->get_offset()] = 1;
    krl->call_function(L"ReadRenderTarget", q);
    const RawArray out = *reinterpret_cast<RawArray*>(q + p_out->get_offset());
    const bool ret = p_ret == nullptr || q[p_ret->get_offset()] != 0;
    // The engine allocated OutSamples; it is left allocated (8 small arrays a session, dev build only) rather
    // than freed with an allocator that may not be the engine's.
    if (!ret || out.data == nullptr || out.num != w * h || IsBadReadPtr(out.data, (size_t)out.num * 4)) {
        char why[128];
        snprintf(why, sizeof(why), "ReadRenderTarget returned %d with %d samples for %dx%d", (int)ret, out.num, w, h);
        retwidget_say(tag, why);
        return;
    }
    const std::string path = std::string(appdata) + "\\UnrealVRMod\\HaloCampaignEvolved\\retprobe_" + tag + ".bmp";
    if (!write_bmp(path, out.data, w, h)) { retwidget_say(tag, "could not write the file"); return; }   // FColor is BGRA
    API::get()->log_info("[Halo-CampE-UEVR] RETWIDGET picture saved: retprobe_%s.bmp (%dx%d, render target %s)",
                         tag.c_str(), w, h, narrow(class_name_of(rt)).c_str());
}

// A WIDGET'S OWN VARIABLES, raw: every property its Blueprint class (and the user-widget classes between it
// and UUserWidget) declares, as name:type=bytes. The zoomed sniper draws no hit marker into the crosshair's
// picture while the tree says the marker is visible and opaque, and the pistol does, so whatever suppresses
// it is a variable of the crosshair or of its hit-marker widget: logged per case, the two are diffed.
std::string retwidget_vars(API::UObject* o) {
    std::string out;
    if (o == nullptr) return out;
    int n = 0;
    for (API::UStruct* st = o->get_class(); st != nullptr; st = st->get_super_struct()) {
        const auto* sn = st->get_fname();
        const std::string cname = sn != nullptr ? narrow(sn->to_string()) : std::string();
        if (cname == "UserWidget" || cname == "Widget" || cname == "Object") break;
        for (API::FField* f = st->get_child_properties(); f != nullptr && n < 160; f = f->get_next()) {
            if (IsBadReadPtr(f, sizeof(void*))) break;
            const auto* fn = f->get_fname();
            auto* fc = f->get_class();
            const std::string type = fc != nullptr ? narrow(fc->get_name()) : "?";
            size_t size = 0;
            if (type == "BoolProperty" || type == "ByteProperty" || type == "EnumProperty") size = 1;
            else if (type == "IntProperty" || type == "FloatProperty") size = 4;
            else if (type == "DoubleProperty" || type == "ObjectProperty") size = 8;
            else if (type == "StructProperty") size = 16;
            else continue;
            const uint32_t off = (uint32_t)static_cast<API::FProperty*>(f)->get_offset();
            const uint8_t* at = reinterpret_cast<const uint8_t*>(o) + off;
            if (IsBadReadPtr(at, size)) continue;
            char b[96];
            int k = snprintf(b, sizeof(b), " %s:%c=", fn != nullptr ? narrow(fn->to_string()).c_str() : "?", type[0]);
            if (type == "FloatProperty") snprintf(b + k, sizeof(b) - k, "%.3f", *reinterpret_cast<const float*>(at));
            else if (type == "DoubleProperty") snprintf(b + k, sizeof(b) - k, "%.3f", *reinterpret_cast<const double*>(at));
            else if (type == "IntProperty") snprintf(b + k, sizeof(b) - k, "%d", *reinterpret_cast<const int32_t*>(at));
            else if (type == "ObjectProperty") snprintf(b + k, sizeof(b) - k, "%s", *reinterpret_cast<API::UObject* const*>(at) != nullptr ? "set" : "null");
            else for (size_t i = 0; i < size && k < (int)sizeof(b) - 3; ++i) k += snprintf(b + k, sizeof(b) - k, "%02X", at[i]);
            out += b;
            ++n;
        }
    }
    return out;
}

void retwidget_probe(uint32_t tick, bool up) {
    static std::string s_last;
    static bool s_last_up = false;
    // A SECOND PICTURE 10 ticks after a marker's first: the first is taken on the tick the marker turns visible,
    // which may be before the widget has drawn it.
    static std::string s_late_tag;
    static uint32_t s_late_tick = 0;
    if (!s_late_tag.empty() && (int32_t)(tick - s_late_tick) >= 0) {
        if (API::UObject* lw = reticule_hosted_widget()) {
            API::get()->log_info("[Halo-CampE-UEVR] RETWIDGET vars %s late: reticle%s | hitmarkers%s", s_late_tag.c_str(),
                                 retwidget_vars(lw).c_str(), retwidget_vars(retwidget_ptr(lw, L"Hitmarkers")).c_str());
        }
        retwidget_export(s_late_tag + "_late");
        s_late_tag.clear();
    }
    if ((tick & 7) != 0 && up == s_last_up) return;
    API::UObject* w = reticule_hosted_widget();
    if (w == nullptr) return;
    std::string sig;
    // The component hosting it: whether it can still redraw the target the layer shows. While the frame
    // is up the hit marker turns on and never times out (its animation is not ticking), so one of
    // UWidgetComponent's redraw conditions fails there.
    if (API::UObject* comp = g_ret_widget_comp.get()) {
        alignas(16) uint8_t p[64] = {0};
        comp->call_function(L"IsVisible", p);
        const int vis = p[0];
        std::memset(p, 0, sizeof(p));
        *reinterpret_cast<float*>(p) = 0.5f;
        comp->call_function(L"WasRecentlyRendered", p);
        const int rendered = p[4];
        std::memset(p, 0, sizeof(p));
        comp->call_function(L"IsComponentTickEnabled", p);
        const int ticking = p[0];
        const auto* manual = comp->get_property_data<uint8_t>(L"bManuallyRedraw");
        const auto* offscreen = comp->get_property_data<uint8_t>(L"TickWhenOffscreen");
        const auto* redraw = comp->get_property_data<float>(L"RedrawTime");
        char b[160];
        snprintf(b, sizeof(b), " [comp visible%d rendered%d ticking%d manual%d offscreen%d redraw%.3f]", vis, rendered,
                 ticking, manual != nullptr ? (int)*manual : -1, offscreen != nullptr ? (int)*offscreen : -1,
                 redraw != nullptr ? *redraw : -1.0f);
        sig += b;
    }
    int budget = 120;
    retwidget_describe(w, 0, &budget, &sig);
    if (sig == s_last && up == s_last_up) return;
    // Only the samples that answer the question: a marker showing, or the frame coming up or down. The
    // crosshair's own recoil changes the description every few ticks and would spend the cap on nothing.
    const bool marker = sig.find("HitMarker_Default(Image) v3") != std::string::npos ||
                        sig.find("HitMarker_Critical(Image) v3") != std::string::npos ||
                        sig.find("HitMarker_Kill(Image) v3") != std::string::npos;
    const bool edge = (up != s_last_up);
    s_last = sig;
    s_last_up = up;
    if (!marker && !edge) return;
    static int s_lines = 0;
    if (++s_lines > 1500) return;
    API::get()->log_info("[Halo-CampE-UEVR] RETWIDGET frame=%s %s:%s", up ? "UP" : "down",
                         narrow(class_name_of(w)).c_str(), sig.c_str());
    // The picture for this case: which scope layer the weapon has, frame up or down, a marker or not.
    std::string scope = "none";
    const size_t k = sig.find("WBP_WeaponAim_Scope_");
    if (k != std::string::npos) {
        const size_t e = sig.find("_C", k + 20);
        if (e != std::string::npos) scope = sig.substr(k + 20, e - (k + 20));
    }
    const std::string tag = scope + (up ? "_up" : "_down") + (marker ? "_marker" : "_nomarker");
    {
        static std::vector<std::string> s_vars_done;
        bool seen = false;
        for (const std::string& d : s_vars_done) seen = seen || d == tag;
        if (!seen && s_vars_done.size() < 12) {
            s_vars_done.push_back(tag);
            API::get()->log_info("[Halo-CampE-UEVR] RETWIDGET vars %s: reticle%s | hitmarkers%s", tag.c_str(),
                                 retwidget_vars(w).c_str(), retwidget_vars(retwidget_ptr(w, L"Hitmarkers")).c_str());
            if (marker && up && s_late_tag.empty()) { s_late_tag = tag; s_late_tick = tick + 10; }
        }
    }
    retwidget_export(tag);
}

void tick_trace_step(uint32_t tick, const Vec3& dir, const Vec3& look, float hit_cm) {
    static bool s_done = false;
    const int want = g_cfg.scope_frame_trace;
    if (want <= 0) { s_ttrace.clear(); s_done = false; return; }
    if (s_done) return;
    const int64_t us = std::chrono::duration_cast<std::chrono::microseconds>(
                           std::chrono::steady_clock::now().time_since_epoch()).count();
    s_ttrace.push_back(TickTraceRow{us, tick, dir.x, dir.y, dir.z, look.x, look.y, look.z, hit_cm});
    // About a third as many ticks as rendered frames covers the same stretch; a margin for slow frames.
    if ((int)s_ttrace.size() >= want / 2) {
        s_done = true;
        std::thread(tick_trace_write, std::move(s_ttrace)).detach();
        s_ttrace.clear();
    }
}
#endif

#if HALO_VR_DEV
// THE SHOT PROBE: what the game actually fires along, against the aim line and the frame's centre, per
// shot, zoomed or not. The spawn params hold the finished direction (docs: BLAMSPAWN), the only ground
// truth for it. Read only. Dev builds only.
// ADDR-HYGIENE: dev-only -- compiled out of player builds, and the prologue is compared before hooking.
constexpr uintptr_t kRvaCreateProjectile = 0x5A0FC0;
constexpr uint8_t   kCreatePrologue[] = {
    0x48,0x89,0x4C,0x24,0x08, 0x41,0x54, 0x41,0x55, 0x48,0x81,0xEC,0x98,0x04,0x00,0x00
};
constexpr uintptr_t kParamsOrigin = 0x1C;
constexpr uintptr_t kParamsDir = 0x28;
constexpr float     kCmPerBlamUnit = 304.8f;
constexpr float     kMineWithinDeg = 20.0f;   // others' rounds point elsewhere

typedef uintptr_t (*CreateFn)(uintptr_t);
CreateFn s_orig_create = nullptr;
bool     s_probe_tried = false;
std::atomic<uint32_t> s_shots{0};
std::atomic<float> s_ray_x{1.0f}, s_ray_y{0.0f}, s_ray_z{0.0f};
// What the eye was last rendered along, and how fast the aim is moving: what a shot is seen against.
std::atomic<float> s_drawn_x{1.0f}, s_drawn_y{0.0f}, s_drawn_z{0.0f};
std::atomic<float> s_aim_speed{0.0f};

float wrap180_probe(float d) {
    while (d > 180.0f) d -= 360.0f;
    while (d < -180.0f) d += 360.0f;
    return d;
}

uintptr_t hooked_create_for_probe(uintptr_t params) {
    if (params != 0 && !IsBadReadPtr((const void*)(params + kParamsDir), 12)) {
        float v[3], o[3];
        memcpy(v, (const void*)(params + kParamsDir), sizeof(v));
        memcpy(o, (const void*)(params + kParamsOrigin), sizeof(o));
        const float sx = v[0], sy = -v[1], sz = v[2];      // Blam negates Y against UE
        {
            const float start_cm[3] = {o[0] * kCmPerBlamUnit, -o[1] * kCmPerBlamUnit, o[2] * kCmPerBlamUnit};
            const float dir[3] = {sx, sy, sz};
            veh_shot_probe(start_cm, dir);
        }
        const float ax = s_ray_x.load(std::memory_order_relaxed), ay = s_ray_y.load(std::memory_order_relaxed),
                    az = s_ray_z.load(std::memory_order_relaxed);
        const float cosine = sx * ax + sy * ay + sz * az;
        if (cosine > std::cos(kMineWithinDeg * kDeg2Rad)) {
            const bool up = s_engaged.load(std::memory_order_relaxed);
            const float lx = up ? s_world_x.load(std::memory_order_relaxed) : ax;
            const float ly = up ? s_world_y.load(std::memory_order_relaxed) : ay;
            const float lz = up ? s_world_z.load(std::memory_order_relaxed) : az;
            const float shot_yaw = std::atan2(sy, sx) / kDeg2Rad, shot_pitch = std::asin(sz) / kDeg2Rad;
            API::get()->log_info(
                "[Halo-CampE-UEVR] Aim Frame shot #%u zoomed=%d: above the aim line %.2f deg, right of it %.2f; "
                "above the frame centre %.2f deg, right of it %.2f",
                s_shots.fetch_add(1, std::memory_order_relaxed) + 1, up ? 1 : 0,
                shot_pitch - std::asin(az) / kDeg2Rad, wrap180_probe(shot_yaw - std::atan2(ay, ax) / kDeg2Rad),
                shot_pitch - std::asin(lz) / kDeg2Rad, wrap180_probe(shot_yaw - std::atan2(ly, lx) / kDeg2Rad));
            // AGAINST THE PICTURE ON SCREEN. The game fires its aim as of its last tick; the picture is rebuilt
            // against the hand every rendered frame, so a moving hand puts one ahead of the other.
            if (up) {
                const float dx_ = s_drawn_x.load(std::memory_order_relaxed), dy_ = s_drawn_y.load(std::memory_order_relaxed),
                            dz_ = s_drawn_z.load(std::memory_order_relaxed);
                API::get()->log_info(
                    "[Halo-CampE-UEVR] Aim Frame shot drawn: above the rendered view %.2f deg, right of it %.2f; aim "
                    "moving %.1f deg/s", shot_pitch - std::asin(dz_) / kDeg2Rad,
                    wrap180_probe(shot_yaw - std::atan2(dy_, dx_) / kDeg2Rad),
                    s_aim_speed.load(std::memory_order_relaxed));
            }
            // WHERE IT STARTS, against the eye, and where that line ends up at the traced range as seen from
            // the eye. A perfect direction from another point still lands off, and the zoom magnifies it.
            Vec3 eye{};
            if (xrlayer_head_pos(&eye)) {
                const float bx = o[0] * kCmPerBlamUnit - eye.x, by = -o[1] * kCmPerBlamUnit - eye.y,
                            bz = o[2] * kCmPerBlamUnit - eye.z;
                const float range = std::sqrt((s_focus.x - eye.x) * (s_focus.x - eye.x) +
                                              (s_focus.y - eye.y) * (s_focus.y - eye.y) +
                                              (s_focus.z - eye.z) * (s_focus.z - eye.z));
                // In the look's own axes. Level right, up from it. Hit point along the shot's line at that range.
                float rx = ly, ry = -lx;   // UE: world up x look, with z left out
                const float rl = std::sqrt(rx * rx + ry * ry);
                if (rl > 1e-3f && range > 1.0f) {
                    rx = -rx / rl; ry = -ry / rl;
                    const float ux = lz * -ry, uy = lz * rx, uz = lx * ry - ly * rx;
                    const float px = bx + sx * range, py = by + sy * range, pz = bz + sz * range;
                    const float along = px * lx + py * ly + pz * lz;
                    API::get()->log_info(
                        "[Halo-CampE-UEVR] Aim Frame shot start: up %.1f right %.1f forward %.1f cm from the eye; at "
                        "%.0f cm that line is %.2f deg above the frame centre, %.2f right",
                        bx * ux + by * uy + bz * uz, bx * rx + by * ry, bx * lx + by * ly + bz * lz, range,
                        std::atan2(px * ux + py * uy + pz * uz, along) / kDeg2Rad,
                        std::atan2(px * rx + py * ry, along) / kDeg2Rad);
                }
            }
        }
    }
    return s_orig_create ? s_orig_create(params) : 0;
}

void shot_probe_install() {
    if (s_probe_tried) return;
    HMODULE sim = GetModuleHandleA("HaloSimulation_tag_release.dll");
    if (sim == nullptr) return;   // arrives late
    s_probe_tried = true;
    void* target = (void*)((uintptr_t)sim + kRvaCreateProjectile);
    if (IsBadReadPtr(target, sizeof(kCreatePrologue)) ||
        memcmp(target, kCreatePrologue, sizeof(kCreatePrologue)) != 0) {
        API::get()->log_info("[Halo-CampE-UEVR] Aim Frame shot probe: the spawn function is not where it was; no probe");
        return;
    }
    const int id = API::get()->param()->functions->register_inline_hook(
        target, (void*)&hooked_create_for_probe, (void**)&s_orig_create);
    API::get()->log_info("[Halo-CampE-UEVR] Aim Frame shot probe: %s (id %d)",
                         (id >= 0 && s_orig_create != nullptr) ? "installed" : "hook FAILED", id);
}
#endif

float dot3(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

Vec3 cross3(const Vec3& a, const Vec3& b) {
    return Vec3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

bool norm3(Vec3* v) {
    const float l = std::sqrt(dot3(*v, *v));
    if (!(l > 1e-4f)) return false;
    v->x /= l; v->y /= l; v->z /= l;
    return true;
}

// The game camera's FOV. UEVR overrides only the projection, so this still holds the flat game's value,
// zoom included. One reflected call per tick while the feature is on, no walk of anything.
float game_fov() {
    auto* pc = API::get()->get_player_controller(0);
    if (pc == nullptr) return 0.0f;
    auto* pcm = pc->get_property_data<API::UObject*>(L"PlayerCameraManager");
    if (pcm == nullptr || *pcm == nullptr) return 0.0f;
    alignas(16) uint8_t q[RIG_PARAM_BUF] = {0};
    (*pcm)->call_function(L"GetFOVAngle", q);
    const float fov = *reinterpret_cast<float*>(q);
    return (fov > 1.0f && fov < 170.0f) ? fov : 0.0f;
}

// THE ZOOM STAGE, for the hands' line filter (HandSmooth.cpp): 0 not zoomed, 1 the game's first zoom, 2 a
// further one. Zoomed = the frame is up (its own rule). The level needs no per-weapon table of
// magnifications (a first stage is 2x on one weapon and 4x on another): the tap zoom's step, or a
// magnification 1.6x the press's first settled one. One reflected call per tick, only while the frame is up.
// The tap zoom's own word that it pressed the game's next zoom level during the current latch
// (aimframe_zoom_trigger, input hook). Read by zoom_stage_step on the game thread.
std::atomic<bool> s_zoom_stepped{false};

void zoom_stage_step() {
    // FROM THE FRAME'S OWN STATE. This used to keep a second copy of "zoomed" (its own widest-FOV baseline
    // and entry rule), and in a headset test it reported stage 0 through a whole 9x zoom with the frame up,
    // so the second-zoom strength never applied (2026-11-28). The frame's rule demonstrably works (it has
    // hysteresis and its baseline is reset only by a real loss of aim), so the stage now follows it:
    // frame down = 0, frame up = 1, and 2 when the tap zoom stepped to the next level or the game's
    // magnification is 1.6x the press's first settled one.
    static float    s_last = 0.0f, s_stage1_mag = 0.0f;
    static uint32_t s_still = 0;
    int stage = 0;
    float mag = 0.0f;
    if (g_cfg.hand_smooth && g_cfg.hand_smooth_two_hand_line && s_engaged.load(std::memory_order_relaxed)) {
        stage = 1;
        const float fov = game_fov();
        if (fov > 0.0f && s_base_fov > fov) {
            s_still = (std::fabs(fov - s_last) < 0.15f) ? s_still + 1 : 0;
            s_last = fov;
            const float t_fov = std::tan(fov * 0.5f * kDeg2Rad);
            mag = t_fov > 1e-4f ? std::tan(s_base_fov * 0.5f * kDeg2Rad) / t_fov : 1.0f;
            if (s_stage1_mag <= 0.0f && s_still >= 4) s_stage1_mag = mag;   // the press's first settled zoom
            if (s_stage1_mag > 0.0f && mag >= 1.6f * s_stage1_mag) stage = 2;
        }
        if (s_zoom_stepped.load(std::memory_order_relaxed)) stage = 2;
    } else {
        s_stage1_mag = 0.0f;
        s_still = 0;
    }
    hand_smooth_set_zoom_stage(stage);
#if HALO_VR_DEV
    static int s_said = -1;
    if (stage != s_said) {
        s_said = stage;
        API::get()->log_info("[Halo-CampE-UEVR] ZOOMSTAGE %d (frame %s, magnification %.2f, first settled %.2f, tap "
                             "stepped %d)", stage, s_engaged.load(std::memory_order_relaxed) ? "up" : "down", mag,
                             s_stage1_mag, (int)s_zoom_stepped.load(std::memory_order_relaxed));
    }
#endif
}

// FRAME-EXACT ON OUR UEVR BUILD (FrameView.hpp). The zoom, the switch to one rendered view and the tag
// that tells the submit "this frame belongs to the Aim Frame" are latched by the backend together, for the
// frame the engine draws next, and travel with that frame to present. So the first frame shown on the
// frame is already zoomed and already rendered once, and the first frame shown without it is already
// stereo again: there is no frame where the two disagree. Elsewhere the projection is written into
// UEVR's memory as before (AimFrameProj.hpp), and the switch to one view does not happen.
bool use_frameview() { return frameview_available(); }

// ONE VIEW WHILE ZOOMED. Both eyes see the same picture on the frame, so the second eye's render is thrown
// away; Mono renders one centre-eye view instead, which costs about half. Its render target is the left
// half of the same double-wide target, so the switch allocates nothing in UEVR.
//
// THE ENGINE DOES REALLOCATE, though, in two places, and both costs land on the first two-view frame:
//   * Its scene textures are sized to the views it is asked for, and with r.SceneRenderTargetResizeMethod 0
//     (the default) they are rebuilt when that size changes. Measured on the Meta XR Simulator, 2026-12-01:
//     the worst frame after switching back to stereo was 82-98 ms against a 45-50 ms normal worst; with 2
//     (grow, keep the largest) it was 50-67 ms. Set once, before the first switch. WRITE ONLY: on this build
//     every console-variable READ through the plugin API returns garbage (r.PostProcessing.PropagateAlpha,
//     set to 1 by the profile, reads 0), while the write takes effect (the measurement above).
//   * The rest was the transient GPU heaps: one view needs less of them, an unused heap is freed after 16
//     frames, and two views create a new one on the render thread (~25 ms, found by stack sampling).
//     TransientHeapHold.hpp keeps them while one view renders.
// Zooming in was clean either way.
// Set the first time UEVR honours a one-view request, not before: on a build that refuses it the engine's
// own resize behaviour is left alone.
void frame_mono_prepare() {
    static bool done = false;
    if (done) return;
    done = true;
    auto* cm = API::get()->get_console_manager();
    auto* var = cm != nullptr ? cm->find_variable(L"r.SceneRenderTargetResizeMethod") : nullptr;
    if (var == nullptr) {
        API::get()->log_info("[Halo-CampE-UEVR] Aim Frame: r.SceneRenderTargetResizeMethod not found; switching "
                             "back to two views may hitch while the engine reallocates");
        return;
    }
    var->set(2);
    API::get()->log_info("[Halo-CampE-UEVR] Aim Frame: r.SceneRenderTargetResizeMethod set to 2 (grow), so "
                         "switching between one and two views reallocates nothing");
}

void disengage(const char* why) {
    if (!s_engaged.exchange(false, std::memory_order_acq_rel)) return;
    if (use_frameview()) frameview_request(-1, 0.0f, 0);
    else aimframeproj_set(0.0f);
    s_applied_tan = 0.0f;
    s_off_valid.store(false, std::memory_order_release);
    xrlayer_clear_frame_render_dir();
    xrlayer_set_pane_is_eye_image(false);
    xrlayer_retire_quad(XRLAYER_SLOT_PANE);
    API::get()->log_info("[Halo-CampE-UEVR] Aim Frame: DOWN (%s)", why);
}

} // namespace

bool aimframe_engaged() {
    return s_engaged.load(std::memory_order_acquire);
}

namespace {
// The frame is drawn ONLY on the OpenXR compositor layer. On OpenVR (UEVR's runtime choice) there is no layer,
// but the zoom and the one-view projection still applied, so each eye cropped the zoomed picture differently
// and the frame never showed: "a different view for each eye". Read on the game thread each tick
// (aimframe_tick); false until then, so nothing owns the zoom before the runtime is known.
std::atomic<bool> s_runtime_openxr{false};
}

bool aimframe_owns_zoom() {
    return g_cfg.scope_frame && g_cfg.xr_layer && s_runtime_openxr.load(std::memory_order_relaxed) &&
           (use_frameview() || !aimframeproj_failed());
}

namespace {
// Does the weapon in hand have a second zoom level? The sniper rifle (FP_SniperRifle) and the beam rifle
// (FP_BeamRifle) do. Read on the game thread while the frame is up, about 8 times a second (one reflected
// call), and read by the input hook. The game's own count is on BlamUnitComponent, which has no cheap path,
// so a weapon missing here zooms out on its second tap rather than risking the right-stick click (melee on
// a weapon with no second level).
std::atomic<bool> s_weapon_steps{false};
std::atomic<bool> s_steps_fresh{false};   // s_weapon_steps was read while the frame has been up this time

void zoom_weapon_step(uint32_t tick) {
    // About 8 times a second whatever the frame is doing, AND on the frame's up edge. Refreshed only while
    // the frame was up, a sniper-to-magnum swap left it true until the frame had been up a few ticks, and a
    // quick tap-and-press then sent the right-stick click, which is melee on a one-zoom weapon. The step is
    // sent only with the frame up, so the up-edge read is the one it relies on.
    static bool s_was_up = false;
    const bool up = s_engaged.load(std::memory_order_relaxed);
    const bool up_edge = up && !s_was_up;
    s_was_up = up;
    if (!up) s_steps_fresh.store(false, std::memory_order_relaxed);
    if (!g_cfg.zoom_tap_hold) return;
    if (!up_edge && (tick & 3) != 0) return;
    const std::string key = weapon_key();
    s_weapon_steps.store(key.find("Sniper") != std::string::npos || key.find("BeamRifle") != std::string::npos,
                         std::memory_order_relaxed);
    if (up) s_steps_fresh.store(true, std::memory_order_release);
}

// The input hook's half: the trigger as pressed, and what the game is given.
constexpr uint64_t kStepPressMs = 80;    // how long the next-level press is held
constexpr uint64_t kZoomGraceMs = 600;   // how long the game may take to zoom before a latch is dropped
constexpr uint64_t kStepWaitMs  = 500;   // a step asked for before the game reads zoomed waits this long
bool     s_lt_phys = false;    // the physical trigger, with hysteresis
bool     s_latched = false;    // zoom held by a tap
bool     s_was_latched = false;// the latch as this press began
bool     s_stepped = false;    // the next level was pressed during this latch
bool     s_press_eaten = false;// this press zoomed out: the trigger stays released until it is let go
uint64_t s_press_ms = 0, s_latch_ms = 0, s_step_until = 0, s_step_wanted = 0;

void zoom_log(const char* what) {
#if HALO_VR_DEV
    API::get()->log_info("[Halo-CampE-UEVR] ZOOMTAP %s (weapon steps %d, frame %s)", what,
                         (int)s_weapon_steps.load(std::memory_order_relaxed),
                         s_engaged.load(std::memory_order_relaxed) ? "up" : "down");
#else
    (void)what;
#endif
}
} // namespace

uint8_t aimframe_zoom_trigger(uint8_t lt_raw, bool routed, bool* step) {
    *step = false;
    const uint8_t on_t = (uint8_t)(g_cfg.scope_thresh * 255.0f), off_t = (uint8_t)(on_t / 2);
    const bool was = s_lt_phys;
    if (!was && lt_raw >= on_t) s_lt_phys = true;
    else if (was && lt_raw <= off_t) s_lt_phys = false;
    if (!routed || !g_cfg.zoom_tap_hold) {
        // Following the trigger anyway, so a trigger already held when the zoom gets it is no fresh press.
        if (s_latched) zoom_log("dropped: the trigger is not the zoom's");
        s_latched = s_stepped = s_press_eaten = false;
        s_step_until = s_step_wanted = 0;
        s_zoom_stepped.store(false, std::memory_order_relaxed);
        return lt_raw;
    }
    const uint64_t now = GetTickCount64();
    const bool zoomed = s_engaged.load(std::memory_order_relaxed);
    if (s_lt_phys && !was) {
        s_press_ms = now;
        s_was_latched = s_latched;
        // ALREADY ZOOMED BY A TAP: the press itself steps or zooms out, at once. Waiting for the release to
        // tell a tap from a hold put the trigger's whole travel and the tap window between the press and the
        // zoom (user 2026-11-21: "a delay for going into second zoom level and exiting"). A press while
        // latched is always the next step, however long it is held.
        if (s_latched) {
            if (!s_stepped && s_weapon_steps.load(std::memory_order_relaxed)) {
                s_stepped = true;
                s_step_wanted = now;
                zoom_log("press: next zoom level");
            } else {
                s_latched = s_stepped = false;
                s_step_wanted = 0;
                s_press_eaten = true;   // the rest of this press does not zoom back in
                zoom_log("press: zoom out");
            }
        }
    } else if (!s_lt_phys && was) {
        const bool tap = (double)(now - s_press_ms) < (double)g_cfg.zoom_tap_ms;
        if (s_was_latched) {
            // Acted on at the press.
        } else if (tap) {
            s_latched = true;
            s_stepped = false;
            s_latch_ms = now;
            zoom_log("tap: zoom held");
        } else {
            zoom_log("hold released: zoom out");
        }
        s_press_eaten = false;
    }
    // The game zoomed out on its own (hurt, a weapon swap): let go, so the next tap zooms in again.
    if (s_latched && !s_lt_phys && !zoomed && now - s_latch_ms > kZoomGraceMs && s_step_until <= now) {
        s_latched = s_stepped = false;
        s_step_wanted = 0;
        zoom_log("dropped: the game is not zoomed");
    }
    // The next-level press goes out only while the game reads zoomed: unzoomed it is a melee.
    if (s_step_wanted != 0) {
        if (zoomed && s_steps_fresh.load(std::memory_order_acquire)) {
            s_step_wanted = 0;
            if (s_weapon_steps.load(std::memory_order_relaxed)) {
                s_step_until = now + kStepPressMs;
            } else {
                // The press was taken as a step on a stale read; the weapon has one level, so it is a zoom-out.
                s_stepped = s_latched = false;
                s_press_eaten = s_lt_phys;
                zoom_log("tap: zoom out (one zoom level on this weapon)");
            }
        }
        else if (now - s_step_wanted > kStepWaitMs) {
            s_step_wanted = 0;
            s_stepped = false;   // never sent: still at the first level, and the next tap may step again
            zoom_log("next level not sent: not zoomed");
        }
    }
    *step = (s_step_until > now);
    s_zoom_stepped.store(s_latched && s_stepped, std::memory_order_relaxed);
    return ((s_lt_phys && !s_press_eaten) || s_latched) ? (uint8_t)255 : (uint8_t)0;
}

void aimframe_notice_ray(const Vec3& origin, const Vec3& target, uint32_t tick) {
    if (!g_cfg.scope_frame) return;
    Vec3 dir{target.x - origin.x, target.y - origin.y, target.z - origin.z};
    if (!norm3(&dir)) return;
    s_origin = origin;
    s_dir = dir;
    s_ray_tick = tick;
#if HALO_VR_DEV
    {
        static Vec3 s_prev_dir{};
        static auto s_prev_at = std::chrono::steady_clock::now();
        const auto at = std::chrono::steady_clock::now();
        const float dt = std::chrono::duration<float>(at - s_prev_at).count();
        const float c = dot3(dir, s_prev_dir);
        if (dt > 0.001f && dt < 0.5f) {
            s_aim_speed.store(std::acos(c < 1.0f ? c : 1.0f) / kDeg2Rad / dt, std::memory_order_relaxed);
        }
        s_prev_dir = dir;
        s_prev_at = at;
    }
    s_ray_x.store(dir.x, std::memory_order_relaxed);
    s_ray_y.store(dir.y, std::memory_order_relaxed);
    s_ray_z.store(dir.z, std::memory_order_relaxed);
#endif
    s_ray_seen = true;
}

void aimframe_notice_focus(const Vec3& world_hit, uint32_t tick) {
    s_focus = world_hit;
    s_focus_tick = tick;
    s_focus_seen = true;
}

void aimframe_notice_sightline(const Vec3& dir, uint32_t tick) {
    Vec3 d = dir;
    if (!norm3(&d)) return;
    s_sl_dir = d;
    s_sl_have_eye = xrlayer_head_pos(&s_sl_eye);   // the eye, never the game camera
    s_sl_tick = tick;
    s_sl_seen = true;
}

#if HALO_VR_DEV
void aimframe_shot_probe() { shot_probe_install(); }
#endif

void aimframe_tick(uint32_t tick) {
    {
        const bool openxr = API::VR::is_openxr();
        s_runtime_openxr.store(openxr, std::memory_order_relaxed);
        static bool s_said = false;
        if (!openxr && g_cfg.scope_frame && !s_said) {
            s_said = true;
            API::get()->log_info("[Halo-CampE-UEVR] Aim Frame: off on this runtime. It draws on the OpenXR layer, and "
                                 "UEVR is running OpenVR, so zooming uses the scope pane instead. Choose OpenXR in "
                                 "UEVR to get the Aim Frame.");
        }
    }
    // Above every early return: the hold must also be RELEASED when the frame comes down for any reason.
    transient_heap_hold_tick(s_engaged.load(std::memory_order_relaxed) && use_frameview() && g_cfg.scope_frame_mono);
    zoom_stage_step();   // above the frame's own early returns: the filter wants the stage with the frame off
    // Above the early returns too: plain frames carry the parked quads, so it is set with the frame down.
    xrlayer_set_frame_keep_places(aimframe_owns_zoom() ? g_cfg.scope_frame_keep_places : 0, kFrameHeightOverWidth);
    zoom_weapon_step(tick);
#if HALO_VR_DEV
    if (g_cfg.scope_frame && g_cfg.retwidget_probe) retwidget_probe(tick, s_engaged.load(std::memory_order_relaxed));
#endif
    if (!aimframe_owns_zoom()) {
        disengage("the frame is off or cannot run");
        return;
    }
    if (!use_frameview()) aimframeproj_tick();

#if HALO_VR_DEV
    const float forced_fov = g_cfg.scope_frame_force;
    if (forced_fov > 0.0f) {
        Vec3 eye{}, view_f{}, view_u{};
        if (!s_engaged.load(std::memory_order_relaxed) && xrlayer_mono_view_pos(&eye) &&
            xrlayer_view_basis(&view_f, &view_u)) {
            s_origin = eye;
            s_dir = view_f;
        }
        s_ray_tick = tick;
        s_ray_seen = true;
    }
#else
    const float forced_fov = 0.0f;
#endif

    const bool ray_fresh = s_ray_seen && (uint32_t)(tick - s_ray_tick) <= kRayFreshTicks;
    if (!ray_fresh) {
        // A menu, a seat, a cutscene: the frame comes down, and the FOV is learned again afterwards,
        // since a player can change it in the game's own menu.
        disengage("no aim");
        s_base_fov = 0.0f;
        return;
    }
#if HALO_VR_DEV
    shot_probe_install();
#endif
    if (use_frameview()) {
        if (g_cfg.scope_frame_mono) transient_heap_hold_prepare();   // once per session, on a background thread
    } else {
        aimframeproj_request();   // ahead of the first zoom: it costs a worker thread about two seconds, once
    }

    const float fov = forced_fov > 0.0f ? forced_fov : game_fov();
    if (!(fov > 0.0f)) {
        disengage("the game's FOV cannot be read");
        return;
    }
    if (fov > s_base_fov) s_base_fov = fov;
    const bool up_now = s_engaged.load(std::memory_order_relaxed);
    s_zoomed_ticks = (fov < s_base_fov * kZoomedBelow) ? s_zoomed_ticks + 1 : 0;
    const bool zoomed = up_now ? (fov < s_base_fov * kUnzoomedAbove) : (s_zoomed_ticks >= kZoomedTicks);
    if ((!zoomed && forced_fov <= 0.0f) || (!use_frameview() && !aimframeproj_ready())) {
        disengage("the game is not zoomed");
        return;
    }

    Vec3 rig_pos{}, rig_f{}, rig_r{}, rig_u{};
    const bool have_rig = xrlayer_rig_frame(&rig_pos, &rig_f, &rig_r, &rig_u);
    if (!have_rig && forced_fov <= 0.0f) {
        disengage("no rig frame");
        return;
    }

    // LOOK AT THE HIT, NOT ALONG THE RAY. The eye, the sightline's origin and the game camera the shot
    // leaves are three different points, so a view parallel to the aim is displaced from the line the
    // shot follows and misses by that offset at every range, which the zoom then magnifies. Aimed from
    // the rendered eye at the traced hit, the point the shot lands on is the picture's centre.
    Vec3 look = s_dir;
    Vec3 eye = s_origin;
    const bool focus_fresh = s_focus_seen && (uint32_t)(tick - s_focus_tick) <= kRayFreshTicks;
    // The EYE (xrlayer_head_pos), not the game camera (xrlayer_mono_view_pos): with the head 75 cm above
    // the camera, a hit 10 m out seen from the camera sat 4 deg above the hand's line, so the frame
    // turned up and the reticule rode low in it, worst over near cover, where the hit is close.
    if (forced_fov <= 0.0f && focus_fresh && xrlayer_head_pos(&eye)) {
        Vec3 to_hit{s_focus.x - eye.x, s_focus.y - eye.y, s_focus.z - eye.z};
        if (norm3(&to_hit)) look = to_hit;
    }
#if HALO_VR_DEV
    {
        const float hx = s_focus.x - eye.x, hy = s_focus.y - eye.y, hz = s_focus.z - eye.z;
        tick_trace_step(tick, s_dir, look, focus_fresh ? std::sqrt(hx * hx + hy * hy + hz * hz) : 0.0f);
    }
#endif
#if HALO_VR_DEV
    if (g_cfg.diag_log && (tick % 32) == 0) {
        const float dx = s_focus.x - eye.x, dy = s_focus.y - eye.y, dz = s_focus.z - eye.z;
        const float c = dot3(look, s_dir);
        API::get()->log_info("[Halo-CampE-UEVR] Aim Frame aim: look is %.2f deg off the aim ray, hit %.0f cm from "
                             "the eye, focus %s", std::acos(c < 1.0f ? c : 1.0f) / kDeg2Rad,
                             std::sqrt(dx * dx + dy * dy + dz * dz), focus_fresh ? "fresh" : "STALE");
        // The look rebuilt from the hand at render rate (THE FRAME FOLLOWS THE HAND) against this tick's look:
        // near 0 with a still hand; a large value is a convention error, not hand motion.
        const Vec3 drawn{s_drawn_x.load(std::memory_order_relaxed), s_drawn_y.load(std::memory_order_relaxed),
                         s_drawn_z.load(std::memory_order_relaxed)};
        const float cd = dot3(look, drawn);
        API::get()->log_info("[Halo-CampE-UEVR] Aim Frame follow: hand path %s, last drawn look %.3f deg from the "
                             "tick's look, turn to the hit %.2f yaw %.2f pitch",
                             s_off_valid.load(std::memory_order_relaxed) ? "on" : "OFF",
                             std::acos(cd < 1.0f ? (cd > -1.0f ? cd : -1.0f) : 1.0f) / kDeg2Rad,
                             s_off_yaw.load(std::memory_order_relaxed), s_off_pitch.load(std::memory_order_relaxed));
        // Where the game's camera is against the eye, in the frame's own axes. A shot leaving it that has
        // not converged lands this far off: a fixed distance, so a shrinking angle with range.
        auto* dev_pc = API::get()->get_player_controller(0);
        auto* dev_pcm = dev_pc != nullptr ? dev_pc->get_property_data<API::UObject*>(L"PlayerCameraManager") : nullptr;
        Vec3 cam{};
        if (dev_pcm != nullptr && *dev_pcm != nullptr && call_ret_vec3(*dev_pcm, L"GetCameraLocation", &cam)) {
            const Vec3 off{cam.x - eye.x, cam.y - eye.y, cam.z - eye.z};
            Vec3 r_ = cross3(Vec3{0.0f, 0.0f, 1.0f}, look);
            (void)norm3(&r_);
            const Vec3 u_ = cross3(look, r_);
            API::get()->log_info("[Halo-CampE-UEVR] Aim Frame aim: game camera from the eye: up %.1f right %.1f "
                                 "forward %.1f cm; aimconverge=%d", dot3(off, u_), dot3(off, r_), dot3(off, look),
                                 g_cfg.aim_converge ? 1 : 0);
        }
    }
#endif

    const float strength = g_cfg.scope_frame_strength > 0.01f ? g_cfg.scope_frame_strength : 1.0f;
    const float tan_h = std::tan(fov * 0.5f * kDeg2Rad) / strength;
    if (use_frameview()) {
        // Every tick while up, so the latch always carries this tick's zoom; a few atomic stores.
        const int mono = g_cfg.scope_frame_mono ? 1 : -1;
        const bool mono_ok = frameview_request(mono, tan_h, kFrameViewTagAimFrame);
        if (mono == 1 && mono_ok) frame_mono_prepare();
        static int s_said = -1;
        const int said = (mono == 1) ? (mono_ok ? 1 : 0) : 2;
        if (said != s_said) {
            s_said = said;
            API::get()->log_info("[Halo-CampE-UEVR] Aim Frame: frame-exact zoom via UEVR; one view while zoomed: %s",
                                 said == 1 ? "ON" : said == 0 ? "REFUSED by UEVR in this configuration (see its log)"
                                                              : "off (scopeframemono=0)");
        }
        s_applied_tan = tan_h;
    } else if (std::fabs(tan_h - s_applied_tan) > 1e-4f) {
        if (!aimframeproj_set(tan_h)) {
            disengage("the projection could not be written");
            return;
        }
        s_applied_tan = tan_h;
    }

    s_aim_f.store(dot3(look, rig_f), std::memory_order_relaxed);
    s_aim_r.store(dot3(look, rig_r), std::memory_order_relaxed);
    s_aim_u.store(dot3(look, rig_u), std::memory_order_relaxed);
    {
        // THE TURN IS GEOMETRY, MEASURED WITHIN ONE SAMPLE. The look comes from last tick's trace, along a
        // ray smoothed for the reticle dot; the hand's aim is read now. Differencing those two put the
        // trace's lag and smoothing into the turn, up to about 2 degrees while the hand moved and a
        // different amount every tick, so the frame stepped at the tick rate and the zoom magnified
        // each step. The turn is now the look against the very ray its hit was traced along, which
        // holds only what the hand cannot give: the eye is not the ray's origin, and the hit's range.
        float want_yaw = 0.0f, want_pitch = 0.0f;
        const bool hand = desired_aim_now(&want_yaw, &want_pitch) && std::isfinite(want_yaw) &&
                          std::isfinite(want_pitch);
        if (hand) {
            const float look_yaw = std::atan2(look.y, look.x) / kDeg2Rad;
            const float look_pitch = std::atan2(look.z, std::sqrt(look.x * look.x + look.y * look.y)) / kDeg2Rad;
            const bool same_trace = forced_fov <= 0.0f && focus_fresh && s_sl_seen && s_sl_tick == s_focus_tick;
            float from_yaw = want_yaw, from_pitch = want_pitch;   // no matching ray: the old way
            float to_yaw = look_yaw, to_pitch = look_pitch;
            if (same_trace) {
                from_yaw = std::atan2(s_sl_dir.y, s_sl_dir.x) / kDeg2Rad;
                from_pitch = std::atan2(s_sl_dir.z, std::sqrt(s_sl_dir.x * s_sl_dir.x + s_sl_dir.y * s_sl_dir.y)) /
                             kDeg2Rad;
                // AND THE EYE FROM THAT SAME MOMENT. The hit is last tick's; the eye read now has moved
                // on by a tick of walking, so the eye-to-hit line from it swings against the direction
                // of travel by (distance walked / range). Strafing right, the frame then sat LEFT of the
                // line the shot follows, and the player had to aim to the left of a target to hit it,
                // the opposite of leading. The turn is geometry of one instant, so all three of its
                // points come from one instant.
                if (s_sl_have_eye) {
                    Vec3 v{s_focus.x - s_sl_eye.x, s_focus.y - s_sl_eye.y, s_focus.z - s_sl_eye.z};
                    if (norm3(&v)) {
                        to_yaw = std::atan2(v.y, v.x) / kDeg2Rad;
                        to_pitch = std::atan2(v.z, std::sqrt(v.x * v.x + v.y * v.y)) / kDeg2Rad;
                    }
                }
            }
            s_off_yaw.store(wrap180f(to_yaw - from_yaw), std::memory_order_relaxed);
            s_off_pitch.store(to_pitch - from_pitch, std::memory_order_relaxed);
        }
        s_off_valid.store(hand, std::memory_order_release);
    }

    // Level with the world: a learned or head up would turn the frame with the head.
    Vec3 right = cross3(Vec3{0.0f, 0.0f, 1.0f}, look);
    if (!norm3(&right)) right = Vec3{0.0f, 1.0f, 0.0f};   // aiming straight up or down
    Vec3 up = cross3(look, right);
    (void)norm3(&up);

    const float dist = kFrameDistM * uevr_cm_per_metre_cached();
    s_frame_dist_atomic.store(dist, std::memory_order_relaxed);
    const Vec3 centre{eye.x + look.x * dist, eye.y + look.y * dist, eye.z + look.z * dist};
    const float width = 2.0f * dist * std::tan(g_cfg.scope_frame_size * 0.5f * kDeg2Rad);

    xrlayer_set_pane_is_eye_image(true);
    xrlayer_set_frame_hud_width(g_cfg.scope_frame_hud_width);
    // TWO-CLOCKS: rig + the hand's aim read at render (xrlayer_set_frame_render_dir) -- the frame rides the hand's aim
    xrlayer_notice_quad(XRLAYER_SLOT_PANE, centre, width, 0.0f, 0, width * kFrameHeightOverWidth);
    xrlayer_set_quad_rig_relative(XRLAYER_SLOT_PANE, have_rig, rig_pos, rig_f, rig_r, rig_u);
    if (have_rig) {
        xrlayer_set_quad_orientation_tracked(XRLAYER_SLOT_PANE, look, up, rig_f, rig_r, rig_u);
    } else {
        xrlayer_set_quad_orientation(XRLAYER_SLOT_PANE, look, up);
    }
    s_view_from_rig.store(have_rig, std::memory_order_relaxed);
    s_world_x.store(look.x, std::memory_order_relaxed);
    s_world_y.store(look.y, std::memory_order_relaxed);
    s_world_z.store(look.z, std::memory_order_relaxed);

    if (!s_engaged.exchange(true, std::memory_order_acq_rel)) {
        API::get()->log_info("[Halo-CampE-UEVR] Aim Frame: UP. The game's FOV %.1f of %.1f, strength %.2f, "
                             "frame %.0f deg", fov, s_base_fov, strength, g_cfg.scope_frame_size);
    }
}

int aimframe_layer_mode() {
    return s_engaged.load(std::memory_order_acquire) ? kLayerDropAppLayers : 0;
}

bool aimframe_view_rotation(float* pitch_deg, float* yaw_deg) {
    if (!s_engaged.load(std::memory_order_acquire)) return false;
    Vec3 d{s_world_x.load(std::memory_order_relaxed), s_world_y.load(std::memory_order_relaxed),
           s_world_z.load(std::memory_order_relaxed)};
    Vec3 pos{}, f{}, r{}, u{};
    float want_yaw = 0.0f, want_pitch = 0.0f;
    if (s_off_valid.load(std::memory_order_acquire) && desired_aim_now(&want_yaw, &want_pitch) &&
        std::isfinite(want_yaw) && std::isfinite(want_pitch)) {
        // The hand's aim at this instant plus the tick's turn to the hit (THE FRAME FOLLOWS THE HAND).
        float yaw = (want_yaw + s_off_yaw.load(std::memory_order_relaxed)) * kDeg2Rad;
        float pitch = want_pitch + s_off_pitch.load(std::memory_order_relaxed);
        pitch = (pitch > 89.0f ? 89.0f : pitch < -89.0f ? -89.0f : pitch) * kDeg2Rad;
        d = Vec3{std::cos(pitch) * std::cos(yaw), std::cos(pitch) * std::sin(yaw), std::sin(pitch)};
        xrlayer_set_frame_render_dir(d, s_frame_dist_atomic.load(std::memory_order_relaxed));
    } else if (s_view_from_rig.load(std::memory_order_relaxed) && xrlayer_rig_frame(&pos, &f, &r, &u)) {
        const float a = s_aim_f.load(std::memory_order_relaxed);
        const float b = s_aim_r.load(std::memory_order_relaxed);
        const float c = s_aim_u.load(std::memory_order_relaxed);
        d = Vec3{f.x * a + r.x * b + u.x * c, f.y * a + r.y * b + u.y * c, f.z * a + r.z * b + u.z * c};
    }
    if (!norm3(&d)) return false;
#if HALO_VR_DEV
    s_drawn_x.store(d.x, std::memory_order_relaxed);
    s_drawn_y.store(d.y, std::memory_order_relaxed);
    s_drawn_z.store(d.z, std::memory_order_relaxed);
#endif
    *yaw_deg = std::atan2(d.y, d.x) / kDeg2Rad;
    *pitch_deg = std::atan2(d.z, std::sqrt(d.x * d.x + d.y * d.y)) / kDeg2Rad;
    return true;
}

} // namespace halo
