/*
 * Infinite Mirror - undoes the console's enlargement on the graphics card (see im_unscale.h).
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#include "im_unscale.h"

#include <algorithm>
#include <string.h>

/* one direction: 16 pixels, with the weights of this row or column */
static const char kShader[] =
    "Texture2D<float4> t0 : register(t0); StructuredBuffer<float> rows : register(t1); RWTexture2D<float4> u0 : register(u0);\n"
    "cbuffer C : register(b0) { uint first; uint vertical; };\n"
    "[numthreads(8, 8, 1)] void undo(uint3 id : SV_DispatchThreadID) {\n"
    "  uint row = first + (vertical ? id.y : id.x) * 17; int from = (int) rows[row]; float3 c = 0;\n"
    "  for (int t = 0; t < 16; t++) c += rows[row + 1 + t] * t0.Load(vertical ? int3(id.x, from + t, 0) : int3(from + t, id.y, 0)).rgb;\n"
    "  u0[id.xy] = float4(c, 1); }\n";

static const int kPitch = 256;                                 /* of a strip: 64 pixels of 4 bytes */

static ComPtr<ID3D12Resource> buffer (ID3D12Device *dev, UINT64 size, D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES state) {
    D3D12_HEAP_PROPERTIES heap = { type };
    D3D12_RESOURCE_DESC rd = {};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = size;
    rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ComPtr<ID3D12Resource> b;
    if (FAILED(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &rd, state, NULL, IID_PPV_ARGS(&b)))) return nullptr;
    return b;
}

void Unscaler::SetDrawn (int w, int h) {
    if (w == drawn_w && h == drawn_h) return;
    if (on) im_report("@@UNSCALE off");
    drawn_w = w;
    drawn_h = h;
    sent_w = sent_h = 0;                                       /* everything anew at the next picture */
    on = false;
}

bool Unscaler::Create (ID3D12Device *dev) {
    D3D12_DESCRIPTOR_RANGE r[2] = { { D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0 }, { D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 1 } };
    D3D12_ROOT_PARAMETER p[3] = {};
    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    p[0].DescriptorTable = { 2, r };
    p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    p[1].Descriptor.ShaderRegister = 1;
    p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    p[2].Constants.Num32BitValues = 2;
    D3D12_ROOT_SIGNATURE_DESC rs = { 3, p, 0, NULL, D3D12_ROOT_SIGNATURE_FLAG_NONE };
    ComPtr<ID3DBlob> blob, code = im_shader(kShader, sizeof(kShader) - 1, "undo", "cs_5_0");
    if (!code || FAILED(D3D12SerializeRootSignature(&rs, D3D_ROOT_SIGNATURE_VERSION_1, &blob, NULL)) ||
        FAILED(dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)))) return false;
    D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
    pd.pRootSignature = root.Get();
    pd.CS = { code->GetBufferPointer(), code->GetBufferSize() };
    D3D12_DESCRIPTOR_HEAP_DESC hd = { D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, SETS * 2, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0 };
    descriptor_size = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    return SUCCEEDED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap))) &&
           SUCCEEDED(dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&pso)));
}

