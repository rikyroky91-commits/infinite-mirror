/*
 * Infinite Mirror - gives back the picture a game drew when the console enlarged it before sending (see unscale_math.h).
 *
 * The GUI says how big the game's picture is, from the console's own report; some of that may be missing, and a game may
 * show just the 1280x720 of its handheld mode. So before anything is changed, and every second afterwards, a few columns
 * of the video are read back and compared with what each of the two would leave: a real 1920x1080 picture is not touched,
 * and the way the console lays the two pictures over each other is found out.
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#ifndef IM_UNSCALE_H
#define IM_UNSCALE_H

#include "im_d3d12.h"
#include "unscale_math.h"

#include <vector>

class Unscaler {
public:
    /* the size the game draws at; 0 x 0 = nothing to undo */
    void SetDrawn (int w, int h);
    /* Before a new picture of w x h is drawn: true = undo it, into Width() x Height(). done: the last fence value reached. */
    bool Next (ID3D12Device *dev, int w, int h, DXGI_FORMAT format, UINT64 done);
    /* a picture of another size: the graphics card must be idle before Next(), as before SetDrawn() */
    bool Stale (int w, int h) const { return sent_w && (w != sent_w || h != sent_h); }
    int Width () const { return size[now].w; }
    int Height () const { return size[now].h; }
    /* what the picture is copied into then */
    ID3D12Resource *Input () const { return input.Get(); }
    /* Input() -> to, which allows unordered access and is in IM_SHADER_READ, as Input() is */
    void Run (ID3D12GraphicsCommandList *list, ID3D12Resource *to);
    /* arrived: the picture as it was sent, in IM_SHADER_READ; reached: the fence value after this list */
    void Check (ID3D12GraphicsCommandList *list, ID3D12Resource *arrived, UINT64 reached);
    /* the graphics card is idle */
    void Destroy ();

private:
    enum { STRIPS = 4, STRIP_W = 64, STEP = 4, COLUMNS = STRIPS * STRIP_W / STEP, SETS = 8,
           SIZES = 2 };

    int drawn_w = 0, drawn_h = 0;              /* what SetDrawn() was told */
    int sent_w = 0, sent_h = 0;
    bool on = false, failed = false;
    struct { int w, h; } size[SIZES] = {};     /* what SetDrawn() was told, and 1280x720 */
    int sizes = 0;
    int now = 0, kind = 0;                     /* in use: which size, which UNSCALE_* */
    int laid = -1;                             /* the same in one number: what the weights buffer holds */

    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> pso;
    ComPtr<ID3D12DescriptorHeap> heap;
    UINT descriptor_size = 0;
    int set = 0;
    ComPtr<ID3D12Resource> input, half, weights;

    ComPtr<ID3D12Resource> strips;             /* columns of the video on their way back */
    UINT64 strips_ready = 0;
    int wait = 0;                              /* pictures until the next check */
    std::vector<float> down[SIZES][UNSCALE_KINDS];    /* the tables for the height, to check with */
    float misfit[SIZES][UNSCALE_KINDS] = {};   /* over the last checks */
    int fits = 0, misses = 0, checks = 0;      /* in a row, in a row, all with something to see */

    bool Create (ID3D12Device *dev);
    bool Prepare (ID3D12Device *dev, DXGI_FORMAT format);
    void Judge ();
    void Pass (ID3D12GraphicsCommandList *list, ID3D12Resource *from, ID3D12Resource *to, int w, int h, UINT first, bool vertical);
};

#endif
