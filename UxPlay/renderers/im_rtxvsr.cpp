/*
 * Infinite Mirror - RTX Video Super Resolution and HDR (see im_rtxvsr.h).
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#include "im_rtxvsr.h"

#include <stdlib.h>
#include <vector>

void RtxUpscaler::Destroy () {
    ready = false;
    if (context) {
        context->ClearState();
        context->Flush();
    }
    input_view.Reset();
    output_view.Reset();
    processor.Reset();
    enumerator.Reset();
    input11.Reset();
    output11.Reset();
    input12.Reset();
    output12.Reset();
    in_w = in_h = W = H = doing = 0;
}

bool RtxUpscaler::Share (ID3D12Device *dev, int w, int h, DXGI_FORMAT format, ComPtr<ID3D12Resource> &r12,
                         ComPtr<ID3D11Texture2D> &r11) {
    D3D12_HEAP_PROPERTIES heap = { D3D12_HEAP_TYPE_DEFAULT };
    D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = (UINT64) w;
    d.Height = (UINT) h;
    d.DepthOrArraySize = d.MipLevels = 1;
    d.Format = format;
    d.SampleDesc.Count = 1;
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
    HANDLE handle = nullptr;
    if (FAILED(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &d, D3D12_RESOURCE_STATE_COMMON, NULL,
                                            IID_PPV_ARGS(r12.ReleaseAndGetAddressOf()))) ||
        FAILED(dev->CreateSharedHandle(r12.Get(), NULL, GENERIC_ALL, NULL, &handle))) return false;
    HRESULT hr = dev11->OpenSharedResource1(handle, IID_PPV_ARGS(r11.ReleaseAndGetAddressOf()));
    CloseHandle(handle);
    return SUCCEEDED(hr);
}

/* NVIDIA's extensions of the video processor, as used by Chromium and mpv */
bool RtxUpscaler::Set (int effect, bool on) {
    static const GUID super_resolution = { 0xd43ce1b3, 0x1f4b, 0x48ac, { 0xba, 0xee, 0xc3, 0xc2, 0x53, 0x75, 0xe6, 0xf7 } },
                      true_hdr = { 0xfdd62bb4, 0x620b, 0x4fd7, { 0x9a, 0xb3, 0x1e, 0x59, 0xd0, 0xd5, 0x44, 0xb3 } };
    struct { UINT version, method, enable; } data = { effect == HDR ? 4u : 1u, effect == HDR ? 3u : 2u, on };
    return SUCCEEDED(video_context->VideoProcessorSetStreamExtension(processor.Get(), 0, effect == HDR ? &true_hdr : &super_resolution,
                                                                     sizeof(data), &data));
}

bool RtxUpscaler::Blit () {
    D3D11_VIDEO_PROCESSOR_STREAM stream = {};
    stream.Enable = TRUE;
    stream.pInputSurface = input_view.Get();
    return SUCCEEDED(video_context->VideoProcessorBlt(processor.Get(), output_view.Get(), 0, 1, &stream));
}

