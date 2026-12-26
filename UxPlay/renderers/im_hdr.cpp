/*
 * Infinite Mirror - SDR to HDR (see im_hdr.h).
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#include "im_hdr.h"

#include <algorithm>
#include <string.h>
#include <vector>

/* ------------------------------------------------------------------ the screen */

/* what the "SDR content brightness" slider of Windows stands at */
static float sdr_white (const wchar_t *device) {
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS) return 200;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), NULL) != ERROR_SUCCESS) return 200;
    for (UINT32 i = 0; i < np; i++) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME name = {};
        name.header = { DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(name), paths[i].sourceInfo.adapterId, paths[i].sourceInfo.id };
        if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS || wcscmp(name.viewGdiDeviceName, device)) continue;
        DISPLAYCONFIG_SDR_WHITE_LEVEL level = {};
        level.header = { DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL, sizeof(level), paths[i].targetInfo.adapterId, paths[i].targetInfo.id };
        if (DisplayConfigGetDeviceInfo(&level.header) == ERROR_SUCCESS && level.SDRWhiteLevel) return (float) level.SDRWhiteLevel * 80 / 1000;
    }
    return 200;
}

HdrScreen im_hdr_screen (HWND hwnd) {
    HdrScreen s;
    HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    ComPtr<IDXGIFactory1> factory;             /* a new one each time: an old one does not see changes */
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return s;
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf()) == S_OK; i++) {
        ComPtr<IDXGIOutput> output;
        for (UINT j = 0; adapter->EnumOutputs(j, output.ReleaseAndGetAddressOf()) == S_OK; j++) {
            ComPtr<IDXGIOutput6> output6;
            DXGI_OUTPUT_DESC1 d;
            if (FAILED(output.As(&output6)) || FAILED(output6->GetDesc1(&d)) || d.Monitor != monitor) continue;
            s.on = d.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
            s.peak = d.MaxLuminance;
            s.white = sdr_white(d.DeviceName);
            return s;
        }
    }
    return s;
}

/* ------------------------------------------------------------------ the converter */

static const int kGlowW = 80, kGlowH = 45;

/* glow: brightness of the picture, 64 samples for each of its few pixels;
 * convert: more light only where a pixel is much brighter than what surrounds it */
static const char kShaders[] =
    "Texture2D<float4> t0 : register(t0); Texture2D<float4> t1 : register(t1); RWTexture2D<float4> u0 : register(u0);\n"
    "SamplerState s : register(s0);\n"
    "cbuffer C : register(b0) { float2 texel; float white; float peak; };\n"
    "static const float3 kY = float3(0.2126, 0.7152, 0.0722);\n"
    "[numthreads(8, 8, 1)] void glow(uint3 id : SV_DispatchThreadID) {\n"
    "  float sum = 0;\n"
    "  for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++)\n"
    "    sum += dot(pow(abs(t0.SampleLevel(s, (id.xy + (float2(x, y) + 0.5) / 8) * texel, 0).rgb), 2.2), kY);\n"
    "  u0[id.xy] = sum / 64; }\n"
    "float3 pq(float3 nits) { float3 y = pow(saturate(nits / 10000), 0.1593017578125);\n"
    "  return pow((0.8359375 + 18.8515625 * y) / (1 + 18.6875 * y), 78.84375); }\n"
    "[numthreads(8, 8, 1)] void convert(uint3 id : SV_DispatchThreadID) {\n"
    "  float2 uv = (id.xy + 0.5) * texel;\n"
    "  float3 c = pow(abs(t0.Load(int3(id.xy, 0)).rgb), 2.2);\n"
    "  float around = 0, sum = 0; float2 size; t1.GetDimensions(size.x, size.y);\n"
    "  for (int y = -2; y <= 2; y++) for (int x = -2; x <= 2; x++) {\n"
    "    float w = exp(-(x * x + y * y) / 4.0); sum += w;\n"
    "    around += w * t1.SampleLevel(s, uv + float2(x, y) * 1.5 / size, 0).r; }\n"
    "  float shine = lerp(dot(c, kY), max(c.r, max(c.g, c.b)), 0.5);\n"
    "  float calm = 1 - 0.75 * smoothstep(0.3, 0.9, around / sum);\n"
    "  c *= white * (1 + (peak / white - 1) * shine * shine * shine * calm);\n"
    "  static const float3x3 to2020 = { 0.6274, 0.3293, 0.0433, 0.0691, 0.9195, 0.0114, 0.0164, 0.0880, 0.8956 };\n"
    /* the finer steps of HDR would show those of the 8 bit picture: half a step of noise hides them */
    "  float n = frac(52.9829189 * frac(dot(float2(id.xy), float2(0.06711056, 0.00583715)))) - 0.5;\n"
    "  float3 o = pq(mul(to2020, c));\n"
    "  u0[id.xy] = float4(o + (o > 0) * n / 1023, 1); }\n";

