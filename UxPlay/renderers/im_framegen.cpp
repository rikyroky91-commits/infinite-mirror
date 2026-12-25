/*
 * Infinite Mirror - AMD FSR 3 frame generation (see im_framegen.h).
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#include "im_framegen.h"

#include <algorithm>
#include <atomic>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "ffx_framegeneration.h"
#include "dx12/ffx_api_dx12.h"
#include "dx12/ffx_api_framegeneration_dx12.h"

struct FfxFunctions {
    PfnFfxCreateContext create = nullptr;
    PfnFfxDestroyContext destroy = nullptr;
    PfnFfxConfigure configure = nullptr;
    PfnFfxQuery query = nullptr;
    PfnFfxDispatch dispatch = nullptr;
    bool tried = false, loaded = false;
};
static FfxFunctions ffx;

/* the signed DLLs live next to uxplay.exe */
static bool load_ffx (std::string &why) {
    if (ffx.tried) {
        if (!ffx.loaded) why = "AMD FidelityFX DLLs not available";
        return ffx.loaded;
    }
    ffx.tried = true;
    std::wstring path = std::wstring(im_program_folder()) + L"amd_fidelityfx_loader_dx12.dll";
    HMODULE m = LoadLibraryExW(path.c_str(), NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!m) {
        why = "amd_fidelityfx_loader_dx12.dll not found next to uxplay.exe";
        return false;
    }
    ffx.create = (PfnFfxCreateContext) (void *) GetProcAddress(m, "ffxCreateContext");
    ffx.destroy = (PfnFfxDestroyContext) (void *) GetProcAddress(m, "ffxDestroyContext");
    ffx.configure = (PfnFfxConfigure) (void *) GetProcAddress(m, "ffxConfigure");
    ffx.query = (PfnFfxQuery) (void *) GetProcAddress(m, "ffxQuery");
    ffx.dispatch = (PfnFfxDispatch) (void *) GetProcAddress(m, "ffxDispatch");
    ffx.loaded = ffx.create && ffx.destroy && ffx.configure && ffx.query && ffx.dispatch;
    if (!ffx.loaded) why = "amd_fidelityfx_loader_dx12.dll has no FidelityFX API exports";
    return ffx.loaded;
}

static void ffx_message (uint32_t type, const wchar_t *message) {
    char text[1024];
    int n = WideCharToMultiByte(CP_UTF8, 0, message, -1, text, sizeof(text), NULL, NULL);
    if (n <= 0) return;
    printf("FSR %s: %s\n", type == FFX_API_MESSAGE_TYPE_ERROR ? "error" : "warning", text);
    fflush(stdout);
}

static std::atomic<unsigned> generated{0};       /* frames made so far; the callback runs on AMD's thread */

