/*
 * Infinite Mirror - Direct3D 12 video presenter (see im_present.h).
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#include "im_present.h"

#include <algorithm>
#include <vector>
#include <mmsystem.h>
#include <math.h>
#include <stdio.h>

static const char kShader[] =
    "Texture2D t0 : register(t0);\n"
    "SamplerState s0 : register(s0);\n"
    "struct VO { float4 pos : SV_Position; float2 uv : TEXCOORD0; };\n"
    "VO vs(uint id : SV_VertexID) {\n"
    "  VO o; o.uv = float2((id << 1) & 2, id & 2);\n"
    "  o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1); return o; }\n"
    "float4 ps(VO i) : SV_Target {\n"
    "  uint w, h; t0.GetDimensions(w, h);\n"
    "  float2 px = ddx(i.uv), py = ddy(i.uv);\n"
    /* shown smaller than it is: four samples per pixel, or thin lines and small text would flicker */
    "  if (abs(px.x) * w > 1.05 || abs(py.y) * h > 1.05) {\n"
    "    float2 a = px * 0.25, b = py * 0.25;\n"
    "    return float4((t0.Sample(s0, i.uv - a - b).rgb + t0.Sample(s0, i.uv + a - b).rgb +\n"
    "                   t0.Sample(s0, i.uv - a + b).rgb + t0.Sample(s0, i.uv + a + b).rgb) * 0.25, 1); }\n"
    "  return float4(t0.Sample(s0, i.uv).rgb, 1); }\n";

/* ------------------------------------------------------------------ setup */

D3D12_CPU_DESCRIPTOR_HANDLE Presenter::Rtv (UINT i) const {
    D3D12_CPU_DESCRIPTOR_HANDLE h = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    h.ptr += (SIZE_T) i * rtv_size;
    return h;
}

D3D12_CPU_DESCRIPTOR_HANDLE Presenter::SrvCpu (UINT i) const {
    D3D12_CPU_DESCRIPTOR_HANDLE h = srv_heap->GetCPUDescriptorHandleForHeapStart();
    h.ptr += (SIZE_T) i * srv_size;
    return h;
}

D3D12_GPU_DESCRIPTOR_HANDLE Presenter::Srv (UINT i) const {
    D3D12_GPU_DESCRIPTOR_HANDLE h = srv_heap->GetGPUDescriptorHandleForHeapStart();
    h.ptr += (UINT64) i * srv_size;
    return h;
}

bool Presenter::CreatePipeline () {
    vs = im_shader(kShader, sizeof(kShader) - 1, "vs", "vs_5_0");
    ps = im_shader(kShader, sizeof(kShader) - 1, "ps", "ps_5_0");
    if (!vs || !ps) return false;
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
    ComPtr<ID3DBlob> blob, err;
    if (FAILED(D3D12SerializeRootSignature(&rs, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err)) ||
        FAILED(dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root_signature)))) {
        GST_ERROR("root signature failed");
        return false;
    }
    D3D12_GRAPHICS_PIPELINE_STATE_DESC &pd = pipeline_desc;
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
    pd.SampleDesc.Count = 1;
    /* render targets: back buffers, then the upscaled picture */
    D3D12_DESCRIPTOR_HEAP_DESC hd = { D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, SRV_COUNT, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0 };
    if (FAILED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&srv_heap)))) return false;
    hd = { D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kBuffers + 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0 };
    if (FAILED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtv_heap)))) return false;
    rtv_size = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    srv_size = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    return CreateDrawing();
}

/* what depends on the format of the back buffers */
bool Presenter::CreateDrawing () {
    pipeline_desc.RTVFormats[0] = BackFormat();
    if (FAILED(dev->CreateGraphicsPipelineState(&pipeline_desc, IID_PPV_ARGS(pso.ReleaseAndGetAddressOf())))) {
        GST_ERROR("pipeline state failed");
        return false;
    }
    upscaled.Reset();
    if (want.upscaling) CreateUpscaling();
    return true;
}

void Presenter::CreateUpscaling () {
    if (!fsr1.Create(dev, pipeline_desc)) im_report("@@UPSCALE unavailable shader");
    if (!sharpener.Create(dev, pipeline_desc)) GST_WARNING("no sharpening after RTX");
}

