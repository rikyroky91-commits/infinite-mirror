/*
 * Infinite Mirror - Direct3D 12 video presenter, GStreamer element "imd3d12sink".
 * Copyright (C) 2026 Infinite Mirror contributors.
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 *
 * Why it exists: d3d12videosink owns its swap chain, so nothing can be inserted between the decoded
 * frame and the screen. This sink draws the frame itself, which makes room for frame generation
 * (AMD FSR 3, through AMD's signed FidelityFX DLLs loaded at run time) and later for upscalers.
 *
 * It behaves like d3d12videosink towards the rest of the program:
 *  - properties "fullscreen", "force-aspect-ratio", "scale-x", "scale-y", "redraw-on-update"
 *    (the GUI's fit / fill / stretch and full-screen commands work unchanged);
 *  - closing the window posts the error "Output window was closed";
 *  - a double click prints "@@KEY DoubleClick" (the GUI toggles full screen);
 *  - timing is GstBaseSink's: sync=false shows every frame at once (Ultra), sync=true on time.
 * Frame generation reports its state on stdout as "@@FG <state> ...".
 */

#include "im_presenter.h"

#ifndef _WIN32
gboolean im_presenter_register (void) { return FALSE; }
#else

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#define GST_USE_UNSTABLE_API
#include <gst/gst.h>
#include <gst/video/video.h>
#include <gst/video/gstvideosink.h>
#include <gst/d3d12/gstd3d12.h>

#include <algorithm>
#include <atomic>
#include <stdarg.h>
#include <mutex>
#include <string>
#include <thread>
#include <stdio.h>
#include <math.h>

#include "ffx_api.h"
#include "ffx_framegeneration.h"
#include "dx12/ffx_api_dx12.h"
#include "dx12/ffx_api_framegeneration_dx12.h"

using Microsoft::WRL::ComPtr;

GST_DEBUG_CATEGORY_STATIC (im_sink_debug);
#define GST_CAT_DEFAULT im_sink_debug

/* one line on stdout, read by the GUI (and saved in its log) */
static void report (const char *fmt, ...) G_GNUC_PRINTF (1, 2);
static void report (const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
}

