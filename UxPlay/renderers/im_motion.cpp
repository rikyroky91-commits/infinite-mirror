/*
 * Infinite Mirror - hardware motion search and motion-compensated interpolation (see im_motion.h).
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#include "im_motion.h"

#include <algorithm>
#include <math.h>
#include <stdio.h>

/* luma:    picture -> brightness, at the size the search works at;
 * choose:  one vector per pixel at the halfway point: of the blocks around it (and "still"), the one with which the
 *          two pictures match best there. Looking both ways from the middle leaves no holes to fill;
 * refine:  tries the neighbours' choices and small corrections (things that turn or grow);
 * blend:   the picture halfway. Where nothing matches (a change of scene) it is simply the new picture; the same,
 *          more strictly, among still things: the digits of a timer do not move, they change. */
static const char kShaders[] =
    "Texture2D<float4> t0 : register(t0); Texture2D<float4> t1 : register(t1); Texture2D<float4> t2 : register(t2);\n"
    "Texture2D<int2> t3 : register(t3);\n"
    "RWTexture2D<float4> u0 : register(u0);\n"
    "SamplerState s : register(s0);\n"
    "cbuffer C : register(b0) { float2 texel; float2 more; float4 rect; };\n"
    "[numthreads(8, 8, 1)] void luma(uint3 id : SV_DispatchThreadID) {\n"
    "  float2 uv = (id.xy + 0.5) * texel, q = texel * 0.25;\n"
    "  float3 c = t0.SampleLevel(s, uv - q, 0).rgb + t0.SampleLevel(s, uv + q, 0).rgb +\n"
    "             t0.SampleLevel(s, uv + float2(q.x, -q.y), 0).rgb + t0.SampleLevel(s, uv + float2(-q.x, q.y), 0).rgb;\n"
    "  u0[id.xy] = dot(c, float3(0.299, 0.587, 0.114) * 0.25) * more.x; }\n"
    /* t0 = new, t1 = last, t3 = vectors of the blocks, new -> last; more.x = block size */
    "static const float2 kTaps[13] = { {0,0}, {1,0}, {-1,0}, {0,1}, {0,-1}, {2,2}, {-2,2}, {2,-2}, {-2,-2}, {4,0}, {-4,0}, {0,4}, {0,-4} };\n"
    "void attempt(float2 uv, float2 mv, float wide, float cost, inout float2 best, inout float least) {\n"
    "  float d = cost;\n"
    "  for (int i = 0; i < 13; i++) {\n"
    "    float2 p = uv + kTaps[i] * wide * texel;\n"
    "    d += abs(t0.SampleLevel(s, p - mv * 0.5 * texel, 0).r - t1.SampleLevel(s, p + mv * 0.5 * texel, 0).r); }\n"
    "  if (d < least) { least = d; best = mv; } }\n"
    "[numthreads(8, 8, 1)] void choose(uint3 id : SV_DispatchThreadID) {\n"
    "  float2 uv = (id.xy + 0.5) * texel, best = 0; float least = 1e6;\n"
    "  attempt(uv, 0, 3, -0.01, best, least);\n"                                    /* still things stay still */
    "  int2 size, c = int2(id.xy / more.x); t3.GetDimensions(size.x, size.y);\n"
    "  for (int y = -1; y <= 1; y++) for (int x = -1; x <= 1; x++)\n"
    "    attempt(uv, t3[clamp(c + int2(x, y) * (1 + (x * y != 0)), 0, size - 1)] * 0.25, 3, 0.002, best, least);\n"
    "  u0[id.xy] = float4(best, least, 0); }\n"
    /* t2 = what choose found */
    "[numthreads(8, 8, 1)] void refine(uint3 id : SV_DispatchThreadID) {\n"
    "  static const int2 k[8] = { {3,0}, {-3,0}, {0,3}, {0,-3}, {7,7}, {-7,7}, {7,-7}, {-7,-7} };\n"
    "  float2 uv = (id.xy + 0.5) * texel, best = 0; float least = 1e6;\n"
    "  int2 size; t2.GetDimensions(size.x, size.y);\n"
    "  attempt(uv, t2[id.xy].xy, 2, 0, best, least);\n"
    "  int i; for (i = 0; i < 8; i++) attempt(uv, t2[clamp(int2(id.xy) + k[i], 0, size - 1)].xy, 2, 0.002, best, least);\n"
    "  float2 base = best;\n"
    "  for (i = 0; i < 8; i++) attempt(uv, base + sign(float2(k[i])) * 0.75, 2, 0.004, best, least);\n"
    "  u0[id.xy] = float4(best, least, 0); }\n"
    /* t0 = after, t1 = before, t2 = refined vectors; more = 1 / size of their picture; rect in uv */
    "[numthreads(8, 8, 1)] void blend(uint3 id : SV_DispatchThreadID) {\n"
    "  float2 uv = (id.xy + 0.5) * texel;\n"
    "  if (any(uv < rect.xy) || any(uv > rect.zw)) { u0[id.xy] = float4(t0[id.xy].rgb, 1); return; }\n"
    "  float3 found = t2.SampleLevel(s, uv, 0).xyz; float2 mv = found.xy;\n"
    "  float still = 0;\n"
    "  for (int i = 5; i < 13; i++) still += length(t2.SampleLevel(s, uv + kTaps[i] * 8 * more, 0).xy) < 0.3;\n"
    "  float bad = max(saturate(found.z * 0.7 - 1), saturate((still - 2) * 0.5) * saturate(found.z * 8 - 1));\n"
    "  float2 pa = clamp(uv - mv * more * 0.5, rect.xy, rect.zw), pb = clamp(uv + mv * more * 0.5, rect.xy, rect.zw);\n"
    "  float3 a = t0.SampleLevel(s, pa, 0).rgb, b = t1.SampleLevel(s, pb, 0).rgb;\n"
    "  u0[id.xy] = float4(lerp((a + b) * 0.5, t0[id.xy].rgb, bad), 1); }\n";