bool HdrConverter::Create (ID3D12Device *d) {
    Destroy();
    dev = d;
    D3D12_DESCRIPTOR_RANGE r[2] = { { D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, 0 }, { D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 2 } };
    D3D12_ROOT_PARAMETER p[2] = {};
    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    p[0].DescriptorTable = { 2, r };
    p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    p[1].Constants.Num32BitValues = 4;
    D3D12_STATIC_SAMPLER_DESC sampler = {};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    D3D12_ROOT_SIGNATURE_DESC rs = { 2, p, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE };
    ComPtr<ID3DBlob> blob;
    if (FAILED(D3D12SerializeRootSignature(&rs, D3D_ROOT_SIGNATURE_VERSION_1, &blob, NULL)) ||
        FAILED(dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)))) return false;
    for (int i = 0; i < 2; i++) {
        ComPtr<ID3DBlob> code = im_shader(kShaders, sizeof(kShaders) - 1, i ? "convert" : "glow", "cs_5_0");
        if (!code) return false;
        D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
        pd.pRootSignature = root.Get();
        pd.CS = { code->GetBufferPointer(), code->GetBufferSize() };
        if (FAILED(dev->CreateComputePipelineState(&pd, IID_PPV_ARGS((i ? pso_convert : pso_glow).ReleaseAndGetAddressOf())))) return false;
    }
    D3D12_DESCRIPTOR_HEAP_DESC hd = { D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kSets * 3, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0 };
    descriptor_size = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    if (FAILED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap)))) return false;
    glow = im_texture(dev, kGlowW, kGlowH, DXGI_FORMAT_R16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, IM_SHADER_READ);
    return ready = glow != nullptr;
}

void HdrConverter::Destroy () {
    ready = false;
    W = H = 0;
    glow.Reset();
    output.Reset();
}

bool HdrConverter::Resize (int w, int h) {
    output = im_texture(dev, w, h, DXGI_FORMAT_R10G10B10A2_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, IM_SHADER_READ);
    W = w;
    H = h;
    return output != nullptr;
}

void HdrConverter::Pass (ID3D12GraphicsCommandList *list, ID3D12PipelineState *pso, ID3D12Resource *a, ID3D12Resource *b,
                         ID3D12Resource *to, int w, int h, const float *more) {
    D3D12_CPU_DESCRIPTOR_HANDLE c = heap->GetCPUDescriptorHandleForHeapStart();
    D3D12_GPU_DESCRIPTOR_HANDLE g = heap->GetGPUDescriptorHandleForHeapStart();
    c.ptr += (SIZE_T) set * 3 * descriptor_size;
    g.ptr += (UINT64) set * 3 * descriptor_size;
    set = (set + 1) % kSets;
    for (ID3D12Resource *t : { a, b }) {
        dev->CreateShaderResourceView(t, NULL, c);
        c.ptr += descriptor_size;
    }
    dev->CreateUnorderedAccessView(to, NULL, NULL, c);
    const float constants[4] = { 1.0f / (float) w, 1.0f / (float) h, more[0], more[1] };
    im_barrier(list, to, IM_SHADER_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list->SetComputeRootSignature(root.Get());
    list->SetDescriptorHeaps(1, heap.GetAddressOf());
    list->SetPipelineState(pso);
    list->SetComputeRootDescriptorTable(0, g);
    list->SetComputeRoot32BitConstants(1, 4, constants, 0);
    list->Dispatch((UINT) (w + 7) / 8, (UINT) (h + 7) / 8, 1);
    im_barrier(list, to, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, IM_SHADER_READ);
}

void HdrConverter::Convert (ID3D12GraphicsCommandList *list, ID3D12Resource *picture, const HdrScreen &screen) {
    /* more than three times white looks unnatural, more than 1000 nits is only tiring */
    const float white = std::max(80.0f, screen.white);
    const float more[2] = { white, std::max(white, std::min({ screen.peak, 1000.0f, 3 * white })) };
    Pass(list, pso_glow.Get(), picture, picture, glow.Get(), kGlowW, kGlowH, more);
    Pass(list, pso_convert.Get(), picture, glow.Get(), output.Get(), W, H, more);
}
