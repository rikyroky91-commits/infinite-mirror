/*
 * Infinite Mirror - SDR to HDR, for screens with HDR switched on in Windows.
 *
 * On RTX cards NVIDIA's driver does it (RTX Video HDR, see im_rtxvsr.h). Everywhere else this converter: the picture
 * keeps the brightness Windows gives to SDR, and what shines in it (lamps, sky, reflections) goes further, up to what
 * the screen can show. Large bright areas - a menu, a white page - stay calm: they are meant to be white, not to dazzle.
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#ifndef IM_HDR_H
#define IM_HDR_H

#include "im_d3d12.h"

/* the screen the window is on; brightness in nits (cd/m2) */
struct HdrScreen {
    bool on = false;                       /* HDR is switched on in Windows */
    float peak = 0;                        /* the brightest it can show */
    float white = 200;                     /* how bright Windows shows SDR white on it */
};
HdrScreen im_hdr_screen (HWND hwnd);

class HdrConverter {
public:
    bool Create (ID3D12Device *dev);
    void Destroy ();
    bool Ready () const { return ready; }
    /* RGBA8 (BT.709) of w x h, readable by shaders -> Output(): RGB10A2, BT.2020 with the PQ curve, readable by shaders.
     * Leaves its own descriptor heap and root signature on the list. New sizes need an idle queue: see Fits(). */
    bool Fits (int w, int h) const { return output && W == w && H == h; }
    bool Resize (int w, int h);
    void Convert (ID3D12GraphicsCommandList *list, ID3D12Resource *picture, const HdrScreen &screen);
    ID3D12Resource *Output () const { return output.Get(); }

private:
    static const UINT kSets = 8;               /* two passes for each picture in flight */
    bool ready = false;
    ID3D12Device *dev = nullptr;
    int W = 0, H = 0;
    UINT set = 0, descriptor_size = 0;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> pso_glow, pso_convert;
    ComPtr<ID3D12DescriptorHeap> heap;
    ComPtr<ID3D12Resource> glow, output;       /* glow: how bright the surroundings are, very small */

    void Pass (ID3D12GraphicsCommandList *list, ID3D12PipelineState *pso, ID3D12Resource *a, ID3D12Resource *b,
               ID3D12Resource *to, int w, int h, const float *more);
};

#endif
