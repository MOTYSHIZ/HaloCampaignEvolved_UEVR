// <Windows.h>'s min/max macros would eat every std::min/std::max below. Before ANY include, since a
// project header may pull <Windows.h> in first.
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "GameFont.hpp"

#include "uevr/API.hpp"
#include "UeObject.hpp"   // RIG_PARAM_BUF

#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwctype>

using namespace uevr;

namespace halo {
API::UObject* load_asset_by_path(const char* path);   // Reticule.cpp
}

namespace halo::gamefont {

namespace {

constexpr const char* kTag = "[Halo-CampE-UEVR] GAMEFONT";

struct FStr { const wchar_t* data; int32_t num; int32_t max; };   // an FString the engine only reads
struct TArr { void* data; int32_t num; int32_t max; };

std::wstring field_class(API::FProperty* p) {
    auto* c = p != nullptr ? p->get_class() : nullptr;
    return c != nullptr ? c->get_name() : std::wstring{};
}

// A property of a class or any class above it.
API::FProperty* find_prop(API::UObject* o, const wchar_t* name) {
    for (API::UStruct* c = o->get_class(); c != nullptr; c = c->get_super_struct())
        if (auto* p = c->find_property(name)) return p;
    return nullptr;
}

// One UFunction call: the parameters written by NAME, each checked against the frame, so a layout this build does
// not have fails the call instead of writing into the wrong slot.
struct Call {
    API::UFunction* fn = nullptr;
    alignas(16) uint8_t p[RIG_PARAM_BUF] = {0};
    bool ok = true;
    explicit Call(API::UObject* on, const wchar_t* name) {
        auto* c = on != nullptr ? on->get_class() : nullptr;
        fn = c != nullptr ? c->find_function(name) : nullptr;
        if (fn == nullptr) { ok = false; API::get()->log_info("%s: no function %ls", kTag, name); }
    }
    API::FProperty* prop(const wchar_t* name) {
        if (!ok) return nullptr;
        auto* pr = fn->find_property(name);
        if (pr == nullptr || pr->get_offset() < 0 || (size_t)pr->get_offset() >= sizeof(p)) {
            ok = false; API::get()->log_info("%s: no parameter %ls", kTag, name); return nullptr;
        }
        return pr;
    }
    void put(const wchar_t* name, const void* v, size_t n) {
        auto* pr = prop(name);
        if (pr == nullptr) return;
        if ((size_t)pr->get_offset() + n > sizeof(p)) { ok = false; return; }
        memcpy(p + pr->get_offset(), v, n);
    }
    template <class T> void set(const wchar_t* name, const T& v) { put(name, &v, sizeof(T)); }
    void set_bool(const wchar_t* name, bool v) {
        auto* pr = prop(name);
        if (pr == nullptr) return;
        auto* b = static_cast<API::FBoolProperty*>(pr);
        uint8_t& byte = p[pr->get_offset() + b->get_byte_offset()];
        byte = v ? (uint8_t)(byte | b->get_byte_mask()) : (uint8_t)(byte & ~b->get_byte_mask());
    }
    // FVector2D is doubles on this engine (UE5's large world coordinates), floats on an older one: by the struct's size.
    void set_vec2(const wchar_t* name, double x, double y) {
        auto* pr = prop(name);
        if (pr == nullptr) return;
        auto* st = field_class(pr) == L"StructProperty" ? static_cast<API::FStructProperty*>(pr)->get_struct() : nullptr;
        const int32_t sz = st != nullptr ? st->get_struct_size() : 0;
        if (sz == 16) { const double v[2] = {x, y}; put(name, v, sizeof(v)); }
        else if (sz == 8) { const float v[2] = {(float)x, (float)y}; put(name, v, sizeof(v)); }
        else ok = false;
    }
    bool vec2(const wchar_t* name, double* x, double* y) {
        auto* pr = prop(name);
        if (pr == nullptr) return false;
        auto* st = field_class(pr) == L"StructProperty" ? static_cast<API::FStructProperty*>(pr)->get_struct() : nullptr;
        const int32_t sz = st != nullptr ? st->get_struct_size() : 0;
        if (sz == 16) { double v[2]; memcpy(v, p + pr->get_offset(), sizeof(v)); *x = v[0]; *y = v[1]; return true; }
        if (sz == 8) { float v[2]; memcpy(v, p + pr->get_offset(), sizeof(v)); *x = v[0]; *y = v[1]; return true; }
        return false;
    }
    template <class T> T get(const wchar_t* name) {
        T v{};
        if (auto* pr = prop(name)) memcpy(&v, p + pr->get_offset(), sizeof(T));
        return v;
    }
    void run(API::UObject* on, const wchar_t* name) { if (ok) on->process_event(fn, p); (void)name; }
};

API::UObject* krl() {
    auto* cls = API::get()->find_uobject<API::UClass>(L"Class /Script/Engine.KismetRenderingLibrary");
    return cls != nullptr ? cls->get_class_default_object() : nullptr;
}

API::UObject* game_font(Face face) {
    const wchar_t* obj  = face == Face::NormativePro ? L"Font /Game/Fonts/Font_NormativePro.Font_NormativePro"
                                                     : L"Font /Game/Fonts/Font_Oxanium.Font_Oxanium";
    const char*    path = face == Face::NormativePro ? "/Game/Fonts/Font_NormativePro.Font_NormativePro"
                                                     : "/Game/Fonts/Font_Oxanium.Font_Oxanium";
    if (auto* f = API::get()->find_uobject<API::UObject>(obj)) return f;
    return load_asset_by_path(path);
}

std::wstring squash(const std::wstring& s) {
    std::wstring o;
    for (wchar_t c : s) if (c != L' ' && c != L'-' && c != L'_') o += (wchar_t)std::towlower(c);
    return o;
}

// THE WEIGHT. A composite font's typefaces are its CompositeFont.DefaultTypeface.Fonts entries, each a Name; Canvas
// draws the one LegacyFontName names. Read the names by reflection and pick the heaviest of the readable weights --
// a thin face is the first thing lost in a headset's optics. Empty = keep the font's own.
API::FName pick_typeface(API::UObject* font, std::string* chosen) {
    API::FName none{};
    auto* cf = find_prop(font, L"CompositeFont");
    if (cf == nullptr || field_class(cf) != L"StructProperty") return none;
    auto* cfs = static_cast<API::FStructProperty*>(cf)->get_struct();
    auto* dt = cfs != nullptr ? cfs->find_property(L"DefaultTypeface") : nullptr;
    if (dt == nullptr || field_class(dt) != L"StructProperty") return none;
    auto* tfs = static_cast<API::FStructProperty*>(dt)->get_struct();
    auto* fonts = tfs != nullptr ? tfs->find_property(L"Fonts") : nullptr;
    if (fonts == nullptr || field_class(fonts) != L"ArrayProperty") return none;
    auto* inner = static_cast<API::FArrayProperty*>(fonts)->get_inner();
    if (inner == nullptr || field_class(inner) != L"StructProperty") return none;
    auto* es = static_cast<API::FStructProperty*>(inner)->get_struct();
    auto* nm = es != nullptr ? es->find_property(L"Name") : nullptr;
    const int32_t esz = es != nullptr ? es->get_struct_size() : 0;
    if (nm == nullptr || esz <= 0) return none;
    const auto* arr = reinterpret_cast<const TArr*>(reinterpret_cast<uint8_t*>(font) + cf->get_offset() + dt->get_offset() +
                                                    fonts->get_offset());
    if (IsBadReadPtr(arr, sizeof(TArr)) || arr->data == nullptr || arr->num <= 0 || arr->num > 64) return none;
    if (IsBadReadPtr(arr->data, (size_t)arr->num * (size_t)esz)) return none;
    static const wchar_t* kWant[] = { L"semibold", L"demibold", L"medium", L"bold", L"regular", L"default" };
    int best = -1, best_rank = 1000;
    std::string all;
    for (int i = 0; i < arr->num; ++i) {
        const auto* n = reinterpret_cast<const API::FName*>(static_cast<const uint8_t*>(arr->data) + (size_t)i * esz + nm->get_offset());
        const std::wstring s = n->to_string();
        if (!all.empty()) all += ", ";
        all.append(s.begin(), s.end());
        const std::wstring q = squash(s);
        for (int r = 0; r < (int)(sizeof(kWant) / sizeof(kWant[0])); ++r)
            if (q == kWant[r] && r < best_rank) { best_rank = r; best = i; }
    }
    if (chosen != nullptr) *chosen = all;
    if (best < 0) return none;
    return *reinterpret_cast<const API::FName*>(static_cast<const uint8_t*>(arr->data) + (size_t)best * esz + nm->get_offset());
}

bool engine_line(const std::wstring& text, int w, int h, Face face, float height_frac, float spacing,
                 std::vector<uint8_t>& cov, std::string* used) {
    auto* font = game_font(face);
    auto* lib = krl();
    auto* pc = API::get()->get_player_controller(0);
    if (font == nullptr || lib == nullptr || pc == nullptr) {
        API::get()->log_info("%s: engine path unavailable (font %p, library %p, controller %p)", kTag, (void*)font, (void*)lib, (void*)pc);
        return false;
    }

    // The render target: 8-bit (RTF_RGBA8 = 2), cleared opaque black, so white text reads back as its own coverage.
    API::UObject* rt = nullptr;
    {
        Call c(lib, L"CreateRenderTarget2D");
        c.set(L"WorldContextObject", (API::UObject*)pc);
        c.set(L"Width", (int32_t)w);
        c.set(L"Height", (int32_t)h);
        c.set(L"Format", (uint8_t)2);
        const float clear[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        c.put(L"ClearColor", clear, sizeof(clear));
        c.set_bool(L"bAutoGenerateMipMaps", false);
        c.run(lib, L"CreateRenderTarget2D");
        rt = c.ok ? c.get<API::UObject*>(L"ReturnValue") : nullptr;
    }
    if (rt == nullptr) { API::get()->log_info("%s: no render target", kTag); return false; }

    // The weight and the size: the font's own LegacyFontName / LegacyFontSize are what Canvas draws with, set for this
    // draw and put back after it. Drawn at its real size (never scaled up, which blurs a runtime font's glyphs).
    auto* lname = font->get_property_data<API::FName>(L"LegacyFontName");
    auto* lsize = font->get_property_data<int32_t>(L"LegacyFontSize");
    if (lname == nullptr || lsize == nullptr) { API::get()->log_info("%s: no LegacyFontName/LegacyFontSize", kTag); return false; }
    const API::FName old_name = *lname;
    const int32_t old_size = *lsize;
    std::string faces;
    const API::FName tf = pick_typeface(font, &faces);
    if (tf.comparison_index != 0) *lname = tf;

    const FStr str{text.c_str(), (int32_t)text.size() + 1, (int32_t)text.size() + 1};
    const double want_h = (double)h * height_frac;
    const double max_w = (double)w * 0.92;
    const int n_gaps = text.size() > 1 ? (int)text.size() - 1 : 0;

    bool drawn = false;
    double tw = 0.0, th = 0.0;
    API::UObject* canvas = nullptr;
    alignas(16) uint8_t ctx[64] = {0};
    int32_t ctx_n = 0;
    {
        Call b(lib, L"BeginDrawCanvasToRenderTarget");
        b.set(L"WorldContextObject", (API::UObject*)pc);
        b.set(L"TextureRenderTarget", rt);
        auto* pctx = b.prop(L"Context");
        b.run(lib, L"BeginDrawCanvasToRenderTarget");
        canvas = b.ok ? b.get<API::UObject*>(L"Canvas") : nullptr;
        if (canvas != nullptr && pctx != nullptr && field_class(pctx) == L"StructProperty") {
            auto* st = static_cast<API::FStructProperty*>(pctx)->get_struct();
            ctx_n = st != nullptr ? st->get_struct_size() : 0;
            if (ctx_n > 0 && ctx_n <= (int32_t)sizeof(ctx)) memcpy(ctx, b.p + pctx->get_offset(), (size_t)ctx_n);
            else ctx_n = 0;
        }
    }
    if (canvas != nullptr && ctx_n > 0) {
        // MEASURE, THEN FIT: a first size, its measured height, one correction to the height wanted, then shrunk to the
        // width if the word is long. Text size is very nearly linear in the font size.
        auto measure = [&](int32_t size, double* mw, double* mh) {
            *lsize = size;
            Call m(canvas, L"K2_TextSize");
            m.set(L"RenderFont", font);
            m.put(L"RenderText", &str, sizeof(str));
            m.set_vec2(L"Scale", 1.0, 1.0);
            m.run(canvas, L"K2_TextSize");
            return m.ok && m.vec2(L"ReturnValue", mw, mh) && *mh > 0.5;
        };
        int32_t size = (int32_t)std::max(6.0, want_h);
        double mw = 0.0, mh = 0.0;
        if (measure(size, &mw, &mh)) {
            size = (int32_t)std::max(6.0, std::floor((double)size * want_h / mh));
            if (measure(size, &mw, &mh)) {
                const double kern = spacing * mh;
                const double full_w = mw + kern * n_gaps;
                if (full_w > max_w && full_w > 0.0) {
                    size = (int32_t)std::max(6.0, std::floor((double)size * max_w / full_w));
                    measure(size, &mw, &mh);
                }
                tw = mw + spacing * mh * n_gaps; th = mh;
                Call d(canvas, L"K2_DrawText");
                d.set(L"RenderFont", font);
                d.put(L"RenderText", &str, sizeof(str));
                // Centred by hand rather than by bCentreX, which centres the text without the added spacing.
                d.set_vec2(L"ScreenPosition", ((double)w - tw) * 0.5, ((double)h - th) * 0.5);
                d.set_vec2(L"Scale", 1.0, 1.0);
                const float white[4] = {1.0f, 1.0f, 1.0f, 1.0f}, clear[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                d.put(L"RenderColor", white, sizeof(white));
                d.set(L"Kerning", (float)(spacing * mh));
                d.put(L"ShadowColor", clear, sizeof(clear));
                d.set_vec2(L"ShadowOffset", 0.0, 0.0);
                d.set_bool(L"bCentreX", false);
                d.set_bool(L"bCentreY", false);
                d.set_bool(L"bOutlined", false);
                d.put(L"OutlineColor", clear, sizeof(clear));
                d.run(canvas, L"K2_DrawText");
                drawn = d.ok;
            }
        }
        Call e(lib, L"EndDrawCanvasToRenderTarget");
        e.set(L"WorldContextObject", (API::UObject*)pc);
        e.put(L"Context", ctx, (size_t)ctx_n);
        e.run(lib, L"EndDrawCanvasToRenderTarget");
    }
    *lname = old_name;
    *lsize = old_size;
    if (!drawn) { API::get()->log_info("%s: the canvas draw did not run", kTag); return false; }

    // ONE READ-BACK (it waits for the GPU): the pixels, BGRA bytes, white on black.
    bool read = false;
    {
        Call r(lib, L"ReadRenderTarget");
        r.set(L"WorldContextObject", (API::UObject*)pc);
        r.set(L"TextureRenderTarget", rt);
        r.set_bool(L"bNormalize", true);
        auto* ps = r.prop(L"OutSamples");
        r.run(lib, L"ReadRenderTarget");
        if (r.ok && ps != nullptr) {
            TArr a{};
            memcpy(&a, r.p + ps->get_offset(), sizeof(a));
            if (a.data != nullptr && a.num == w * h && !IsBadReadPtr(a.data, (size_t)a.num * 4)) {
                const uint8_t* px = static_cast<const uint8_t*>(a.data);
                cov.assign((size_t)w * (size_t)h, 0);
                int lit = 0;
                for (int i = 0; i < a.num; ++i) {
                    const uint8_t m = std::max(px[i * 4 + 0], std::max(px[i * 4 + 1], px[i * 4 + 2]));
                    cov[(size_t)i] = m;
                    if (m > 64) ++lit;
                }
                read = lit > 0;   // an empty picture is a failed draw, not a blank word
            }
            if (a.data != nullptr) { if (auto* fm = API::FMalloc::get()) fm->free(a.data); }
        }
    }
    if (!read) { API::get()->log_info("%s: the read-back came back empty", kTag); return false; }
    if (used != nullptr) {
        *used = std::string(face == Face::NormativePro ? "the game's Normative Pro" : "the game's Oxanium");
        if (tf.comparison_index != 0) { const std::wstring t = tf.to_string(); *used += " " + std::string(t.begin(), t.end()); }
        if (!faces.empty()) *used += " (of " + faces + ")";
    }
    return true;
}

// THE WINDOWS FALLBACK, the way XrLayer's "Grip" label draws: GDI, white on black, antialiased (never ClearType, whose
// per-channel coverage would fringe an alpha mask), measured then fitted.
bool gdi_line(const std::wstring& text, int w, int h, float height_frac, float spacing, std::vector<uint8_t>& cov,
              std::string* used) {
    HDC dc = CreateCompatibleDC(nullptr);
    if (dc == nullptr) return false;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;   // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (bmp == nullptr || bits == nullptr) { DeleteDC(dc); return false; }
    ZeroMemory(bits, (size_t)w * (size_t)h * 4);
    HGDIOBJ old_bmp = SelectObject(dc, bmp);

    // The first face Windows really has: CreateFont substitutes a missing name silently, so the face is read back.
    static const wchar_t* kFaces[] = { L"Bahnschrift SemiBold SemiCondensed", L"Bahnschrift", L"Segoe UI Semibold", L"Segoe UI" };
    const wchar_t* face = kFaces[3];
    int px = std::max(6, (int)((float)h * height_frac * 1.25f));   // cell height, ~1.25 x the capitals
    HFONT font = nullptr;
    for (const wchar_t* f : kFaces) {
        HFONT t = CreateFontW(-px, 0, 0, 0, (f == kFaces[0] || f == kFaces[2]) ? FW_NORMAL : FW_SEMIBOLD, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, f);
        if (t == nullptr) continue;
        HGDIOBJ o = SelectObject(dc, t);
        wchar_t got[LF_FACESIZE] = {0};
        GetTextFaceW(dc, LF_FACESIZE, got);
        SelectObject(dc, o);
        if (_wcsicmp(got, f) == 0) { font = t; face = f; break; }
        DeleteObject(t);
    }
    if (font == nullptr) font = CreateFontW(-px, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS,
                                            CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, face);
    HGDIOBJ old_font = font != nullptr ? SelectObject(dc, font) : nullptr;
    const int gap = (int)std::lround(spacing * (float)px * 0.8f);
    SetTextCharacterExtra(dc, gap);
    SIZE ext{};
    const int avail = (int)((float)w * 0.92f);
    if (GetTextExtentPoint32W(dc, text.c_str(), (int)text.size(), &ext) && ext.cx > avail && ext.cx > 0) {
        const int shrunk = std::max(6, (int)((float)px * (float)avail / (float)ext.cx));
        HFONT f2 = CreateFontW(-shrunk, 0, 0, 0, (face == kFaces[0] || face == kFaces[2]) ? FW_NORMAL : FW_SEMIBOLD, FALSE, FALSE,
                               FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                               DEFAULT_PITCH | FF_DONTCARE, face);
        if (f2 != nullptr) {
            SelectObject(dc, f2);
            if (font != nullptr) DeleteObject(font);
            font = f2;
            SetTextCharacterExtra(dc, (int)std::lround(spacing * (float)shrunk * 0.8f));
        }
    }
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    RECT rc{0, 0, w, h};
    DrawTextW(dc, text.c_str(), -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOCLIP);
    GdiFlush();
    const uint8_t* src = static_cast<const uint8_t*>(bits);
    cov.assign((size_t)w * (size_t)h, 0);
    for (size_t i = 0; i < (size_t)w * (size_t)h; ++i)
        cov[i] = std::max(src[i * 4 + 0], std::max(src[i * 4 + 1], src[i * 4 + 2]));
    if (old_font != nullptr) SelectObject(dc, old_font);
    if (font != nullptr) DeleteObject(font);
    SelectObject(dc, old_bmp);
    DeleteObject(bmp);
    DeleteDC(dc);
    if (used != nullptr) { const std::wstring f(face); *used = "Windows' " + std::string(f.begin(), f.end()); }
    return true;
}

} // namespace

bool rasterise_line(const std::wstring& text, int w, int h, Face face, float height_frac, float spacing,
                    std::vector<uint8_t>& coverage, std::string* used) {
    if (text.empty() || w <= 0 || h <= 0 || w > 4096 || h > 4096) return false;
    height_frac = std::clamp(height_frac, 0.1f, 1.0f);
    spacing = std::clamp(spacing, 0.0f, 1.0f);
    if (face != Face::Windows && engine_line(text, w, h, face, height_frac, spacing, coverage, used)) return true;
    return gdi_line(text, w, h, height_frac, spacing, coverage, used);
}

} // namespace halo::gamefont
