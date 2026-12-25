/*
 * Infinite Mirror - "uxplay -nrtest": tries the user's DLSS 5 file on a drawn picture, without any video.
 *
 * It runs in a process of its own because a file made for other graphics cards can crash it. The last line is
 *   "@@NRTEST ok <ms> <w>x<h> <change>"   ms per picture; how much it changed the picture, in thousandths
 *   "@@NRTEST failed"                     the reason is in the "@@NR failed" line before
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#include "im_presenter.h"
#include "im_dlssnr.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

static const int kW = 1920, kH = 1080;

/* something like a picture: a sky, round shapes with light on them, some grain */
static void draw (unsigned char *rgba, size_t pitch) {
    unsigned seed = 1;
    for (int y = 0; y < kH; y++) {
        for (int x = 0; x < kW; x++) {
            float r = 0.35f + 0.2f * (float) y / kH, g = 0.5f, b = 0.8f - 0.4f * (float) y / kH;
            for (int i = 0; i < 5; i++) {
                float cx = 250.0f + 350.0f * (float) i, cy = 540.0f + 160.0f * sinf((float) i * 2), rad = 190;
                float dx = ((float) x - cx) / rad, dy = ((float) y - cy) / rad, d = dx * dx + dy * dy;
                if (d < 1) {
                    float light = fmaxf(0.0f, (-dx - dy + sqrtf(1 - d)) / 1.75f);
                    r = 0.1f + light * (0.9f - 0.12f * (float) i);
                    g = 0.08f + light * (0.6f + 0.05f * (float) i);
                    b = 0.07f + light * (0.45f + 0.1f * (float) i);
                }
            }
            seed = seed * 1664525u + 1013904223u;
            float grain = ((float) (seed >> 24) - 128) / 6000.0f;
            unsigned char *p = rgba + (size_t) y * pitch + (size_t) x * 4;
            p[0] = (unsigned char) (fminf(fmaxf(r + grain, 0), 1) * 255);
            p[1] = (unsigned char) (fminf(fmaxf(g + grain, 0), 1) * 255);
            p[2] = (unsigned char) (fminf(fmaxf(b + grain, 0), 1) * 255);
            p[3] = 255;
        }
    }
}

static ComPtr<ID3D12Resource> buffer (ID3D12Device *dev, UINT64 size, D3D12_HEAP_TYPE type) {
    D3D12_HEAP_PROPERTIES heap = { type };
    D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = size;
    d.Height = d.DepthOrArraySize = d.MipLevels = 1;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ComPtr<ID3D12Resource> r;
    dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d,
                                 type == D3D12_HEAP_TYPE_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ : D3D12_RESOURCE_STATE_COPY_DEST,
                                 NULL, IID_PPV_ARGS(&r));
    return r;
}

static int failed (const char *why) {
    if (why) im_report("@@NR failed test|0|%s", why);
    im_report("@@NRTEST failed");
    return 1;
}

