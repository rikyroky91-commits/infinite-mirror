/*
 * Infinite Mirror - frame generation: a picture in between every two that arrive.
 *
 * The pictures in between come from the graphics card's motion search hardware (im_motion.h); on cards without it,
 * from AMD FSR 3. In both cases AMD's swap chain (signed FidelityFX DLLs, loaded at run time) replaces the window's
 * and shows real and generated pictures at an even pace. Measured on 1080p games-like scenes, RTX 3080 Ti, against
 * the real picture in between (dB, fast / slow scenes): FSR 3 alone 18.3 / 22.6, ours 27.0 / 33.9; on harder scenes with
 * a running timer ours gives 26.7 / 32.2. GPU time at 4K: 3.9 and 1.9 ms.
 *
 * Reports to the GUI: "@@FG ready flow|<FSR version>", "@@FG active|standby <fps> <screen Hz>",
 * "@@FG unavailable <why>", "@@FG off", "@@FGRATE <in> <out>".
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#ifndef IM_FRAMEGEN_H
#define IM_FRAMEGEN_H

#include "im_d3d12.h"
#include "im_motion.h"
#include <stdint.h>
#include <string>
#include "ffx_api.h"
#include "ffx_framegeneration.h"

class FrameGeneration {
public:
    /* AMD's swap chain for the window; null + why when it is not possible */
    ComPtr<IDXGISwapChain4> CreateSwapChain (IDXGIFactory2 *factory, ID3D12CommandQueue *queue, HWND hwnd,
                                             DXGI_SWAP_CHAIN_DESC1 desc, std::string &why);
    /* the generator, for back buffers of w x h (again after every resize) */
    bool CreateGenerator (ID3D12Device *dev, IDXGISwapChain4 *swap, int w, int h, bool hdr);
    void DestroyGenerator (IDXGISwapChain4 *swap);
    /* after DestroyGenerator and once the back buffers are released */
    void DestroySwapChain ();
    bool OwnsSwapChain () const { return swap_ctx != nullptr; }

    /* before the command list is closed; target = the back buffer, drawn and in PRESENT state;
     * picture = where the video is in it */
    void Prepare (ID3D12GraphicsCommandList *list, IDXGISwapChain4 *swap, ID3D12Resource *target, HWND hwnd,
                  const RECT &picture, bool new_frame);
    /* after that list has been submitted, before Present() */
    void Submitted (ID3D12CommandQueue *queue);
    void Presented (bool new_frame);
    void SceneCut () { reset = true; }
    /* switched on again by the user: say everything anew */
    void Restart ();

private:
    ffxContext swap_ctx = nullptr, fg_ctx = nullptr;
    bool hdr = false;                  /* the pictures are RGB10A2 with the PQ curve, not RGBA8 */
    bool flow = false;                 /* frames made by MotionEstimator; otherwise by FSR 3 */
    MotionEstimator motion;
    ComPtr<ID3D12Resource> shown[2];   /* the last two pictures sent to the screen */
    bool shown_index = false, searching = false;
    RECT area = {};
    ComPtr<ID3D12Resource> depth, still;   /* for FSR 3 */
    int width = 0, height = 0;
    uint64_t frame_id = 0;
    bool announced = false, reset = true, generating = false;
    int vote = 0;                      /* hysteresis for switching generation on/off */
    int settle = 0;                    /* frames until the first state is reported, even "standby" */
    double frame_ms = 0;               /* smoothed interval between real frames */
    LARGE_INTEGER last_frame = {}, rate_start = {};
    int refresh_hz = 60, refresh_check = 0;
    int rate_frames = 0;
    LARGE_INTEGER presented = {};      /* when the last real picture had been handed over */
    int late = 0;                      /* pictures in a row that were already waiting then */
    bool single = false;               /* this one is shown once: no picture in between */
    unsigned rate_generated = 0;

    float Measure (HWND hwnd);
    void CatchUp (bool new_frame);
    static ffxReturnCode_t Generate (ffxDispatchDescFrameGeneration *params, void *user);
};

#endif