/* AMD's swap chain asks for the frame in between, from inside Present() */
ffxReturnCode_t FrameGeneration::Generate (ffxDispatchDescFrameGeneration *params, void *user) {
    FrameGeneration *self = (FrameGeneration *) user;
    if (!self->single) generated += params->numGeneratedFrames;
    if (!self->flow) return ffx.dispatch(&self->fg_ctx, &params->header);
    ID3D12GraphicsCommandList *list = (ID3D12GraphicsCommandList *) params->commandList;
    ID3D12Resource *output = (ID3D12Resource *) params->outputs[0].resource;
    ID3D12Resource *now = self->shown[self->shown_index].Get(), *last = self->shown[!self->shown_index].Get();
    if (self->motion.Valid() && !self->single) {
        self->motion.Interpolate(list, last, now, output, self->area);
    } else {
        im_barrier(list, now, IM_SHADER_READ, D3D12_RESOURCE_STATE_COPY_SOURCE);
        im_barrier(list, output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
        list->CopyResource(output, now);
        im_barrier(list, output, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        im_barrier(list, now, D3D12_RESOURCE_STATE_COPY_SOURCE, IM_SHADER_READ);
    }
    return FFX_API_RETURN_OK;
}

/* ------------------------------------------------------------------ swap chain and generator */

ComPtr<IDXGISwapChain4> FrameGeneration::CreateSwapChain (IDXGIFactory2 *factory, ID3D12CommandQueue *queue, HWND hwnd,
                                                          DXGI_SWAP_CHAIN_DESC1 desc, std::string &why) {
    ComPtr<IDXGISwapChain4> swap;
    if (!load_ffx(why)) return swap;
    DXGI_SWAP_CHAIN_FULLSCREEN_DESC fs = {};
    fs.Windowed = TRUE;
    IDXGISwapChain4 *proxy = nullptr;
    ffxCreateContextDescFrameGenerationSwapChainForHwndDX12 sc = {};
    sc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_FOR_HWND_DX12;
    sc.swapchain = &proxy;
    sc.hwnd = hwnd;
    sc.desc = &desc;
    sc.fullscreenDesc = &fs;
    sc.dxgiFactory = factory;
    sc.gameQueue = queue;
    ffxCreateContextDescFrameGenerationSwapChainVersionDX12 version = {};
    version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_VERSION_DX12;
    version.version = FFX_FRAMEGENERATION_SWAPCHAIN_DX12_VERSION;
    sc.header.pNext = &version.header;
    ffxReturnCode_t rc = ffx.create(&swap_ctx, &sc.header, NULL);
    if (rc == FFX_API_RETURN_OK && proxy) {
        swap.Attach(proxy);
        /* After a slow stretch (a game that loads) AMD's default margin, 0.1 ms, kept the slow pace for another 10 s and
         * more, and up to 37 real pictures a second were lost meanwhile. This is the value its header suggests. */
        FfxApiSwapchainFramePacingTuning pacing = { 0.75f, 0.1f, false, 2, false };
        ffxConfigureDescFrameGenerationSwapChainKeyValueDX12 kv = {};
        kv.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_KEYVALUE_DX12;
        kv.key = FFX_API_CONFIGURE_FG_SWAPCHAIN_KEY_FRAMEPACINGTUNING;
        kv.ptr = &pacing;
        ffx.configure(&swap_ctx, &kv.header);
    } else {
        swap_ctx = nullptr;
        why = "the FSR swap chain could not be created (code " + std::to_string(rc) + ")";
    }
    return swap;
}

void FrameGeneration::DestroySwapChain () {
    if (swap_ctx) ffx.destroy(&swap_ctx, NULL);
    swap_ctx = nullptr;
}

void FrameGeneration::Restart () {
    announced = generating = false;
    last_frame.QuadPart = rate_start.QuadPart = 0;
    frame_ms = 0;
    rate_frames = 0;
    rate_generated = generated;
}

bool FrameGeneration::CreateGenerator (ID3D12Device *dev, IDXGISwapChain4 *swap, int w, int h, bool hdr_pictures) {
    hdr = hdr_pictures;
    static const char *wanted = getenv("IM_FRAMEGEN");              /* "fsr": never our own, to compare */
    flow = !(wanted && !strcmp(wanted, "fsr")) && motion.Create(dev, w, h);
    for (auto &t : shown) {
        if (flow && !(t = im_texture(dev, w, h, hdr ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM,
                                      D3D12_RESOURCE_FLAG_NONE, IM_SHADER_READ))) flow = false;
    }
    /* With our own frames AMD's generator only carries the settings to its swap chain: the smallest will do.
     * FSR gets a small "rendered" picture too: there is nothing in it (see below), and it costs less. */
    const uint32_t gw = flow ? 64 : (uint32_t) w, gh = flow ? 64 : (uint32_t) h;
    width = flow ? 64 : std::min(w, 960);
    height = flow ? 64 : std::min(h, 540);
    ffxCreateContextDescFrameGeneration cd = {};
    cd.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
    cd.flags = hdr ? FFX_FRAMEGENERATION_ENABLE_HIGH_DYNAMIC_RANGE : 0;
    cd.displaySize = { gw, gh };
    cd.maxRenderSize = { (uint32_t) width, (uint32_t) height };
    cd.backBufferFormat = hdr ? FFX_API_SURFACE_FORMAT_R10G10B10A2_UNORM : FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    ffxCreateBackendDX12Desc backend = {};
    backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
    backend.device = dev;
    ffxCreateContextDescFrameGenerationVersion version = {};
    version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION;
    version.version = FFX_FRAMEGENERATION_VERSION;
    cd.header.pNext = &backend.header;
    backend.header.pNext = &version.header;
    ffxReturnCode_t rc = ffx.create(&fg_ctx, &cd.header, NULL);
    if (rc != FFX_API_RETURN_OK) {
        printf("FSR frame generation context: code %u\n", rc);
        fg_ctx = nullptr;
        return false;
    }
    static bool debug_set = false;
    if (!debug_set) {
        ffxConfigureDescGlobalDebug debug = {};
        debug.header.type = FFX_API_CONFIGURE_DESC_TYPE_GLOBALDEBUG;
        debug.effectId = FFX_API_EFFECT_ID_FRAMEGENERATION;
        debug.fpMessage = ffx_message;
        debug.debugLevel = FFX_API_CONFIGURE_GLOBALDEBUG_LEVEL_WARNINGS;
        ffx.configure(&fg_ctx, &debug.header);
        debug_set = true;
    }

    /* FSR alone, on a card without motion search: a video has no depth and no engine motion vectors; a flat depth and
     * zero vectors make it rely on its own optical flow. Committed resources start zero-filled. */
    if (!flow) {
        depth = im_texture(dev, width, height, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        still = im_texture(dev, width, height, DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        if (!depth || !still) {
            DestroyGenerator(swap);
            return false;
        }
    }
    if (!announced) {
        ffxQueryGetProviderVersion pv = {};
        pv.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
        if (!flow) ffx.query(&fg_ctx, &pv.header);
        im_report("@@FG ready %s", flow ? "flow" : pv.versionName ? pv.versionName : "FSR");
        announced = true;
        settle = 30;  /* only after switching on, not after every resize */
    }
    reset = true;
    generating = false;
    vote = 0;
    return true;
}

void FrameGeneration::DestroyGenerator (IDXGISwapChain4 *swap) {
    if (!fg_ctx) return;
    ffxConfigureDescFrameGeneration cfg = {};
    cfg.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
    cfg.swapChain = swap;
    cfg.frameGenerationEnabled = false;
    cfg.frameID = frame_id++;
    ffx.configure(&fg_ctx, &cfg.header);  /* waits for the presents that use its resources */
    ffx.destroy(&fg_ctx, NULL);
    fg_ctx = nullptr;
    depth.Reset();
    still.Reset();
    motion.Destroy();
    shown[0].Reset();
    shown[1].Reset();
}

/* ------------------------------------------------------------------ every frame */

static int screen_refresh_rate (HWND hwnd) {
    MONITORINFOEXW mi;
    mi.cbSize = sizeof(mi);
    DEVMODEW dm = {};
    dm.dmSize = sizeof(dm);
    if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi) &&
        EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1) {
        return (int) dm.dmDisplayFrequency;
    }
    return 0;
}

static double seconds (LARGE_INTEGER from, LARGE_INTEGER to) {
    static LARGE_INTEGER frequency = {};
    if (!frequency.QuadPart) QueryPerformanceFrequency(&frequency);
    return (double) (to.QuadPart - from.QuadPart) / (double) frequency.QuadPart;
}

/* Timing of the real frames: generation only helps when the screen refreshes clearly faster than frames arrive
 * (30 fps game on a 60 Hz screen, 60 fps on 120 Hz and more). Returns the time since the last one, in ms. */
float FrameGeneration::Measure (HWND hwnd) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    float delta = 16.7f;
    if (last_frame.QuadPart) {
        double ms = seconds(last_frame, now) * 1000.0;
        if (ms > 250) reset = true;    /* the picture stood still: start over */
        ms = std::min(ms, 250.0);
        delta = (float) ms;
        frame_ms = frame_ms > 0 ? frame_ms * 0.9 + ms * 0.1 : ms;
    }
    last_frame = now;
    if (refresh_check-- <= 0) {
        int hz = screen_refresh_rate(hwnd);
        if (hz) refresh_hz = hz;
        refresh_check = 120;
    }
    double fps = frame_ms > 0 ? 1000.0 / frame_ms : 0;
    bool useful = fps > 1 && refresh_hz >= 1.7 * fps;
    vote = useful == generating ? 0 : vote + 1;
    /* tell the GUI at once why nothing is generated (e.g. 60 fps on a 60 Hz screen) */
    if (settle > 0 && --settle == 0 && !useful && !generating) im_report("@@FG standby %.0f %d", fps, refresh_hz);
    if (vote >= 30) {
        generating = useful;
        vote = 0;
        reset = true;
        im_report("@@FG %s %.0f %d", generating ? "active" : "standby", fps, refresh_hz);
    }
    return delta;
}

/* When the next picture is already waiting several times in a row, the screen is behind: show one picture once instead of
 * twice. So a made up picture is lost and not a real one, and nothing waits longer than needed (60 fps on a 120 Hz
 * screen: 17 ms before, 2-3 ms now). */
void FrameGeneration::CatchUp (bool new_frame) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const bool waiting = new_frame && presented.QuadPart && seconds(presented, now) < 0.0015;
    late = waiting ? late + 1 : 0;
    single = generating && flow && late >= 3;
    if (single) late = 0;
}

