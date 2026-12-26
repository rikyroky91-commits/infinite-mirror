/*
 * Infinite Mirror - AMD FSR 1 (FidelityFX Super Resolution 1.0, MIT): EASU upscales with edge-adaptive filtering,
 * RCAS sharpens. It works on single frames, so it suits video (FSR 2/3 upscaling needs a game's motion vectors).
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#ifndef IM_FSR1_H
#define IM_FSR1_H

#include "im_d3d12.h"

class Fsr1 {
public:
    /* base: a full-screen triangle pipeline with one SRV table and 16 constants; only the pixel shader changes */
    bool Create (ID3D12Device *dev, const D3D12_GRAPHICS_PIPELINE_STATE_DESC &base);
    bool Ready () const { return easu && rcas; }

    /* Both draw with the caller's root signature, heaps and render target already set.
     * Upscale fills a render target of dst_w x dst_h; Sharpen writes it at x, y of the current target. */
    void Upscale (ID3D12GraphicsCommandList *list, D3D12_GPU_DESCRIPTOR_HANDLE picture, int src_w, int src_h,
                  int dst_w, int dst_h);
    void Sharpen (ID3D12GraphicsCommandList *list, D3D12_GPU_DESCRIPTOR_HANDLE upscaled, int x, int y, int w, int h,
                  float amount);           /* 1 = normal */

private:
    ComPtr<ID3D12PipelineState> easu, rcas;
};

#endif
