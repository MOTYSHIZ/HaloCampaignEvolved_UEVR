// SwitchTiming -- see the header. Dev builds only.

#include "core/dev/SwitchTiming.hpp"
#include "DevTools.hpp"

#if HALO_VR_DEV

#include "uevr/API.hpp"
#include "Config.hpp"
#include "core/config/CfgRead.hpp"

#include <Windows.h>
#include <d3d12.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#pragma comment(lib, "winmm.lib")

using uevr::API;

namespace halo {
namespace {

int64_t qpc_now() {
    LARGE_INTEGER v{};
    QueryPerformanceCounter(&v);
    return v.QuadPart;
}
double qpc_to_ms(int64_t ticks) {
    static const double s_ms = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return 1000.0 / (double)f.QuadPart;
    }();
    return (double)ticks * s_ms;
}

// Game thread: the tick's duration, the longest since the last present, and how many ticks.
int64_t              g_tick_begin = 0;
std::atomic<int64_t> g_tick_max{0};
std::atomic<int>     g_tick_n{0};

// Render thread: slate draw to slate draw, the longest since the last present.
std::atomic<int64_t> g_rt_last{0};
std::atomic<int64_t> g_rt_max{0};

void raise_max(std::atomic<int64_t>& slot, int64_t v) {
    int64_t cur = slot.load(std::memory_order_relaxed);
    while (v > cur && !slot.compare_exchange_weak(cur, v, std::memory_order_relaxed)) {}
}

std::atomic<DWORD> g_rt_tid{0}, g_rhi_tid{0};

// ---- STACK SAMPLER -------------------------------------------------------------------------------
// A late thread cannot say what it is doing, so it is asked from outside: a sampler thread suspends it
// every millisecond for a short window, walks its stack with the PE unwind data, and resumes it. Windows:
// the first 250 ms after the engine is set up for two views again, the first 250 ms after it is set up for
// one, and a 250 ms baseline in steady stereo. Each window logs the functions most often on the stack
// (inclusive) and at its top (exclusive), as module+RVA of the function start, for the render thread and
// the present thread.
constexpr int kDepth = 48;
constexpr int kMaxSamples = 2048;
struct Sample { uint8_t thread; uint8_t depth; uint64_t pc[kDepth]; };
Sample*            g_samples = nullptr;
int                g_sample_n = 0;
HANDLE             g_arm_event = nullptr;
std::atomic<int>   g_arm_kind{0};        // 1 to two views, 2 to one view, 3 steady-stereo baseline
std::atomic<bool>  g_sampling{false};

// THE ONE LOCK THE SAMPLER CANNOT AVOID. Walking a suspended thread's stack takes the loader's function-table
// lock (shared). If the suspended thread holds it exclusively, or another thread is queued for it, the
// sampler would wait forever with its target still suspended: a hung render thread. So a watchdog resumes
// any target the sampler has held for more than 50 ms; a resume of a thread that is already running does
// nothing, so the sampler's own ResumeThread afterwards is harmless.
std::atomic<HANDLE>  g_held{nullptr};
std::atomic<int64_t> g_held_since{0};
std::atomic<int>     g_rescues{0};

void watchdog() {
    for (;;) {
        Sleep(10);
        const HANDLE h = g_held.load(std::memory_order_acquire);
        if (h == nullptr) continue;
        if (qpc_to_ms(qpc_now() - g_held_since.load(std::memory_order_acquire)) > 50.0) {
            ResumeThread(h);
            g_rescues.fetch_add(1, std::memory_order_relaxed);
            g_held.store(nullptr, std::memory_order_release);
        }
    }
}

int unwind_stack(const CONTEXT& start, uint64_t* out) {
    CONTEXT c = start;
    int d = 0;
    __try {
        while (d < kDepth) {
            const DWORD64 pc = c.Rip;
            if (pc == 0) break;
            out[d++] = pc;
            DWORD64 base = 0;
            PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(pc, &base, nullptr);
            if (rf == nullptr) {
                c.Rip = *(DWORD64*)c.Rsp;
                c.Rsp += 8;
            } else {
                void* handler_data = nullptr;
                DWORD64 establisher = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, pc, rf, &c, &handler_data, &establisher, nullptr);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return d;
}

std::string key_name(uint64_t pc, std::unordered_map<uint64_t, std::string>& mod_names) {
    DWORD64 base = 0;
    PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(pc, &base, nullptr);
    HMODULE mod = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCWSTR)pc, &mod);
    const uint64_t mbase = (uint64_t)mod;
    auto it = mod_names.find(mbase);
    if (it == mod_names.end()) {
        char path[MAX_PATH] = "?";
        if (mod != nullptr) GetModuleFileNameA(mod, path, MAX_PATH);
        const char* slash = strrchr(path, '\\');
        it = mod_names.emplace(mbase, slash != nullptr ? slash + 1 : path).first;
    }
    char buf[128];
    if (rf != nullptr && base == mbase) {
        snprintf(buf, sizeof(buf), "%s+0x%llx", it->second.c_str(), (unsigned long long)rf->BeginAddress);
    } else {
        snprintf(buf, sizeof(buf), "%s+0x%llx(pc)", it->second.c_str(), (unsigned long long)(pc - mbase));
    }
    return buf;
}

void report(int kind) {
    static const char* kNames[] = {"", "TO TWO VIEWS", "TO ONE VIEW", "STEADY STEREO baseline"};
    static const char* kThreads[] = {"render", "present"};
    std::unordered_map<uint64_t, std::string> mod_names;
    std::unordered_map<uint64_t, std::string> names;
    auto name_of = [&](uint64_t pc) -> const std::string& {
        auto it = names.find(pc);
        if (it == names.end()) it = names.emplace(pc, key_name(pc, mod_names)).first;
        return it->second;
    };
    for (int t = 0; t < 2; ++t) {
        std::unordered_map<std::string, int> incl, excl;
        int n = 0;
        for (int i = 0; i < g_sample_n; ++i) {
            const Sample& s = g_samples[i];
            if (s.thread != t || s.depth == 0) continue;
            ++n;
            ++excl[name_of(s.pc[0])];
            std::unordered_set<std::string> seen;
            for (int d = 0; d < s.depth; ++d) {
                const std::string& k = name_of(s.pc[d]);
                if (seen.insert(k).second) ++incl[k];
            }
        }
        std::vector<std::pair<std::string, int>> vi(incl.begin(), incl.end()), ve(excl.begin(), excl.end());
        auto by_count = [](const std::pair<std::string, int>& a, const std::pair<std::string, int>& b) {
            return a.second > b.second;
        };
        std::sort(vi.begin(), vi.end(), by_count);
        std::sort(ve.begin(), ve.end(), by_count);
        std::string line_i, line_e;
        for (size_t i = 0; i < vi.size() && i < 60; ++i) line_i += " " + vi[i].first + "=" + std::to_string(vi[i].second);
        for (size_t i = 0; i < ve.size() && i < 20; ++i) line_e += " " + ve[i].first + "=" + std::to_string(ve[i].second);
        API::get()->log_info("[Halo-CampE-UEVR] SWITCHSAMPLE %s, %s thread, %d samples. INCL:%s", kNames[kind],
                             kThreads[t], n, line_i.c_str());
        API::get()->log_info("[Halo-CampE-UEVR] SWITCHSAMPLE %s, %s thread EXCL:%s", kNames[kind], kThreads[t],
                             line_e.c_str());
    }
}

void sampler() {
    std::thread(watchdog).detach();
    HANDLE th[2] = {nullptr, nullptr};
    DWORD th_id[2] = {0, 0};
    for (;;) {
        WaitForSingleObject(g_arm_event, INFINITE);
        const int kind = g_arm_kind.load(std::memory_order_acquire);
        const DWORD want[2] = {g_rt_tid.load(), g_rhi_tid.load()};
        for (int t = 0; t < 2; ++t) {
            if (want[t] != th_id[t]) {
                if (th[t] != nullptr) CloseHandle(th[t]);
                th[t] = want[t] != 0 ? OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION,
                                                  FALSE, want[t]) : nullptr;
                th_id[t] = want[t];
            }
        }
        g_sample_n = 0;
        timeBeginPeriod(1);   // 1 ms sleeps for this window only
        const ULONGLONG until = GetTickCount64() + 250;
        while (GetTickCount64() < until && g_sample_n + 2 <= kMaxSamples) {
            for (int t = 0; t < 2; ++t) {
                if (th[t] == nullptr) continue;
                if (SuspendThread(th[t]) == (DWORD)-1) continue;
                g_held_since.store(qpc_now(), std::memory_order_release);
                g_held.store(th[t], std::memory_order_release);
                CONTEXT ctx{};
                ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
                Sample& s = g_samples[g_sample_n];
                s.thread = (uint8_t)t;
                s.depth = GetThreadContext(th[t], &ctx) ? (uint8_t)unwind_stack(ctx, s.pc) : 0;
                g_held.store(nullptr, std::memory_order_release);
                ResumeThread(th[t]);
                ++g_sample_n;
            }
            Sleep(1);
        }
        timeEndPeriod(1);
        report(kind);
        if (const int rescued = g_rescues.exchange(0)) {
            API::get()->log_info("[Halo-CampE-UEVR] SWITCHSAMPLE: the watchdog resumed a target %d time(s): the "
                                 "sampler stalled while it was suspended (samples from that window are partial)",
                                 rescued);
        }
        g_sampling.store(false, std::memory_order_release);
    }
}

