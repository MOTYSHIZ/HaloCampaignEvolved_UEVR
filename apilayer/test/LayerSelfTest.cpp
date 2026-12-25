// LayerSelfTest -- drive XrApiLayer_HALOVR_reticule.dll through a FAKE OPENXR LOADER.
//
// ============================================================================================
// WHAT THIS PROVES, AND WHY IT IS WORTH A SEPARATE PROGRAM
// ============================================================================================
// The layer's whole job happens between two parties we do not control: the OpenXR loader above it
// and the runtime below it. The obvious way to test it is to run the game -- which needs the game
// installed, a headset or a simulator, an injection, and a human. That is a slow, scarce and
// serialised resource on this project, and it is the WRONG instrument anyway: when a quad does not
// appear in a headset, "the negotiation struct is wrong" and "the pose maths is wrong" look
// identical.
//
// So this harness IS the loader. It builds XrNegotiateLoaderInfo by hand, calls the layer's
// negotiation export, walks the layer through xrCreateApiLayerInstance with a stub chain underneath
// it, and then inspects EXACTLY WHAT THE RUNTIME WOULD HAVE RECEIVED. Every claim below is checked
// against the stub's recorded arguments rather than against the layer's own reporting -- a layer
// that says it appended a quad and a runtime that received one are different facts, and this
// project has already lost days to code that reported success and ran zero times.
//
// It needs no game, no headset, no OpenXR runtime, and no UEVR. It runs in about a second.
//
// WHAT IT DOES NOT PROVE, stated here so nobody reads a green run as more than it is:
//   * That the REAL loader accepts this layer. The negotiation ABI is implemented here from the
//     same header the loader is built from, but this harness cannot catch a disagreement between
//     that header and the loader binary actually on a player's machine.
//   * That UEVR's statically-linked loader walks the implicit-layer registry. That is evidence
//     (Virtual Desktop's implicit layer is observed loaded in the Halo process) rather than proof,
//     and only a live run settles it.
//   * Anything about D3D12, swapchains, poses or pixels. None of that is in the layer.
//
// Modes, because the process-name gate is decided ONCE per process and cannot be tested both ways
// in one run:
//   active  -- HALOVR_LAYER_FORCE is set by the caller; the layer must intercept and function.
//   gated   -- no force variable and the host is not the game; the layer must be INVISIBLE.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "../../src/XrLayerAbi.h"
#include "../src/FadeFrame.hpp"
#include "HudSplitTest.hpp"
#include "../../src/features/viewfade/ViewFadeGate.hpp"
#include "thirdparty/openxr/loader_interfaces.h"

#include <cmath>
#include <cstdio>
#include <cstring>

// ============================================================================================
// Test scaffolding
// ============================================================================================

static int g_failures = 0;
static int g_checks   = 0;

static void check(bool cond, const char* what) {
    ++g_checks;
    if (cond) {
        printf("  ok    %s\n", what);
    } else {
        printf("  FAIL  %s\n", what);
        ++g_failures;
    }
}

// ============================================================================================
// The stub chain -- everything BELOW the layer
// ============================================================================================
//
// This stands in for the runtime. It records what it was handed so the test can assert on the
// runtime's view rather than on the layer's claims.

