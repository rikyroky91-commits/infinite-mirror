/*
 * Infinite Mirror - a stand-in for NVIDIA's nvngx_dlssnr.dll, to test the bridge and the engine without it.
 *
 * It has the same functions and is as picky as the real one: it checks the caller's file name, the parameters and
 * the texture formats. "Neural rendering" here means: green up, blue down. IM_MOCK_NR=refuse|crash|crash-evaluate
 * makes it misbehave.
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "../renderers/im_ngx.h"

static ID3D12Device *device;

struct Feature {
    ID3D12RootSignature *rs;
    ID3D12PipelineState *pso;
    ID3D12DescriptorHeap *heap;
    unsigned w, h;
};

static const char kShader[] =
    "Texture2D<float4> c : register(t0); RWTexture2D<float4> o : register(u0);\n"
    "[numthreads(8, 8, 1)] void main(uint3 p : SV_DispatchThreadID) { float4 v = c[p.xy];\n"
    "  o[p.xy] = float4(v.r, v.g + 0.2, v.b - 0.2, 1); }\n";

static bool caller_ok (void *address) {
    HMODULE m = NULL;
    wchar_t path[MAX_PATH] = L"";
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR) address, &m);
    GetModuleFileNameW(m, path, MAX_PATH);
    return wcsstr(path, L"nvngx.dll") != NULL;
}
#define CHECK_CALLER() if (!caller_ok(__builtin_return_address(0))) return 0xBAD00011u
static bool mode (const char *name) {
    const char *m = getenv("IM_MOCK_NR");
    return m && !strcmp(m, name);
}

extern "C" {

__declspec(dllexport) unsigned NVSDK_NGX_D3D12_Init_Ext (unsigned long long, const wchar_t *folder, ID3D12Device *d,
                                                         unsigned version, NgxParameters *params) {
    CHECK_CALLER();
    if (!folder || !d || version != 0x15 || !params) return 0xBAD00005u;
    device = d;
    return 1;
}

__declspec(dllexport) unsigned NVSDK_NGX_D3D12_CreateFeature (ID3D12GraphicsCommandList *list, unsigned id,
                                                              NgxParameters *p, Feature **out) {
    CHECK_CALLER();
    if (mode("refuse")) return 0xBAD00001u;
    if (mode("crash")) *(volatile int *) 8 = 1;
    unsigned w = 0, h = 0, ow = 0, oh = 0;
    float intensity = -1;
    if (id != 18 || !list || !device || p->Get("Width", &w) != 1 || p->Get("Height", &h) != 1 || p->Get("OutWidth", &ow) != 1 ||
        p->Get("OutHeight", &oh) != 1 || !w || !h || w != ow || h != oh || p->Get("DLSSNR.Intensity", &intensity) != 1 ||
        intensity < 0) return 0xBAD00005u;
    Feature *f = new Feature();
    D3D12_DESCRIPTOR_RANGE r[2] = { { D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0 }, { D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 1 } };
    D3D12_ROOT_PARAMETER rp = {};
    rp.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    rp.DescriptorTable = { 2, r };
    D3D12_ROOT_SIGNATURE_DESC rs = { 1, &rp, 0, NULL, D3D12_ROOT_SIGNATURE_FLAG_NONE };
    ID3DBlob *blob = NULL, *code = NULL;
    D3D12SerializeRootSignature(&rs, D3D_ROOT_SIGNATURE_VERSION_1, &blob, NULL);
    device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&f->rs));
    D3DCompile(kShader, sizeof(kShader) - 1, NULL, NULL, NULL, "main", "cs_5_0", 0, 0, &code, NULL);
    D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
    pd.pRootSignature = f->rs;
    pd.CS = { code->GetBufferPointer(), code->GetBufferSize() };
    device->CreateComputePipelineState(&pd, IID_PPV_ARGS(&f->pso));
    D3D12_DESCRIPTOR_HEAP_DESC hd = { D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0 };
    device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&f->heap));
    blob->Release();
    code->Release();
    f->w = w;
    f->h = h;
    *out = f;
    return 1;
}

__declspec(dllexport) unsigned NVSDK_NGX_D3D12_EvaluateFeature (ID3D12GraphicsCommandList *list, Feature *f,
                                                                const NgxParameters *p, void *) {
    CHECK_CALLER();
    if (mode("crash-evaluate")) *(volatile int *) 8 = 1;
    const char *names[] = { "DLSSNR.Color", "DLSSNR.Depth", "DLSSNR.MVec", "DLSSNR.Output" };
    const DXGI_FORMAT formats[] = { DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R16G16_FLOAT,
                                    DXGI_FORMAT_R16G16B16A16_FLOAT };
    ID3D12Resource *t[4] = {};
    for (int i = 0; i < 4; i++) {
        if (p->Get(names[i], &t[i]) != 1 || !t[i]) return 0xBAD0000Au;
        D3D12_RESOURCE_DESC d = t[i]->GetDesc();
        if (d.Format != formats[i] || d.Width != f->w || d.Height != f->h) return 0xBAD0000Eu;
    }
    if (!(t[3]->GetDesc().Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)) return 0xBAD00009u;
    D3D12_CPU_DESCRIPTOR_HANDLE c = f->heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateShaderResourceView(t[0], NULL, c);
    c.ptr += device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    device->CreateUnorderedAccessView(t[3], NULL, NULL, c);
    list->SetDescriptorHeaps(1, &f->heap);
    list->SetComputeRootSignature(f->rs);
    list->SetPipelineState(f->pso);
    list->SetComputeRootDescriptorTable(0, f->heap->GetGPUDescriptorHandleForHeapStart());
    list->Dispatch((f->w + 7) / 8, (f->h + 7) / 8, 1);
    return 1;
}

__declspec(dllexport) unsigned NVSDK_NGX_D3D12_ReleaseFeature (Feature *f) {
    CHECK_CALLER();
    f->pso->Release();
    f->rs->Release();
    f->heap->Release();
    delete f;
    return 1;
}

__declspec(dllexport) unsigned NVSDK_NGX_D3D12_Shutdown1 (ID3D12Device *) {
    CHECK_CALLER();
    device = NULL;
    return 1;
}

}