/* ------------------------------------------------------------------ AMD FidelityFX (run-time loaded) */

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
    wchar_t exe[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
    std::wstring path(exe, n);
    size_t slash = path.find_last_of(L"\\/");
    path = (slash == std::wstring::npos ? L"" : path.substr(0, slash + 1)) + L"amd_fidelityfx_loader_dx12.dll";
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

static ffxReturnCode_t ffx_generate (ffxDispatchDescFrameGeneration *params, void *user) {
    return ffx.dispatch((ffxContext *) user, &params->header);
}

/* ------------------------------------------------------------------ shaders */

static const char kShader[] =
    "Texture2D t0 : register(t0);\n"
    "SamplerState s0 : register(s0);\n"
    "struct VO { float4 pos : SV_Position; float2 uv : TEXCOORD0; };\n"
    "VO vs(uint id : SV_VertexID) {\n"
    "  VO o; o.uv = float2((id << 1) & 2, id & 2);\n"
    "  o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1); return o; }\n"
    "float4 ps(VO i) : SV_Target { return float4(t0.Sample(s0, i.uv).rgb, 1); }\n";

/* AMD FSR 1 (FidelityFX Super Resolution 1.0, MIT): EASU upscales with edge-adaptive filtering, RCAS
 * sharpens. It works on single frames, so it suits video (FSR 2/3 upscaling needs a game's motion vectors). */
#define A_CPU 1
#include "ffx_a.h"
#include "ffx_fsr1.h"
#undef A_CPU
#include "im_fsr1_src.h"

static std::string fsr_shader_source () {
    std::string s = "#define A_GPU 1\n#define A_HLSL 1\n";
    s += kFfxA;
    s += "\nTexture2D t0 : register(t0);\n"
         "SamplerState s0 : register(s0);\n"
         "cbuffer C : register(b0) { uint4 con0; uint4 con1; uint4 con2; uint4 con3; };\n"
         "#define FSR_EASU_F 1\n#define FSR_RCAS_F 1\n"
         "AF4 FsrEasuRF(AF2 p) { return t0.GatherRed(s0, p); }\n"
         "AF4 FsrEasuGF(AF2 p) { return t0.GatherGreen(s0, p); }\n"
         "AF4 FsrEasuBF(AF2 p) { return t0.GatherBlue(s0, p); }\n"
         "AF4 FsrRcasLoadF(ASU2 p) { return t0.Load(int3(ASU2(p), 0)); }\n"
         "void FsrRcasInputF(inout AF1 r, inout AF1 g, inout AF1 b) {}\n";
    s += kFfxFsr1;
    s += "\nstruct VO { float4 pos : SV_Position; float2 uv : TEXCOORD0; };\n"
         "float4 easu(VO i) : SV_Target { AF3 c; FsrEasuF(c, AU2(i.pos.xy), con0, con1, con2, con3); return float4(c, 1); }\n"
         /* con1.xy: where the picture starts in the window (may be negative when zoomed in) */
         "float4 rcas(VO i) : SV_Target { AF1 r, g, b;\n"
         "  FsrRcasF(r, g, b, AU2(int2(i.pos.xy) - asint(con1.xy)), con0); return float4(r, g, b, 1); }\n";
    return s;
}

/* ------------------------------------------------------------------ presenter */

#define WM_APP_FULLSCREEN (WM_APP + 1)
#define WM_APP_REDRAW     (WM_APP + 2)
#define WM_APP_QUIT       (WM_APP + 3)
#define TIMER_REDRAW      1

class Presenter {
public:
    explicit Presenter (GstElement *sink) : sink(sink) {}
    ~Presenter () { Shutdown(); }

    bool Init (GstD3D12Device *device, int video_w, int video_h, bool want_fg, bool want_upscale,
               bool ultra_mode, bool start_fullscreen);
    void Shutdown ();
    void Frame (GstD3D12Frame *frame);
    void SetView (bool keep, float sx, float sy, bool redraw);
    void SetFullscreen (bool on) { if (hwnd) PostMessageW(hwnd, WM_APP_FULLSCREEN, on, 0); }
    /* switched while the video plays (F3 / F4 in Infinite Mirror) */
    void SetUpscaling (bool on);
    void SetFrameGeneration (bool on);
    bool Closed () const { return closed; }
    bool Fullscreen () const { return fullscreen.load(); }

private:
    static const UINT kBuffers = 3;
    static const int kAllocators = 3;

    GstElement *sink;
    GstD3D12Device *gdev = nullptr;
    ID3D12Device *dev = nullptr;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12Fence> fence;
    UINT64 fence_value = 0;
    HANDLE fence_event = nullptr;
    ComPtr<ID3D12CommandAllocator> allocators[kAllocators];
    UINT64 allocator_fence[kAllocators] = {};
    GstBuffer *held[kAllocators] = {};    /* decoder frames kept alive until our copy has run */
    int allocator_index = 0;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12RootSignature> root_signature;
    ComPtr<ID3D12PipelineState> pso;
    ComPtr<ID3D12DescriptorHeap> srv_heap, rtv_heap;
    UINT rtv_size = 0, srv_size = 0;

    /* FSR 1 upscaling: EASU into 'up' (the size the picture is shown at), then RCAS into the window */
    bool up_wanted = false;
    ComPtr<ID3DBlob> vs_blob, ps_blob;  /* kept for building the FSR 1 pipelines later */
    D3D12_GRAPHICS_PIPELINE_STATE_DESC base_pd = {};
    ComPtr<ID3D12PipelineState> pso_easu, pso_rcas;
    ComPtr<ID3D12Resource> up;
    int up_w = 0, up_h = 0;
    int up_reported = -1;              /* last state told to the GUI: 0 off, 1 on */

    /* debugging: IM_PRESENTER_DUMP=<file.ppm> saves the 90th picture sent to the screen */
    int dump_frames = 0;
    ComPtr<ID3D12Resource> dump_buf;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT dump_fp = {};

    /* last frame, kept so the picture can be redrawn (resize, fit/fill) without a new frame */
    ComPtr<ID3D12Resource> src;
    int src_w = 0, src_h = 0;
    DXGI_FORMAT src_format = DXGI_FORMAT_UNKNOWN;

    ComPtr<IDXGISwapChain4> swap;
    ComPtr<ID3D12Resource> back[kBuffers];
    UINT swap_flags = 0;
    HANDLE waitable = nullptr;
    bool tearing = false;
    int bb_w = 0, bb_h = 0;
    bool ultra = false;

    /* frame generation */
    bool fg_wanted = false;
    bool fg_announced = false;
    ffxContext swap_ctx = nullptr;     /* proxy swap chain context: non-null = FSR swap chain */
    ffxContext fg_ctx = nullptr;
    ComPtr<ID3D12Resource> fg_depth, fg_motion;
    uint64_t fg_frame_id = 0;
    bool fg_reset = true;
    bool fg_generating = false;
    int fg_vote = 0;                   /* hysteresis for switching generation on/off */
    int fg_settle = 0;                 /* frames until the first state is reported, even "standby" */
    double frame_ms_avg = 0;           /* smoothed interval between real frames */
    LARGE_INTEGER last_frame = {}, qpf = {};
    int refresh_hz = 60, refresh_check = 0;
    LARGE_INTEGER rate_start = {};
    int rate_frames = 0;
    UINT rate_presents = 0;

    /* view (set from other threads) */
    std::mutex view_lock;
    bool keep_aspect = true;
    float scale_x = 1.0f, scale_y = 1.0f;

    /* window (own thread) */
    HWND hwnd = nullptr;
    std::thread window_thread;
    HANDLE window_ready = nullptr;
    std::atomic<int> client_w{0}, client_h{0};
    std::atomic<bool> resize_pending{false};
    std::atomic<bool> closed{false};
    std::atomic<bool> fullscreen{false};
    RECT saved_rect = {};
    LONG saved_style = 0;
    std::wstring title;

    std::mutex render_lock;

    void WindowLoop (int w, int h, bool start_fullscreen);
    static LRESULT CALLBACK WndProc (HWND h, UINT msg, WPARAM wp, LPARAM lp);
    void ApplyFullscreen (bool on);
    void Redraw ();

    bool CreatePipeline ();
    bool CreateSwapChain (int w, int h);
    void ReleaseSwapChain ();
    bool GetBuffers ();
    bool CreateFrameGeneration (int w, int h);
    void DestroyFrameGeneration ();
    void Resize (int w, int h);
    bool EnsureSource (int w, int h, DXGI_FORMAT format);
    bool CreateUpscalePipelines (const D3D12_GRAPHICS_PIPELINE_STATE_DESC &base);
    bool EnsureUpscaleTarget (int w, int h);
    void WaitIdle ();
    void Render (GstD3D12Frame *frame);
    void UpdateRefreshRate ();
};

/* ---------------- window */

LRESULT CALLBACK Presenter::WndProc (HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    Presenter *p = (Presenter *) GetWindowLongPtrW(h, GWLP_USERDATA);
    if (msg == WM_NCCREATE) {
        p = (Presenter *) ((CREATESTRUCTW *) lp)->lpCreateParams;
        SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR) p);
    }
    if (!p) return DefWindowProcW(h, msg, wp, lp);
    switch (msg) {
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) {
            p->client_w = LOWORD(lp);
            p->client_h = HIWORD(lp);
            p->resize_pending = true;
            SetTimer(h, TIMER_REDRAW, 30, NULL);  /* redraw once the size settles */
        }
        return 0;
    case WM_TIMER:
        if (wp == TIMER_REDRAW) {
            KillTimer(h, TIMER_REDRAW);
            p->Redraw();
        }
        return 0;
    case WM_APP_REDRAW:
        p->Redraw();
        return 0;
    case WM_APP_FULLSCREEN:
        p->ApplyFullscreen(wp != 0);
        return 0;
    case WM_LBUTTONDBLCLK:
        report("@@KEY DoubleClick");
        return 0;
    case WM_SYSKEYDOWN:
        if (wp == VK_RETURN) {  /* Alt+Enter */
            p->ApplyFullscreen(!p->fullscreen);
            return 0;
        }
        break;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        ValidateRect(h, NULL);
        SetTimer(h, TIMER_REDRAW, 15, NULL);
        return 0;
    case WM_CLOSE:
        if (!p->closed.exchange(true)) {
            ShowWindow(h, SW_HIDE);
            GST_ELEMENT_ERROR(p->sink, RESOURCE, NOT_FOUND, ("Output window was closed"), (NULL));
        }
        return 0;
    case WM_APP_QUIT:
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void Presenter::ApplyFullscreen (bool on) {
    if (!hwnd || on == fullscreen) return;
    if (on) {
        saved_style = GetWindowLongW(hwnd, GWL_STYLE);
        GetWindowRect(hwnd, &saved_rect);
        MONITORINFO mi = { sizeof(mi) };
        GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
        SetWindowLongW(hwnd, GWL_STYLE, (saved_style & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
        SetWindowPos(hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
    } else {
        SetWindowLongW(hwnd, GWL_STYLE, saved_style);
        SetWindowPos(hwnd, NULL, saved_rect.left, saved_rect.top, saved_rect.right - saved_rect.left,
                     saved_rect.bottom - saved_rect.top,
                     SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
    }
    fullscreen = on;
}

void Presenter::WindowLoop (int w, int h, bool start_fullscreen) {
    /* real pixels on high-DPI screens (the process itself may be DPI-unaware) */
    typedef DPI_AWARENESS_CONTEXT (WINAPI *SetCtx)(DPI_AWARENESS_CONTEXT);
    SetCtx set_ctx = (SetCtx) (void *) GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext");
    if (set_ctx) set_ctx(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    static ATOM cls = 0;
    if (!cls) {
        WNDCLASSEXW wc = { sizeof(wc) };
        wc.style = CS_DBLCLKS;
        wc.lpfnWndProc = WndProc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512));  /* IDC_ARROW */
        wc.hbrBackground = (HBRUSH) GetStockObject(BLACK_BRUSH);
        wc.lpszClassName = L"InfiniteMirrorVideo";
        cls = RegisterClassExW(&wc);
    }

    /* the video's size, made smaller if it does not fit the screen, centred */
    MONITORINFO mi = { sizeof(mi) };
    POINT cursor;
    GetCursorPos(&cursor);
    GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY), &mi);
    int area_w = mi.rcWork.right - mi.rcWork.left, area_h = mi.rcWork.bottom - mi.rcWork.top;
    double fit = std::min(1.0, std::min(0.85 * area_w / std::max(w, 1), 0.85 * area_h / std::max(h, 1)));
    RECT r = { 0, 0, (LONG) (w * fit), (LONG) (h * fit) };
    AdjustWindowRectEx(&r, WS_OVERLAPPEDWINDOW, FALSE, 0);
    int ww = r.right - r.left, wh = r.bottom - r.top;
    hwnd = CreateWindowExW(0, L"InfiniteMirrorVideo", title.c_str(), WS_OVERLAPPEDWINDOW,
                           mi.rcWork.left + (area_w - ww) / 2, mi.rcWork.top + (area_h - wh) / 2, ww, wh,
                           NULL, NULL, GetModuleHandleW(NULL), this);
    if (hwnd) {
        RECT c;
        GetClientRect(hwnd, &c);
        client_w = c.right;
        client_h = c.bottom;
        ShowWindow(hwnd, SW_SHOWNORMAL);
        if (start_fullscreen) ApplyFullscreen(true);
    }
    SetEvent(window_ready);
    if (!hwnd) return;
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    hwnd = nullptr;
}

/* ---------------- setup */

bool Presenter::CreatePipeline () {
    ComPtr<ID3DBlob> vs, ps, err;
    if (FAILED(D3DCompile(kShader, sizeof(kShader) - 1, "im_presenter", NULL, NULL, "vs", "vs_5_0", 0, 0, &vs, &err)) ||
        FAILED(D3DCompile(kShader, sizeof(kShader) - 1, "im_presenter", NULL, NULL, "ps", "ps_5_0", 0, 0, &ps, &err))) {
        GST_ERROR("shader compilation failed: %s", err ? (const char *) err->GetBufferPointer() : "?");
        return false;
    }
    D3D12_DESCRIPTOR_RANGE range = { D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND };
    D3D12_ROOT_PARAMETER params[2] = {};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable.NumDescriptorRanges = 1;
    params[0].DescriptorTable.pDescriptorRanges = &range;
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[1].Constants.ShaderRegister = 0;
    params[1].Constants.Num32BitValues = 16;
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_STATIC_SAMPLER_DESC sampler = {};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC rs = { 2, params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE };
    ComPtr<ID3DBlob> blob;
    if (FAILED(D3D12SerializeRootSignature(&rs, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err)) ||
        FAILED(dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root_signature)))) {
        GST_ERROR("root signature failed");
        return false;
    }
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pd = {};
    pd.pRootSignature = root_signature.Get();
    pd.VS = { vs->GetBufferPointer(), vs->GetBufferSize() };
    pd.PS = { ps->GetBufferPointer(), ps->GetBufferSize() };
    pd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pd.SampleMask = UINT_MAX;
    pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pd.RasterizerState.DepthClipEnable = TRUE;
    pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pd.NumRenderTargets = 1;
    pd.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    pd.SampleDesc.Count = 1;
    if (FAILED(dev->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&pso)))) {
        GST_ERROR("pipeline state failed");
        return false;
    }
    /* SRVs: 0 = frame, 1 = upscaled picture. RTVs: back buffers, then the upscaled picture */
    D3D12_DESCRIPTOR_HEAP_DESC hd = { D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0 };
    if (FAILED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&srv_heap)))) return false;
    hd = { D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kBuffers + 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0 };
    if (FAILED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtv_heap)))) return false;
    rtv_size = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    srv_size = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    vs_blob = vs;
    ps_blob = ps;
    base_pd = pd;
    if (up_wanted && !CreateUpscalePipelines(pd)) report("@@UPSCALE unavailable shader");
    return true;
}