bool MotionEstimator::CreatePipelines () {
    D3D12_DESCRIPTOR_RANGE r[2] = { { D3D12_DESCRIPTOR_RANGE_TYPE_SRV, SRVS, 0, 0, 0 }, { D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, SRVS } };
    D3D12_ROOT_PARAMETER p[2] = {};
    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    p[0].DescriptorTable = { 2, r };
    p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    p[1].Constants.Num32BitValues = 8;
    D3D12_STATIC_SAMPLER_DESC sampler = {};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    D3D12_ROOT_SIGNATURE_DESC rs = { 2, p, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE };
    ComPtr<ID3DBlob> blob;
    if (FAILED(D3D12SerializeRootSignature(&rs, D3D_ROOT_SIGNATURE_VERSION_1, &blob, NULL)) ||
        FAILED(dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)))) return false;
    const struct { const char *name; ComPtr<ID3D12PipelineState> *pso; } passes[] = {
        { "luma", &pso_luma }, { "choose", &pso_choose }, { "refine", &pso_refine },
        { "blend", &pso_blend } };
    for (const auto &e : passes) {
        ComPtr<ID3DBlob> code = im_shader(kShaders, sizeof(kShaders) - 1, e.name, "cs_5_0");
        if (!code) return false;
        D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
        pd.pRootSignature = root.Get();
        pd.CS = { code->GetBufferPointer(), code->GetBufferSize() };
        if (FAILED(dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(e.pso->ReleaseAndGetAddressOf())))) return false;
    }
    D3D12_DESCRIPTOR_HEAP_DESC hd = { D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kFrames * PASSES * DESCRIPTORS_PER_PASS,
                                      D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0 };
    descriptor_size = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    return SUCCEEDED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&descriptors)));
}