void arm_sampler(int kind) {
    if (g_samples == nullptr || g_cfg.switch_timing < 2) return;
    bool expected = false;
    if (!g_sampling.compare_exchange_strong(expected, true)) return;   // one window at a time
    g_arm_kind.store(kind, std::memory_order_release);
    SetEvent(g_arm_event);
}

void on_pre_slate(UEVR_FSlateRHIRendererHandle, UEVR_FViewportInfoHandle) {
    if (g_rt_tid.load(std::memory_order_relaxed) == 0) g_rt_tid.store(GetCurrentThreadId());
    const int64_t now = qpc_now();
    const int64_t prev = g_rt_last.exchange(now, std::memory_order_relaxed);
    if (prev != 0) raise_max(g_rt_max, now - prev);
}

// One row per presented frame.
constexpr uint32_t kRows = 64;
struct Row {
    uint32_t frame = 0;
    int      kind = -1;
    int64_t  present = 0;          // qpc at present
    int64_t  present_gap = 0;      // since the previous present
    int64_t  tick_max = 0;         // longest game-thread tick since the previous present
    int      tick_n = 0;
    int64_t  rt_max = 0;           // longest render-thread interval since the previous present
    uint64_t fence_value = 0;
    std::atomic<int64_t> gpu_done{0};   // qpc when the GPU finished everything before this present
};
Row g_rows[kRows];
uint64_t g_row_n = 0;              // rows written (submit thread only)

