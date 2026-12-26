/*
 * Infinite Mirror - DLSS 5 Neural Rendering on the video (see im_dlssnr.h).
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#include "im_dlssnr.h"

#include <algorithm>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "../dlss_bridge/dlss_bridge.h"
#include "im_ngx.h"

typedef im_nr_bridge_t Bridge;

/* ------------------------------------------------------------------ the driver's NGX */

typedef unsigned (*PfnInitExt) (unsigned long long, const wchar_t *, ID3D12Device *, unsigned, const void *);
typedef unsigned (*PfnAllocateParameters) (NgxParameters **);

/* The parameter block comes from the driver: a runtime expects the driver's own. The driver is never asked for
 * the neural rendering feature itself. One per process, never freed. */
static NgxParameters *driver_parameters (ID3D12Device *dev, const wchar_t *data_folder, unsigned *code, const char **why) {
    static NgxParameters *params = nullptr;
    if (params) return params;
    *code = 0;
    wchar_t path[MAX_PATH] = L"";
    DWORD size = sizeof(path);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\NVIDIA Corporation\\Global\\NGXCore", L"FullPath", RRF_RT_REG_SZ, NULL,
                     path, &size) != ERROR_SUCCESS) {
        *why = "no NVIDIA driver with NGX on this PC";
        return nullptr;
    }
    std::wstring dll = std::wstring(path) + L"\\_nvngx.dll";
    HMODULE m = LoadLibraryExW(dll.c_str(), NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    PfnInitExt init = m ? (PfnInitExt) (void *) GetProcAddress(m, "NVSDK_NGX_D3D12_Init_Ext") : nullptr;
    PfnAllocateParameters allocate = m ? (PfnAllocateParameters) (void *) GetProcAddress(m, "NVSDK_NGX_D3D12_AllocateParameters") : nullptr;
    if (!init || !allocate) {
        *code = GetLastError();
        *why = "the driver's _nvngx.dll could not be used";
        return nullptr;
    }
    *code = init(0x24480451ull, data_folder, dev, 0x15, NULL);
    if (*code != 1) {
        *why = "the driver's NGX refused to start";
        return nullptr;
    }
    NgxParameters *p = nullptr;
    *code = allocate(&p);
    if (*code != 1 || !p) {
        *why = "the driver's NGX gave no parameter block";
        return nullptr;
    }
    /* write, then read back, one of each kind we use: proves that the virtual functions are where we think */
    unsigned u = 0;
    int i = 0;
    float f = 0;
    ID3D12Resource *r = nullptr, *fake = (ID3D12Resource *) (UINT_PTR) 0x12340;
    p->Set("InfiniteMirror.U", 0xFEDC1234u);
    p->Set("InfiniteMirror.I", -77);
    p->Set("InfiniteMirror.F", 0.375f);
    p->Set("InfiniteMirror.R", fake);
    if (p->Get("InfiniteMirror.U", &u) != 1 || p->Get("InfiniteMirror.I", &i) != 1 || p->Get("InfiniteMirror.F", &f) != 1 ||
        p->Get("InfiniteMirror.R", &r) != 1 || u != 0xFEDC1234u || i != -77 || f != 0.375f || r != fake) {
        *code = 0;
        *why = "this driver's NGX parameters have an unknown layout";
        return nullptr;
    }
    p->Reset();
    return params = p;
}

