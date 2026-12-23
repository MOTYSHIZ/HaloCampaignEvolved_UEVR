// HudRowProbe -- see the header. Dev builds only.

#include "core/dev/HudRowProbe.hpp"
#include "DevTools.hpp"

#if HALO_VR_DEV

#include "Config.hpp"
#include "core/Clock.hpp"
#include "core/config/CfgRead.hpp"
#include "uevr/API.hpp"

#include <Windows.h>
#include <d3d12.h>

#include <atomic>
#include <bitset>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>

using uevr::API;

namespace halo {
namespace {

constexpr const char* kTag = "[Halo-CampE-UEVR] HUDROWS:";
constexpr uint32_t    kMaxRows  = 4320;
constexpr int         kAlphaMin = 3;       // of 255: below this a row counts as empty
constexpr uint32_t    kMinGap   = 8;       // rows: a shorter empty stretch does not end a run
constexpr long long   kEveryMs  = 1000;
constexpr int         kWaitFrames = 4;     // callbacks between recording the copy and reading it

using RowMask = std::bitset<kMaxRows>;

std::mutex        s_mutex;                 // guards the three below
RowMask           s_rows;
uint32_t          s_row_count = 0;
std::string       s_problem;
std::atomic<bool> s_fresh{false};

void tell(const std::string& problem) {
    std::lock_guard<std::mutex> lock(s_mutex);
    s_problem = problem;
    s_fresh.store(true, std::memory_order_release);
}

bool eight_bit_alpha_last(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_B8G8R8A8_TYPELESS: case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_TYPELESS: case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
            return true;
        default:
            return false;
    }
}

// Render thread, with UEVR's command list open.
void on_post_render_dx12(void* cmd_list, void*, void*) {
    CFG_HOOK_READ;   // off the game thread: see core/config/CfgRead.hpp
    static ID3D12Resource* s_buffer = nullptr;
    static UINT64          s_buffer_bytes = 0;
    static D3D12_PLACED_SUBRESOURCE_FOOTPRINT s_fp{};
    static int             s_wait = 0;     // > 0: a copy is in flight
    static long long       s_next_ms = 0;

    if (s_wait > 0) {
        // No fence can be waited on from here. The list runs with this frame, so a few frames later it is done.
        if (--s_wait > 0) return;
        void* mapped = nullptr;
        const D3D12_RANGE read{ 0, (SIZE_T)s_buffer_bytes };
        if (FAILED(s_buffer->Map(0, &read, &mapped)) || mapped == nullptr) { tell("the copy could not be read"); return; }
        RowMask rows;
        const uint32_t n = s_fp.Footprint.Height < kMaxRows ? s_fp.Footprint.Height : kMaxRows;
        for (uint32_t y = 0; y < n; ++y) {
            const auto* alpha = static_cast<const uint8_t*>(mapped) + (size_t)y * s_fp.Footprint.RowPitch + 3;
            for (uint32_t x = 0; x < s_fp.Footprint.Width; x += 2) {
                if (alpha[(size_t)x * 4] >= kAlphaMin) { rows.set(y); break; }
            }
        }
        const D3D12_RANGE nothing_written{ 0, 0 };
        s_buffer->Unmap(0, &nothing_written);
        std::lock_guard<std::mutex> lock(s_mutex);
        s_rows = rows;
        s_row_count = n;
        s_problem.clear();
        s_fresh.store(true, std::memory_order_release);
        return;
    }

    if (!g_cfg.hud_row_probe) return;
    const long long now = clock::now_ms();
    if (now < s_next_ms) return;
    s_next_ms = now + kEveryMs;

    auto* list = static_cast<ID3D12GraphicsCommandList*>(cmd_list);
    auto* ui   = API::StereoHook::get_ui_render_target();
    auto* src  = ui != nullptr ? static_cast<ID3D12Resource*>(ui->get_native_resource()) : nullptr;
    if (list == nullptr || src == nullptr) { tell("no 2D picture to read"); return; }
    const D3D12_RESOURCE_DESC desc = src->GetDesc();
    if (!eight_bit_alpha_last(desc.Format)) { tell("the 2D picture has a format this cannot read (" + std::to_string((int)desc.Format) + ")"); return; }

    ID3D12Device* device = nullptr;
    if (FAILED(src->GetDevice(__uuidof(ID3D12Device), (void**)&device)) || device == nullptr) { tell("no device"); return; }
    UINT64 bytes = 0;
    device->GetCopyableFootprints(&desc, 0, 1, 0, &s_fp, nullptr, nullptr, &bytes);
    if (s_buffer == nullptr || bytes > s_buffer_bytes) {
        if (s_buffer != nullptr) { s_buffer->Release(); s_buffer = nullptr; }
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC buffer{};
        buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        buffer.Width = bytes;
        buffer.Height = 1;
        buffer.DepthOrArraySize = 1;
        buffer.MipLevels = 1;
        buffer.SampleDesc.Count = 1;
        buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST,
                                                   nullptr, __uuidof(ID3D12Resource), (void**)&s_buffer))) {
            s_buffer = nullptr;
        }
        s_buffer_bytes = bytes;
    }
    device->Release();
    if (s_buffer == nullptr) { tell("no memory for the copy"); return; }

    // The state UEVR's own copy of this picture finds it in and leaves it in.
    constexpr auto kState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource   = src;
    barrier.Transition.StateBefore = kState;
    barrier.Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_SOURCE;
    list->ResourceBarrier(1, &barrier);
    D3D12_TEXTURE_COPY_LOCATION to{}, from{};
    to.pResource = s_buffer;
    to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    to.PlacedFootprint = s_fp;
    from.pResource = src;
    from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
    barrier.Transition.StateAfter  = kState;
    list->ResourceBarrier(1, &barrier);
    s_wait = kWaitFrames;
}

std::string row_runs(const RowMask& rows, uint32_t n) {
    std::string out;
    uint32_t first = 0, last = 0;
    bool open = false;
    auto close = [&] {
        char part[32];
        _snprintf_s(part, sizeof(part), _TRUNCATE, " %u-%u", first, last);
        if (out.size() < 300) out += part;
        open = false;
    };
    for (uint32_t y = 0; y < n; ++y) {
        if (!rows.test(y)) continue;
        if (open && y - last > kMinGap) close();
        if (!open) { first = y; open = true; }
        last = y;
    }
    if (open) close();
    return out.empty() ? " none" : out;
}

} // namespace

void hud_row_probe_register() {
    static bool s_registered = false;
    if (s_registered) return;
    s_registered = true;
    auto* param = API::get()->param();
    if (param == nullptr || param->callbacks == nullptr || param->callbacks->on_post_render_vr_framework_dx12 == nullptr) {
        API::get()->log_info("%s this UEVR build has no render callback; hudrowprobe does nothing", kTag);
        return;
    }
    param->callbacks->on_post_render_vr_framework_dx12(&on_post_render_dx12);
}

void hud_row_probe_poll() {
    if (!s_fresh.load(std::memory_order_acquire)) return;
    static std::string s_said;
    std::string line;
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        s_fresh.store(false, std::memory_order_relaxed);
        line = !s_problem.empty() ? " " + s_problem : " of " + std::to_string(s_row_count) + ":" + row_runs(s_rows, s_row_count);
    }
    if (line == s_said) return;
    s_said = line;
    API::get()->log_info("%s%s", kTag, line.c_str());
}

} // namespace halo

#else   // player builds: nothing registered, nothing read

namespace halo {
void hud_row_probe_register() {}
void hud_row_probe_poll() {}
} // namespace halo

#endif