bool Presenter::CreateUpscalePipelines (const D3D12_GRAPHICS_PIPELINE_STATE_DESC &base) {
    std::string src_text = fsr_shader_source();
    ComPtr<ID3DBlob> easu, rcas, err;
    UINT flags = D3DCOMPILE_OPTIMIZATION_LEVEL3;
    if (FAILED(D3DCompile(src_text.data(), src_text.size(), "fsr1", NULL, NULL, "easu", "ps_5_0", flags, 0, &easu, &err)) ||
        FAILED(D3DCompile(src_text.data(), src_text.size(), "fsr1", NULL, NULL, "rcas", "ps_5_0", flags, 0, &rcas, &err))) {
        GST_ERROR("FSR shader compilation failed: %s", err ? (const char *) err->GetBufferPointer() : "?");
        return false;
    }
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pd = base;
    pd.PS = { easu->GetBufferPointer(), easu->GetBufferSize() };
    if (FAILED(dev->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&pso_easu)))) return false;
    pd.PS = { rcas->GetBufferPointer(), rcas->GetBufferSize() };
    if (FAILED(dev->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&pso_rcas)))) {
        pso_easu.Reset();
        return false;
    }
    return true;
}

/* the upscaled picture, as big as it is shown */
bool Presenter::EnsureUpscaleTarget (int w, int h) {
    if (up && up_w == w && up_h == h) return true;
    WaitIdle();
    up.Reset();
    D3D12_HEAP_PROPERTIES heap = { D3D12_HEAP_TYPE_DEFAULT };
    D3D12_RESOURCE_DESC rd = {};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = w;
    rd.Height = h;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    rd.SampleDesc.Count = 1;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    if (FAILED(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                            NULL, IID_PPV_ARGS(&up)))) {
        up_w = up_h = 0;
        return false;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE s = srv_heap->GetCPUDescriptorHandleForHeapStart();
    s.ptr += srv_size;
    dev->CreateShaderResourceView(up.Get(), NULL, s);
    D3D12_CPU_DESCRIPTOR_HANDLE r = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    r.ptr += (SIZE_T) kBuffers * rtv_size;
    dev->CreateRenderTargetView(up.Get(), NULL, r);
    up_w = w;
    up_h = h;
    return true;
}

bool Presenter::Init (GstD3D12Device *device, int video_w, int video_h, bool want_fg, bool want_upscale,
                      bool ultra_mode, bool start_fullscreen) {
    gdev = (GstD3D12Device *) gst_object_ref(device);
    dev = gst_d3d12_device_get_device_handle(gdev);
    fg_wanted = want_fg;
    up_wanted = want_upscale;
    ultra = ultra_mode;
    QueryPerformanceFrequency(&qpf);

    D3D12_COMMAND_QUEUE_DESC qd = { D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_COMMAND_QUEUE_PRIORITY_HIGH,
                                    D3D12_COMMAND_QUEUE_FLAG_NONE, 0 };
    if (FAILED(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)))) {
        qd.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
        if (FAILED(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)))) return false;
    }
    if (FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) return false;
    fence_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    for (int i = 0; i < kAllocators; i++) {
        if (FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocators[i])))) return false;
    }
    if (FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators[0].Get(), NULL, IID_PPV_ARGS(&list))))
        return false;
    list->Close();
    if (!CreatePipeline()) return false;

    const char *name = g_get_application_name();
    if (!name) name = "Infinite Mirror";
    wchar_t wname[256];
    MultiByteToWideChar(CP_UTF8, 0, name, -1, wname, 256);
    title = wname;

    window_ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    window_thread = std::thread(&Presenter::WindowLoop, this, video_w, video_h, start_fullscreen);
    WaitForSingleObject(window_ready, INFINITE);
    if (!hwnd) {
        GST_ERROR("could not create the video window");
        return false;
    }
    std::lock_guard<std::mutex> guard(render_lock);
    return CreateSwapChain(std::max((int) client_w, 1), std::max((int) client_h, 1));
}