static const Bridge *load_bridge () {
    static const Bridge *bridge = nullptr;
    if (bridge) return bridge;
    std::wstring path = std::wstring(im_program_folder()) + L"nvngx.dll_dlssnr.dll";
    HMODULE m = LoadLibraryExW(path.c_str(), NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    im_nr_get_bridge_t get = m ? (im_nr_get_bridge_t) (void *) GetProcAddress(m, IM_NR_GET_BRIDGE) : nullptr;
    const Bridge *b = get ? get() : nullptr;
    if (b && b->version == IM_NR_API_VERSION) bridge = b;
    return bridge;
}

static const char *ngx_error (unsigned code) {
    switch (code) {
    case 0xBAD00001u: return "this DLSS 5 file does not support this graphics card";
    case 0xBAD00002u: return "platform error: this DLSS 5 file does not work on this PC";
    case 0xBAD00005u: return "invalid parameter: this DLSS 5 version expects something else";
    case 0xBAD00007u: return "not initialised";
    case 0xBAD00008u: case 0xBAD0000Eu: return "picture format not accepted";
    case 0xBAD0000Bu: return "the network could not be built";
    case 0xBAD0000Cu: return "the graphics driver is too old for this DLSS 5 file";
    case 0xBAD0000Du: return "not enough video memory";
    case 0xBAD00010u: return "parameter not supported by this DLSS 5 version";
    case 0xBAD00011u: return "denied by the DLSS 5 file";
    case IM_NR_CRASHED: return "the DLSS 5 file crashed: it is probably made for other graphics cards";
    case IM_NR_NOT_LOADED: return "Windows could not load the DLSS 5 file";
    case IM_NR_NOT_RUNTIME: return "the chosen file is not a DLSS 5 Neural Rendering runtime";
    }
    return "unknown error";
}

std::wstring im_dlssnr_data_folder (const std::wstring &runtime) {
    size_t slash = runtime.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"." : runtime.substr(0, slash);
}

/* ------------------------------------------------------------------ shaders
 * prepare: the picture, reduced to the runtime's resolution, as 16-bit floats (sRGB values as they are: the network
 *          was trained on displayed pictures);
 * blend:   full-resolution picture + what the runtime changed. */

static const char kShaders[] =
    "Texture2D<float4> picture : register(t0); Texture2D<float4> before : register(t1); Texture2D<float4> after : register(t2);\n"
    "RWTexture2D<float4> target : register(u0);\n"
    "SamplerState s : register(s0);\n"
    "cbuffer C : register(b0) { float2 texel; float intensity; float taps; };\n"      /* texel = 1 / size of the target */
    "[numthreads(8, 8, 1)] void prepare(uint3 id : SV_DispatchThreadID) {\n"
    "  float3 c = 0;\n"
    "  int n = (int) taps;\n"                                                         /* area average when reducing */
    "  for (int y = 0; y < n; y++) for (int x = 0; x < n; x++)\n"
    "    c += picture.SampleLevel(s, (id.xy + (float2(x, y) + 0.5) / n) * texel, 0).rgb;\n"
    "  target[id.xy] = float4(c / (n * n), 1); }\n"
    "[numthreads(8, 8, 1)] void blend(uint3 id : SV_DispatchThreadID) {\n"
    "  float2 uv = (id.xy + 0.5) * texel;\n"
    "  float3 change = after.SampleLevel(s, uv, 0).rgb - before.SampleLevel(s, uv, 0).rgb;\n"
    "  change = any(isnan(change)) || any(isinf(change)) ? 0 : change;\n"
    "  target[id.xy] = float4(saturate(picture[id.xy].rgb + change * intensity), 1); }\n";

enum { SRV_PICTURE, SRV_BEFORE, SRV_AFTER, UAV_COLOR, UAV_ENHANCED, DESCRIPTORS };

bool NeuralRenderer::CreatePipelines () {
    D3D12_DESCRIPTOR_RANGE srv = { D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 0, 0, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND };
    D3D12_DESCRIPTOR_RANGE uav = { D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND };
    D3D12_ROOT_PARAMETER p[3] = {};
    p[0].ParameterType = p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    p[0].DescriptorTable = { 1, &srv };
    p[1].DescriptorTable = { 1, &uav };
    p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    p[2].Constants.Num32BitValues = 4;
    D3D12_STATIC_SAMPLER_DESC sampler = {};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    D3D12_ROOT_SIGNATURE_DESC rs = { 3, p, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE };
    ComPtr<ID3DBlob> blob;
    if (FAILED(D3D12SerializeRootSignature(&rs, D3D_ROOT_SIGNATURE_VERSION_1, &blob, NULL)) ||
        FAILED(dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)))) return false;
    ComPtr<ID3DBlob> prepare = im_shader(kShaders, sizeof(kShaders) - 1, "prepare", "cs_5_0"),
                     blend = im_shader(kShaders, sizeof(kShaders) - 1, "blend", "cs_5_0");
    if (!prepare || !blend) return false;
    D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
    pd.pRootSignature = root.Get();
    pd.CS = { prepare->GetBufferPointer(), prepare->GetBufferSize() };
    if (FAILED(dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&pso_prepare)))) return false;
    pd.CS = { blend->GetBufferPointer(), blend->GetBufferSize() };
    if (FAILED(dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&pso_blend)))) return false;

    D3D12_QUERY_HEAP_DESC qh = { D3D12_QUERY_HEAP_TYPE_TIMESTAMP, kSlots * 2, 0 };
    D3D12_HEAP_PROPERTIES readback = { D3D12_HEAP_TYPE_READBACK };
    D3D12_RESOURCE_DESC bd = {};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = kSlots * 2 * sizeof(UINT64);
    bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1;
    bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(dev->CreateQueryHeap(&qh, IID_PPV_ARGS(&queries))) ||
        FAILED(dev->CreateCommittedResource(&readback, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, NULL,
                                            IID_PPV_ARGS(&query_buffer))) ||
        FAILED(queue->GetTimestampFrequency(&ticks_per_second))) ticks_per_second = 0;   /* it works without */
    return true;
}

