/*
 * Infinite Mirror - sharpening after the enlargement (see im_sharpen.h).
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#include "im_sharpen.h"

#include <algorithm>

static const char kShader[] =
    "Texture2D<float4> t0 : register(t0); SamplerState s0 : register(s0);\n"
    "cbuffer C : register(b0) { int2 origin; float2 texel; float radius; float amount; float noise; float beyond; };\n"
    "float luma(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }\n"
    "float4 ps(float4 pos : SV_Position) : SV_Target {\n"
    "  float2 at = pos.xy - origin; float3 c = t0.Load(int3(at, 0)).rgb;\n"
    "  float y = luma(c), sum = y, weight = 1, lo = y, hi = y;\n"
    "  for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) {\n"
    "    if (!i && !j) continue;\n"
    "    float v = luma(t0.SampleLevel(s0, (at + float2(i, j) * 1.5 * radius) * texel, 0).rgb), w = i && j ? 0.105 : 0.325;\n"
    "    sum += v * w; weight += w; lo = min(lo, v); hi = max(hi, v); }\n"
    "  float span = hi - lo, real = saturate((span - noise) / (2 * noise));\n"
    /* the same step on the three colours: the hue stays, and the coarser colour of the video is not sharpened */
    "  float to = clamp(y + amount * real * (y - sum / weight), lo - beyond * span, hi + beyond * span);\n"
    "  return float4(saturate(c + to - y), 1); }\n";

bool Sharpener::Create (ID3D12Device *dev, const D3D12_GRAPHICS_PIPELINE_STATE_DESC &base) {
    ComPtr<ID3DBlob> ps = im_shader(kShader, sizeof(kShader) - 1, "ps", "ps_5_0");
    if (!ps) return false;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pd = base;
    pd.PS = { ps->GetBufferPointer(), ps->GetBufferSize() };
    return SUCCEEDED(dev->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(pso.ReleaseAndGetAddressOf())));
}

void Sharpener::Draw (ID3D12GraphicsCommandList *list, D3D12_GPU_DESCRIPTOR_HANDLE picture, int x, int y, int w, int h,
                      float enlarged, float amount, bool hdr) {
    /* 0.6: 1080p to 4K, a fifth more fine detail than RTX alone, and as close to a true 4K picture */
    struct { INT origin[2]; float texel[2], radius, amount, noise, beyond; } c =
        { { x, y }, { 1.0f / (float) w, 1.0f / (float) h }, std::clamp(0.8f * enlarged, 0.8f, 2.4f), 0.6f * amount, (hdr ? 3.0f : 6.0f) / 255,
          hdr ? 0.01f : 0.1f };                                /* near the top of the PQ curve a tenth more is twice the light */
    D3D12_VIEWPORT vp = { (float) x, (float) y, (float) w, (float) h, 0.0f, 1.0f };
    list->RSSetViewports(1, &vp);
    list->SetPipelineState(pso.Get());
    list->SetGraphicsRootDescriptorTable(0, picture);
    list->SetGraphicsRoot32BitConstants(1, sizeof(c) / 4, &c, 0);
    list->DrawInstanced(3, 1, 0, 0);
}
