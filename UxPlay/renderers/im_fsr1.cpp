/*
 * Infinite Mirror - AMD FSR 1 upscaling (see im_fsr1.h).
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#include "im_fsr1.h"

#include <math.h>
#include <stdint.h>
#include <string>

#define A_CPU 1
#include "ffx_a.h"
#include "ffx_fsr1.h"
#undef A_CPU
#include "im_fsr1_src.h"

static std::string shader_source () {
    std::string s = "#define A_GPU 1\n#define A_HLSL 1\n";
    s += kFfxA;
    s += "\nTexture2D t0 : register(t0);\n"
         "SamplerState s0 : register(s0);\n"
         "cbuffer C : register(b0) { uint4 con0; uint4 con1; uint4 con2; uint4 con3; };\n"
         "#define FSR_EASU_F 1\n#define FSR_RCAS_F 1\n"
         /* a compressed video is noisy: do not sharpen the noise */
         "#define FSR_RCAS_DENOISE 1\n"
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

bool Fsr1::Create (ID3D12Device *dev, const D3D12_GRAPHICS_PIPELINE_STATE_DESC &base) {
    std::string text = shader_source();
    ComPtr<ID3DBlob> e = im_shader(text.data(), text.size(), "easu", "ps_5_0"),
                     r = im_shader(text.data(), text.size(), "rcas", "ps_5_0");
    if (!e || !r) return false;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pd = base;
    pd.PS = { e->GetBufferPointer(), e->GetBufferSize() };
    if (FAILED(dev->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&easu)))) return false;
    pd.PS = { r->GetBufferPointer(), r->GetBufferSize() };
    return SUCCEEDED(dev->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&rcas)));
}

static void draw (ID3D12GraphicsCommandList *list, ID3D12PipelineState *pso, D3D12_GPU_DESCRIPTOR_HANDLE srv,
                  const AU1 con[16], int x, int y, int w, int h) {
    D3D12_VIEWPORT vp = { (float) x, (float) y, (float) w, (float) h, 0.0f, 1.0f };
    list->RSSetViewports(1, &vp);
    list->SetPipelineState(pso);
    list->SetGraphicsRootDescriptorTable(0, srv);
    list->SetGraphicsRoot32BitConstants(1, 16, con, 0);
    list->DrawInstanced(3, 1, 0, 0);
}

void Fsr1::Upscale (ID3D12GraphicsCommandList *list, D3D12_GPU_DESCRIPTOR_HANDLE picture, int src_w, int src_h,
                    int dst_w, int dst_h) {
    AU1 con[16] = {};
    FsrEasuCon(con, con + 4, con + 8, con + 12, (AF1) src_w, (AF1) src_h, (AF1) src_w, (AF1) src_h,
               (AF1) dst_w, (AF1) dst_h);
    draw(list, easu.Get(), picture, con, 0, 0, dst_w, dst_h);
}

void Fsr1::Sharpen (ID3D12GraphicsCommandList *list, D3D12_GPU_DESCRIPTOR_HANDLE upscaled, int x, int y, int w, int h,
                    float amount) {
    AU1 con[16] = {};
    FsrRcasCon(con, fmaxf(1.25f - amount, 0.0f));   /* sharpness in stops: 0 = strongest */
    con[4] = (AU1) x;
    con[5] = (AU1) y;
    draw(list, rcas.Get(), upscaled, con, x, y, w, h);
}