/* ------------------------------------------------------------------ building, on its own thread */

void NeuralRenderer::Fail (const char *step, unsigned code) {
    im_report("@@NR failed %s|0x%08X|%s", step, code, ngx_error(code));
}

bool NeuralRenderer::Load () {
    im_report("@@NR loading");
    std::wstring folder = im_dlssnr_data_folder(runtime);
    unsigned code = 0;
    const char *why = "";
    params = driver_parameters(dev, folder.c_str(), &code, &why);
    if (!params) {
        im_report("@@NR failed driver|0x%08X|%s", code, why);
        return false;
    }
    bridge = load_bridge();
    if (!bridge) {
        im_report("@@NR failed bridge|0x%08lX|nvngx.dll_dlssnr.dll is missing next to uxplay.exe", GetLastError());
        return false;
    }
    code = bridge->open(runtime.c_str(), folder.c_str(), dev, params);
    if (code != IM_NR_OK) {
        if (code == IM_NR_NOT_LOADED || code == IM_NR_CRASHED) printf("DLSS 5: Windows error 0x%lx\n", bridge->last_error());
        Fail("load", code);
        if (code == IM_NR_CRASHED || code == IM_NR_NOT_LOADED || code == IM_NR_NOT_RUNTIME) bridge = nullptr;
        return false;
    }
    return CreatePipelines();
}

void NeuralRenderer::FreeSet () {
    if (set.feature && bridge) bridge->release(set.feature);
    set = Set();
}