bool Presenter::Init (GstD3D12Device *device, int video_w, int video_h, const Options &o) {
    gdev = (GstD3D12Device *) gst_object_ref(device);
    dev = gst_d3d12_device_get_device_handle(gdev);
    want = o;
    unscaler.SetDrawn(o.drawn_w, o.drawn_h);
    static bool timer = timeBeginPeriod(1) == TIMERR_NOERROR;     /* see im_rtxvsr.h */
    (void) timer;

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
    wchar_t title[256] = L"";
    MultiByteToWideChar(CP_UTF8, 0, name ? name : "Infinite Mirror", -1, title, 256);
    /* from here on the window may ask for a redraw: it waits for the lock */
    std::lock_guard<std::mutex> guard(render_lock);
    if (!window.Open(this, title, video_w, video_h, want.fullscreen)) {
        GST_ERROR("could not create the video window");
        return false;
    }
    if (!CreateSwapChain(std::max(window.Width(), 1), std::max(window.Height(), 1))) return false;
    if (want.neural_rendering) StartNeuralRendering();
    return true;
}

void Presenter::WarmUp (GstD3D12Device *device, const Options &o) {
    Presenter p(nullptr);
    p.gdev = (GstD3D12Device *) gst_object_ref(device);
    p.dev = gst_d3d12_device_get_device_handle(device);
    p.want = o;
    if (!p.CreatePipeline()) return;
    if (o.frame_generation) {
        MotionEstimator motion;
        motion.Create(p.dev, 1920, 1080);
    }
    if (o.upscaling && o.rtx) p.rtx.Create(p.dev, 1280, 720, 1920, 1080, RtxUpscaler::ENLARGE);
    if (o.hdr) p.rtx.Create(p.dev, 1280, 720, 1920, 1080, RtxUpscaler::HDR);
}

Presenter::~Presenter () {
    closed = true;
    {
        std::lock_guard<std::mutex> guard(render_lock);
        WaitIdle();
        nr.Stop();
        ReleaseSwapChain();
        src.Reset();
        upscaled.Reset();
        unscaler.Destroy();
        rtx.Destroy();
        hdr.Destroy();
        for (int i = 0; i < kAllocators; i++) gst_clear_buffer(&held[i]);
    }
    window.Close();
    if (fence_event) CloseHandle(fence_event);
    if (gdev) gst_object_unref(gdev);
}

/* ------------------------------------------------------------------ swap chain */

bool Presenter::GetBuffers () {
    for (UINT i = 0; i < kBuffers; i++) {
        if (FAILED(swap->GetBuffer(i, IID_PPV_ARGS(&back[i])))) return false;
        dev->CreateRenderTargetView(back[i].Get(), NULL, Rtv(i));
    }
    return true;
}

bool Presenter::CreateSwapChain (int w, int h) {
    HWND hwnd = window.Handle();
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
    desc.Format = BackFormat();
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = kBuffers;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;

    swap_flags = 0;
    if (want.frame_generation) {
        std::string why;
        swap = fg.CreateSwapChain(factory, queue.Get(), hwnd, desc, why);
        if (!swap) im_report("@@FG unavailable %s", why.c_str());
    }
    if (!swap) {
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
        if (waitable) WaitForSingleObjectEx(waitable, 100, FALSE);   /* it starts signalled; see Present() */
    }
    factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    SetColours();
    bb_w = w;
    bb_h = h;
    if (!GetBuffers()) return false;
    if (fg.OwnsSwapChain() && !fg.CreateGenerator(dev, swap.Get(), w, h, hdr_on)) {
        /* keep AMD's swap chain: it presents normally while generation is off */
        im_report("@@FG unavailable the frame generation context could not be created on this GPU");
    }
    return true;
}

void Presenter::ReleaseSwapChain () {
    fg.DestroyGenerator(swap.Get());
    for (UINT i = 0; i < kBuffers; i++) back[i].Reset();
    fg.DestroySwapChain();
    swap.Reset();
    if (waitable) CloseHandle(waitable);  /* GetFrameLatencyWaitableObject hands us a handle to close */
    waitable = nullptr;
}

void Presenter::WaitIdle () {
    if (!queue || !fence) return;
    queue->Signal(fence.Get(), ++fence_value);
    im_wait_fence(fence.Get(), fence_value, fence_event, 2000);
}