ID3D12Fence*          g_fence = nullptr;
HANDLE                g_event = nullptr;
std::atomic<uint64_t> g_signalled{0};
bool                  g_fence_failed = false;

void waiter() {
    uint64_t next = 1;
    for (;;) {
        // Blocks until the fence reaches `next`, signalled or not yet: SetEventOnCompletion accepts a value
        // in the future, so nothing polls while timing is off or the game is paused.
        g_fence->SetEventOnCompletion(next, g_event);
        if (WaitForSingleObject(g_event, INFINITE) != WAIT_OBJECT_0) continue;
        const int64_t now = qpc_now();
        const uint64_t done = g_fence->GetCompletedValue();
        for (; next <= done; ++next) {
            Row& r = g_rows[(next - 1) % kRows];   // row idx carries fence value idx + 1
            if (r.fence_value == next) r.gpu_done.store(now, std::memory_order_release);
        }
    }
}

int      g_last_kind = -1;
uint64_t g_switch_row = 0;         // row index of the first frame of the new kind
uint64_t g_dump_at = 0;            // log when this many rows exist (0 = nothing pending)
constexpr uint64_t kBefore = 4, kAfter = 12, kSlack = 4;

void dump() {
    const Row& first = g_rows[g_switch_row % kRows];
    API::get()->log_info("[Halo-CampE-UEVR] SWITCHTIME: switch to %s at frame %u. Per presented frame: present "
                         "interval / longest game tick (ticks) / longest render-thread interval / GPU done after "
                         "present / GPU done interval, ms",
                         first.kind == 1 ? "ONE view" : "TWO views", first.frame);
    const uint64_t lo = g_switch_row >= kBefore ? g_switch_row - kBefore : 0;
    for (uint64_t i = lo; i < g_switch_row + kAfter; ++i) {
        const Row& r = g_rows[i % kRows];
        const int64_t done = r.gpu_done.load(std::memory_order_acquire);
        const int64_t prev_done = i > 0 ? g_rows[(i - 1) % kRows].gpu_done.load(std::memory_order_acquire) : 0;
        API::get()->log_info("[Halo-CampE-UEVR] SWITCHTIME %+3d frame %u %s: present %6.2f  tick %6.2f (%d)  rt %6.2f"
                             "  gpu+%6.2f  gpu-int %6.2f",
                             (int)((int64_t)i - (int64_t)g_switch_row), r.frame, r.kind == 1 ? "one" : "two",
                             qpc_to_ms(r.present_gap), qpc_to_ms(r.tick_max), r.tick_n, qpc_to_ms(r.rt_max),
                             done != 0 ? qpc_to_ms(done - r.present) : -1.0,
                             (done != 0 && prev_done != 0) ? qpc_to_ms(done - prev_done) : -1.0);
    }
}