bool NeuralRenderer::Build (const Job &j) {
    im_report("@@NR building %dx%d", j.nr_w, j.nr_h);
    Set s;
    s.w = j.w;
    s.h = j.h;
    s.nr_w = j.nr_w;
    s.nr_h = j.nr_h;
    const D3D12_RESOURCE_FLAGS uav = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    const D3D12_RESOURCE_STATES read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    s.color = im_texture(dev, j.nr_w, j.nr_h, DXGI_FORMAT_R16G16B16A16_FLOAT, uav, read);
    s.result = im_texture(dev, j.nr_w, j.nr_h, DXGI_FORMAT_R16G16B16A16_FLOAT, uav, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    /* a video has neither: flat depth, nothing moves (new textures are filled with zeros) */
    s.depth = im_texture(dev, j.nr_w, j.nr_h, DXGI_FORMAT_R32_FLOAT, uav, read);
    s.motion = im_texture(dev, j.nr_w, j.nr_h, DXGI_FORMAT_R16G16_FLOAT, uav, read);
    s.enhanced = im_texture(dev, j.w, j.h, DXGI_FORMAT_R8G8B8A8_UNORM, uav, IM_SHADER_READ);
    D3D12_DESCRIPTOR_HEAP_DESC hd = { D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, DESCRIPTORS, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0 };
    if (!s.color || !s.result || !s.depth || !s.motion || !s.enhanced || FAILED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&s.heap)))) {
        Fail("textures", 0xBAD0000Du);
        return false;
    }
    UINT step = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto at = [&](int i) {
        D3D12_CPU_DESCRIPTOR_HANDLE h = s.heap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += (SIZE_T) i * step;
        return h;
    };
    dev->CreateShaderResourceView(s.color.Get(), NULL, at(SRV_BEFORE));
    dev->CreateShaderResourceView(s.result.Get(), NULL, at(SRV_AFTER));
    dev->CreateUnorderedAccessView(s.color.Get(), NULL, NULL, at(UAV_COLOR));
    dev->CreateUnorderedAccessView(s.enhanced.Get(), NULL, NULL, at(UAV_ENHANCED));

    NgxParameters *p = params;
    p->Reset();
    const unsigned w = (unsigned) j.nr_w, h = (unsigned) j.nr_h;
    p->Set("CreationNodeMask", 1u);
    p->Set("VisibilityNodeMask", 1u);
    p->Set("Width", w);
    p->Set("Height", h);
    p->Set("OutWidth", w);
    p->Set("OutHeight", h);
    p->Set("PerfQualityValue", 2u);
    p->Set("DLSSNR.Enabled", 1u);
    p->Set("DLSSNR.Width", w);
    p->Set("DLSSNR.Height", h);
    p->Set("DLSSNR.Hint.Render.Preset", 0u);       /* the runtime's default */
    p->Set("DLSSNR.Intensity", 1.0f);              /* ours is applied when blending: it can change at any time */
    p->Set("DLSSNR.Style", 0u);
    p->Set("DLSSNR.LocalStructureStrength", 1.0f);
    p->Set("DLSSNR.LocalToneStrength", 1.0f);
    p->Set("DLSSNR.UseAutoMask", 1u);
    p->Set("DLSSNR.UICorrection", 1u);

    /* its own queue: the network's weights are uploaded while the video goes on */
    ComPtr<ID3D12CommandQueue> q;
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> done;
    D3D12_COMMAND_QUEUE_DESC qd = { D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_COMMAND_QUEUE_PRIORITY_NORMAL, D3D12_COMMAND_QUEUE_FLAG_NONE, 0 };
    if (FAILED(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&q))) ||
        FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc))) ||
        FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), NULL, IID_PPV_ARGS(&list))) ||
        FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&done)))) {
        Fail("queue", 0xBAD00002u);
        return false;
    }
    unsigned code = bridge->create(list.Get(), p, &s.feature);
    if (code != IM_NR_OK || !s.feature) {
        if (code == IM_NR_CRASHED) printf("DLSS 5: exception 0x%lx\n", bridge->last_error());
        Fail("create", code == IM_NR_OK ? 0xBAD0000Bu : code);
        return false;
    }
    list->Close();
    ID3D12CommandList *lists[] = { list.Get() };
    q->ExecuteCommandLists(1, lists);
    q->Signal(done.Get(), 1);
    HANDLE e = CreateEventW(NULL, FALSE, FALSE, NULL);
    bool ok = im_wait_fence(done.Get(), 1, e, 20000);
    CloseHandle(e);
    if (!ok || FAILED(dev->GetDeviceRemovedReason())) {
        Fail("build", 0xBAD00002u);
        return false;                              /* the feature is left alone: the GPU may still be using it */
    }
    set = s;
    return true;
}

void NeuralRenderer::Loop () {
    bool loaded = Load();
    std::unique_lock<std::mutex> l(lock);
    if (!loaded) state = OFF;
    HANDLE e = CreateEventW(NULL, FALSE, FALSE, NULL);
    while (loaded) {
        wake.wait(l, [&] { return quit || have_job; });
        if (quit) break;
        Job j = job;
        have_job = false;
        state = BUILDING;                          /* Record() keeps its hands off the set from here */
        UINT64 used = last_use;
        l.unlock();
        bool ok = im_wait_fence(fence.Get(), used, e, 5000);
        if (ok) {
            FreeSet();
            ok = Build(j);
        }
        l.lock();
        if (have_job) continue;                    /* the picture changed size meanwhile */
        state = ok ? READY : OFF;
        if (!ok) break;
        samples = 0;
        ms = 0;
        generation++;
        im_report("@@NR active %dx%d", j.nr_w, j.nr_h);
    }
    CloseHandle(e);
}