/* for another size of the video, or of the game */
bool Unscaler::Prepare (ID3D12Device *dev, DXGI_FORMAT format) {
    if (!pso && !Create(dev)) return false;
    sizes = 0;
    size[sizes++] = { drawn_w, drawn_h };
    if (drawn_w > 1280 && drawn_h > 720) size[sizes++] = { 1280, 720 };
    input = im_texture(dev, sent_w, sent_h, format, D3D12_RESOURCE_FLAG_NONE, IM_SHADER_READ);
    half = im_texture(dev, sent_w, drawn_h, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, IM_SHADER_READ);
    weights = buffer(dev, (UINT64) (drawn_w + drawn_h) * UNSCALE_ROW * sizeof(float), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    strips = buffer(dev, (UINT64) STRIPS * kPitch * (UINT64) sent_h, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    for (int s = 0; s < sizes; s++) {
        for (int k = 0; k < UNSCALE_KINDS; k++) {
            down[s][k].resize((size_t) size[s].h * UNSCALE_ROW);
            unscale_rows(size[s].h, sent_h, k, down[s][k].data());
            misfit[s][k] = 0;
        }
    }
    laid = -1;
    now = kind = fits = misses = checks = wait = 0;
    strips_ready = 0;
    return input && half && weights && strips;
}

bool Unscaler::Next (ID3D12Device *dev, int w, int h, DXGI_FORMAT format, UINT64 done) {
    /* 15/8: 1024x576; beyond that 16 pixels are not enough to compute one */
    if (!drawn_w || failed || drawn_w >= w || drawn_h >= h || 15 * drawn_w < 8 * w || 15 * drawn_h < 8 * h || h > 2160 ||
        format != DXGI_FORMAT_R8G8B8A8_UNORM) {
        if (on) im_report("@@UNSCALE off");
        on = false;
        sent_w = sent_h = 0;                                   /* nothing to check either */
        strips_ready = 0;
        return false;
    }
    if (w != sent_w || h != sent_h) {
        on = false;
        sent_w = w;
        sent_h = h;
        if (!Prepare(dev, format)) {
            failed = true;
            return false;
        }
    }
    if (strips_ready && done >= strips_ready) {
        strips_ready = 0;
        Judge();
    }
    return on;
}

void Unscaler::Judge () {
    const D3D12_RANGE all = { 0, (SIZE_T) (STRIPS * kPitch * sent_h) }, none = { 0, 0 };
    const uint8_t *data = nullptr;
    if (FAILED(strips->Map(0, &all, (void **) &data))) return;
    std::vector<float> luma((size_t) COLUMNS * (size_t) sent_h);
    float *to = luma.data();
    for (int s = 0; s < STRIPS; s++) {
        for (int x = 0; x < STRIP_W; x += STEP) {
            const uint8_t *p = data + (size_t) s * kPitch * (size_t) sent_h + x * 4;
            for (int y = 0; y < sent_h; y++, p += kPitch) *to++ = 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];
        }
    }
    strips->Unmap(0, &none);
    /* once it is clear which kind it is, only that one */
    const bool settled = on && checks >= 20;
    float detail = 0, off[SIZES][UNSCALE_KINDS] = {}, best = 0;
    for (int s = 0; s < sizes; s++) {
        for (int k = settled ? kind : 0; k < (settled ? kind + 1 : UNSCALE_KINDS); k++) {
            /* the more lines were drawn, the fewer are left to contradict: count what each of those says */
            off[s][k] = unscale_misfit(luma.data(), COLUMNS, sent_h, size[s].h, k, down[s][k].data(), &detail) *
                        (float) sent_h / (float) (sent_h - size[s].h);
            if (!best || off[s][k] < best) best = off[s][k];
        }
    }
    if (detail < 2) return;                                    /* a dark or flat picture says nothing */
    const float limit = 2.5f + 0.1f * detail;                  /* the traces of the compression, and a part of the detail */
    const bool fit = best < (on ? limit : 0.8f * limit);
    fits = fit ? fits + 1 : 0;
    misses = fit ? 0 : misses + 1;
    if (fit) {
        if (checks < 1000) checks++;
        for (int s = 0; s < sizes; s++) for (int k = 0; k < UNSCALE_KINDS; k++) misfit[s][k] = 0.9f * misfit[s][k] + off[s][k];
    }

    int likely = now, likely_kind = kind;
    for (int s = 0; s < sizes; s++) {
        for (int k = settled ? kind : 0; k < (settled ? kind + 1 : UNSCALE_KINDS); k++) {
            if (misfit[s][k] < misfit[likely][likely_kind]) likely = s, likely_kind = k;
        }
    }
    const bool better = (likely != now || likely_kind != kind) &&
                        (!on || (checks >= 10 && misfit[likely][likely_kind] < 0.95f * misfit[now][kind]));
    if (better) now = likely, kind = likely_kind;
    if (checks < 20 || misses || likely != now) wait = 6;      /* something is changing: look again soon */
    if (misses == 4) {
        on = false;
        checks = 0;                                            /* whatever comes next is something else */
        memset(misfit, 0, sizeof(misfit));
        im_report("@@UNSCALE mismatch %dx%d %.2f %.1f", size[now].w, size[now].h, best, detail);
    } else if (fits >= 3 && (!on || better)) {
        on = true;
        im_report("@@UNSCALE on %dx%d %dx%d %d %.2f %.2f %.2f %.1f", sent_w, sent_h, size[now].w, size[now].h, kind,
                  off[now][0], off[now][1], off[now][2], detail);
    }
}

void Unscaler::Check (ID3D12GraphicsCommandList *list, ID3D12Resource *arrived, UINT64 reached) {
    if (!sent_w || strips_ready || wait-- > 0) return;
    wait = 60;
    im_barrier(list, arrived, IM_SHADER_READ, D3D12_RESOURCE_STATE_COPY_SOURCE);
    for (int s = 0; s < STRIPS; s++) {
        D3D12_TEXTURE_COPY_LOCATION to = {}, from = {};
        to.pResource = strips.Get();
        to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        to.PlacedFootprint.Offset = (UINT64) s * kPitch * (UINT64) sent_h;
        to.PlacedFootprint.Footprint = { DXGI_FORMAT_R8G8B8A8_UNORM, STRIP_W, (UINT) sent_h, 1, kPitch };
        from.pResource = arrived;
        from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        const UINT x = (UINT) (sent_w * (2 * s + 1) / (2 * STRIPS) - STRIP_W / 2);
        const D3D12_BOX box = { x, 0, 0, x + STRIP_W, (UINT) sent_h, 1 };
        list->CopyTextureRegion(&to, 0, 0, 0, &from, &box);
    }
    im_barrier(list, arrived, D3D12_RESOURCE_STATE_COPY_SOURCE, IM_SHADER_READ);
    strips_ready = reached;
}

void Unscaler::Pass (ID3D12GraphicsCommandList *list, ID3D12Resource *from, ID3D12Resource *to, int w, int h,
                     UINT first, bool vertical) {
    ComPtr<ID3D12Device> dev;
    if (FAILED(heap->GetDevice(IID_PPV_ARGS(&dev)))) return;
    D3D12_CPU_DESCRIPTOR_HANDLE c = heap->GetCPUDescriptorHandleForHeapStart();
    D3D12_GPU_DESCRIPTOR_HANDLE g = heap->GetGPUDescriptorHandleForHeapStart();
    c.ptr += (SIZE_T) set * 2 * descriptor_size;
    g.ptr += (UINT64) set * 2 * descriptor_size;
    set = (set + 1) % SETS;
    dev->CreateShaderResourceView(from, NULL, c);
    c.ptr += descriptor_size;
    dev->CreateUnorderedAccessView(to, NULL, NULL, c);
    const UINT constants[2] = { first, vertical };
    im_barrier(list, to, IM_SHADER_READ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list->SetComputeRootDescriptorTable(0, g);
    list->SetComputeRoot32BitConstants(2, 2, constants, 0);
    list->Dispatch((UINT) (w + 7) / 8, (UINT) (h + 7) / 8, 1);
    im_barrier(list, to, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, IM_SHADER_READ);
}

void Unscaler::Run (ID3D12GraphicsCommandList *list, ID3D12Resource *to) {
    const int w = Width(), h = Height();
    const std::vector<float> &table = down[now][kind];
    if (laid != now * UNSCALE_KINDS + kind) {
        /* pictures still being drawn use the old weights for a moment: one of them may be a third of a pixel off */
        float *data = nullptr;
        const D3D12_RANGE none = { 0, 0 };
        if (SUCCEEDED(weights->Map(0, &none, (void **) &data))) {
            std::vector<float> across((size_t) w * UNSCALE_ROW);
            unscale_rows(w, sent_w, kind, across.data());
            memcpy(data, table.data(), table.size() * sizeof(float));
            memcpy(data + table.size(), across.data(), across.size() * sizeof(float));
            weights->Unmap(0, NULL);
        }
        laid = now * UNSCALE_KINDS + kind;
    }
    list->SetComputeRootSignature(root.Get());
    list->SetDescriptorHeaps(1, heap.GetAddressOf());
    list->SetPipelineState(pso.Get());
    list->SetComputeRootShaderResourceView(1, weights->GetGPUVirtualAddress());
    Pass(list, input.Get(), half.Get(), sent_w, h, 0, true);
    Pass(list, half.Get(), to, w, h, (UINT) table.size(), false);
}

void Unscaler::Destroy () {
    input.Reset();
    half.Reset();
    weights.Reset();
    strips.Reset();
    sent_w = sent_h = 0;
    on = false;
}
