/*
 * Infinite Mirror - small Direct3D 12 helpers (see im_d3d12.h).
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#include "im_d3d12.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <mutex>
#include <string>

void im_report (const char *fmt, ...) {
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line) - 1, fmt, ap);
    va_end(ap);
    strcat(line, "\n");
    fputs(line, stdout);
    fflush(stdout);
}

void im_barrier (ID3D12GraphicsCommandList *list, ID3D12Resource *resource, D3D12_RESOURCE_STATES from,
                 D3D12_RESOURCE_STATES to) {
    if (from == to) return;
    D3D12_RESOURCE_BARRIER b = {};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = resource;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = from;
    b.Transition.StateAfter = to;
    list->ResourceBarrier(1, &b);
}

ComPtr<ID3D12Resource> im_texture (ID3D12Device *dev, int w, int h, DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags,
                                   D3D12_RESOURCE_STATES state) {
    D3D12_HEAP_PROPERTIES heap = { D3D12_HEAP_TYPE_DEFAULT };
    D3D12_RESOURCE_DESC rd = {};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = (UINT64) w;
    rd.Height = (UINT) h;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = format;
    rd.SampleDesc.Count = 1;
    rd.Flags = flags;
    ComPtr<ID3D12Resource> t;
    if (FAILED(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &rd, state, NULL, IID_PPV_ARGS(&t)))) return nullptr;
    return t;
}

ComPtr<ID3DBlob> im_shader (const char *source, size_t length, const char *entry, const char *target) {
    static std::mutex lock;
    static std::map<std::string, ComPtr<ID3DBlob>> compiled;
    std::lock_guard<std::mutex> guard(lock);
    ComPtr<ID3DBlob> &code = compiled[std::string(target) + " " + entry + "\n" + std::string(source, length)];
    if (code) return code;
    ComPtr<ID3DBlob> err;
    if (FAILED(D3DCompile(source, length, entry, NULL, NULL, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err))) {
        printf("shader %s: %s\n", entry, err ? (const char *) err->GetBufferPointer() : "compilation failed");
        fflush(stdout);
        return nullptr;
    }
    return code;
}

bool im_wait_fence (ID3D12Fence *fence, UINT64 value, HANDLE event, DWORD timeout_ms) {
    ULONGLONG end = GetTickCount64() + timeout_ms;
    /* the event may still be set by an earlier wait that timed out: only the fence tells the truth */
    while (fence->GetCompletedValue() < value) {
        ULONGLONG now = GetTickCount64();
        if (now >= end || FAILED(fence->SetEventOnCompletion(value, event))) return fence->GetCompletedValue() >= value;
        WaitForSingleObject(event, (DWORD) (end - now));
    }
    return true;
}

const wchar_t *im_program_folder () {
    static const std::wstring folder = [] {
        wchar_t exe[MAX_PATH];
        DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
        std::wstring p(exe, n);
        size_t slash = p.find_last_of(L"\\/");
        return slash == std::wstring::npos ? std::wstring() : p.substr(0, slash + 1);
    }();
    return folder.c_str();
}