void NeuralRenderer::Start (ID3D12Device *d, ID3D12CommandQueue *q, ID3D12Fence *f, const std::wstring &dll) {
    if (thread.joinable()) return;
    dev = d;
    queue = q;
    fence = f;
    runtime = dll;
    state = IDLE;
    quit = have_job = false;
    area = 0;
    changes = 0;
    QueryPerformanceFrequency(&frequency);
    last_record.QuadPart = 0;
    memset(slot_fence, 0, sizeof(slot_fence));
    thread = std::thread(&NeuralRenderer::Loop, this);
}

void NeuralRenderer::Stop () {
    if (!thread.joinable()) return;
    {
        std::lock_guard<std::mutex> guard(lock);
        quit = true;
    }
    wake.notify_all();
    thread.join();
    FreeSet();
    if (bridge) bridge->close(dev);
    bridge = nullptr;
    pso_prepare.Reset();
    pso_blend.Reset();
    root.Reset();
    queries.Reset();
    query_buffer.Reset();
    fence.Reset();
    queue.Reset();
}

/* ------------------------------------------------------------------ every picture. lock held, except Record */

/* asks for a set for pictures of w x h, computing about 'area' pixels */
void NeuralRenderer::Request (int w, int h) {
    double full = (double) w * h;
    if (area <= 0) area = std::min(full, 1280.0 * 720.0);     /* a careful start: it grows if there is room */
    double k = std::min(1.0, sqrt(area / full));
    Job j = { w, h, std::max(64, (int) (w * k + 4) & ~7), std::max(64, (int) (h * k + 4) & ~7) };
    job = j;
    have_job = true;
    state = BUILDING;
    wake.notify_all();
}

/* adapts the resolution to the time the graphics card takes */
void NeuralRenderer::Measure (int w, int h) {
    if (!ticks_per_second || !slot_fence[slot] || fence->GetCompletedValue() < slot_fence[slot]) return;
    UINT64 *t = nullptr;
    D3D12_RANGE range = { (SIZE_T) slot * 16, (SIZE_T) slot * 16 + 16 }, none = { 0, 0 };
    if (FAILED(query_buffer->Map(0, &range, (void **) &t)) || !t) return;
    double took = t[slot * 2 + 1] > t[slot * 2] ? (double) (t[slot * 2 + 1] - t[slot * 2]) * 1000.0 / (double) ticks_per_second : 0;
    query_buffer->Unmap(0, &none);
    slot_fence[slot] = 0;
    if (++samples <= 8) return;                               /* the first ones include warming up */
    ms = ms > 0 ? ms * 0.9 + took * 0.1 : took;
    if (++since_report >= 120) {
        since_report = 0;
        im_report("@@NR time %.1f %dx%d", ms, set.nr_w, set.nr_h);
    }
    if (samples < 40) return;
    double budget = std::min(kMaxBudgetMs, interval_ms * kBudget), full = (double) w * h, now = (double) set.nr_w * set.nr_h;
    double wanted = std::min(full, now * budget * 0.85 / ms);
    if (ms > budget * 1.1) {
        if (wanted < 480.0 * 270.0 || changes > 6) {
            im_report("@@NR slow %.1f", ms);
            state = OFF;
            return;
        }
    } else if (!(changes < 2 && wanted > now * 1.3)) {
        return;
    }
    changes++;
    area = wanted;
    Request(w, h);
}