int im_dlssnr_selftest (const wchar_t *runtime) {
    ComPtr<IDXGIFactory6> factory;
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<ID3D12Device> dev;
    if (!runtime || !*runtime) return failed("no DLSS 5 file has been chosen");
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)))) return failed("no Direct3D 12");
    for (UINT i = 0; !dev && SUCCEEDED(factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                                           IID_PPV_ARGS(adapter.ReleaseAndGetAddressOf()))); i++) {
        DXGI_ADAPTER_DESC1 d;
        if (SUCCEEDED(adapter->GetDesc1(&d)) && d.VendorId == 0x10DE) D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&dev));
    }
    if (!dev) return failed("DLSS 5 needs an NVIDIA graphics card");

    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    D3D12_COMMAND_QUEUE_DESC qd = { D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_COMMAND_QUEUE_PRIORITY_NORMAL, D3D12_COMMAND_QUEUE_FLAG_NONE, 0 };
    if (FAILED(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue))) ||
        FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc))) ||
        FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), NULL, IID_PPV_ARGS(&list))) ||
        FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) return failed("Direct3D 12 could not start");
    HANDLE event = CreateEventW(NULL, FALSE, FALSE, NULL);
    UINT64 value = 0;
    auto run = [&]() {
        ID3D12CommandList *lists[] = { list.Get() };
        list->Close();
        queue->ExecuteCommandLists(1, lists);
        queue->Signal(fence.Get(), ++value);
        bool ok = im_wait_fence(fence.Get(), value, event, 5000);
        alloc->Reset();
        list->Reset(alloc.Get(), NULL);
        return ok;
    };

    ComPtr<ID3D12Resource> picture = im_texture(dev.Get(), kW, kH, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE,
                                                D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout;
    UINT64 size = 0;
    D3D12_RESOURCE_DESC pd = picture ? picture->GetDesc() : D3D12_RESOURCE_DESC();
    if (picture) dev->GetCopyableFootprints(&pd, 0, 1, 0, &layout, NULL, NULL, &size);
    ComPtr<ID3D12Resource> up = buffer(dev.Get(), size, D3D12_HEAP_TYPE_UPLOAD), down = buffer(dev.Get(), size, D3D12_HEAP_TYPE_READBACK);
    unsigned char *mapped = nullptr;
    if (!picture || !up || !down || FAILED(up->Map(0, NULL, (void **) &mapped))) return failed("not enough video memory");
    std::vector<unsigned char> drawn((size_t) size);
    draw(drawn.data(), layout.Footprint.RowPitch);
    memcpy(mapped, drawn.data(), drawn.size());
    up->Unmap(0, NULL);
    D3D12_TEXTURE_COPY_LOCATION tex = { picture.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX }, buf = { up.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT };
    buf.PlacedFootprint = layout;
    list->CopyTextureRegion(&tex, 0, 0, 0, &buf, NULL);
    im_barrier(list.Get(), picture.Get(), D3D12_RESOURCE_STATE_COPY_DEST, IM_SHADER_READ);
    if (!run()) return failed("the graphics card does not answer");

    /* about two seconds of video at 60 fps, after up to 30 s of loading */
    NeuralRenderer nr;
    nr.Start(dev.Get(), queue.Get(), fence.Get(), runtime);
    int shown = 0;
    ULONGLONG limit = GetTickCount64() + 30000;
    while (shown < 120 && GetTickCount64() < limit && !nr.Failed()) {
        bool ready = nr.Record(list.Get(), picture.Get(), value + 1);
        if (!run()) return failed("the graphics card stopped answering: the DLSS 5 file does not work on it");
        if (ready) shown++;
        Sleep(ready ? 8 : 16);
    }
    if (shown < 120) {
        bool slow = !nr.Failed();
        nr.Stop();
        return failed(slow ? "it did not start within 30 seconds" : nullptr);
    }
    nr.Record(list.Get(), picture.Get(), value + 1);
    im_barrier(list.Get(), nr.Output(), IM_SHADER_READ, D3D12_RESOURCE_STATE_COPY_SOURCE);
    tex.pResource = nr.Output();
    buf.pResource = down.Get();
    list->CopyTextureRegion(&buf, 0, 0, 0, &tex, NULL);
    im_barrier(list.Get(), nr.Output(), D3D12_RESOURCE_STATE_COPY_SOURCE, IM_SHADER_READ);
    run();
    double change = 0;
    if (SUCCEEDED(down->Map(0, NULL, (void **) &mapped))) {
        for (int y = 0; y < kH; y++)
            for (int x = 0; x < kW; x++)
                for (int c = 0; c < 3; c++) {
                    size_t at = (size_t) y * layout.Footprint.RowPitch + (size_t) x * 4 + (size_t) c;
                    change += abs((int) mapped[at] - (int) drawn[at]);
                }
        change = change * 1000 / (255.0 * 3 * kW * kH);
    }
    int w = 0, h = 0;
    double ms = nr.Milliseconds(&w, &h);
    nr.Stop();
    CloseHandle(event);
    im_report("@@NRTEST ok %.2f %dx%d %.1f", ms, w, h, change);
    return 0;
}