void Presenter::Resize (int w, int h) {
    WaitIdle();
    fg.DestroyGenerator(swap.Get());
    for (UINT i = 0; i < kBuffers; i++) back[i].Reset();
    HRESULT hr = swap->ResizeBuffers(kBuffers, w, h, BackFormat(), swap_flags);
    if (FAILED(hr)) {
        GST_WARNING("ResizeBuffers failed: 0x%08lx", (unsigned long) hr);
    } else {
        bb_w = w;
        bb_h = h;
        SetColours();
    }
    if (GetBuffers() && fg.OwnsSwapChain()) fg.CreateGenerator(dev, swap.Get(), bb_w, bb_h, hdr_on);
}

void Presenter::SetColours () {
    if (hdr_on && FAILED(swap->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)))
        GST_WARNING("the swap chain does not take the HDR10 colour space");
}

void Presenter::RebuildSwapChain () {
    int w = bb_w > 0 ? bb_w : std::max(window.Width(), 1), h = bb_h > 0 ? bb_h : std::max(window.Height(), 1);
    WaitIdle();
    ReleaseSwapChain();
    if (!CreateSwapChain(w, h)) {
        GST_ERROR("could not rebuild the swap chain");
        if (want.frame_generation) im_report("@@FG unavailable the video window could not be rebuilt");
    }
}

/* HDR as long as it is wanted and the screen has it switched on: that may change while the video plays, in Windows or
 * by moving the window to another screen */
void Presenter::FollowScreen () {
    if (want.hdr && screen_check-- <= 0) {
        screen_check = 60;
        HMONITOR monitor = MonitorFromWindow(window.Handle(), MONITOR_DEFAULTTONEAREST);
        if (!screen_factory || !screen_factory->IsCurrent() || monitor != screen_monitor) {
            screen_monitor = monitor;
            CreateDXGIFactory1(IID_PPV_ARGS(screen_factory.ReleaseAndGetAddressOf()));
            screen = im_hdr_screen(window.Handle());
            const char *test = getenv("IM_HDR");                   /* "sdr": as if HDR were off in Windows */
            if (test && !strcmp(test, "sdr")) screen.on = false;
        }
        if (!screen.on) ReportHdr(0);
    }
    const bool now = want.hdr && screen.on;
    if (now == hdr_on) return;
    WaitIdle();
    hdr_on = now;
    CreateDrawing();
    RebuildSwapChain();
}

/* 0 = the screen is not in HDR, 1 = our converter, 2 = RTX Video HDR */
void Presenter::ReportHdr (int how) {
    if (how == hdr_reported) return;
    hdr_reported = how;
    if (how) im_report("@@HDR on %s %.0f %.0f", how == 2 ? "rtx" : "own", screen.white, screen.peak);
    else im_report("@@HDR unavailable screen");
}

/* ------------------------------------------------------------------ textures */

bool Presenter::EnsureSource (int w, int h, DXGI_FORMAT format, bool writable) {
    if (src && src_w == w && src_h == h && src_format == format && (src_writable || !writable)) return true;
    WaitIdle();
    nr_valid = false;
    src = im_texture(dev, w, h, format, writable ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE, IM_SHADER_READ);
    if (!src) {
        GST_ERROR("could not allocate the %dx%d frame texture", w, h);
        return false;
    }
    dev->CreateShaderResourceView(src.Get(), NULL, SrvCpu(SRV_SOURCE));
    src_w = w;
    src_h = h;
    src_format = format;
    src_writable = writable;
    up_reported = -1;
    fg.SceneCut();
    return true;
}

bool Presenter::EnsureUpscaled (int w, int h) {
    if (upscaled && up_w == w && up_h == h) return true;
    WaitIdle();
    upscaled = im_texture(dev, w, h, BackFormat(), D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, IM_SHADER_READ);
    if (!upscaled) return false;
    dev->CreateShaderResourceView(upscaled.Get(), NULL, SrvCpu(SRV_UPSCALED));
    dev->CreateRenderTargetView(upscaled.Get(), NULL, Rtv(kBuffers));
    up_w = w;
    up_h = h;
    return true;
}