bool NeuralRenderer::Record (ID3D12GraphicsCommandList *list, ID3D12Resource *picture, UINT64 fence_value) {
    std::unique_lock<std::mutex> l(lock, std::try_to_lock);
    if (!l.owns_lock() || state == OFF) return false;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (last_record.QuadPart) {
        double gap = (double) (now.QuadPart - last_record.QuadPart) * 1000.0 / (double) frequency.QuadPart;
        if (gap < 100) interval_ms = interval_ms * 0.95 + gap * 0.05;
        else set.first = true;                                /* the video stood still: forget the past */
    }
    last_record = now;
    D3D12_RESOURCE_DESC pd = picture->GetDesc();
    int w = (int) pd.Width, h = (int) pd.Height;
    if (state == IDLE || (state == BUILDING && (job.w != w || job.h != h)) || (state == READY && (set.w != w || set.h != h))) {
        Request(w, h);
        return false;
    }
    if (state != READY) return false;
    Measure(w, h);
    if (state != READY) return false;

    UINT step = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    if (set.picture != picture) {
        dev->CreateShaderResourceView(picture, NULL, set.heap->GetCPUDescriptorHandleForHeapStart());
        set.picture = picture;
    }
    auto at = [&](int i) {
        D3D12_GPU_DESCRIPTOR_HANDLE g = set.heap->GetGPUDescriptorHandleForHeapStart();
        g.ptr += (UINT64) i * step;
        return g;
    };
    auto pass = [&](ID3D12PipelineState *pso, int uav, int tw, int th, float taps) {
        const float c[4] = { 1.0f / (float) tw, 1.0f / (float) th, intensity, taps };
        list->SetComputeRootSignature(root.Get());
        list->SetDescriptorHeaps(1, set.heap.GetAddressOf());
        list->SetPipelineState(pso);
        list->SetComputeRootDescriptorTable(0, at(0));
        list->SetComputeRootDescriptorTable(1, at(uav));
        list->SetComputeRoot32BitConstants(2, 4, c, 0);
        list->Dispatch((UINT) (tw + 7) / 8, (UINT) (th + 7) / 8, 1);
    };
    const D3D12_RESOURCE_STATES read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, write = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    if (ticks_per_second) list->EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, (UINT) slot * 2);

    im_barrier(list, set.color.Get(), read, write);
    pass(pso_prepare.Get(), UAV_COLOR, set.nr_w, set.nr_h, ceilf((float) w / (float) set.nr_w));
    im_barrier(list, set.color.Get(), write, read);

    NgxParameters *p = params;
    p->Set("DLSSNR.Color", set.color.Get());
    p->Set("DLSSNR.Depth", set.depth.Get());
    p->Set("DLSSNR.MVec", set.motion.Get());
    p->Set("DLSSNR.Output", set.result.Get());
    p->Set("DLSSNR.Reset", set.first ? 1u : 0u);
    p->Set("DLSSNR.DepthInverted", 0u);
    p->Set("DLSSNR.MVecScaleX", 1.0f);
    p->Set("DLSSNR.MVecScaleY", 1.0f);
    static const char *const kSubrects[4][4] = {
        { "DLSSNR.ColorSubrectBaseX", "DLSSNR.ColorSubrectBaseY", "DLSSNR.ColorSubrectWidth", "DLSSNR.ColorSubrectHeight" },
        { "DLSSNR.DepthSubrectBaseX", "DLSSNR.DepthSubrectBaseY", "DLSSNR.DepthSubrectWidth", "DLSSNR.DepthSubrectHeight" },
        { "DLSSNR.MVecSubrectBaseX", "DLSSNR.MVecSubrectBaseY", "DLSSNR.MVecSubrectWidth", "DLSSNR.MVecSubrectHeight" },
        { "DLSSNR.OutputSubrectBaseX", "DLSSNR.OutputSubrectBaseY", "DLSSNR.OutputSubrectWidth", "DLSSNR.OutputSubrectHeight" },
    };
    for (const auto &r : kSubrects) {
        p->Set(r[0], 0u);
        p->Set(r[1], 0u);
        p->Set(r[2], (unsigned) set.nr_w);
        p->Set(r[3], (unsigned) set.nr_h);
    }
    unsigned code = bridge->evaluate(list, set.feature, p);
    if (code != IM_NR_OK) {
        if (code == IM_NR_CRASHED) printf("DLSS 5: exception 0x%lx\n", bridge->last_error());
        Fail("evaluate", code);
        state = OFF;
        last_use = fence_value;                               /* what was recorded so far still runs */
        return false;
    }
    set.first = false;

    im_barrier(list, set.result.Get(), write, read);
    im_barrier(list, set.enhanced.Get(), IM_SHADER_READ, write);
    pass(pso_blend.Get(), UAV_ENHANCED, w, h, 1);
    im_barrier(list, set.enhanced.Get(), write, IM_SHADER_READ);
    im_barrier(list, set.result.Get(), read, write);

    if (ticks_per_second) {
        list->EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, (UINT) slot * 2 + 1);
        list->ResolveQueryData(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, (UINT) slot * 2, 2, query_buffer.Get(), (UINT64) slot * 16);
        slot_fence[slot] = fence_value;
        slot = (slot + 1) % kSlots;
    }
    last_use = fence_value;
    return true;
}
