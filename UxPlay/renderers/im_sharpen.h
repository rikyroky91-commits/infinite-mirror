/*
 * Infinite Mirror - gives an enlarged picture back some of the fine detail that enlarging leaves soft.
 *
 * RTX Video Super Resolution cleans and enlarges, but stays careful with fine detail. What differs from its
 * surroundings is made stronger here, about as wide as a pixel of the original; flat areas, where only the traces of
 * the compression are, are left alone, and edges may hardly go beyond the brightness around them (no halos).
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#ifndef IM_SHARPEN_H
#define IM_SHARPEN_H

#include "im_d3d12.h"

class Sharpener {
public:
    /* base: a full-screen triangle pipeline with one SRV table and 16 constants; only the pixel shader changes */
    bool Create (ID3D12Device *dev, const D3D12_GRAPHICS_PIPELINE_STATE_DESC &base);
    bool Ready () const { return pso != nullptr; }

    /* Draws the w x h picture pixel for pixel at x, y of the current render target, with the caller's root signature and
     * heaps. enlarged: by how much it was; amount: 0 = as it is, 1 = normal; hdr: the picture is on the PQ curve. */
    void Draw (ID3D12GraphicsCommandList *list, D3D12_GPU_DESCRIPTOR_HANDLE picture, int x, int y, int w, int h,
               float enlarged, float amount, bool hdr);

private:
    ComPtr<ID3D12PipelineState> pso;
};

#endif