Presenter::Upscaler Presenter::ChooseUpscaler (int w, int h) {
    const int enlarge = RtxUpscaler::ENLARGE, to_hdr = RtxUpscaler::HDR;
    const bool bigger = want.upscaling && (w > src_w || h > src_h) && w <= 8192 && h <= 8192;
    rtx_does = 0;
    if (src_format == DXGI_FORMAT_R8G8B8A8_UNORM) {
        if (bigger && want.rtx && w <= 4096 && h <= 4096 && w >= 256 && h >= 256) rtx_does |= enlarge;
        if (hdr_on) rtx_does |= to_hdr;
    }
    static const char *wanted = getenv("IM_HDR");                  /* "own": never RTX Video HDR, to compare */
    if (wanted && !strcmp(wanted, "own")) rtx_failed |= to_hdr;
    /* RTX does what it can of the two, in one go */
    while (rtx_does &= ~rtx_failed) {
        const int out_w = rtx_does & enlarge ? w : src_w, out_h = rtx_does & enlarge ? h : src_h;
        if (rtx.Ready() && rtx.Fits(src_w, src_h, out_w, out_h, rtx_does)) break;
        WaitIdle();
        if (rtx.Create(dev, src_w, src_h, out_w, out_h, rtx_does)) {
            dev->CreateShaderResourceView(rtx.Output(), NULL, SrvCpu(SRV_RTX));
            break;
        }
        rtx_failed |= rtx.Refused() ? rtx.Refused() : rtx_does;
    }
    if (rtx_does & enlarge) return UP_RTX;
    return bigger && fsr1.Ready() && EnsureUpscaled(w, h) ? UP_FSR1 : UP_NONE;
}