bool g_registered = false;

}   // namespace

void switch_timing_register() {
    if (g_registered) return;
    g_registered = true;
    auto* param = API::get()->param();
    if (param == nullptr || param->sdk == nullptr || param->sdk->callbacks == nullptr
        || param->sdk->callbacks->on_pre_slate_draw_window_render_thread == nullptr) {
        API::get()->log_info("[Halo-CampE-UEVR] SWITCHTIME: no slate render-thread callback; render-thread "
                             "column will read 0");
        return;
    }
    param->sdk->callbacks->on_pre_slate_draw_window_render_thread(&on_pre_slate);
}

void switch_timing_note_setup(int kind) {
    if (g_cfg.switch_timing < 2) return;
    if (g_samples == nullptr) {   // the sampler's buffer and thread exist only once it is asked for
        static bool s_tried = false;
        if (s_tried) return;
        s_tried = true;
        g_samples = (Sample*)VirtualAlloc(nullptr, sizeof(Sample) * kMaxSamples, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        g_arm_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (g_samples == nullptr || g_arm_event == nullptr) { g_samples = nullptr; return; }
        std::thread(sampler).detach();
    }
    static int s_last = -1;
    static ULONGLONG s_two_at = 0;
    static bool s_baseline_done = true;
    const ULONGLONG now = GetTickCount64();
    if (s_last != -1 && kind != s_last) {
        arm_sampler(kind == 0 ? 1 : 2);
        if (kind == 0) {
            s_two_at = now;
            s_baseline_done = false;
        }
    } else if (kind == 0 && !s_baseline_done && now - s_two_at > 3000) {
        s_baseline_done = true;
        arm_sampler(3);
    }
    s_last = kind;
}

void switch_timing_tick_begin() { g_tick_begin = qpc_now(); }

void switch_timing_tick_end() {
    if (g_tick_begin == 0) return;
    raise_max(g_tick_max, qpc_now() - g_tick_begin);
    g_tick_n.fetch_add(1, std::memory_order_relaxed);
}

void switch_timing_present(ID3D12Device* device, ID3D12CommandQueue* queue, int kind, unsigned frame) {
    CFG_HOOK_READ;   // the submit thread: see core/config/CfgRead.hpp
    if (g_cfg.switch_timing < 1) return;
    if (g_rhi_tid.load(std::memory_order_relaxed) == 0) g_rhi_tid.store(GetCurrentThreadId());
    if (device == nullptr || queue == nullptr || g_fence_failed) return;
    if (g_fence == nullptr) {
        g_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (g_event == nullptr || FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_fence)))) {
            g_fence_failed = true;
            API::get()->log_info("[Halo-CampE-UEVR] SWITCHTIME: could not create the timing fence");
            return;
        }
        std::thread(waiter).detach();
    }
    const int64_t now = qpc_now();
    const uint64_t idx = g_row_n;
    Row& r = g_rows[idx % kRows];
    const int64_t prev_present = idx > 0 ? g_rows[(idx - 1) % kRows].present : 0;
    r.frame = frame;
    r.kind = kind;
    r.present = now;
    r.present_gap = prev_present != 0 ? now - prev_present : 0;
    r.tick_max = g_tick_max.exchange(0, std::memory_order_relaxed);
    r.tick_n = g_tick_n.exchange(0, std::memory_order_relaxed);
    r.rt_max = g_rt_max.exchange(0, std::memory_order_relaxed);
    r.gpu_done.store(0, std::memory_order_relaxed);
    const uint64_t v = idx + 1;
    r.fence_value = v;
    queue->Signal(g_fence, v);
    g_signalled.store(v, std::memory_order_release);
    ++g_row_n;

    if (g_last_kind != -1 && kind != g_last_kind && g_dump_at == 0) {
        g_switch_row = idx;
        g_dump_at = idx + kAfter + kSlack;
    }
    g_last_kind = kind;
    if (g_dump_at != 0 && g_row_n >= g_dump_at) {
        dump();
        g_dump_at = 0;
    }
}

}   // namespace halo

#else

namespace halo {
void switch_timing_register() {}
void switch_timing_note_setup(int) {}
void switch_timing_tick_begin() {}
void switch_timing_tick_end() {}
void switch_timing_present(ID3D12Device*, ID3D12CommandQueue*, int, unsigned) {}
}   // namespace halo

#endif