bool RtxUpscaler::Create (ID3D12Device *dev, int w, int h, int out_w, int out_h, int what) {
    Destroy();
    refused = 0;
    if (!dev11) {
        ComPtr<IDXGIFactory4> factory;
        ComPtr<IDXGIAdapter1> adapter;
        DXGI_ADAPTER_DESC1 ad;
        ComPtr<ID3D11Device> d;
        ComPtr<ID3D11DeviceContext> c;
        if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) ||
            FAILED(factory->EnumAdapterByLuid(dev->GetAdapterLuid(), IID_PPV_ARGS(&adapter))) ||
            FAILED(adapter->GetDesc1(&ad)) || ad.VendorId != 0x10DE) return false;
        if (FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, NULL, D3D11_CREATE_DEVICE_VIDEO_SUPPORT, NULL, 0,
                                     D3D11_SDK_VERSION, &d, NULL, &c)) ||
            FAILED(d.As(&dev11)) || FAILED(c.As(&context)) || FAILED(d.As(&video)) || FAILED(c.As(&video_context))) {
            dev11.Reset();
            return false;
        }
        HANDLE handle = nullptr;
        HRESULT hr = dev->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(fence12.ReleaseAndGetAddressOf()));
        if (SUCCEEDED(hr)) hr = dev->CreateSharedHandle(fence12.Get(), NULL, GENERIC_ALL, NULL, &handle);
        if (SUCCEEDED(hr)) hr = dev11->OpenSharedFence(handle, IID_PPV_ARGS(fence11.ReleaseAndGetAddressOf()));
        if (handle) CloseHandle(handle);
        fence_value = 0;
        if (FAILED(hr)) {
            dev11.Reset();
            return false;
        }
    }
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd = { D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE, { 60, 1 }, (UINT) w, (UINT) h, { 60, 1 },
                                              (UINT) out_w, (UINT) out_h, D3D11_VIDEO_USAGE_PLAYBACK_NORMAL };
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC iv = {};
    iv.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ov = {};
    ov.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    const DXGI_FORMAT sdr = DXGI_FORMAT_R8G8B8A8_UNORM;
    if (!Share(dev, w, h, sdr, input12, input11) ||
        !Share(dev, out_w, out_h, what & HDR ? DXGI_FORMAT_R10G10B10A2_UNORM : sdr, output12, output11) ||
        FAILED(video->CreateVideoProcessorEnumerator(&cd, &enumerator)) ||
        FAILED(video->CreateVideoProcessor(enumerator.Get(), 0, &processor)) ||
        FAILED(video->CreateVideoProcessorInputView(input11.Get(), enumerator.Get(), &iv, &input_view)) ||
        FAILED(video->CreateVideoProcessorOutputView(output11.Get(), enumerator.Get(), &ov, &output_view))) {
        Destroy();
        return false;
    }
    video_context->VideoProcessorSetStreamAutoProcessingMode(processor.Get(), 0, FALSE);
    video_context->VideoProcessorSetStreamColorSpace1(processor.Get(), 0, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    video_context->VideoProcessorSetOutputColorSpace1(processor.Get(), what & HDR ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                                                                                  : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    in_w = w;
    in_h = h;
    W = out_w;
    H = out_h;
    for (int effect : { HDR, ENLARGE }) {
        if (!(what & effect)) continue;
        if (proven & effect ? !Set(effect, true) : !Works(effect)) {
            Destroy();
            refused = effect;
            return false;
        }
        proven |= effect;
    }
    doing = what;
    return ready = true;
}

std::atomic<int> RtxUpscaler::proven{0};

/* The driver accepts the request even when it will not do it (older card, switched off in NVIDIA's settings): convert
 * a drawn picture without and with it, and see whether anything changes. */
bool RtxUpscaler::Works (int effect) {
    std::vector<unsigned> picture((size_t) in_w * (size_t) in_h);
    for (int y = 0; y < in_h; y++)
        for (int x = 0; x < in_w; x++) {
            int cx = x % 64 - 32, cy = y % 64 - 32;
            picture[(size_t) y * (size_t) in_w + (size_t) x] = cx * cx + cy * cy < 500 ? 0xFF30A0E0u : ((x + y) / 6) & 1 ? 0xFFE0E0E0u : 0xFF402010u;
        }
    D3D11_TEXTURE2D_DESC td;
    output11->GetDesc(&td);
    td.Width = td.Height = 128;
    td.BindFlags = td.MiscFlags = 0;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(dev11->CreateTexture2D(&td, NULL, &staging))) return false;
    context->UpdateSubresource(input11.Get(), 0, NULL, picture.data(), (UINT) in_w * 4, 0);
    std::vector<unsigned char> plain;
    long long change = 0;
    for (int on = 0; on < 2; on++) {
        if (!Set(effect, on)) return false;
        for (int i = 0; i < 2; i++)
            if (!Blit()) return false;
        D3D11_BOX box = { (UINT) W / 2 - 64, (UINT) H / 2 - 64, 0, (UINT) W / 2 + 64, (UINT) H / 2 + 64, 1 };
        context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, output11.Get(), 0, &box);
        D3D11_MAPPED_SUBRESOURCE m;
        if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
        for (int y = 0; y < 128; y++)
            for (int x = 0; x < 512; x++) {
                unsigned char v = ((unsigned char *) m.pData)[(size_t) y * m.RowPitch + (size_t) x];
                if (on) change += abs((int) v - (int) plain[(size_t) y * 512 + (size_t) x]);
                else plain.push_back(v);
            }
        context->Unmap(staging.Get(), 0);
    }
    return change > 128 * 512 / 2;                            /* half a level per value on average: far from chance */
}

bool RtxUpscaler::Run (ID3D12CommandQueue *queue) {
    if (!ready) return false;
    queue->Signal(fence12.Get(), ++fence_value);
    context->Wait(fence11.Get(), fence_value);
    bool ok = Blit();
    context->Signal(fence11.Get(), ++fence_value);
    context->Flush();
    queue->Wait(fence12.Get(), fence_value);
    return ok;
}