void FrameGeneration::Prepare (ID3D12GraphicsCommandList *list, IDXGISwapChain4 *swap, ID3D12Resource *target, HWND hwnd,
                               const RECT &picture, bool new_frame) {
    searching = false;
    if (!fg_ctx) return;
    float delta_ms = new_frame ? Measure(hwnd) : 16.7f;
    CatchUp(new_frame);
    ffxConfigureDescFrameGeneration cfg = {};
    cfg.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
    cfg.swapChain = swap;
    cfg.frameGenerationCallback = Generate;
    cfg.frameGenerationCallbackUserContext = this;
    cfg.frameGenerationEnabled = generating;
    cfg.allowAsyncWorkloads = false;
    cfg.flags = 0;
    cfg.onlyPresentGenerated = single;
    cfg.generationRect = { picture.left, picture.top, picture.right - picture.left, picture.bottom - picture.top };
    cfg.frameID = frame_id;
    ffx.configure(&fg_ctx, &cfg.header);
    if (generating && flow) {
        /* keep what goes to the screen: the next frame in between starts from it */
        shown_index = !shown_index;
        ID3D12Resource *now = shown[shown_index].Get();
        im_barrier(list, target, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
        im_barrier(list, now, IM_SHADER_READ, D3D12_RESOURCE_STATE_COPY_DEST);
        list->CopyResource(now, target);
        im_barrier(list, now, D3D12_RESOURCE_STATE_COPY_DEST, IM_SHADER_READ);
        im_barrier(list, target, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
        area = picture;
        if (reset) motion.SceneCut();
        reset = false;
        motion.RecordInput(list, now, hdr ? 1.4f : 1.0f);
        searching = true;
    } else if (generating) {
        ffxDispatchDescFrameGenerationPrepareV2 prep = {};
        prep.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2;
        prep.frameID = frame_id;
        prep.flags = 0;
        prep.commandList = list;
        prep.renderSize = { (uint32_t) width, (uint32_t) height };
        prep.jitterOffset = { 0, 0 };
        prep.motionVectorScale = { 1, 1 };
        prep.frameTimeDelta = delta_ms;
        prep.reset = reset;
        prep.cameraNear = 0.1f;
        prep.cameraFar = 1000.0f;
        prep.cameraFovAngleVertical = 1.0f;
        prep.viewSpaceToMetersFactor = 1.0f;
        prep.depth = ffxApiGetResourceDX12(depth.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.motionVectors = ffxApiGetResourceDX12(still.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ);
        prep.cameraUp[1] = 1.0f;
        prep.cameraRight[0] = 1.0f;
        prep.cameraForward[2] = 1.0f;
        ffx.dispatch(&fg_ctx, &prep.header);
        reset = false;
    }
    frame_id++;
}

void FrameGeneration::Submitted (ID3D12CommandQueue *queue) {
    if (searching && !motion.Estimate(queue) && motion.Valid()) motion.SceneCut();
    searching = false;
}

/* while generating: real frames, and real + generated ones, once a second ("@@FGRATE in out").
 * (DXGI's own statistics stay at zero with AMD's swap chain.) */
void FrameGeneration::Presented (bool new_frame) {
    if (!new_frame || !swap_ctx) return;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    presented = now;
    rate_frames++;
    double s = rate_start.QuadPart ? seconds(rate_start, now) : 0;
    if (rate_start.QuadPart && s < 1.0) return;
    unsigned made = generated;
    if (rate_start.QuadPart && generating) {
        im_report("@@FGRATE %.0f %.0f", (rate_frames - 1) / s, (rate_frames - 1 + (made - rate_generated)) / s);
    }
    rate_generated = made;
    rate_start = now;
    rate_frames = 1;
}