namespace stub {

const XrInstance kInstance = (XrInstance)(uintptr_t)0xA11CE000;
const XrSession  kSession  = (XrSession)(uintptr_t)0x5E5510;

int      end_frame_calls = 0;
uint32_t last_layer_count = 0;
const XrCompositionLayerBaseHeader* last_layers[64];
XrResult next_end_frame_result = XR_SUCCESS;   // flip to force the fail-open retry
int      create_session_calls = 0;
int      destroy_session_calls = 0;
// The quads of the last frame, COPIED: a quad the layer builds lives only until xrEndFrame returns.
XrCompositionLayerQuad last_quads[8];
uint32_t last_quad_count = 0;

void reset() {
    end_frame_calls = 0;
    last_layer_count = 0;
    last_quad_count = 0;
    memset(last_layers, 0, sizeof(last_layers));
    next_end_frame_result = XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL end_frame(XrSession, const XrFrameEndInfo* info) {
    ++end_frame_calls;
    last_layer_count = info->layerCount;
    for (uint32_t i = 0; i < info->layerCount && i < 64; ++i) last_layers[i] = info->layers[i];
    last_quad_count = 0;
    for (uint32_t i = 0; i < info->layerCount && last_quad_count < 8; ++i) {
        if (info->layers[i] != nullptr && info->layers[i]->type == XR_TYPE_COMPOSITION_LAYER_QUAD)
            last_quads[last_quad_count++] = *(const XrCompositionLayerQuad*)info->layers[i];
    }
    // The first call may be made to fail on purpose; the fail-open RETRY must then succeed, which is
    // what makes "a missing overlay, not a dropped frame" a tested property rather than a comment.
    const XrResult r = next_end_frame_result;
    next_end_frame_result = XR_SUCCESS;
    return r;
}

XRAPI_ATTR XrResult XRAPI_CALL create_session(XrInstance, const XrSessionCreateInfo*, XrSession* s) {
    ++create_session_calls;
    *s = kSession;
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL destroy_session(XrSession) {
    ++destroy_session_calls;
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL destroy_instance(XrInstance) { return XR_SUCCESS; }

// A function the layer does NOT wrap, used to prove pass-through reaches the bottom of the chain.
XRAPI_ATTR XrResult XRAPI_CALL request_exit_session(XrSession) { return XR_SUCCESS; }

// Swapchains: handles handed out in order; a release of the handle in `fail_release_of` fails.
uintptr_t next_swapchain = 0x5C000;
uintptr_t fail_release_of = 0;
XRAPI_ATTR XrResult XRAPI_CALL create_swapchain(XrSession, const XrSwapchainCreateInfo*, XrSwapchain* sc) {
    *sc = (XrSwapchain)(next_swapchain += 0x10);
    return XR_SUCCESS;
}
XRAPI_ATTR XrResult XRAPI_CALL destroy_swapchain(XrSwapchain) { return XR_SUCCESS; }
XRAPI_ATTR XrResult XRAPI_CALL release_swapchain_image(XrSwapchain sc, const XrSwapchainImageReleaseInfo*) {
    return ((uintptr_t)sc == fail_release_of) ? XR_ERROR_CALL_ORDER_INVALID : XR_SUCCESS;
}

// Reference spaces: handles handed out in order.
uintptr_t next_space = 0x5AACE00;
XRAPI_ATTR XrResult XRAPI_CALL create_reference_space(XrSession, const XrReferenceSpaceCreateInfo*, XrSpace* sp) {
    *sp = (XrSpace)(next_space += 0x10);
    return XR_SUCCESS;
}
XRAPI_ATTR XrResult XRAPI_CALL destroy_space(XrSpace) { return XR_SUCCESS; }

// The runtime's name, read by the layer at instance creation: SteamVR's for the first instance.
const char* runtime_name = "SteamVR/OpenXR";
XRAPI_ATTR XrResult XRAPI_CALL get_instance_properties(XrInstance, XrInstanceProperties* props) {
    if (props == nullptr) return XR_ERROR_VALIDATION_FAILURE;
    strcpy_s(props->runtimeName, runtime_name);
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL gipa(XrInstance, const char* name, PFN_xrVoidFunction* fn) {
    if (name == nullptr || fn == nullptr) return XR_ERROR_VALIDATION_FAILURE;
    if (strcmp(name, "xrEndFrame") == 0)          { *fn = (PFN_xrVoidFunction)end_frame;           return XR_SUCCESS; }
    if (strcmp(name, "xrCreateSession") == 0)     { *fn = (PFN_xrVoidFunction)create_session;      return XR_SUCCESS; }
    if (strcmp(name, "xrDestroySession") == 0)    { *fn = (PFN_xrVoidFunction)destroy_session;     return XR_SUCCESS; }
    if (strcmp(name, "xrDestroyInstance") == 0)   { *fn = (PFN_xrVoidFunction)destroy_instance;    return XR_SUCCESS; }
    if (strcmp(name, "xrRequestExitSession") == 0){ *fn = (PFN_xrVoidFunction)request_exit_session; return XR_SUCCESS; }
    if (strcmp(name, "xrCreateSwapchain") == 0)   { *fn = (PFN_xrVoidFunction)create_swapchain;     return XR_SUCCESS; }
    if (strcmp(name, "xrDestroySwapchain") == 0)  { *fn = (PFN_xrVoidFunction)destroy_swapchain;    return XR_SUCCESS; }
    if (strcmp(name, "xrReleaseSwapchainImage") == 0) { *fn = (PFN_xrVoidFunction)release_swapchain_image; return XR_SUCCESS; }
    if (strcmp(name, "xrGetInstanceProperties") == 0) { *fn = (PFN_xrVoidFunction)get_instance_properties; return XR_SUCCESS; }
    if (strcmp(name, "xrCreateReferenceSpace") == 0) { *fn = (PFN_xrVoidFunction)create_reference_space; return XR_SUCCESS; }
    if (strcmp(name, "xrDestroySpace") == 0)         { *fn = (PFN_xrVoidFunction)destroy_space;          return XR_SUCCESS; }
    *fn = nullptr;
    return XR_ERROR_FUNCTION_UNSUPPORTED;
}

XRAPI_ATTR XrResult XRAPI_CALL create_api_layer_instance(const XrInstanceCreateInfo*,
                                                         const XrApiLayerCreateInfo* layer_info,
                                                         XrInstance* instance) {
    // The bottom of the chain: the loader's terminator. It must have been handed a create-info
    // whose nextInfo has ALREADY been advanced past the layer -- if the layer forgot to advance it,
    // a real loader would loop forever here.
    if (layer_info != nullptr && layer_info->nextInfo != nullptr) {
        printf("  FAIL  the layer did not advance nextInfo before forwarding\n");
        ++g_failures;
    }
    *instance = kInstance;
    return XR_SUCCESS;
}

}   // namespace stub

// ============================================================================================
// The plugin side -- a stand-in for what XrLayer.cpp will do
// ============================================================================================

namespace plugin {

// Static storage, because the ABI says the pointers must outlive the call. A stack local here would
// be the exact bug the contract warns about, and it would pass on a good day.
XrCompositionLayerQuad g_quads[3];
uint32_t g_quads_to_emit = 0;
uint32_t g_overclaim     = 0;    // return this many MORE than were actually written
int      g_callback_hits = 0;
void*    g_seen_user     = nullptr;

XRAPI_ATTR uint32_t XRAPI_CALL on_end_frame(XrSession, const XrFrameEndInfo*,
                                            const XrCompositionLayerBaseHeader** out,
                                            uint32_t capacity, void* user) {
    ++g_callback_hits;
    g_seen_user = user;
    uint32_t n = 0;
    for (uint32_t i = 0; i < g_quads_to_emit && i < capacity && i < 3; ++i) {
        g_quads[i] = XrCompositionLayerQuad{XR_TYPE_COMPOSITION_LAYER_QUAD};
        g_quads[i].size = {0.1f, 0.1f};
        out[n++] = (const XrCompositionLayerBaseHeader*)&g_quads[i];
    }
    return n + g_overclaim;
}

}   // namespace plugin

// ============================================================================================

static XrFrameEndInfo make_frame(const XrCompositionLayerBaseHeader** layers, uint32_t count) {
    XrFrameEndInfo info{XR_TYPE_FRAME_END_INFO};
    info.displayTime               = 1;
    info.environmentBlendMode      = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    info.layerCount                = count;
    info.layers                    = layers;
    return info;
}

int main(int argc, char** argv) {
    const bool gated_mode = (argc > 1 && strcmp(argv[1], "gated") == 0);

    printf("XrApiLayer_HALOVR_reticule self-test  [mode: %s]\n", gated_mode ? "gated" : "active");
    printf("----------------------------------------------------------------\n");

    // ---- load the layer exactly as the loader would ------------------------------------------
    HMODULE lib = LoadLibraryW(HALOVR_LAYER_MODULE_W);
    if (lib == nullptr) {
        printf("  FAIL  could not load %ls (error %lu)\n", HALOVR_LAYER_MODULE_W, GetLastError());
        return 1;
    }
    auto negotiate = (PFN_xrNegotiateLoaderApiLayerInterface)
        GetProcAddress(lib, "xrNegotiateLoaderApiLayerInterface");
    auto get_api = (PFN_halovr_layer_get_api)GetProcAddress(lib, HALOVR_LAYER_GET_API_SYM);
    check(negotiate != nullptr, "exports xrNegotiateLoaderApiLayerInterface");
    check(get_api   != nullptr, "exports " HALOVR_LAYER_GET_API_SYM);
    if (negotiate == nullptr || get_api == nullptr) return 1;

    // ---- negotiation -------------------------------------------------------------------------
    XrNegotiateLoaderInfo loader_info{};
    loader_info.structType         = XR_LOADER_INTERFACE_STRUCT_LOADER_INFO;
    loader_info.structVersion      = XR_LOADER_INFO_STRUCT_VERSION;
    loader_info.structSize         = sizeof(XrNegotiateLoaderInfo);
    loader_info.minInterfaceVersion = 1;
    loader_info.maxInterfaceVersion = XR_CURRENT_LOADER_API_LAYER_VERSION;
    loader_info.minApiVersion       = XR_MAKE_VERSION(1, 0, 0);
    loader_info.maxApiVersion       = XR_MAKE_VERSION(1, 0, 0xFFF);

    XrNegotiateApiLayerRequest req{};
    req.structType    = XR_LOADER_INTERFACE_STRUCT_API_LAYER_REQUEST;
    req.structVersion = XR_API_LAYER_INFO_STRUCT_VERSION;
    req.structSize    = sizeof(XrNegotiateApiLayerRequest);

    check(negotiate(&loader_info, HALOVR_LAYER_NAME, &req) == XR_SUCCESS, "negotiation succeeds");
    check(req.getInstanceProcAddr    != nullptr, "negotiation returns a getInstanceProcAddr");
    check(req.createApiLayerInstance != nullptr, "negotiation returns a createApiLayerInstance");
    check(req.layerInterfaceVersion  == XR_CURRENT_LOADER_API_LAYER_VERSION,
          "negotiation reports the loader interface version it was asked for");

    // Negotiation must REFUSE a malformed or out-of-range request rather than filling it in. A layer
    // that answers a struct it does not understand is how a loader ends up calling a garbage
    // pointer -- the exact failure mode CLAUDE.md records for LuaVR.
    {
        XrNegotiateLoaderInfo bad = loader_info;
        bad.structSize = sizeof(XrNegotiateLoaderInfo) + 8;
        XrNegotiateApiLayerRequest r2 = req;
        check(negotiate(&bad, HALOVR_LAYER_NAME, &r2) != XR_SUCCESS,
              "negotiation refuses a loader info of the wrong size");

        XrNegotiateLoaderInfo future = loader_info;
        future.minInterfaceVersion = XR_CURRENT_LOADER_API_LAYER_VERSION + 1;
        future.maxInterfaceVersion = XR_CURRENT_LOADER_API_LAYER_VERSION + 2;
        check(negotiate(&future, HALOVR_LAYER_NAME, &r2) != XR_SUCCESS,
              "negotiation refuses an interface version it does not implement");

        check(negotiate(&loader_info, "XR_APILAYER_SOMEONE_else", &r2) != XR_SUCCESS,
              "negotiation refuses a request for a different layer name");
    }

    // ---- instance creation, with our stub as the chain below -----------------------------------
    XrApiLayerNextInfo next_info{};
    next_info.structType    = XR_LOADER_INTERFACE_STRUCT_API_LAYER_NEXT_INFO;
    next_info.structVersion = XR_API_LAYER_NEXT_INFO_STRUCT_VERSION;
    next_info.structSize    = sizeof(XrApiLayerNextInfo);
    strcpy_s(next_info.layerName, HALOVR_LAYER_NAME);
    next_info.nextGetInstanceProcAddr    = stub::gipa;
    next_info.nextCreateApiLayerInstance = stub::create_api_layer_instance;
    next_info.next = nullptr;

    XrApiLayerCreateInfo create{};
    create.structType    = XR_LOADER_INTERFACE_STRUCT_API_LAYER_CREATE_INFO;
    create.structVersion = XR_API_LAYER_CREATE_INFO_STRUCT_VERSION;
    create.structSize    = sizeof(XrApiLayerCreateInfo);
    create.loaderInstance = nullptr;
    create.nextInfo       = &next_info;

    XrInstanceCreateInfo ici{XR_TYPE_INSTANCE_CREATE_INFO};
    strcpy_s(ici.applicationInfo.applicationName, "LayerSelfTest");
    ici.applicationInfo.apiVersion = XR_CURRENT_API_VERSION;

    XrInstance instance = XR_NULL_HANDLE;
    check(req.createApiLayerInstance(&ici, &create, &instance) == XR_SUCCESS,
          "createApiLayerInstance succeeds");
    check(instance == stub::kInstance, "the instance came from the chain below, unchanged");

    // A malformed create-info must be refused, not dereferenced.
    {
        XrApiLayerCreateInfo bad = create;
        bad.nextInfo = nullptr;
        XrInstance dummy = XR_NULL_HANDLE;
        check(req.createApiLayerInstance(&ici, &bad, &dummy) != XR_SUCCESS,
              "createApiLayerInstance refuses a create-info with no nextInfo");
    }

    // ---- dispatch ------------------------------------------------------------------------------
    PFN_xrVoidFunction fn = nullptr;
    check(req.getInstanceProcAddr(instance, "xrEndFrame", &fn) == XR_SUCCESS && fn != nullptr,
          "xrEndFrame resolves through the layer");
    auto layer_end_frame = (PFN_xrEndFrame)fn;

    PFN_xrVoidFunction passthrough = nullptr;
    req.getInstanceProcAddr(instance, "xrRequestExitSession", &passthrough);
    check(passthrough == (PFN_xrVoidFunction)stub::request_exit_session,
          "an unwrapped function passes straight through to the chain below");

    if (gated_mode) {
        // THE WHOLE POINT OF THIS MODE. In a process that is not the game the layer must be
        // indistinguishable from not being installed: no wrapping, no API, nothing.
        check(layer_end_frame == (PFN_xrEndFrame)stub::end_frame,
              "GATED: xrEndFrame is NOT wrapped - the chain below is returned verbatim");
        check(get_api(HALOVR_LAYER_ABI_VERSION) == nullptr,
              "GATED: halovr_layer_get_api refuses, so the plugin cannot arm a layer that is inert");
        PFN_xrVoidFunction gated_rel = nullptr, gated_cs = nullptr;
        req.getInstanceProcAddr(instance, "xrReleaseSwapchainImage", &gated_rel);
        req.getInstanceProcAddr(instance, "xrCreateSwapchain", &gated_cs);
        check(gated_rel == (PFN_xrVoidFunction)stub::release_swapchain_image &&
              gated_cs == (PFN_xrVoidFunction)stub::create_swapchain,
              "GATED: the swapchain functions are NOT wrapped either");
        PFN_xrVoidFunction gated_crs = nullptr, gated_dsp = nullptr;
        req.getInstanceProcAddr(instance, "xrCreateReferenceSpace", &gated_crs);
        req.getInstanceProcAddr(instance, "xrDestroySpace", &gated_dsp);
        check(gated_crs == (PFN_xrVoidFunction)stub::create_reference_space &&
              gated_dsp == (PFN_xrVoidFunction)stub::destroy_space,
              "GATED: the space functions are NOT wrapped either");

        printf("----------------------------------------------------------------\n");
        printf("%d checks, %d failures\n", g_checks, g_failures);
        return g_failures == 0 ? 0 : 1;
    }

    check(layer_end_frame != (PFN_xrEndFrame)stub::end_frame,
          "ACTIVE: xrEndFrame IS wrapped by the layer");

    // ---- the bridge API ------------------------------------------------------------------------
    check(get_api(HALOVR_LAYER_ABI_VERSION + 1000) == nullptr,
          "get_api REFUSES an ABI version it does not implement (no silent adaptation)");

    const HaloVrLayerApi* api = get_api(HALOVR_LAYER_ABI_VERSION);
    check(api != nullptr, "get_api returns the API for the matching ABI version");
    if (api == nullptr) return 1;

    check(api->struct_size == sizeof(HaloVrLayerApi), "struct_size matches the header both sides use");
    check(api->abi_version == HALOVR_LAYER_ABI_VERSION, "abi_version matches");
    check(api->get_instance() == stub::kInstance, "get_instance reports the live instance");
    check(api->get_proc("xrEndFrame") == (PFN_xrVoidFunction)stub::end_frame,
          "get_proc resolves BELOW the layer - the plugin never re-enters our own xrEndFrame");
    check(api->get_proc("xrNoSuchFunction") == nullptr, "get_proc returns null for an unknown name");

    // ---- session tracking ----------------------------------------------------------------------
    PFN_xrVoidFunction cs = nullptr;
    req.getInstanceProcAddr(instance, "xrCreateSession", &cs);
    XrSession session = XR_NULL_HANDLE;
    XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO};
    ((PFN_xrCreateSession)cs)(instance, &sci, &session);
    check(api->get_session() == stub::kSession, "the layer captures the session at xrCreateSession");

    // ---- the frame path ------------------------------------------------------------------------
    XrCompositionLayerProjection app_layer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    const XrCompositionLayerBaseHeader* app_layers[1] = {
        (const XrCompositionLayerBaseHeader*)&app_layer
    };

    // (a) no callback registered -> the application's frame goes through untouched.
    stub::reset();
    {
        XrFrameEndInfo f = make_frame(app_layers, 1);
        check(layer_end_frame(session, &f) == XR_SUCCESS, "unarmed: xrEndFrame succeeds");
        check(stub::last_layer_count == 1, "unarmed: the runtime sees the application's frame unchanged");
    }
    const uint64_t frames_after_a = api->frames_seen();
    check(frames_after_a >= 1, "frames_seen counts calls that reached the layer");
    check(api->layers_appended() == 0, "layers_appended stays 0 while nothing is registered");

    // (b) armed with two quads -> the runtime must receive three layers, OURS LAST.
    int user_marker = 42;
    check(api->set_end_frame_callback(plugin::on_end_frame, &user_marker) == 1,
          "the callback registers");
    plugin::g_quads_to_emit = 2;
    plugin::g_overclaim     = 0;
    stub::reset();
    {
        XrFrameEndInfo f = make_frame(app_layers, 1);
        check(layer_end_frame(session, &f) == XR_SUCCESS, "armed: xrEndFrame succeeds");
        check(plugin::g_callback_hits == 1, "armed: the plugin callback ran");
        check(plugin::g_seen_user == &user_marker, "armed: the user pointer arrived intact");
        check(stub::last_layer_count == 3, "armed: THE RUNTIME RECEIVED 3 LAYERS (1 app + 2 ours)");
        check(stub::last_layers[0] == app_layers[0],
              "armed: the application's own layer is still first");
        check(stub::last_layers[1] == (const XrCompositionLayerBaseHeader*)&plugin::g_quads[0] &&
              stub::last_layers[2] == (const XrCompositionLayerBaseHeader*)&plugin::g_quads[1],
              "armed: ours are appended LAST, therefore topmost");
        check(api->layers_appended() == 1, "armed: layers_appended moved");
    }

    // (c) FAIL OPEN. The runtime rejects the frame that contains our layers; the layer must retry
    //     with the application's original list rather than dropping the player's frame.
    stub::reset();
    stub::next_end_frame_result = XR_ERROR_LAYER_INVALID;
    {
        XrFrameEndInfo f = make_frame(app_layers, 1);
        const XrResult r = layer_end_frame(session, &f);
        check(r == XR_SUCCESS, "fail-open: the frame still succeeds after the runtime rejected ours");
        check(stub::end_frame_calls == 2, "fail-open: the layer retried");
        check(stub::last_layer_count == 1, "fail-open: the retry carried the application's frame ONLY");
    }

    // (d) a callback that overclaims must have its whole batch discarded, not clamped.
    plugin::g_quads_to_emit = 2;
    plugin::g_overclaim     = HALOVR_LAYER_MAX_EXTRA_LAYERS;    // returns far more than it wrote
    stub::reset();
    {
        XrFrameEndInfo f = make_frame(app_layers, 1);
        check(layer_end_frame(session, &f) == XR_SUCCESS, "overclaim: the frame still succeeds");
        check(stub::last_layer_count == 1,
              "overclaim: the batch is DISCARDED - the runtime sees the untouched frame");
    }
    plugin::g_overclaim = 0;

    // (e) clearing the callback must actually stop the calls.
    const int hits_before = plugin::g_callback_hits;
    check(api->set_end_frame_callback(nullptr, nullptr) == 1, "the callback clears");
    stub::reset();
    {
        XrFrameEndInfo f = make_frame(app_layers, 1);
        layer_end_frame(session, &f);
        check(plugin::g_callback_hits == hits_before, "cleared: the plugin callback no longer runs");
        check(stub::last_layer_count == 1, "cleared: the runtime sees the untouched frame again");
    }

    // (f) THE SWAPCHAIN RELEASE ORDER (swapchain_info): which eye image was released first for a submit.
    {
        PFN_xrVoidFunction f_cs = nullptr, f_ds = nullptr, f_rel = nullptr;
        req.getInstanceProcAddr(instance, "xrCreateSwapchain", &f_cs);
        req.getInstanceProcAddr(instance, "xrDestroySwapchain", &f_ds);
        req.getInstanceProcAddr(instance, "xrReleaseSwapchainImage", &f_rel);
        check(f_rel != nullptr && f_rel != (PFN_xrVoidFunction)stub::release_swapchain_image,
              "ACTIVE: xrReleaseSwapchainImage IS wrapped by the layer");
        check(api->get_proc("xrReleaseSwapchainImage") == (PFN_xrVoidFunction)stub::release_swapchain_image,
              "get_proc's xrReleaseSwapchainImage is BELOW the layer: the plugin's own releases are not counted");
        auto sc_create = (PFN_xrCreateSwapchain)f_cs;
        auto sc_destroy = (PFN_xrDestroySwapchain)f_ds;
        auto sc_release = (PFN_xrReleaseSwapchainImage)f_rel;
        XrSwapchainCreateInfo ci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        XrSwapchain left = XR_NULL_HANDLE, right = XR_NULL_HANDLE;
        ci.width = 1800; ci.height = 1900;
        sc_create(session, &ci, &left);
        ci.width = 1700; ci.height = 1800;
        sc_create(session, &ci, &right);
        uint32_t w = 0, h = 0;
        uint64_t sl = 0, sr = 0, mark = 0, mark2 = 0;
        check(api->swapchain_info(left, &w, &h, &sl, &mark) == 1 && w == 1800 && h == 1900 && sl == 0,
              "swapchain_info knows a created swapchain and its size; never released = seq 0");
        XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        // Frame 1: left released first (a left-eye frame under AFW: rendered eye, then the warper's).
        sc_release(left, &ri);
        sc_release(right, &ri);
        api->swapchain_info(left, nullptr, nullptr, &sl, &mark);
        api->swapchain_info(right, nullptr, nullptr, &sr, &mark2);
        check(sl > mark && sr > mark && sl < sr, "frame 1: both released since the mark, left first");
        stub::reset();
        XrFrameEndInfo f = make_frame(app_layers, 1);
        layer_end_frame(session, &f);
        api->swapchain_info(left, nullptr, nullptr, &sl, &mark);
        api->swapchain_info(right, nullptr, nullptr, &sr, &mark2);
        check(sl <= mark && sr <= mark, "after xrEndFrame the mark passes both: neither belongs to the next submit");
        // Frame 2: right first.
        sc_release(right, &ri);
        sc_release(left, &ri);
        api->swapchain_info(left, nullptr, nullptr, &sl, &mark);
        api->swapchain_info(right, nullptr, nullptr, &sr, &mark2);
        check(sl > mark && sr > mark && sr < sl, "frame 2: right released first");
        // A failed release is not counted.
        const uint64_t before = sl;
        stub::fail_release_of = (uintptr_t)left;
        check(sc_release(left, &ri) != XR_SUCCESS, "a failed release returns the runtime's error untouched");
        stub::fail_release_of = 0;
        api->swapchain_info(left, nullptr, nullptr, &sl, &mark);
        check(sl == before, "a failed release does not move the swapchain's seq");
        check(api->swapchain_info((XrSwapchain)(uintptr_t)0xDEAD0, &w, &h, &sl, &mark) == 0,
              "an unknown swapchain answers 0");
        sc_destroy(left);
        check(api->swapchain_info(left, &w, &h, &sl, &mark) == 0, "a destroyed swapchain is forgotten");
        sc_destroy(right);
    }

    // (h) THE CUTSCENE SCREEN STAYS (set_mono_stay). In mode 6 the movie quad, and a quad the application
    // submits in a view space, are placed once from the head as it was and then do not follow it.
    {
        PFN_xrVoidFunction f_crs = nullptr, f_dsp = nullptr;
        req.getInstanceProcAddr(instance, "xrCreateReferenceSpace", &f_crs);
        req.getInstanceProcAddr(instance, "xrDestroySpace", &f_dsp);
        check(f_crs != nullptr && f_crs != (PFN_xrVoidFunction)stub::create_reference_space,
              "ACTIVE: xrCreateReferenceSpace IS wrapped by the layer");
        XrReferenceSpaceCreateInfo rci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
        rci.poseInReferenceSpace.orientation.w = 1.f;
        XrSpace view = XR_NULL_HANDLE, stage = XR_NULL_HANDLE;
        rci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
        ((PFN_xrCreateReferenceSpace)f_crs)(session, &rci, &view);
        rci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
        ((PFN_xrCreateReferenceSpace)f_crs)(session, &rci, &stage);

        XrCompositionLayerProjectionView views[2];
        // Two eyes 64 mm apart around a head at (x, y, z), turned `yaw_deg` to the left of -Z and
        // pitched `pitch_deg` up.
        auto set_head = [&](float x, float y, float z, float yaw_deg, float pitch_deg) {
            const float hy = 0.5f * yaw_deg * 0.0174532925f, hp = 0.5f * pitch_deg * 0.0174532925f;
            // yaw about +Y, then pitch about the head's own right
            const XrQuaternionf q{ cosf(hy) * sinf(hp), sinf(hy) * cosf(hp), -sinf(hy) * sinf(hp), cosf(hy) * cosf(hp) };
            const float rx = cosf(2.f * hy), rz = -sinf(2.f * hy);   // the head's right
            for (int i = 0; i < 2; ++i) {
                views[i] = XrCompositionLayerProjectionView{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
                const float e = (i == 0) ? -0.032f : 0.032f;
                views[i].pose.position    = XrVector3f{ x + rx * e, y, z + rz * e };
                views[i].pose.orientation = q;
                views[i].fov = XrFovf{ -0.7853982f, 0.7853982f, 0.7853982f, -0.7853982f };
                views[i].subImage.imageRect.extent = {1800, 1900};
            }
        };
        XrCompositionLayerProjection proj{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        proj.space = stage; proj.viewCount = 2; proj.views = views;
        XrCompositionLayerQuad ui{XR_TYPE_COMPOSITION_LAYER_QUAD};          // rides the head, as UEVR's does
        ui.space = view; ui.pose.orientation.w = 1.f; ui.pose.position = XrVector3f{0.1f, -0.2f, -2.0f};
        ui.size = XrExtent2Df{2.f, 1.f};
        XrCompositionLayerQuad fixed_ui = ui;                               // already placed in the room
        fixed_ui.space = stage;
        const XrCompositionLayerBaseHeader* frame_layers[3] = {
            (const XrCompositionLayerBaseHeader*)&proj, (const XrCompositionLayerBaseHeader*)&ui,
            (const XrCompositionLayerBaseHeader*)&fixed_ui };
        auto near3 = [](const XrVector3f& a, float x, float y, float z) {
            return fabsf(a.x - x) < 1e-3f && fabsf(a.y - y) < 1e-3f && fabsf(a.z - z) < 1e-3f;
        };
        auto yaw90 = [](const XrQuaternionf& q) {   // a quarter turn to the left about +Y, nothing else
            return fabsf(q.x) < 1e-3f && fabsf(q.z) < 1e-3f && fabsf(q.y - 0.70711f) < 1e-3f && fabsf(q.w - 0.70711f) < 1e-3f;
        };
        XrTime t = 5000000000;
        auto submit = [&]() {
            stub::reset();
            XrFrameEndInfo f = make_frame(frame_layers, 3);
            f.displayTime = t;
            return layer_end_frame(session, &f);
        };

        api->set_mono_screen(2.0f, 1.0f);
        api->set_mono_place(0.f, 0.f);
        api->set_projection_mono(6);
        check(api->set_mono_stay(1) == 1, "set_mono_stay(1) is accepted");

        // A: the head at (1, 1.6, 2) facing -X and looking 30 degrees down. The screen is LEVEL.
        set_head(1.f, 1.6f, 2.f, 90.f, -30.f);
        check(submit() == XR_SUCCESS && stub::last_layer_count == 3 && stub::last_quad_count == 3,
              "stay: the runtime receives the movie quad and both UI quads");
        check(stub::last_quads[0].space == stage && near3(stub::last_quads[0].pose.position, -1.f, 1.6f, 2.f) &&
              yaw90(stub::last_quads[0].pose.orientation),
              "stay: the movie is 2 m in front of the head's heading, level, in the projection's space");
        check(stub::last_quads[1].space == stage && near3(stub::last_quads[1].pose.position, -1.f, 1.4f, 1.9f) &&
              yaw90(stub::last_quads[1].pose.orientation),
              "stay: the view-space quad is placed from the same anchor, its own offset kept");
        check(stub::last_layers[2] == (const XrCompositionLayerBaseHeader*)&fixed_ui,
              "stay: a quad that was not in a view space arrives untouched");

        // B: the head turns and steps aside. Nothing moves.
        t += 11000000;
        set_head(1.2f, 1.5f, 2.1f, 20.f, 10.f);
        submit();
        check(near3(stub::last_quads[0].pose.position, -1.f, 1.6f, 2.f) && yaw90(stub::last_quads[0].pose.orientation) &&
              near3(stub::last_quads[1].pose.position, -1.f, 1.4f, 1.9f) && stub::last_quads[1].space == stage,
              "stay: the head moved and turned; the movie and the subtitles stayed");

        // C: switched off inside the cutscene: both follow the head again, the UI quad as the app sent it.
        t += 11000000;
        api->set_mono_stay(0);
        set_head(1.2f, 1.5f, 2.1f, 0.f, 0.f);
        submit();
        check(near3(stub::last_quads[0].pose.position, 1.2f, 1.5f, 0.1f) &&
              stub::last_layers[1] == (const XrCompositionLayerBaseHeader*)&ui,
              "stay off: the movie follows the head and the view-space quad passes through");

        // D: back on within the same cutscene: the place it had.
        t += 11000000;
        api->set_mono_stay(1);
        submit();
        check(near3(stub::last_quads[0].pose.position, -1.f, 1.6f, 2.f),
              "stay back on in the same cutscene: the screen returns to where it was");

        // E: 1.2 s more than 0.7 m from the anchor: not yet. Past 1.5 s: placed again from the head.
        set_head(3.f, 1.6f, 2.f, 0.f, 0.f);
        t += 11000000; submit();
        for (int i = 0; i < 12; ++i) { t += 100000000; submit(); }
        check(near3(stub::last_quads[0].pose.position, -1.f, 1.6f, 2.f),
              "stay: 1.2 s away from the anchor does not move the screen");
        for (int i = 0; i < 4; ++i) { t += 100000000; submit(); }
        check(near3(stub::last_quads[0].pose.position, 3.f, 1.6f, 0.f),
              "stay: 1.6 s away from the anchor places the screen in front of the head again");

        // F: the next cutscene (no mode-6 frame for over half a second) is placed anew.
        t += 2000000000;
        set_head(0.f, 1.7f, 0.f, 90.f, 0.f);
        submit();
        check(near3(stub::last_quads[0].pose.position, -2.f, 1.7f, 0.f) && yaw90(stub::last_quads[0].pose.orientation),
              "stay: a new cutscene places the screen from the head as it is then");

        // G: a destroyed view space is forgotten; its handle no longer marks a quad as riding the head.
        ((PFN_xrDestroySpace)f_dsp)(view);
        t += 11000000;
        submit();
        check(stub::last_layers[1] == (const XrCompositionLayerBaseHeader*)&ui,
              "stay: a quad in a destroyed view space passes through");

        // H: out of the cutscene the frame is the application's own again.
        api->set_projection_mono(0);
        t += 11000000;
        submit();
        check(stub::last_layer_count == 3 && stub::last_layers[0] == (const XrCompositionLayerBaseHeader*)&proj &&
              stub::last_layers[1] == (const XrCompositionLayerBaseHeader*)&ui,
              "stay: with no cutscene mode the frame arrives unchanged");
        api->set_mono_stay(0);
        ((PFN_xrDestroySpace)f_dsp)(stage);
    }

    // (j) THE HUD'S TOP AND BOTTOM PARTS: the arithmetic, and what the layer does with it. Before (i), which ends
    // with the fade switched off for the session.
    {
        hud_split_arithmetic(&check);

        XrCompositionLayerProjectionView scene_views[2];
        for (XrCompositionLayerProjectionView& v : scene_views) {
            v = XrCompositionLayerProjectionView{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
            v.subImage.imageRect.extent = {1800, 1900};
        }
        XrCompositionLayerProjection scene{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        scene.viewCount = 2;
        scene.views     = scene_views;
        XrCompositionLayerQuad ui{XR_TYPE_COMPOSITION_LAYER_QUAD};
        ui.space         = (XrSpace)(uintptr_t)0x71;
        ui.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
        ui.subImage.swapchain        = (XrSwapchain)(uintptr_t)0x72;
        ui.subImage.imageRect.extent = {3840, 2160};
        ui.pose.orientation = {0.f, 0.f, 0.f, 1.f};
        ui.pose.position    = {0.f, 0.f, -2.43f};
        ui.size             = {3.5556f, 2.0f};
        XrCompositionLayerQuad one_eye = ui;
        one_eye.eyeVisibility = XR_EYE_VISIBILITY_LEFT;
        XrCompositionLayerQuad menu_quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
        menu_quad.size = {1.f, 1.f};
        XrCompositionLayerCylinderKHR cyl{XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR};
        const auto* sc = (const XrCompositionLayerBaseHeader*)&scene;
        const auto* ub = (const XrCompositionLayerBaseHeader*)&ui;
        const auto* mb = (const XrCompositionLayerBaseHeader*)&menu_quad;
        const XrCompositionLayerBaseHeader* usual[3]    = { sc, ub, mb };
        const XrCompositionLayerBaseHeader* curved[3]   = { sc, (const XrCompositionLayerBaseHeader*)&cyl, mb };
        const XrCompositionLayerBaseHeader* per_eye[3]  = { sc, (const XrCompositionLayerBaseHeader*)&one_eye, mb };
        const XrCompositionLayerBaseHeader* no_scene[2] = { ub, mb };
        auto submit = [&](const XrCompositionLayerBaseHeader** list, uint32_t n) {
            stub::end_frame_calls = 0;
            XrFrameEndInfo f = make_frame(list, n);
            return layer_end_frame(session, &f);
        };
        auto untouched = [&](const XrCompositionLayerBaseHeader** list, uint32_t n) {
            if (stub::last_layer_count != n) return false;
            for (uint32_t i = 0; i < n; ++i) if (stub::last_layers[i] != list[i]) return false;
            return true;
        };
        auto ask = [&](int frames, float top, float bottom, int flags) {
            return api->set_hud_split(frames, top, bottom, 0.31f, 0.725f, flags);
        };
        // Frames 20 ms apart until the heights have arrived.
        auto settle = [&](float top, float bottom, int flags) {
            for (int i = 0; i < 20; ++i) { ask(3, top, bottom, flags); submit(usual, 3); Sleep(20); }
        };
        auto is_parked = [](const XrCompositionLayerQuad& q) { return q.size.width < 0.01f && q.pose.position.y < -10.f; };
        auto near_f    = [](float a, float b) { return std::fabs(a - b) < 1e-3f; };
        constexpr int kShow = HALOVR_HUD_SPLIT_SHOW, kKeep = HALOVR_HUD_SPLIT_KEEP_PLACES;

        stub::reset();
        submit(usual, 3);
        check(untouched(usual, 3), "hud split: never armed = the frame arrives unchanged");
        check(ask(3, 0.f, 0.f, kShow) == 1, "set_hud_split is accepted");
        submit(usual, 3);
        check(stub::last_layer_count == 5 && stub::last_layers[0] == sc && stub::last_layers[4] == mb &&
              stub::last_quads[0].subImage.imageRect.extent.height == 896 &&
              stub::last_quads[1].subImage.imageRect.offset.y == 0 &&
              stub::last_quads[2].subImage.imageRect.offset.y == 1566,
              "hud split: the 2D layer becomes middle, top, bottom, between the scene and UEVR's menu");
        submit(usual, 3);
        submit(usual, 3);
        check(stub::last_layer_count == 5, "hud split: armed for three frames at most: the third has it");
        submit(usual, 3);
        check(untouched(usual, 3), "hud split: ...and the fourth does not, with nobody disarming it");

        // The upper edge of the top part, found by its rows: its place depends on the fillers being there.
        auto top_edge = [] {
            for (uint32_t i = 0; i < stub::last_quad_count; ++i) {
                const XrCompositionLayerQuad& q = stub::last_quads[i];
                if (q.subImage.imageRect.offset.y == 0 && q.subImage.imageRect.extent.height == 670)
                    return q.pose.position.y + q.size.height / 2;
            }
            return -99.f;
        };
        Sleep(120);
        ask(3, 0.1f, -0.1f, kShow);
        submit(usual, 3);
        check(near_f(top_edge(), 1.0f), "hud split: the first frame after a pause moves nothing, however long it was");
        api->set_projection_mono(4);
        submit(usual, 3);
        Sleep(120);
        api->set_projection_mono(0);
        ask(3, 0.1f, -0.1f, kShow);
        submit(usual, 3);
        check(near_f(top_edge(), 1.0f), "hud split: ...nor the first after a flat cutscene");
        Sleep(20);
        ask(3, 0.1f, -0.1f, kShow);
        submit(usual, 3);
        check(top_edge() > 1.01f && top_edge() < 1.15f, "hud split: a height does not jump");
        settle(0.1f, -0.1f, kShow);
        check(stub::last_layer_count == 7 && near_f(stub::last_quads[3].pose.position.y + stub::last_quads[3].size.height / 2, 1.2f) &&
              near_f(stub::last_quads[4].pose.position.y - stub::last_quads[4].size.height / 2, -1.2f),
              "hud split: ...it arrives, with a filler for each gap under the two parts");
        ask(3, 0.1f, -0.1f, 0);
        submit(usual, 3);
        check(stub::last_layer_count == 7, "hud split: no longer shown = the parts slide home first");
        settle(0.1f, -0.1f, 0);
        check(untouched(usual, 3), "hud split: ...then the application's own quad is back");

        // Places kept: the same list whether the parts show or not.
        settle(0.1f, -0.1f, kShow | kKeep);
        bool same = stub::last_layer_count == 8 && stub::last_layers[7] == mb && is_parked(stub::last_quads[5]) &&
                    !is_parked(stub::last_quads[0]) && !is_parked(stub::last_quads[1]);
        XrRect2Di shown_rect[6];
        for (int i = 0; i < 6; ++i) shown_rect[i] = stub::last_quads[i].subImage.imageRect;
        check(same, "hud split, places kept: five parts and the whole picture, parked");
        settle(0.1f, -0.1f, kKeep);
        same = stub::last_layer_count == 8 && stub::last_layers[6] == ub && stub::last_layers[7] == mb;
        for (int i = 0; i < 6; ++i) {
            same = same && memcmp(&shown_rect[i], &stub::last_quads[i].subImage.imageRect, sizeof(XrRect2Di)) == 0 &&
                   (i == 5 || is_parked(stub::last_quads[i]));
        }
        check(same, "hud split, places kept: in one piece the list is the same, place for place, and the parts are parked");
        api->set_projection_mono(7);
        ask(3, 0.1f, -0.1f, kShow | kKeep);
        submit(usual, 3);
        same = stub::last_quad_count == 5;
        for (uint32_t i = 0; i < stub::last_quad_count; ++i) same = same && is_parked(stub::last_quads[i]);
        check(same, "hud split, places kept: an Aim Frame frame holds the five places and shows none");
        ask(3, 0.1f, -0.1f, kShow);
        submit(usual, 3);
        check(stub::last_quad_count == 0, "hud split: ...and nothing without places to keep");
        api->set_projection_mono(4);
        ask(3, 0.1f, -0.1f, kShow | kKeep);
        submit(usual, 3);
        check(stub::last_quad_count == 2 && stub::last_layers[0] == ub, "hud split: not in a flat cutscene mode");
        api->set_projection_mono(0);

        // The view fade comes with every hitch; the caller says when the picture must be whole for it.
        constexpr int kWhole = HALOVR_HUD_SPLIT_WHOLE;
        settle(0.1f, -0.1f, kShow);
        api->set_view_fade(3, 0, 0.f);
        ask(3, 0.1f, -0.1f, kShow);
        submit(usual, 3);
        check(stub::last_layer_count == 11 && stub::last_layers[10] == mb && stub::last_quads[0].size.width == halovr_fade::kFar &&
              stub::last_quads[4].subImage.imageRect.extent.height == 896,
              "hud split: the view fade of a hitch goes under the parts, which stay");
        ask(3, 0.1f, -0.1f, kWhole);
        submit(usual, 3);
        check(stub::last_layer_count == 7 && stub::last_layers[5] == ub, "hud split: under a black screen the picture is whole, at once");
        api->set_view_fade(0, 0, 0.f);
        ask(3, 0.1f, -0.1f, kShow);
        submit(usual, 3);
        check(stub::last_layer_count == 7 && near_f(top_edge(), 1.2f), "hud split: ...and afterwards the heights are back at once");
        ask(3, 0.1f, -0.1f, kWhole);
        submit(usual, 3);
        ask(3, 0.1f, -0.1f, 0);
        submit(usual, 3);
        check(untouched(usual, 3), "hud split: ...but a menu that follows shows no parts sliding home");
        settle(0.1f, -0.1f, kShow | kKeep);
        ask(3, 0.1f, -0.1f, kWhole | kKeep);
        submit(usual, 3);
        check(stub::last_layer_count == 8 && stub::last_layers[6] == ub && is_parked(stub::last_quads[0]) && is_parked(stub::last_quads[4]),
              "hud split, places kept: whole under a black screen, with the parts parked in their places");

        ask(3, 0.1f, -0.1f, kShow | kKeep);
        submit(curved, 3);
        check(untouched(curved, 3), "hud split: a 2D layer on a cylinder is left alone, and the menu's quad is not mistaken for it");
        submit(per_eye, 3);
        check(untouched(per_eye, 3), "hud split: a 2D layer per eye is left alone");
        submit(no_scene, 2);
        check(untouched(no_scene, 2), "hud split: a frame without a scene is left alone");
        const XrCompositionLayerBaseHeader* full[62];
        for (const XrCompositionLayerBaseHeader*& p : full) p = ub;
        full[0] = sc;
        ask(3, 0.1f, -0.1f, kShow);
        submit(full, 62);
        check(untouched(full, 62), "hud split: a frame without room for the parts is left alone");

        for (int i = 0; i < 2; ++i) {
            ask(3, 0.1f, -0.1f, kShow);
            stub::next_end_frame_result = XR_ERROR_LAYER_INVALID;
            check(submit(usual, 3) == XR_SUCCESS && stub::end_frame_calls == 2 && untouched(usual, 3),
                  "hud split: a refused frame is sent again as the application's own");
        }
        ask(3, 0.1f, -0.1f, kShow);
        submit(usual, 3);
        check(stub::last_layer_count > 3, "hud split: two refusals do not end it, and a good frame clears them");
        for (int i = 0; i < 3; ++i) {
            check(ask(3, 0.1f, -0.1f, kShow) == 1, "hud split: still accepted");
            stub::next_end_frame_result = XR_ERROR_LAYER_INVALID;
            submit(usual, 3);
        }
        check(ask(3, 0.1f, -0.1f, kShow) == -1, "hud split: three refusals in a row switch it off for the session");
        submit(usual, 3);
        check(untouched(usual, 3) && stub::end_frame_calls == 1, "hud split: ...and frames go out unchanged, once");
        stub::reset();
    }

    // (i) BLACK SCREENS AND FADES OVER THE WHOLE VIEW: when the four quads may be asked for (the gate, plain
    // arithmetic), where they go (the geometry), and what the layer does with them.
    {
        using halo::ViewFadeCause;
        using halo::ViewFadeGate;
        using halo::ViewFadeInputs;
        using halo::ViewFadeLoad;
        auto at = [](ViewFadeInputs in, long long now) { in.now_ms = now; return ViewFadeGate{}.step(in); };
        ViewFadeInputs play;
        play.ready = true; play.after_ms = 10000; play.beat_ms = 5000;

        { ViewFadeInputs in;
          check(at(in, 50000).cause == ViewFadeCause::None, "gate: no heartbeat yet = off");
          in.beat_ms = 1000;
          check(at(in, 50000).cause == ViewFadeCause::None, "gate: a stall before the game has a player = off"); }
        { ViewFadeInputs in = play;
          check(at(in, 5000).cause == ViewFadeCause::None && at(in, 5100).cause == ViewFadeCause::None,
                "gate: up to 100 ms without a tick in play = off");
          const auto a = at(in, 5101);
          check(a.cause == ViewFadeCause::Stall && !a.hide_world_quads, "gate: past 100 ms = on, our own quads stay");
          check(at(in, 5251).hide_world_quads, "gate: past 250 ms our world quads go");
          in.fade = true;
          check(at(in, 5000).cause == ViewFadeCause::Fade, "gate: the game's fade value = on");
          in.menu = true;
          check(at(in, 5250).cause == ViewFadeCause::None, "gate: ...not with a menu open");
          check(at(in, 5251).cause == ViewFadeCause::Stall, "gate: with a menu open a stall counts from 250 ms");
          in.menu = false; in.frontend = true;
          check(at(in, 5500).cause == ViewFadeCause::None && at(in, 5501).cause == ViewFadeCause::Stall,
                "gate: at the main menu from 500 ms");
          in.cutscene = true;
          const auto b = at(in, 9000);
          check(b.cause == ViewFadeCause::None && !b.hide_world_quads, "gate: a flat cutscene = off, whatever else");
          in.forced = true;
          check(at(in, 9000).cause == ViewFadeCause::Forced, "gate: forced = on"); }
        { ViewFadeInputs in = play;
          in.load_ms = 5000;
          check(at(in, 5000).cause == ViewFadeCause::AfterStall, "gate: after a load = on");
          in.beat_ms = 14999;
          check(at(in, 14999).cause == ViewFadeCause::AfterStall, "gate: ...for the time set");
          in.beat_ms = 15000;
          check(at(in, 15000).cause == ViewFadeCause::None, "gate: ...and not longer");
          in.beat_ms = 6000; in.menu = true;
          check(at(in, 6000).cause == ViewFadeCause::None, "gate: a menu opened after a load = off"); }
        { ViewFadeInputs in = play;   // the tail: here with a tick on every frame
          auto run = [&in](ViewFadeGate& g, long long now) { in.now_ms = in.beat_ms = now; return g.step(in).cause; };
          ViewFadeGate g;
          in.fade = true;  run(g, 6000);
          in.fade = false;
          check(run(g, 6010) == ViewFadeCause::Fade && run(g, 6499) == ViewFadeCause::Fade, "tail: stays on when the fade ends");
          check(run(g, 6500) == ViewFadeCause::None && run(g, 6510) == ViewFadeCause::None,
                "tail: for half a second, however many frames it was on in");
          in.fade = true;  run(g, 7000);
          in.fade = false; in.menu = true;
          check(run(g, 7010) == ViewFadeCause::None, "tail: a menu opened ends it");
          in.menu = false;
          check(run(g, 7020) == ViewFadeCause::None, "tail: ...for good");
          in.load_ms = 8000; in.after_ms = 1000; run(g, 8990);
          in.load_ms = 0;
          check(run(g, 9000) == ViewFadeCause::AfterStall && run(g, 9490) == ViewFadeCause::None, "tail: after a load's time too");
          in.now_ms = 9690; in.beat_ms = 9490;
          check(g.step(in).cause == ViewFadeCause::Stall && run(g, 9700) == ViewFadeCause::None, "tail: none after a hitch");
          in.now_ms = 9960; in.beat_ms = 9700;
          check(g.step(in).cause == ViewFadeCause::Stall && run(g, 9970) == ViewFadeCause::Stall, "tail: after a real stop, on");
          in.forced = true;  run(g, 11000);
          in.forced = false;
          check(run(g, 11010) == ViewFadeCause::None, "tail: none after viewfadegate=0"); }
        { ViewFadeInputs in = play;   // black, when the four quads may overlap without a line showing
          check(!at(in, 5200).black, "black: not in a hitch");
          check(at(in, 5300).black, "black: a load");
          in.level = 0.5f;
          check(!at(in, 5300).black, "black: not when it stopped the game half way through a fade");
          in.fade = true;
          check(!at(in, 5000).black, "black: not half way through a fade");
          in.level = 0.96f;
          check(at(in, 5000).black, "black: a fade that has nearly closed");
          in.level = 1.f; in.menu = true;
          check(!at(in, 5000).black, "black: not when nothing is spread at all");
          in = play; in.load_ms = 5000;
          check(at(in, 5000).black, "black: after a load, while no fade has begun");
          in.level = 0.3f; in.fade = true;
          check(!at(in, 5000).black, "black: ...and not once one has"); }
        { ViewFadeLoad l;
          l.ran(2000, 999);
          check(l.ended() == 0, "load: a stall under a second is not one");
          l.ran(5000, 3000);
          check(l.ended() == 5000, "load: a longer one is");
          for (long long t = 5200; t < 15000; t += 200) l.ran(t, 200);
          check(l.ended() == 5000, "load: hitches after it do not extend its time");
          l.ran(9000, 1000);
          check(l.ended() == 9000, "load: a second load does");
          l.fade(0.f);
          check(l.ended() == 9000, "load: no fade seen = its time stands");
          l.fade(1.f); l.fade(0.f);
          check(l.ended() == 9000, "load: a value held at 1 and then dropped is not a fade that ran");
          l.fade(1.f); l.fade(0.6f); l.fade(0.01f);
          check(l.ended() == 9000, "load: a fade still running keeps it");
          l.fade(0.f);
          check(l.ended() == 0, "load: a fade that has run out ends it");
          l.ran(30000, 2000);
          l.fade(0.f);
          check(l.ended() == 30000, "load: the next load starts over"); }

        auto near_f = [](float a, float b) { return std::fabs(a - b) < 1e-3f; };
        XrCompositionLayerProjectionView scene_views[2];
        for (XrCompositionLayerProjectionView& v : scene_views) {
            v = XrCompositionLayerProjectionView{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
            v.subImage.imageRect.extent = {1800, 1900};
        }
        XrCompositionLayerProjection scene{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        scene.viewCount = 2;
        scene.views     = scene_views;
        XrCompositionLayerQuad ui{XR_TYPE_COMPOSITION_LAYER_QUAD};
        ui.layerFlags    = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
        ui.space         = (XrSpace)(uintptr_t)0x51;
        ui.eyeVisibility = XR_EYE_VISIBILITY_LEFT;
        ui.subImage.swapchain        = (XrSwapchain)(uintptr_t)0x52;
        ui.subImage.imageRect.extent = {1920, 1080};
        ui.pose.orientation = {0.f, 0.f, 0.f, 1.f};
        ui.pose.position    = {0.f, 1.5f, -2.f};
        ui.size             = {3.2f, 1.8f};

        XrCompositionLayerQuad q[4];
        const float laps[] = { 0.005f, 0.f };
        for (const float lap : laps) {
            check(halovr_fade::build_frame(ui, 0, lap, q), "fade frame: built from a UI quad");
            check(near_f(q[0].pose.position.x + q[0].size.width / 2, -1.6f + lap) &&
                  near_f(q[1].pose.position.x - q[1].size.width / 2,  1.6f - lap) &&
                  near_f(q[2].pose.position.y - q[2].size.height / 2, 1.5f + 0.9f - lap) &&
                  near_f(q[3].pose.position.y + q[3].size.height / 2, 1.5f - 0.9f + lap),
                  "fade frame: every side reaches the lap under the picture's rim (0 = its edge), no further");
            check(q[0].size.height > 2.f * halovr_fade::kFar && near_f(q[2].size.width, 3.2f) &&
                  near_f(q[0].pose.position.x + q[0].size.width / 2, q[2].pose.position.x - q[2].size.width / 2 + lap) &&
                  near_f(q[1].pose.position.x - q[1].size.width / 2, q[3].pose.position.x + q[3].size.width / 2 - lap) &&
                  near_f(q[0].pose.position.z, -2.f) && near_f(q[2].pose.position.z, -2.f),
                  "fade frame: the sides cover the corners, the top and bottom overlap them by the lap (0 = they meet), all in one plane");
        }
        bool cloned = true;
        for (const XrCompositionLayerQuad& e : q) {
            cloned = cloned && e.next == nullptr && e.space == ui.space && e.layerFlags == ui.layerFlags &&
                     e.eyeVisibility == XR_EYE_VISIBILITY_BOTH && e.subImage.swapchain == ui.subImage.swapchain &&
                     e.subImage.imageRect.offset.x == 2 && e.subImage.imageRect.offset.y == 538 &&
                     e.subImage.imageRect.extent.width == 4 && e.subImage.imageRect.extent.height == 4;
        }
        check(cloned, "fade frame: the picture's own space, blending and image, both eyes, the left edge's middle");
        XrCompositionLayerQuad turned = ui;
        const float s45 = std::sqrt(0.5f);
        turned.pose.orientation = {0.f, s45, 0.f, s45};   // 90 degrees left: the picture's right is world -z
        halovr_fade::build_frame(turned, 0, 0.005f, q);
        check(near_f(q[1].pose.position.x, 0.f) && near_f(q[1].pose.position.z, -2.f - (1.6f + 30.f - 0.005f)) &&
              near_f(q[2].pose.position.y, 1.5f + 0.9f + 30.f - 0.005f),
              "fade frame: turns with the picture");
        XrRect2Di r{};
        const XrRect2Di part{{100, 50}, {200, 100}}, tiny{{7, 9}, {3, 2}}, none{{0, 0}, {0, 100}};
        check(halovr_fade::sample_rect(part, 1, &r) && r.offset.x == 294 && r.offset.y == 98 &&
              halovr_fade::sample_rect(part, 2, &r) && r.offset.x == 198 && r.offset.y == 52 &&
              halovr_fade::sample_rect(part, 3, &r) && r.offset.x == 198 && r.offset.y == 144,
              "fade frame: right, top and bottom samples, inside a picture that is part of its image");
        check(halovr_fade::sample_rect(tiny, 0, &r) && r.offset.x == 7 && r.offset.y == 9 &&
              r.extent.width == 3 && r.extent.height == 2 && !halovr_fade::sample_rect(none, 0, &r),
              "fade frame: a tiny picture is sampled whole, an empty one not at all");
        XrCompositionLayerQuad bad = ui;
        bad.size.width = 0.f;
        check(!halovr_fade::build_frame(bad, 0, 0.005f, q), "fade frame: a picture without a size builds nothing");
        bad = ui; bad.pose.position.x = NAN;
        check(!halovr_fade::build_frame(bad, 0, 0.005f, q), "fade frame: a pose that is not a number builds nothing");
        check(halovr_fade::build_frame(ui, 0, NAN, q) && near_f(q[1].pose.position.x - q[1].size.width / 2, 1.6f),
              "fade frame: a lap that is not a number is none");

        // THE LAYER.
        XrCompositionLayerQuad menu_quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
        XrCompositionLayerCylinderKHR cyl{XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR};
        const auto* sc = (const XrCompositionLayerBaseHeader*)&scene;
        const auto* ub = (const XrCompositionLayerBaseHeader*)&ui;
        const auto* mb = (const XrCompositionLayerBaseHeader*)&menu_quad;
        const auto* cb = (const XrCompositionLayerBaseHeader*)&cyl;
        const XrCompositionLayerBaseHeader* usual[3]    = { sc, ub, mb };
        const XrCompositionLayerBaseHeader* curved[3]   = { sc, cb, mb };
        const XrCompositionLayerBaseHeader* no_scene[1] = { ub };
        const XrCompositionLayerBaseHeader* no_ui[1]    = { sc };
        auto submit = [&](const XrCompositionLayerBaseHeader** list, uint32_t n) {
            stub::end_frame_calls = 0;
            XrFrameEndInfo f = make_frame(list, n);
            return layer_end_frame(session, &f);
        };
        auto untouched = [&](const XrCompositionLayerBaseHeader** list, uint32_t n) {
            if (stub::last_layer_count != n) return false;
            for (uint32_t i = 0; i < n; ++i) if (stub::last_layers[i] != list[i]) return false;
            return true;
        };
        stub::reset();
        submit(usual, 3);
        check(untouched(usual, 3), "fade: never armed = the frame arrives unchanged");
        check(api->set_view_fade(99, 0, 0.f) == 1, "set_view_fade is accepted");
        submit(usual, 3);
        check(stub::last_layer_count == 7 && stub::last_layers[0] == sc && stub::last_layers[5] == ub &&
              stub::last_layers[6] == mb, "fade: four quads between the scene and the 2D layer, the rest in order");
        check(stub::last_quads[0].size.width == halovr_fade::kFar && stub::last_quads[3].size.height == halovr_fade::kFar &&
              stub::last_quads[0].subImage.swapchain == ui.subImage.swapchain,
              "fade: ...and they are the 2D layer's");
        submit(usual, 3);
        submit(usual, 3);
        check(stub::last_layer_count == 7, "fade: armed for three frames at most: the third has it");
        submit(usual, 3);
        check(untouched(usual, 3), "fade: ...and the fourth does not, with nobody disarming it");
        api->set_view_fade(3, 0, 0.f);
        api->set_view_fade(0, 0, 0.f);
        submit(usual, 3);
        check(untouched(usual, 3), "fade: 0 disarms at once");

        api->set_view_fade(3, 0, 0.f);
        submit(curved, 3);
        check(untouched(curved, 3), "fade: a 2D layer on a cylinder is left alone, and the menu's quad is not mistaken for it");
        submit(no_scene, 1);
        check(untouched(no_scene, 1), "fade: a frame without a scene is left alone");
        submit(no_ui, 1);
        check(untouched(no_ui, 1), "fade: a frame without a 2D layer is left alone");
        api->set_projection_mono(4);
        api->set_view_fade(3, 0, 0.f);
        submit(usual, 3);
        bool far_quad = false;
        for (uint32_t i = 0; i < stub::last_quad_count; ++i) far_quad = far_quad || stub::last_quads[i].size.width == halovr_fade::kFar;
        check(!far_quad, "fade: not in a flat cutscene mode");
        api->set_projection_mono(0);

        const XrCompositionLayerBaseHeader* full[62];
        for (const XrCompositionLayerBaseHeader*& p : full) p = ub;
        full[0] = sc;
        api->set_view_fade(3, 0, 0.f);
        submit(full, 62);
        check(untouched(full, 62), "fade: a frame without room for four more is left alone");

        // Refused by the runtime: the frame goes out as the application's own, and three in a row end it.
        const XrResult refusals[] = { XR_ERROR_VALIDATION_FAILURE, XR_ERROR_POSE_INVALID };
        for (const XrResult refusal : refusals) {
            api->set_view_fade(3, 0, 0.f);
            stub::next_end_frame_result = refusal;
            check(submit(usual, 3) == XR_SUCCESS && stub::end_frame_calls == 2 && untouched(usual, 3),
                  "fade: a refused frame is sent again as the application's own");
        }
        api->set_view_fade(3, 0, 0.f);
        submit(usual, 3);
        check(stub::last_layer_count == 7, "fade: two refusals do not end it, and a good frame clears them");
        for (int i = 0; i < 3; ++i) {
            check(api->set_view_fade(3, 0, 0.f) == 1, "fade: still accepted");
            stub::next_end_frame_result = XR_ERROR_LAYER_INVALID;
            submit(usual, 3);
        }
        check(submit(usual, 3) == XR_SUCCESS && stub::end_frame_calls == 1, "fade: (a frame without it is sent once)");
        check(api->set_view_fade(3, 0, 0.f) == -1, "fade: three refusals in a row switch it off for the session");
        submit(usual, 3);
        check(untouched(usual, 3) && stub::end_frame_calls == 1, "fade: ...and frames go out unchanged, once");
        stub::reset();
    }

    // (g) UEVR'S VIRTUAL DESKTOP FIX: its dummy projection (2x4 per eye, first in the list) is left out
    // on SteamVR's runtime only, only with a real projection left, and kept when the plugin says so.
    {
        XrCompositionLayerProjectionView dummy_views[2], real_views[2];
        for (int i = 0; i < 2; ++i) {
            dummy_views[i] = XrCompositionLayerProjectionView{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
            dummy_views[i].subImage.imageRect.extent = {2, 4};
            real_views[i] = XrCompositionLayerProjectionView{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
            real_views[i].subImage.imageRect.extent = {1800, 1900};
        }
        XrCompositionLayerProjection dummy{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        dummy.viewCount = 2;
        dummy.views     = dummy_views;
        XrCompositionLayerProjection real{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        real.viewCount = 2;
        real.views     = real_views;
        XrCompositionLayerQuad ui{XR_TYPE_COMPOSITION_LAYER_QUAD};
        const auto* d = (const XrCompositionLayerBaseHeader*)&dummy;
        const auto* r = (const XrCompositionLayerBaseHeader*)&real;
        const auto* u = (const XrCompositionLayerBaseHeader*)&ui;
        const XrCompositionLayerBaseHeader* with_fix[3]    = { d, r, u };
        const XrCompositionLayerBaseHeader* without_fix[2] = { r, u };
        const XrCompositionLayerBaseHeader* fix_only[1]    = { d };

        stub::reset();
        XrFrameEndInfo f = make_frame(with_fix, 3);
        check(layer_end_frame(session, &f) == XR_SUCCESS, "VD fix, SteamVR: xrEndFrame succeeds");
        check(stub::last_layer_count == 2 && stub::last_layers[0] == r && stub::last_layers[1] == u,
              "VD fix, SteamVR: the dummy layer is left out; the rest arrives, in order");
        check((api->issue_flags() & HALOVR_ISSUE_VD_FIX) == 0,
              "VD fix, SteamVR: a dropped fix is not reported to the menu");

        stub::reset();
        f = make_frame(without_fix, 2);
        layer_end_frame(session, &f);
        check(stub::last_layer_count == 2 && stub::last_layers[0] == r && stub::last_layers[1] == u,
              "VD fix: a frame without the fix arrives unchanged");

        stub::reset();
        f = make_frame(fix_only, 1);
        layer_end_frame(session, &f);
        check(stub::last_layer_count == 1 && stub::last_layers[0] == d,
              "VD fix: a frame of the dummy alone is not emptied");

        check(api->set_vd_fix_drop(0) == 1, "set_vd_fix_drop(0) is accepted");
        stub::reset();
        f = make_frame(with_fix, 3);
        layer_end_frame(session, &f);
        check(stub::last_layer_count == 3 && stub::last_layers[0] == d,
              "VD fix, SteamVR, xrlayervdfixdrop=0: the dummy is kept");
        check((api->issue_flags() & HALOVR_ISSUE_VD_FIX) != 0,
              "VD fix, SteamVR, kept: the menu is told");
        api->set_vd_fix_drop(1);

        // ANOTHER RUNTIME: a fresh instance on Virtual Desktop's own runtime leaves the fix alone.
        stub::runtime_name = "VirtualDesktopXR";
        XrInstance other = XR_NULL_HANDLE;
        check(req.createApiLayerInstance(&ici, &create, &other) == XR_SUCCESS,
              "VD fix: an instance on another runtime is created");
        stub::reset();
        f = make_frame(with_fix, 3);
        layer_end_frame(session, &f);
        check(stub::last_layer_count == 3 && stub::last_layers[0] == d && stub::last_layers[1] == r,
              "VD fix, not SteamVR: the frame arrives unchanged, the dummy included");
        stub::runtime_name = "SteamVR/OpenXR";
    }

    // ---- teardown -------------------------------------------------------------------------------
    PFN_xrVoidFunction ds = nullptr;
    req.getInstanceProcAddr(instance, "xrDestroySession", &ds);
    ((PFN_xrDestroySession)ds)(session);
    check(api->get_session() == XR_NULL_HANDLE, "the session is forgotten at xrDestroySession");

    PFN_xrVoidFunction di = nullptr;
    req.getInstanceProcAddr(instance, "xrDestroyInstance", &di);
    ((PFN_xrDestroyInstance)di)(instance);
    check(api->get_instance() == XR_NULL_HANDLE, "the instance is forgotten at xrDestroyInstance");
    check(api->get_proc("xrEndFrame") == nullptr,
          "after teardown get_proc refuses - no handing out pointers into a destroyed instance");

    printf("\nstatus: %s\n", api->status());
    printf("----------------------------------------------------------------\n");
    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