bool Presenter::GetBuffers () {
    D3D12_CPU_DESCRIPTOR_HANDLE h = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    for (UINT i = 0; i < kBuffers; i++) {
        if (FAILED(swap->GetBuffer(i, IID_PPV_ARGS(&back[i])))) return false;
        dev->CreateRenderTargetView(back[i].Get(), NULL, h);
        h.ptr += rtv_size;
    }
    return true;
}

bool Presenter::CreateSwapChain (int w, int h) {
    IDXGIFactory2 *factory = gst_d3d12_device_get_factory_handle(gdev);
    ComPtr<IDXGIFactory5> factory5;
    BOOL allow = FALSE;
    if (SUCCEEDED(factory->QueryInterface(IID_PPV_ARGS(&factory5))) &&
        SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow, sizeof(allow)))) {
        tearing = allow;
    }
    DXGI_SWAP_CHAIN_DESC1 desc = {};
    desc.Width = w;
    desc.Height = h;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = kBuffers;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;

    std::string why;
    if (fg_wanted && load_ffx(why)) {
        /* AMD's proxy swap chain: it paces the real and the generated frames itself */
        swap_flags = 0;
        desc.Flags = swap_flags;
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
        sc.gameQueue = queue.Get();
        ffxCreateContextDescFrameGenerationSwapChainVersionDX12 version = {};
        version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_VERSION_DX12;
        version.version = FFX_FRAMEGENERATION_SWAPCHAIN_DX12_VERSION;
        sc.header.pNext = &version.header;
        ffxReturnCode_t rc = ffx.create(&swap_ctx, &sc.header, NULL);
        if (rc == FFX_API_RETURN_OK && proxy) {
            swap.Attach(proxy);
        } else {
            swap_ctx = nullptr;
            why = "the FSR swap chain could not be created (code " + std::to_string(rc) + ")";
        }
    }
    if (!swap) {
        if (fg_wanted) report("@@FG unavailable %s", why.c_str());
        swap_flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT | (tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
        desc.Flags = swap_flags;
        ComPtr<IDXGISwapChain1> sc1;
        HRESULT hr = factory->CreateSwapChainForHwnd(queue.Get(), hwnd, &desc, NULL, NULL, &sc1);
        if (FAILED(hr) || FAILED(sc1.As(&swap))) {
            GST_ERROR("swap chain creation failed: 0x%08lx", (unsigned long) hr);
            return false;
        }
        swap->SetMaximumFrameLatency(1);
        waitable = swap->GetFrameLatencyWaitableObject();
    }
    factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    bb_w = w;
    bb_h = h;
    if (!GetBuffers()) return false;
    if (swap_ctx && !CreateFrameGeneration(w, h)) {
        /* keep the proxy swap chain: it presents normally while generation is off */
        report("@@FG unavailable the frame generation context could not be created on this GPU");
    }
    return true;
}

bool Presenter::CreateFrameGeneration (int w, int h) {
    ffxCreateContextDescFrameGeneration cd = {};
    cd.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
    cd.flags = 0;
    cd.displaySize = { (uint32_t) w, (uint32_t) h };
    cd.maxRenderSize = { (uint32_t) w, (uint32_t) h };
    cd.backBufferFormat = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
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
        GST_WARNING("FSR frame generation context: code %u", rc);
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

    /* a video has no depth and no engine motion vectors: a flat depth and zero vectors make the
     * interpolation rely on FSR's own optical flow, measured between consecutive frames.
     * Committed resources start zero-filled. */
    D3D12_HEAP_PROPERTIES heap = { D3D12_HEAP_TYPE_DEFAULT };
    D3D12_RESOURCE_DESC rd = {};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = w;
    rd.Height = h;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Format = DXGI_FORMAT_R32_FLOAT;
    HRESULT hr_d = dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                                NULL, IID_PPV_ARGS(&fg_depth));
    rd.Format = DXGI_FORMAT_R16G16_FLOAT;
    HRESULT hr_m = dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                                NULL, IID_PPV_ARGS(&fg_motion));
    if (FAILED(hr_d) || FAILED(hr_m) || !fg_depth || !fg_motion) {
        DestroyFrameGeneration();
        report("@@FG unavailable out of video memory");
        return false;
    }

    if (!fg_announced) {
        ffxQueryGetProviderVersion pv = {};
        pv.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
        ffx.query(&fg_ctx, &pv.header);
        report("@@FG ready %s", pv.versionName ? pv.versionName : "FSR");
        fg_announced = true;
        fg_settle = 30;  /* only after switching on, not after every resize */
    }
    fg_reset = true;
    fg_generating = false;
    fg_vote = 0;
    return true;
}

void Presenter::DestroyFrameGeneration () {
    if (!fg_ctx) return;
    ffxConfigureDescFrameGeneration cfg = {};
    cfg.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
    cfg.swapChain = swap.Get();
    cfg.frameGenerationEnabled = false;
    cfg.frameID = fg_frame_id++;
    ffx.configure(&fg_ctx, &cfg.header);  /* waits for the presents that use its resources */
    ffx.destroy(&fg_ctx, NULL);
    fg_ctx = nullptr;
    fg_depth.Reset();
    fg_motion.Reset();
}

void Presenter::ReleaseSwapChain () {
    DestroyFrameGeneration();
    for (UINT i = 0; i < kBuffers; i++) back[i].Reset();
    if (swap_ctx) {
        ffx.destroy(&swap_ctx, NULL);
        swap_ctx = nullptr;
    }
    swap.Reset();
    if (waitable) CloseHandle(waitable);  /* GetFrameLatencyWaitableObject hands us a handle to close */
    waitable = nullptr;
}

void Presenter::WaitIdle () {
    if (!queue || !fence) return;
    fence_value++;
    queue->Signal(fence.Get(), fence_value);
    if (fence->GetCompletedValue() < fence_value) {
        fence->SetEventOnCompletion(fence_value, fence_event);
        WaitForSingleObject(fence_event, 2000);
    }
}

void Presenter::Resize (int w, int h) {
    WaitIdle();
    bool had_fg = fg_ctx != nullptr;
    DestroyFrameGeneration();
    for (UINT i = 0; i < kBuffers; i++) back[i].Reset();
    HRESULT hr = swap->ResizeBuffers(kBuffers, w, h, DXGI_FORMAT_R8G8B8A8_UNORM, swap_flags);
    if (FAILED(hr)) {
        GST_WARNING("ResizeBuffers failed: 0x%08lx", (unsigned long) hr);
    } else {
        bb_w = w;
        bb_h = h;
    }
    if (GetBuffers() && had_fg) CreateFrameGeneration(bb_w, bb_h);
}

bool Presenter::EnsureSource (int w, int h, DXGI_FORMAT format) {
    if (src && src_w == w && src_h == h && src_format == format) return true;
    WaitIdle();
    src.Reset();
    D3D12_HEAP_PROPERTIES heap = { D3D12_HEAP_TYPE_DEFAULT };
    D3D12_RESOURCE_DESC rd = {};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = w;
    rd.Height = h;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = format;
    rd.SampleDesc.Count = 1;
    if (FAILED(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                            NULL, IID_PPV_ARGS(&src)))) {
        GST_ERROR("could not allocate the %dx%d frame texture", w, h);
        return false;
    }
    dev->CreateShaderResourceView(src.Get(), NULL, srv_heap->GetCPUDescriptorHandleForHeapStart());
    src_w = w;
    src_h = h;
    src_format = format;
    fg_reset = true;
    return true;
}