bool MotionEstimator::Create (ID3D12Device *d, int w, int h) {
    Destroy();
    dev = d;
    picture_w = w;
    picture_h = h;
    /* the search works on a picture of about 960 x 540: enough for the motion, and its reach grows with the screen */
    double k = std::min(1.0, 540.0 / std::min(w, h));
    width = std::max(64, (int) (w * k + 4) & ~7);
    height = std::max(64, (int) (h * k + 4) & ~7);

    ComPtr<ID3D12VideoDevice1> vd;
    if (FAILED(dev->QueryInterface(IID_PPV_ARGS(&vd)))) return false;
    D3D12_FEATURE_DATA_VIDEO_MOTION_ESTIMATOR me = {};
    me.InputFormat = DXGI_FORMAT_NV12;
    if (FAILED(vd->CheckFeatureSupport(D3D12_FEATURE_VIDEO_MOTION_ESTIMATOR, &me, sizeof(me))) ||
        !(me.PrecisionFlags & D3D12_VIDEO_MOTION_ESTIMATOR_VECTOR_PRECISION_FLAG_QUARTER_PEL) || !me.BlockSizeFlags ||
        (UINT) width > me.SizeRange.MaxWidth || (UINT) height > me.SizeRange.MaxHeight ||
        (UINT) width < me.SizeRange.MinWidth || (UINT) height < me.SizeRange.MinHeight) return false;
    bool small_blocks = me.BlockSizeFlags & D3D12_VIDEO_MOTION_ESTIMATOR_SEARCH_BLOCK_SIZE_FLAG_8X8;
    block = small_blocks ? 8 : 16;
    if (block == 16) {
        width = (width + 15) & ~15;
        height = (height + 15) & ~15;
    }
    const D3D12_VIDEO_SIZE_RANGE range = { (UINT) width, (UINT) height, (UINT) width, (UINT) height };
    const D3D12_VIDEO_MOTION_ESTIMATOR_SEARCH_BLOCK_SIZE size =
        small_blocks ? D3D12_VIDEO_MOTION_ESTIMATOR_SEARCH_BLOCK_SIZE_8X8 : D3D12_VIDEO_MOTION_ESTIMATOR_SEARCH_BLOCK_SIZE_16X16;
    D3D12_VIDEO_MOTION_ESTIMATOR_DESC ed = { 0, DXGI_FORMAT_NV12, size, D3D12_VIDEO_MOTION_ESTIMATOR_VECTOR_PRECISION_QUARTER_PEL, range };
    D3D12_VIDEO_MOTION_VECTOR_HEAP_DESC hd = { 0, DXGI_FORMAT_NV12, size, D3D12_VIDEO_MOTION_ESTIMATOR_VECTOR_PRECISION_QUARTER_PEL, range };
    if (FAILED(vd->CreateVideoMotionEstimator(&ed, NULL, IID_PPV_ARGS(&estimator))) ||
        FAILED(vd->CreateVideoMotionVectorHeap(&hd, NULL, IID_PPV_ARGS(&heap)))) return false;

    D3D12_COMMAND_QUEUE_DESC qd = { D3D12_COMMAND_LIST_TYPE_VIDEO_ENCODE, D3D12_COMMAND_QUEUE_PRIORITY_NORMAL, D3D12_COMMAND_QUEUE_FLAG_NONE, 0 };
    if (FAILED(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&video_queue))) ||
        FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) return false;
    for (int i = 0; i < kFrames; i++) {
        if (FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_VIDEO_ENCODE, IID_PPV_ARGS(&allocators[i])))) return false;
        allocator_fence[i] = 0;
    }
    if (FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_VIDEO_ENCODE, allocators[0].Get(), NULL, IID_PPV_ARGS(&list_video)))) return false;
    list_video->Close();
    event = CreateEventW(NULL, FALSE, FALSE, NULL);

    const D3D12_RESOURCE_FLAGS uav = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    for (auto &t : luma) {
        if (!(t = im_texture(dev, width, height, DXGI_FORMAT_NV12, uav, D3D12_RESOURCE_STATE_COMMON))) return false;
    }
    raw = im_texture(dev, width / block, height / block, DXGI_FORMAT_R16G16_SINT, uav, D3D12_RESOURCE_STATE_COMMON);
    for (auto &t : vectors) {
        if (!(t = im_texture(dev, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, uav, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE))) return false;
    }
    if (!raw || !CreatePipelines()) return false;
    pictures = 0;
    return ready = true;
}

void MotionEstimator::Destroy () {
    ready = false;
    if (fence && fence_value) im_wait_fence(fence.Get(), fence_value, event, 1000);
    list_video.Reset();
    for (auto &a : allocators) a.Reset();
    estimator.Reset();
    for (int i = 0; i < 2; i++) {
        luma[i].Reset();
        vectors[i].Reset();
    }
    heap.Reset();
    raw.Reset();
    video_queue.Reset();
    fence.Reset();
    fence_value = 0;
    if (event) CloseHandle(event);
    event = nullptr;
}

void MotionEstimator::Pass (ID3D12GraphicsCommandList *list, int index, ID3D12PipelineState *pso, ID3D12Resource *const srv[SRVS],
                            ID3D12Resource *uav, DXGI_FORMAT uav_format, int w, int h, const float *more) {
    UINT first = ((frame % kFrames) * PASSES + (UINT) index) * DESCRIPTORS_PER_PASS;
    D3D12_CPU_DESCRIPTOR_HANDLE c = descriptors->GetCPUDescriptorHandleForHeapStart();
    D3D12_GPU_DESCRIPTOR_HANDLE g = descriptors->GetGPUDescriptorHandleForHeapStart();
    c.ptr += (SIZE_T) first * descriptor_size;
    g.ptr += (UINT64) first * descriptor_size;
    for (int i = 0; i < SRVS; i++) {
        D3D12_SHADER_RESOURCE_VIEW_DESC sd = {};
        sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sd.Texture2D.MipLevels = 1;
        sd.Format = srv[i] ? srv[i]->GetDesc().Format : i == 3 ? DXGI_FORMAT_R16G16_SINT : DXGI_FORMAT_R8G8B8A8_UNORM;
        if (sd.Format == DXGI_FORMAT_NV12) sd.Format = DXGI_FORMAT_R8_UNORM;     /* its first plane: brightness */
        dev->CreateShaderResourceView(srv[i], &sd, c);
        c.ptr += descriptor_size;
    }
    D3D12_UNORDERED_ACCESS_VIEW_DESC ud = {};
    ud.Format = uav_format;
    ud.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    dev->CreateUnorderedAccessView(uav, NULL, &ud, c);
    float constants[8] = { 1.0f / (float) w, 1.0f / (float) h };
    for (int i = 0; i < 6; i++) constants[2 + i] = more[i];
    list->SetComputeRootSignature(root.Get());
    list->SetDescriptorHeaps(1, descriptors.GetAddressOf());
    list->SetPipelineState(pso);
    list->SetComputeRootDescriptorTable(0, g);
    list->SetComputeRoot32BitConstants(1, 8, constants, 0);
    list->Dispatch((UINT) (w + 7) / 8, (UINT) (h + 7) / 8, 1);
}

