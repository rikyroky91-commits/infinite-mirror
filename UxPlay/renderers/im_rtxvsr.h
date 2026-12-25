/*
 * Infinite Mirror - RTX Video Super Resolution and RTX Video HDR: the AI upscaling and the SDR to HDR conversion built
 * into NVIDIA's driver (RTX 20 and later).
 *
 * It enlarges a compressed video and cleans its artifacts at the same time. Browsers and players reach it as we do,
 * through the Direct3D 11 video processor; the pictures are shared with Direct3D 12. Measured on an RTX 3080 Ti,
 * 1280x720 H.264 to 3840x2160: 27.6 dB against 25.7 of FSR 1, in 1.3 ms.
 *
 * The process must have asked Windows for a 1 ms timer (timeBeginPeriod): the driver sleeps while it works, and
 * with the usual 15.6 ms timer it would wake up a whole frame late.
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#ifndef IM_RTXVSR_H
#define IM_RTXVSR_H

#include "im_d3d12.h"
#include <atomic>
#include <d3d11_4.h>

class RtxUpscaler {
public:
    ~RtxUpscaler () { Destroy(); }
    enum { ENLARGE = 1, HDR = 2 };             /* what it is asked to do */
    /* for one pair of sizes; false = this card, driver or its settings do not do one of them (tried on a drawn picture) */
    bool Create (ID3D12Device *dev, int w, int h, int out_w, int out_h, int what);
    void Destroy ();
    bool Fits (int w, int h, int out_w, int out_h, int what) const {
        return w == in_w && h == in_h && out_w == W && out_h == H && what == doing;
    }
    bool Ready () const { return ready; }
    int Refused () const { return refused; }   /* after Create() has failed: which of them; 0 = for another reason */

    /* RGBA8; with HDR the output is RGB10A2, BT.2020 with the PQ curve. Both are in COMMON between command lists, and change state by themselves when used in one */
    ID3D12Resource *Input () const { return input12.Get(); }
    ID3D12Resource *Output () const { return output12.Get(); }
    /* after the list that fills Input() has been submitted to queue, before the one that reads Output() */
    bool Run (ID3D12CommandQueue *queue);

private:
    int in_w = 0, in_h = 0, W = 0, H = 0, doing = 0, refused = 0;
    bool ready = false;
    static std::atomic<int> proven;            /* once is enough for the whole program */
    ComPtr<ID3D11Device5> dev11;
    ComPtr<ID3D11DeviceContext4> context;
    ComPtr<ID3D11VideoDevice> video;
    ComPtr<ID3D11VideoContext1> video_context;
    ComPtr<ID3D11VideoProcessorEnumerator> enumerator;
    ComPtr<ID3D11VideoProcessor> processor;
    ComPtr<ID3D11VideoProcessorInputView> input_view;
    ComPtr<ID3D11VideoProcessorOutputView> output_view;
    ComPtr<ID3D12Resource> input12, output12;
    ComPtr<ID3D11Texture2D> input11, output11;
    ComPtr<ID3D12Fence> fence12;
    ComPtr<ID3D11Fence> fence11;
    UINT64 fence_value = 0;

    bool Share (ID3D12Device *dev, int w, int h, DXGI_FORMAT format, ComPtr<ID3D12Resource> &r12, ComPtr<ID3D11Texture2D> &r11);
    bool Set (int effect, bool on);
    bool Blit ();
    bool Works (int effect);
};

#endif