void Presenter::UpdateRefreshRate () {
    MONITORINFOEXW mi;
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) return;
    DEVMODEW dm = {};
    dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1) {
        refresh_hz = (int) dm.dmDisplayFrequency;
    }
}

static void barrier (ID3D12GraphicsCommandList *l, ID3D12Resource *r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
    D3D12_RESOURCE_BARRIER b = {};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = from;
    b.Transition.StateAfter = to;
    l->ResourceBarrier(1, &b);
}

/* draws the last frame (after copying the new one, if any) and presents it. render_lock held. */
void Presenter::Render (GstD3D12Frame *frame) {
    if (closed || !swap) return;
    if (resize_pending.exchange(false)) {
        int w = client_w, h = client_h;
        if (w > 0 && h > 0 && (w != bb_w || h != bb_h)) Resize(w, h);
    }
    if (!frame && !src) return;
    if (frame && !EnsureSource(GST_VIDEO_INFO_WIDTH(&frame->info), GST_VIDEO_INFO_HEIGHT(&frame->info),
                               frame->data[0]->GetDesc().Format)) return;

    /* no back buffer (the swap chain could not be rebuilt, e.g. device removed): nothing to draw on.
     * Checked before the command list is reset, so the list is never left open. */
    if (!back[swap->GetCurrentBackBufferIndex()]) return;
    if (waitable) WaitForSingleObjectEx(waitable, 100, TRUE);
    int a = allocator_index;
    if (fence->GetCompletedValue() < allocator_fence[a]) {
        fence->SetEventOnCompletion(allocator_fence[a], fence_event);
        if (WaitForSingleObject(fence_event, 1000) != WAIT_OBJECT_0) return;
    }
    gst_clear_buffer(&held[a]);
    allocators[a]->Reset();
    list->Reset(allocators[a].Get(), pso.Get());

    if (frame) {
        /* the decoder's texture is only borrowed: copy it, and tell its pool when the copy is done */
        for (int i = 0; i < GST_VIDEO_MAX_PLANES; i++) {
            if (frame->fence[i].fence) queue->Wait(frame->fence[i].fence, frame->fence[i].fence_value);
        }
        barrier(list.Get(), src.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_TEXTURE_COPY_LOCATION dst = {}, from = {};
        dst.pResource = src.Get();
        dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst.SubresourceIndex = 0;
        from.pResource = frame->data[0];
        from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        from.SubresourceIndex = frame->subresource_index[0];
        const D3D12_RECT &pr = frame->plane_rect[0];
        D3D12_BOX box = { (UINT) pr.left, (UINT) pr.top, 0, (UINT) std::min<LONG>(pr.right, pr.left + src_w),
                          (UINT) std::min<LONG>(pr.bottom, pr.top + src_h), 1 };
        list->CopyTextureRegion(&dst, 0, 0, 0, &from, &box);
        barrier(list.Get(), src.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }

    /* where the picture goes: fit (bars) or the whole window, then the GUI's scale (fill = zoom) */
    bool keep;
    float sx, sy;
    {
        std::lock_guard<std::mutex> v(view_lock);
        keep = keep_aspect;
        sx = scale_x;
        sy = scale_y;
    }
    float dw = (float) bb_w, dh = (float) bb_h;
    if (keep) {
        float s = std::min((float) bb_w / src_w, (float) bb_h / src_h);
        dw = src_w * s;
        dh = src_h * s;
    }
    dw *= sx;
    dh *= sy;
    float dx = (bb_w - dw) / 2, dy = (bb_h - dh) / 2;

    /* FSR 1 when the picture is shown bigger than it arrives; plain bilinear otherwise */
    int uw = (int) (dw + 0.5f), uh = (int) (dh + 0.5f);
    bool fsr = up_wanted && pso_easu && pso_rcas && (uw > src_w || uh > src_h) && uw <= 8192 && uh <= 8192 &&
               EnsureUpscaleTarget(uw, uh);
    if (up_wanted && (fsr ? 1 : 0) != up_reported) {
        up_reported = fsr ? 1 : 0;
        if (fsr) report("@@UPSCALE on %dx%d %dx%d", src_w, src_h, uw, uh);
        else if (pso_easu) report("@@UPSCALE off %dx%d", src_w, src_h);
    }

    list->SetGraphicsRootSignature(root_signature.Get());
    ID3D12DescriptorHeap *heaps[] = { srv_heap.Get() };
    list->SetDescriptorHeaps(1, heaps);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    D3D12_GPU_DESCRIPTOR_HANDLE srv_frame = srv_heap->GetGPUDescriptorHandleForHeapStart(), srv_up = srv_frame;
    srv_up.ptr += srv_size;

    if (fsr) {
        AU1 con[16] = {};
        FsrEasuCon(con, con + 4, con + 8, con + 12, (AF1) src_w, (AF1) src_h, (AF1) src_w, (AF1) src_h,
                   (AF1) uw, (AF1) uh);
        D3D12_CPU_DESCRIPTOR_HANDLE urtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
        urtv.ptr += (SIZE_T) kBuffers * rtv_size;
        barrier(list.Get(), up.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        list->OMSetRenderTargets(1, &urtv, FALSE, NULL);
        D3D12_VIEWPORT uvp = { 0, 0, (float) uw, (float) uh, 0.0f, 1.0f };
        D3D12_RECT usc = { 0, 0, uw, uh };
        list->RSSetViewports(1, &uvp);
        list->RSSetScissorRects(1, &usc);
        list->SetPipelineState(pso_easu.Get());
        list->SetGraphicsRootDescriptorTable(0, srv_frame);
        list->SetGraphicsRoot32BitConstants(1, 16, con, 0);
        list->DrawInstanced(3, 1, 0, 0);
        barrier(list.Get(), up.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }

    UINT index = swap->GetCurrentBackBufferIndex();
    ID3D12Resource *target = back[index].Get();
    barrier(list.Get(), target, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += (SIZE_T) index * rtv_size;
    const float black[4] = { 0, 0, 0, 1 };
    list->OMSetRenderTargets(1, &rtv, FALSE, NULL);
    list->ClearRenderTargetView(rtv, black, 0, NULL);
    D3D12_RECT scissor = { 0, 0, bb_w, bb_h };
    list->RSSetScissorRects(1, &scissor);
    if (fsr) {
        /* RCAS reads the upscaled picture pixel for pixel: place it on whole pixels */
        int ox = (int) floorf((bb_w - uw) / 2.0f), oy = (int) floorf((bb_h - uh) / 2.0f);
        AU1 con[16] = {};
        FsrRcasCon(con, 0.25f);   /* sharpness in stops: 0 = strongest */
        con[4] = (AU1) ox;
        con[5] = (AU1) oy;
        D3D12_VIEWPORT vp = { (float) ox, (float) oy, (float) uw, (float) uh, 0.0f, 1.0f };
        list->RSSetViewports(1, &vp);
        list->SetPipelineState(pso_rcas.Get());
        list->SetGraphicsRootDescriptorTable(0, srv_up);
        list->SetGraphicsRoot32BitConstants(1, 16, con, 0);
    } else {
        D3D12_VIEWPORT vp = { dx, dy, dw, dh, 0.0f, 1.0f };
        list->RSSetViewports(1, &vp);
        list->SetPipelineState(pso.Get());
        list->SetGraphicsRootDescriptorTable(0, srv_frame);
    }
    list->DrawInstanced(3, 1, 0, 0);
    barrier(list.Get(), target, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);

    if (fg_ctx) {
        /* timing of the real frames: generation only helps when the screen refreshes clearly faster
         * than frames arrive (30 fps game on a 60 Hz screen, 60 fps on 120 Hz and more) */
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        float delta_ms = 16.7f;
        if (frame) {
            if (last_frame.QuadPart) {
                double ms = (now.QuadPart - last_frame.QuadPart) * 1000.0 / qpf.QuadPart;
                if (ms > 250) fg_reset = true;  /* the picture stood still: start over */
                ms = std::min(ms, 250.0);
                delta_ms = (float) ms;
                frame_ms_avg = frame_ms_avg > 0 ? frame_ms_avg * 0.9 + ms * 0.1 : ms;
            }
            last_frame = now;
            if (refresh_check-- <= 0) {
                UpdateRefreshRate();
                refresh_check = 120;
            }
            double fps = frame_ms_avg > 0 ? 1000.0 / frame_ms_avg : 0;
            bool useful = fps > 1 && refresh_hz >= 1.7 * fps;
            fg_vote = useful == fg_generating ? 0 : fg_vote + 1;
            /* tell the GUI at once why nothing is generated (e.g. 60 fps on a 60 Hz screen) */
            if (fg_settle > 0 && --fg_settle == 0 && !useful && !fg_generating)
                report("@@FG standby %.0f %d", fps, refresh_hz);
            if (fg_vote >= 30) {
                fg_generating = useful;
                fg_vote = 0;
                fg_reset = true;
                report("@@FG %s %.0f %d", fg_generating ? "active" : "standby", fps, refresh_hz);
            }
        }
        float gx0 = std::max(dx, 0.0f), gy0 = std::max(dy, 0.0f);
        float gx1 = std::min(dx + dw, (float) bb_w), gy1 = std::min(dy + dh, (float) bb_h);
        ffxConfigureDescFrameGeneration cfg = {};
        cfg.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
        cfg.swapChain = swap.Get();
        cfg.frameGenerationCallback = ffx_generate;
        cfg.frameGenerationCallbackUserContext = &fg_ctx;
        cfg.frameGenerationEnabled = fg_generating;
        cfg.allowAsyncWorkloads = false;
        cfg.flags = 0;
        cfg.onlyPresentGenerated = false;
        cfg.generationRect = { (int32_t) gx0, (int32_t) gy0, (int32_t) (gx1 - gx0), (int32_t) (gy1 - gy0) };
        cfg.frameID = fg_frame_id;
        ffx.configure(&fg_ctx, &cfg.header);
        if (fg_generating) {
            ffxDispatchDescFrameGenerationPrepareV2 prep = {};
            prep.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2;
            prep.frameID = fg_frame_id;
            prep.flags = 0;
            prep.commandList = list.Get();
            prep.renderSize = { (uint32_t) bb_w, (uint32_t) bb_h };
            prep.jitterOffset = { 0, 0 };
            prep.motionVectorScale = { 1, 1 };
            prep.frameTimeDelta = delta_ms;
            prep.reset = fg_reset;
            prep.cameraNear = 0.1f;
            prep.cameraFar = 1000.0f;
            prep.cameraFovAngleVertical = 1.0f;
            prep.viewSpaceToMetersFactor = 1.0f;
            prep.depth = ffxApiGetResourceDX12(fg_depth.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ);
            prep.motionVectors = ffxApiGetResourceDX12(fg_motion.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ);
            prep.cameraUp[1] = 1.0f;
            prep.cameraRight[0] = 1.0f;
            prep.cameraForward[2] = 1.0f;
            ffx.dispatch(&fg_ctx, &prep.header);
            fg_reset = false;
        }
        fg_frame_id++;
    }

    const char *dump_path = g_getenv("IM_PRESENTER_DUMP");
    bool dump = dump_path && frame && ++dump_frames == 90;
    if (dump) {
        D3D12_RESOURCE_DESC td = target->GetDesc();
        UINT64 total = 0;
        dev->GetCopyableFootprints(&td, 0, 1, 0, &dump_fp, NULL, NULL, &total);
        D3D12_HEAP_PROPERTIES heap = { D3D12_HEAP_TYPE_READBACK };
        D3D12_RESOURCE_DESC bd = {};
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bd.Width = total;
        bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1;
        bd.SampleDesc.Count = 1;
        bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        dump = SUCCEEDED(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST,
                                                      NULL, IID_PPV_ARGS(&dump_buf)));
        if (dump) {
            barrier(list.Get(), target, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
            D3D12_TEXTURE_COPY_LOCATION d = {}, f = {};
            d.pResource = dump_buf.Get();
            d.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            d.PlacedFootprint = dump_fp;
            f.pResource = target;
            f.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            list->CopyTextureRegion(&d, 0, 0, 0, &f, NULL);
            barrier(list.Get(), target, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
        }
    }

    list->Close();
    ID3D12CommandList *lists[] = { list.Get() };
    queue->ExecuteCommandLists(1, lists);
    fence_value++;
    queue->Signal(fence.Get(), fence_value);
    if (dump) {
        WaitIdle();
        unsigned char *m = nullptr;
        if (SUCCEEDED(dump_buf->Map(0, NULL, (void **) &m))) {
            FILE *fp = fopen(dump_path, "wb");
            if (fp) {
                UINT w = dump_fp.Footprint.Width, h = dump_fp.Footprint.Height;
                fprintf(fp, "P6\n%u %u\n255\n", w, h);
                for (UINT y = 0; y < h; y++)
                    for (UINT x = 0; x < w; x++) fwrite(m + (size_t) y * dump_fp.Footprint.RowPitch + x * 4, 1, 3, fp);
                fclose(fp);
            }
            dump_buf->Unmap(0, NULL);
        }
        dump_buf.Reset();
    }
    allocator_fence[a] = fence_value;
    allocator_index = (a + 1) % kAllocators;
    if (frame) held[a] = gst_buffer_ref(frame->buffer);

    HRESULT hr;
    if (swap_ctx) hr = swap->Present(1, 0);
    else if (ultra) hr = swap->Present(0, tearing ? DXGI_PRESENT_ALLOW_TEARING : 0);
    else hr = swap->Present(1, 0);
    if (hr != S_OK) GST_WARNING("Present: 0x%08lx", (unsigned long) hr);
    GST_LOG("presented %dx%d view %.0fx%.0f", bb_w, bb_h, dw, dh);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        GST_ELEMENT_ERROR(sink, RESOURCE, FAILED, ("The graphics device was lost"), ("Present: 0x%08lx", (unsigned long) hr));
        closed = true;
    }

    /* while generating: real frames and frames actually shown, once a second ("@@FGRATE in out") */
    if (frame && swap_ctx) {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        rate_frames++;
        double s = rate_start.QuadPart ? (double) (now.QuadPart - rate_start.QuadPart) / qpf.QuadPart : 0;
        if (!rate_start.QuadPart || s >= 1.0) {
            DXGI_FRAME_STATISTICS st = {};
            bool have = SUCCEEDED(swap->GetFrameStatistics(&st));
            if (rate_start.QuadPart && fg_generating) {
                double shown = have && rate_presents ? (st.PresentCount - rate_presents) / s : 0;
                report("@@FGRATE %.0f %.0f", (rate_frames - 1) / s, shown);
            }
            rate_presents = have ? st.PresentCount : 0;
            rate_start = now;
            rate_frames = 1;
        }
    }
}

void Presenter::Frame (GstD3D12Frame *frame) {
    std::lock_guard<std::mutex> guard(render_lock);
    Render(frame);
}

void Presenter::SetUpscaling (bool on) {
    {
        std::lock_guard<std::mutex> guard(render_lock);
        if (on == up_wanted || closed) return;
        up_wanted = on;
        up_reported = -1;  /* the next picture reports whether it is upscaled */
        if (on && !pso_easu && !CreateUpscalePipelines(base_pd)) report("@@UPSCALE unavailable shader");
        if (!on) report("@@UPSCALE disabled");
    }
    if (hwnd) PostMessageW(hwnd, WM_APP_REDRAW, 0, 0);
}

/* FSR 3 needs AMD's own swap chain: the window's swap chain is rebuilt */
void Presenter::SetFrameGeneration (bool on) {
    {
        std::lock_guard<std::mutex> guard(render_lock);
        if (on == fg_wanted || closed || !hwnd) return;
        int w = bb_w > 0 ? bb_w : std::max((int) client_w, 1), h = bb_h > 0 ? bb_h : std::max((int) client_h, 1);
        WaitIdle();
        ReleaseSwapChain();
        fg_wanted = on;
        fg_announced = false;
        fg_generating = false;
        last_frame.QuadPart = 0;
        frame_ms_avg = 0;
        rate_frames = rate_presents = 0;
        rate_start.QuadPart = 0;
        if (!CreateSwapChain(w, h)) {
            GST_ERROR("could not rebuild the swap chain");
            report("@@FG unavailable the video window could not be rebuilt");
        }
        if (!on) report("@@FG off");
    }
    if (hwnd) PostMessageW(hwnd, WM_APP_REDRAW, 0, 0);
}

/* window thread: never blocks on a frame being drawn; tries again shortly instead */
void Presenter::Redraw () {
    if (!render_lock.try_lock()) {
        if (hwnd) SetTimer(hwnd, TIMER_REDRAW, 15, NULL);
        return;
    }
    Render(nullptr);
    render_lock.unlock();
}

void Presenter::SetView (bool keep, float sx, float sy, bool redraw) {
    {
        std::lock_guard<std::mutex> v(view_lock);
        keep_aspect = keep;
        scale_x = sx;
        scale_y = sy;
    }
    if (redraw && hwnd) PostMessageW(hwnd, WM_APP_REDRAW, 0, 0);
}

void Presenter::Shutdown () {
    {
        std::lock_guard<std::mutex> guard(render_lock);
        WaitIdle();
        ReleaseSwapChain();
        src.Reset();
        up.Reset();
        for (int i = 0; i < kAllocators; i++) gst_clear_buffer(&held[i]);
    }
    if (window_thread.joinable()) {
        if (hwnd) PostMessageW(hwnd, WM_APP_QUIT, 0, 0);
        window_thread.join();
    }
    if (window_ready) { CloseHandle(window_ready); window_ready = nullptr; }
    if (fence_event) { CloseHandle(fence_event); fence_event = nullptr; }
    if (gdev) { gst_object_unref(gdev); gdev = nullptr; }
}

/* ------------------------------------------------------------------ GStreamer element */

typedef struct _ImSink {
    GstVideoSink parent;
    GstD3D12Device *device;
    GstVideoInfo info;
    Presenter *presenter;
    GMutex lock;
    gboolean fullscreen, keep_aspect, redraw, frame_generation, upscaling;
    gfloat scale_x, scale_y;
} ImSink;

typedef struct _ImSinkClass {
    GstVideoSinkClass parent_class;
} ImSinkClass;

enum { PROP_0, PROP_FULLSCREEN, PROP_FORCE_ASPECT_RATIO, PROP_SCALE_X, PROP_SCALE_Y, PROP_REDRAW, PROP_FRAME_GENERATION,
       PROP_UPSCALING };

G_DEFINE_TYPE (ImSink, im_sink, GST_TYPE_VIDEO_SINK)
#define IM_SINK(o) ((ImSink *) (o))

static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE ("sink", GST_PAD_SINK, GST_PAD_ALWAYS,
    GST_STATIC_CAPS ("video/x-raw(" GST_CAPS_FEATURE_MEMORY_D3D12_MEMORY "), format=(string){ RGBA, BGRA }, "
                     "width=(int)[1,16384], height=(int)[1,16384], framerate=(fraction)[0/1,2147483647/1]"));

static void im_sink_set_property (GObject *object, guint id, const GValue *value, GParamSpec *pspec) {
    ImSink *self = IM_SINK(object);
    g_mutex_lock(&self->lock);
    bool view = false;
    switch (id) {
    case PROP_FULLSCREEN:
        self->fullscreen = g_value_get_boolean(value);
        if (self->presenter) self->presenter->SetFullscreen(self->fullscreen);
        break;
    case PROP_FORCE_ASPECT_RATIO: self->keep_aspect = g_value_get_boolean(value); view = true; break;
    case PROP_SCALE_X: self->scale_x = g_value_get_float(value); view = true; break;
    case PROP_SCALE_Y: self->scale_y = g_value_get_float(value); view = true; break;
    case PROP_REDRAW: self->redraw = g_value_get_boolean(value); view = self->redraw; break;
    case PROP_FRAME_GENERATION:
        self->frame_generation = g_value_get_boolean(value);
        if (self->presenter) self->presenter->SetFrameGeneration(self->frame_generation);
        break;
    case PROP_UPSCALING:
        self->upscaling = g_value_get_boolean(value);
        if (self->presenter) self->presenter->SetUpscaling(self->upscaling);
        break;
    default: G_OBJECT_WARN_INVALID_PROPERTY_ID(object, id, pspec);
    }
    if (view && self->presenter) {
        self->presenter->SetView(self->keep_aspect, self->scale_x, self->scale_y, self->redraw);
    }
    g_mutex_unlock(&self->lock);
}

static void im_sink_get_property (GObject *object, guint id, GValue *value, GParamSpec *pspec) {
    ImSink *self = IM_SINK(object);
    g_mutex_lock(&self->lock);
    switch (id) {
    case PROP_FULLSCREEN:
        g_value_set_boolean(value, self->presenter ? self->presenter->Fullscreen() : self->fullscreen);
        break;
    case PROP_FORCE_ASPECT_RATIO: g_value_set_boolean(value, self->keep_aspect); break;
    case PROP_SCALE_X: g_value_set_float(value, self->scale_x); break;
    case PROP_SCALE_Y: g_value_set_float(value, self->scale_y); break;
    case PROP_REDRAW: g_value_set_boolean(value, self->redraw); break;
    case PROP_FRAME_GENERATION: g_value_set_boolean(value, self->frame_generation); break;
    case PROP_UPSCALING: g_value_set_boolean(value, self->upscaling); break;
    default: G_OBJECT_WARN_INVALID_PROPERTY_ID(object, id, pspec);
    }
    g_mutex_unlock(&self->lock);
}

static void im_sink_finalize (GObject *object) {
    ImSink *self = IM_SINK(object);
    g_mutex_clear(&self->lock);
    G_OBJECT_CLASS(im_sink_parent_class)->finalize(object);
}

static void im_sink_set_context (GstElement *element, GstContext *context) {
    gst_d3d12_handle_set_context(element, context, -1, &IM_SINK(element)->device);
    GST_ELEMENT_CLASS(im_sink_parent_class)->set_context(element, context);
}

static gboolean im_sink_query (GstBaseSink *sink, GstQuery *query) {
    if (GST_QUERY_TYPE(query) == GST_QUERY_CONTEXT &&
        gst_d3d12_handle_context_query(GST_ELEMENT(sink), query, IM_SINK(sink)->device)) {
        return TRUE;
    }
    return GST_BASE_SINK_CLASS(im_sink_parent_class)->query(sink, query);
}

static gboolean im_sink_start (GstBaseSink *sink) {
    ImSink *self = IM_SINK(sink);
    if (!gst_d3d12_ensure_element_data(GST_ELEMENT(sink), -1, &self->device)) {
        GST_ELEMENT_ERROR(sink, RESOURCE, NOT_FOUND, ("No Direct3D 12 device"), (NULL));
        return FALSE;
    }
    return TRUE;
}

static gboolean im_sink_stop (GstBaseSink *sink) {
    ImSink *self = IM_SINK(sink);
    g_mutex_lock(&self->lock);
    Presenter *p = self->presenter;
    self->presenter = NULL;
    g_mutex_unlock(&self->lock);
    delete p;
    gst_clear_object(&self->device);
    return TRUE;
}

static gboolean im_sink_set_caps (GstBaseSink *sink, GstCaps *caps) {
    ImSink *self = IM_SINK(sink);
    if (!gst_video_info_from_caps(&self->info, caps)) return FALSE;
    g_mutex_lock(&self->lock);
    bool need = self->presenter == NULL;
    bool fg = self->frame_generation, upscale = self->upscaling, fs = self->fullscreen;
    g_mutex_unlock(&self->lock);
    if (!need) return TRUE;
    Presenter *p = new Presenter(GST_ELEMENT(sink));
    bool ultra = !gst_base_sink_get_sync(sink);
    if (!p->Init(self->device, GST_VIDEO_INFO_WIDTH(&self->info), GST_VIDEO_INFO_HEIGHT(&self->info), fg, upscale, ultra, fs)) {
        delete p;
        GST_ELEMENT_ERROR(sink, RESOURCE, FAILED, ("Could not start the Direct3D 12 presenter"), (NULL));
        return FALSE;
    }
    g_mutex_lock(&self->lock);
    p->SetView(self->keep_aspect, self->scale_x, self->scale_y, false);
    self->presenter = p;
    g_mutex_unlock(&self->lock);
    return TRUE;
}

static GstFlowReturn im_sink_show_frame (GstVideoSink *vsink, GstBuffer *buffer) {
    ImSink *self = IM_SINK(vsink);
    Presenter *p = self->presenter;
    if (!p) return GST_FLOW_NOT_NEGOTIATED;
    if (p->Closed()) return GST_FLOW_OK;
    GstMemory *mem = gst_buffer_peek_memory(buffer, 0);
    if (!gst_is_d3d12_memory(mem) || !gst_d3d12_device_is_equal(GST_D3D12_MEMORY_CAST(mem)->device, self->device)) {
        GST_ELEMENT_ERROR(vsink, STREAM, FAILED, ("The frame is not on this Direct3D 12 device"), (NULL));
        return GST_FLOW_ERROR;
    }
    GstD3D12Frame frame;
    if (!gst_d3d12_frame_map(&frame, &self->info, buffer, GST_MAP_READ_D3D12, GST_D3D12_FRAME_MAP_FLAG_NONE)) {
        GST_ELEMENT_ERROR(vsink, STREAM, FAILED, ("Could not map the video frame"), (NULL));
        return GST_FLOW_ERROR;
    }
    p->Frame(&frame);
    gst_d3d12_frame_unmap(&frame);
    return GST_FLOW_OK;
}

static void im_sink_class_init (ImSinkClass *klass) {
    GObjectClass *object_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseSinkClass *base_class = GST_BASE_SINK_CLASS(klass);
    GstVideoSinkClass *video_class = GST_VIDEO_SINK_CLASS(klass);

    object_class->set_property = im_sink_set_property;
    object_class->get_property = im_sink_get_property;
    object_class->finalize = im_sink_finalize;
    GParamFlags rw = (GParamFlags) (G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);
    g_object_class_install_property(object_class, PROP_FULLSCREEN,
        g_param_spec_boolean("fullscreen", "Fullscreen", "Borderless full screen", FALSE, rw));
    g_object_class_install_property(object_class, PROP_FORCE_ASPECT_RATIO,
        g_param_spec_boolean("force-aspect-ratio", "Force aspect ratio", "Keep the picture's proportions", TRUE, rw));
    g_object_class_install_property(object_class, PROP_SCALE_X,
        g_param_spec_float("scale-x", "Scale X", "Horizontal zoom around the centre", 0.01f, 100.0f, 1.0f, rw));
    g_object_class_install_property(object_class, PROP_SCALE_Y,
        g_param_spec_float("scale-y", "Scale Y", "Vertical zoom around the centre", 0.01f, 100.0f, 1.0f, rw));
    g_object_class_install_property(object_class, PROP_REDRAW,
        g_param_spec_boolean("redraw-on-update", "Redraw on update", "Redraw at once when the view changes", TRUE, rw));
    g_object_class_install_property(object_class, PROP_FRAME_GENERATION,
        g_param_spec_boolean("frame-generation", "Frame generation",
                             "AMD FSR 3 frame generation (needs the FidelityFX DLLs next to the program)", FALSE, rw));
    g_object_class_install_property(object_class, PROP_UPSCALING,
        g_param_spec_boolean("upscaling", "Upscaling",
                             "AMD FSR 1 upscaling and sharpening when the picture is shown bigger than it arrives",
                             FALSE, rw));

    element_class->set_context = im_sink_set_context;
    gst_element_class_set_static_metadata(element_class, "Infinite Mirror Direct3D 12 sink", "Sink/Video",
                                          "Shows Direct3D 12 frames, optionally with AMD FSR 1 upscaling and FSR 3 frame generation",
                                          "Infinite Mirror");
    gst_element_class_add_static_pad_template(element_class, &sink_template);
    base_class->start = im_sink_start;
    base_class->stop = im_sink_stop;
    base_class->set_caps = im_sink_set_caps;
    base_class->query = im_sink_query;
    video_class->show_frame = im_sink_show_frame;
}

static void im_sink_init (ImSink *self) {
    g_mutex_init(&self->lock);
    self->device = NULL;
    self->presenter = NULL;
    self->fullscreen = FALSE;
    self->keep_aspect = TRUE;
    self->redraw = TRUE;
    self->frame_generation = FALSE;
    self->upscaling = FALSE;
    self->scale_x = self->scale_y = 1.0f;
    gst_video_info_init(&self->info);
}

gboolean im_presenter_register (void) {
    static gsize once = 0;
    static gboolean ok = FALSE;
    if (g_once_init_enter(&once)) {
        GST_DEBUG_CATEGORY_INIT(im_sink_debug, "imd3d12sink", 0, "Infinite Mirror Direct3D 12 sink");
        ok = gst_element_register(NULL, "imd3d12sink", GST_RANK_NONE, im_sink_get_type());
        g_once_init_leave(&once, 1);
    }
    return ok;
}

#endif /* _WIN32 */