void MotionEstimator::RecordInput (ID3D12GraphicsCommandList *list, ID3D12Resource *picture, float gain) {
    frame++;
    ID3D12Resource *now = luma[frame & 1].Get(), *srv[SRVS] = { picture };
    const float more[6] = { gain };
    im_barrier(list, now, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    Pass(list, 0, pso_luma.Get(), srv, now, DXGI_FORMAT_R8_UNORM, width, height, more);
    im_barrier(list, now, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    pictures++;
}

bool MotionEstimator::Estimate (ID3D12CommandQueue *queue) {
    if (!Valid()) return false;
    int a = (int) (frame % kFrames);
    if (!im_wait_fence(fence.Get(), allocator_fence[a], event, 500)) return false;
    allocators[a]->Reset();
    list_video->Reset(allocators[a].Get());
    auto barrier = [&](ID3D12Resource *t, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
        D3D12_RESOURCE_BARRIER b = {};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition = { t, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to };
        list_video->ResourceBarrier(1, &b);
    };
    const D3D12_RESOURCE_STATES common = D3D12_RESOURCE_STATE_COMMON, read = D3D12_RESOURCE_STATE_VIDEO_ENCODE_READ,
                                write = D3D12_RESOURCE_STATE_VIDEO_ENCODE_WRITE;
    barrier(luma[0].Get(), common, read);
    barrier(luma[1].Get(), common, read);
    D3D12_VIDEO_MOTION_ESTIMATOR_OUTPUT out = { heap.Get() };
    D3D12_VIDEO_MOTION_ESTIMATOR_INPUT in = { luma[frame & 1].Get(), 0, luma[~frame & 1].Get(), 0, NULL };
    list_video->EstimateMotion(estimator.Get(), &out, &in);
    barrier(raw.Get(), common, write);
    D3D12_RESOLVE_VIDEO_MOTION_VECTOR_HEAP_OUTPUT ro = {};
    ro.pMotionVectorTexture2D = raw.Get();
    D3D12_RESOLVE_VIDEO_MOTION_VECTOR_HEAP_INPUT ri = { heap.Get(), (UINT) width, (UINT) height };
    list_video->ResolveMotionVectorHeap(&ro, &ri);
    barrier(raw.Get(), write, common);
    barrier(luma[0].Get(), read, common);
    barrier(luma[1].Get(), read, common);
    if (FAILED(list_video->Close())) return false;
    /* graphics -> video engine -> graphics */
    queue->Signal(fence.Get(), ++fence_value);
    video_queue->Wait(fence.Get(), fence_value);
    ID3D12CommandList *lists[] = { list_video.Get() };
    video_queue->ExecuteCommandLists(1, lists);
    video_queue->Signal(fence.Get(), ++fence_value);
    queue->Wait(fence.Get(), fence_value);
    allocator_fence[a] = fence_value;
    return true;
}

/* textures in COMMON are readable by shaders without a transition, and go back to it by themselves */
void MotionEstimator::Interpolate (ID3D12GraphicsCommandList *list, ID3D12Resource *before, ID3D12Resource *after,
                                   ID3D12Resource *output, const RECT &rect) {
    const D3D12_RESOURCE_STATES read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, write = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    ID3D12Resource *srv[SRVS] = { luma[frame & 1].Get(), luma[~frame & 1].Get(), NULL, raw.Get() };
    const float choose[6] = { (float) block };
    for (int i = 0; i < 2; i++) {
        im_barrier(list, vectors[i].Get(), read, write);
        Pass(list, 1 + i, i ? pso_refine.Get() : pso_choose.Get(), srv, vectors[i].Get(), DXGI_FORMAT_R16G16B16A16_FLOAT,
             width, height, choose);
        im_barrier(list, vectors[i].Get(), write, read);
        srv[2] = vectors[i].Get();
    }
    ID3D12Resource *both[SRVS] = { after, before, vectors[1].Get(), NULL };
    const float w = (float) picture_w, h = (float) picture_h;
    const float area[6] = { 1.0f / (float) width, 1.0f / (float) height, (float) rect.left / w, (float) rect.top / h,
                            (float) rect.right / w, (float) rect.bottom / h };
    Pass(list, 3, pso_blend.Get(), both, output, output->GetDesc().Format, picture_w, picture_h, area);
}
