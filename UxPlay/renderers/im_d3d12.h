/*
 * Infinite Mirror - small Direct3D 12 helpers shared by the presenter's modules.
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#ifndef IM_D3D12_H
#define IM_D3D12_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <stddef.h>

using Microsoft::WRL::ComPtr;

/* one line on stdout, read by the GUI (and saved in its log) */
void im_report (const char *fmt, ...) __attribute__((format(printf, 1, 2)));

void im_barrier (ID3D12GraphicsCommandList *list, ID3D12Resource *resource, D3D12_RESOURCE_STATES from,
                 D3D12_RESOURCE_STATES to);

/* a texture in video memory, zero-filled; null when out of memory */
ComPtr<ID3D12Resource> im_texture (ID3D12Device *dev, int w, int h, DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags,
                                   D3D12_RESOURCE_STATES state);

/* compiles HLSL; on failure prints the reason and returns null */
ComPtr<ID3DBlob> im_shader (const char *source, size_t length, const char *entry, const char *target);

/* waits until the fence reaches value; false = not within timeout_ms (GPU hung or device lost) */
bool im_wait_fence (ID3D12Fence *fence, UINT64 value, HANDLE event, DWORD timeout_ms);

/* folder of this program, with the final backslash */
const wchar_t *im_program_folder ();

const D3D12_RESOURCE_STATES IM_SHADER_READ = (D3D12_RESOURCE_STATES)
    (D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

#endif