/* the decoder's texture is only borrowed: copy it, and keep its buffer until the copy has run */
void Presenter::CopyFrame (GstD3D12Frame *frame, ID3D12Resource *to, int w, int h) {
    for (int i = 0; i < GST_VIDEO_MAX_PLANES; i++) {
        if (frame->fence[i].fence) queue->Wait(frame->fence[i].fence, frame->fence[i].fence_value);
    }
    im_barrier(list.Get(), to, IM_SHADER_READ, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION dst = {}, from = {};
    dst.pResource = to;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    from.pResource = frame->data[0];
    from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    from.SubresourceIndex = frame->subresource_index[0];
    const D3D12_RECT &pr = frame->plane_rect[0];
    D3D12_BOX box = { (UINT) pr.left, (UINT) pr.top, 0, (UINT) std::min<LONG>(pr.right, pr.left + w),
                      (UINT) std::min<LONG>(pr.bottom, pr.top + h), 1 };
    list->CopyTextureRegion(&dst, 0, 0, 0, &from, &box);
    im_barrier(list.Get(), to, D3D12_RESOURCE_STATE_COPY_DEST, IM_SHADER_READ);
}

/* ------------------------------------------------------------------ drawing */

/* draws the last frame (after copying the new one, if any) and presents it. render_lock held. */
void Presenter::Render (GstD3D12Frame *frame) {
    if (closed || !swap) return;
    FollowScreen();
    if (!swap) return;
    if (window.TakeResize()) {
        int w = window.Width(), h = window.Height();
        if (w > 0 && h > 0 && (w != bb_w || h != bb_h)) Resize(w, h);
    }
    if (!frame && !src) return;
    int sent_w = 0, sent_h = 0;
    bool undo = false;                                             /* the console's enlargement */
    if (frame) {
        const DXGI_FORMAT format = frame->data[0]->GetDesc().Format;
        sent_w = GST_VIDEO_INFO_WIDTH(&frame->info);
        sent_h = GST_VIDEO_INFO_HEIGHT(&frame->info);
        if (unscaler.Stale(sent_w, sent_h)) WaitIdle();
        undo = unscaler.Next(dev, sent_w, sent_h, format, fence->GetCompletedValue());
        if (!EnsureSource(undo ? unscaler.Width() : sent_w, undo ? unscaler.Height() : sent_h, format, undo)) return;
    }

    /* where the picture goes: fit (bars) or the whole window, then the GUI's scale (fill = zoom) */
    bool keep;
    float dw = (float) bb_w, dh = (float) bb_h;
    {
        std::lock_guard<std::mutex> v(view_lock);
        keep = keep_aspect;
        if (keep) {
            float s = std::min((float) bb_w / (float) src_w, (float) bb_h / (float) src_h);
            dw = (float) src_w * s;
            dh = (float) src_h * s;
        }
        dw *= scale_x;
        dh *= scale_y;
    }
    float dx = ((float) bb_w - dw) / 2, dy = ((float) bb_h - dh) / 2;
    window.SetPicture(dx, dy, dw, dh);

    /* upscaling when the picture is shown bigger than it arrives; plain bilinear otherwise */
    int uw = (int) (dw + 0.5f), uh = (int) (dh + 0.5f);
    Upscaler upscaler = ChooseUpscaler(uw, uh);
    if (want.upscaling && (int) upscaler != up_reported) {
        up_reported = upscaler;
        if (upscaler) im_report("@@UPSCALE on %dx%d %dx%d %s", src_w, src_h, uw, uh, upscaler == UP_RTX ? "rtx" : "fsr1");
        else if (fsr1.Ready()) im_report("@@UPSCALE off %dx%d", src_w, src_h);
    }

    /* without RTX Video HDR: our own converter, at the size the picture has by then */
    if (hdr_on && !(rtx_does & RtxUpscaler::HDR)) {
        const int w = rtx_does ? uw : src_w, h = rtx_does ? uh : src_h;
        if (!hdr.Fits(w, h)) {
            WaitIdle();
            if ((!hdr.Ready() && !hdr.Create(dev)) || !hdr.Resize(w, h)) {
                want.hdr = false;                                  /* the next picture is SDR again */
                im_report("@@HDR unavailable converter");
                return;
            }
            dev->CreateShaderResourceView(hdr.Output(), NULL, SrvCpu(SRV_HDR));
        }
    }

    /* no back buffer (the swap chain could not be rebuilt, e.g. device removed): nothing to draw on.
     * Checked before the command list is reset, so the list is never left open. */
    UINT index = swap->GetCurrentBackBufferIndex();
    ID3D12Resource *target = back[index].Get();
    int a = allocator_index;
    QueryPerformanceCounter(&clock_lap);
    if (!target || !im_wait_fence(fence.Get(), allocator_fence[a], fence_event, 1000)) return;
    Lap(TIME_CARD);
    gst_clear_buffer(&held[a]);
    allocators[a]->Reset();
    list->Reset(allocators[a].Get(), pso.Get());

    if (frame) {
        ID3D12Resource *arrived = undo ? unscaler.Input() : src.Get();
        CopyFrame(frame, arrived, sent_w, sent_h);
        if (undo) unscaler.Run(list.Get(), src.Get());
        unscaler.Check(list.Get(), arrived, fence_value + 1);
    }
    if (!want.neural_rendering) nr_valid = false;
    else if (frame || !nr_valid) nr_valid = nr.Record(list.Get(), src.Get(), fence_value + 1);
    if (nr_valid && nr.Generation() != nr_generation) {
        nr_generation = nr.Generation();
        dev->CreateShaderResourceView(nr.Output(), NULL, SrvCpu(SRV_NEURAL));
    }
    D3D12_GPU_DESCRIPTOR_HANDLE picture = Srv(nr_valid ? SRV_NEURAL : SRV_SOURCE);
    ID3D12Resource *from = nr_valid ? nr.Output() : src.Get();

    if (rtx_does) {
        /* it works in Direct3D 11, between two command lists */
        im_barrier(list.Get(), from, IM_SHADER_READ, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list->CopyResource(rtx.Input(), from);
        im_barrier(list.Get(), from, D3D12_RESOURCE_STATE_COPY_SOURCE, IM_SHADER_READ);
        if (!Submit()) return;
        rtx.Run(queue.Get());
        list->Reset(allocators[a].Get(), pso.Get());
        picture = Srv(SRV_RTX);
        from = rtx.Output();
    }
    if (hdr_on && !(rtx_does & RtxUpscaler::HDR)) {
        hdr.Convert(list.Get(), from, screen);
        picture = Srv(SRV_HDR);
    }
    if (hdr_on) ReportHdr(rtx_does & RtxUpscaler::HDR ? 2 : 1);

    list->SetGraphicsRootSignature(root_signature.Get());
    list->SetDescriptorHeaps(1, srv_heap.GetAddressOf());
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    if (upscaler == UP_FSR1) {
        im_barrier(list.Get(), upscaled.Get(), IM_SHADER_READ, D3D12_RESOURCE_STATE_RENDER_TARGET);
        D3D12_CPU_DESCRIPTOR_HANDLE rtv = Rtv(kBuffers);
        D3D12_RECT all = { 0, 0, uw, uh };
        list->OMSetRenderTargets(1, &rtv, FALSE, NULL);
        list->RSSetScissorRects(1, &all);
        fsr1.Upscale(list.Get(), picture, src_w, src_h, uw, uh);
        im_barrier(list.Get(), upscaled.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, IM_SHADER_READ);
    }

    im_barrier(list.Get(), target, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = Rtv(index);
    const float black[4] = { 0, 0, 0, 1 };
    D3D12_RECT all = { 0, 0, bb_w, bb_h };
    list->OMSetRenderTargets(1, &rtv, FALSE, NULL);
    list->ClearRenderTargetView(rtv, black, 0, NULL);
    list->RSSetScissorRects(1, &all);
    if (upscaler == UP_FSR1) picture = Srv(SRV_UPSCALED);
    /* an upscaled picture has the size it is shown at: place it on whole pixels, or it would be drawn blurred */
    const int px = (int) floorf((float) (bb_w - uw) / 2.0f), py = (int) floorf((float) (bb_h - uh) / 2.0f);
    if (upscaler == UP_FSR1 && want.sharpness > 0) {
        fsr1.Sharpen(list.Get(), picture, px, py, uw, uh, want.sharpness);
    } else if (upscaler == UP_RTX && want.sharpness > 0 && sharpener.Ready()) {
        sharpener.Draw(list.Get(), picture, px, py, uw, uh, (float) uh / (float) src_h, want.sharpness, hdr_on);
    } else {
        D3D12_VIEWPORT vp = { dx, dy, dw, dh, 0.0f, 1.0f };
        if (upscaler) vp = { (float) px, (float) py, (float) uw, (float) uh, 0.0f, 1.0f };
        list->RSSetViewports(1, &vp);
        list->SetPipelineState(pso.Get());
        list->SetGraphicsRootDescriptorTable(0, picture);
        list->DrawInstanced(3, 1, 0, 0);
    }
    im_barrier(list.Get(), target, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);

    RECT shown = { (LONG) std::max(dx, 0.0f), (LONG) std::max(dy, 0.0f), (LONG) std::min(dx + dw, (float) bb_w),
                   (LONG) std::min(dy + dh, (float) bb_h) };
    fg.Prepare(list.Get(), swap.Get(), target, window.Handle(), shown, frame != nullptr);

    bool dump = frame && RecordDump(target);
    if (!Submit()) return;
    fg.Submitted(queue.Get());
    if (dump) SaveDump();
    allocator_fence[a] = fence_value;
    allocator_index = (a + 1) % kAllocators;
    if (frame) held[a] = gst_buffer_ref(frame->buffer);
    Lap(TIME_DRAW);
    Present(frame != nullptr);
    Lap(TIME_SCREEN);
    if (frame) Account();
}

void Presenter::Lap (int what) {
    static const double per_ms = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return (double) f.QuadPart / 1000; }();
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    spent[what] += (double) (now.QuadPart - clock_lap.QuadPart) / per_ms;
    clock_lap = now;
}

/* what one picture costs, on average: the card still busy with an older one, drawing, handing over, room on the screen */
void Presenter::Account () {
    clock_frames++;
    if (!clock_start.QuadPart) clock_start = clock_lap;
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    if (clock_lap.QuadPart - clock_start.QuadPart < f.QuadPart) return;
    double all = 0;
    for (double &ms : spent) all += ms /= clock_frames;
    if (all > 30 && clock_told < 20) {
        clock_told++;
        im_report("@@SLOW %.0f ms: card %.0f draw %.0f present %.0f screen %.0f", all, spent[TIME_CARD], spent[TIME_DRAW],
                  spent[TIME_PRESENT], spent[TIME_SCREEN]);
    }
    for (double &ms : spent) ms = 0;
    clock_frames = 0;
    clock_start = clock_lap;
}

bool Presenter::Submit () {
    if (FAILED(list->Close())) {
        GST_ERROR("invalid command list");
        return false;
    }
    ID3D12CommandList *lists[] = { list.Get() };
    queue->ExecuteCommandLists(1, lists);
    queue->Signal(fence.Get(), ++fence_value);
    return true;
}

void Presenter::Present (bool new_frame) {
    bool wait_for_screen = fg.OwnsSwapChain() || !want.show_at_once;
    HRESULT hr = wait_for_screen ? swap->Present(1, 0) : swap->Present(0, tearing ? DXGI_PRESENT_ALLOW_TEARING : 0);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        GST_ELEMENT_ERROR(sink, RESOURCE, FAILED, ("The graphics device was lost"), ("Present: 0x%08lx", (unsigned long) hr));
        closed = true;
        return;
    }
    if (hr != S_OK) GST_WARNING("Present: 0x%08lx", (unsigned long) hr);
    fg.Presented(new_frame);
    Lap(TIME_PRESENT);
    /* Wait here until the screen has room for the next picture, not at the start of the next Render(): there the
     * frame is already in hand and grows old while waiting, here the pipeline keeps replacing it with newer ones. */
    if (waitable) WaitForSingleObjectEx(waitable, 100, FALSE);
}

void Presenter::Frame (GstD3D12Frame *frame) {
    std::lock_guard<std::mutex> guard(render_lock);
    Render(frame);
}

/* window thread: never blocks on a frame being drawn; tries again shortly instead */
void Presenter::WindowRedraw () {
    if (!render_lock.try_lock()) {
        window.Redraw(15);
        return;
    }
    Render(nullptr);
    render_lock.unlock();
}

void Presenter::WindowClosed () {
    if (!closed.exchange(true)) GST_ELEMENT_ERROR(sink, RESOURCE, NOT_FOUND, ("Output window was closed"), (NULL));
}

/* ------------------------------------------------------------------ switches */

void Presenter::SetUpscaling (bool on) {
    {
        std::lock_guard<std::mutex> guard(render_lock);
        if (on == want.upscaling || closed) return;
        want.upscaling = on;
        up_reported = -1;  /* the next picture reports whether it is upscaled */
        if (on) CreateUpscaling();
        if (!on) im_report("@@UPSCALE disabled");
    }
    window.Redraw();
}

void Presenter::SetRtx (bool on) {
    {
        std::lock_guard<std::mutex> guard(render_lock);
        if (on == want.rtx || closed) return;
        want.rtx = on;
        rtx_failed = 0;
    }
    window.Redraw();
}

/* FSR 3 needs AMD's own swap chain: the window's swap chain is rebuilt */
void Presenter::SetFrameGeneration (bool on) {
    {
        std::lock_guard<std::mutex> guard(render_lock);
        if (on == want.frame_generation || closed) return;
        want.frame_generation = on;
        fg.Restart();
        RebuildSwapChain();
        if (!on) im_report("@@FG off");
    }
    window.Redraw();
}

void Presenter::SetHdr (bool on) {
    {
        std::lock_guard<std::mutex> guard(render_lock);
        if (on == want.hdr || closed) return;
        want.hdr = on;
        screen_check = 0;
        hdr_reported = -1;
        if (!on) im_report("@@HDR off");
    }
    window.Redraw();
}

void Presenter::SetSharpness (float v) {
    {
        std::lock_guard<std::mutex> guard(render_lock);
        want.sharpness = v;
    }
    window.Redraw();
}

void Presenter::SetDrawnSize (int w, int h) {
    std::lock_guard<std::mutex> guard(render_lock);
    if (closed) return;
    WaitIdle();
    unscaler.SetDrawn(w, h);                                       /* from the next picture on */
}

/* the GUI passes the file in the environment: a path cannot travel in a pipeline description */
void Presenter::StartNeuralRendering () {
    gunichar2 *path = g_utf8_to_utf16(g_getenv("IM_DLSSNR_RUNTIME") ? g_getenv("IM_DLSSNR_RUNTIME") : "", -1, NULL, NULL, NULL);
    if (path && *path) {
        nr.SetIntensity(want.neural_intensity);
        nr.Start(dev, queue.Get(), fence.Get(), (const wchar_t *) path);
    } else {
        im_report("@@NR failed file|0|no DLSS 5 file has been chosen");
        want.neural_rendering = false;
    }
    g_free(path);
}

void Presenter::SetNeuralRendering (bool on) {
    {
        std::lock_guard<std::mutex> guard(render_lock);
        if (on == want.neural_rendering || closed) return;
        want.neural_rendering = on;
        nr_valid = false;
        if (on) {
            StartNeuralRendering();
        } else {
            WaitIdle();
            nr.Stop();
            im_report("@@NR off");
        }
    }
    window.Redraw();
}

void Presenter::SetNeuralIntensity (float v) {
    std::lock_guard<std::mutex> guard(render_lock);
    want.neural_intensity = v;
    nr.SetIntensity(v);
}

void Presenter::SetView (bool keep, float sx, float sy, bool redraw) {
    {
        std::lock_guard<std::mutex> v(view_lock);
        keep_aspect = keep;
        scale_x = sx;
        scale_y = sy;
    }
    if (redraw) window.Redraw();
}

/* ------------------------------------------------------------------ debugging */

bool Presenter::RecordDump (ID3D12Resource *target) {
    static const char *path = g_getenv("IM_PRESENTER_DUMP"), *when = g_getenv("IM_PRESENTER_DUMP_FRAME");
    if (!path) return false;
    ++dump_frames;
    /* one frame, or a list: "1,10,30" */
    bool wanted = false;
    for (const char *p = when ? when : "90"; p && !wanted; p = strchr(p, ',') ? strchr(p, ',') + 1 : nullptr)
        wanted = atoi(p) == dump_frames;
    if (!wanted) return false;
    D3D12_RESOURCE_DESC td = target->GetDesc();
    UINT64 total = 0;
    dev->GetCopyableFootprints(&td, 0, 1, 0, &dump_layout, NULL, NULL, &total);
    D3D12_HEAP_PROPERTIES heap = { D3D12_HEAP_TYPE_READBACK };
    D3D12_RESOURCE_DESC bd = {};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = total;
    bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1;
    bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, NULL,
                                            IID_PPV_ARGS(&dump_buffer)))) return false;
    im_barrier(list.Get(), target, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION to = {}, from = {};
    to.pResource = dump_buffer.Get();
    to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    to.PlacedFootprint = dump_layout;
    from.pResource = target;
    from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    list->CopyTextureRegion(&to, 0, 0, 0, &from, NULL);
    im_barrier(list.Get(), target, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
    return true;
}

void Presenter::SaveDump () {
    im_wait_fence(fence.Get(), fence_value, fence_event, 2000);
    unsigned char *m = nullptr;
    char name[1024];
    g_snprintf(name, sizeof name, "%s.%d.ppm", g_getenv("IM_PRESENTER_DUMP"), dump_frames);
    FILE *fp = SUCCEEDED(dump_buffer->Map(0, NULL, (void **) &m)) ? fopen(name, "wb") : nullptr;
    if (fp) {
        UINT w = dump_layout.Footprint.Width, h = dump_layout.Footprint.Height;
        /* HDR10: two bytes for each value, 0-1023 on the PQ curve */
        const bool ten = dump_layout.Footprint.Format == DXGI_FORMAT_R10G10B10A2_UNORM || dump_layout.Footprint.Format == DXGI_FORMAT_R10G10B10A2_TYPELESS;
        fprintf(fp, "P6\n%u %u\n%d\n", w, h, ten ? 1023 : 255);
        std::vector<unsigned char> row((size_t) w * (ten ? 6 : 3));
        for (UINT y = 0; y < h; y++) {
            const unsigned char *in = m + (size_t) y * dump_layout.Footprint.RowPitch;
            for (UINT x = 0; x < w; x++) {
                if (!ten) memcpy(&row[(size_t) x * 3], in + (size_t) x * 4, 3);
                else for (int c = 0; c < 3; c++) {
                    unsigned v = ((const uint32_t *) in)[x] >> (10 * c) & 1023;
                    row[(size_t) x * 6 + (size_t) c * 2] = (unsigned char) (v >> 8);
                    row[(size_t) x * 6 + (size_t) c * 2 + 1] = (unsigned char) v;
                }
            }
            fwrite(row.data(), 1, row.size(), fp);
        }
        fclose(fp);
    }
    dump_buffer.Reset();
}
