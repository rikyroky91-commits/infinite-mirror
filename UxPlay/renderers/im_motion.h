/*
 * Infinite Mirror - motion between consecutive pictures, measured by the graphics card's motion search hardware
 * (Direct3D 12 video motion estimation: NVIDIA's optical flow / encoder engine, and the like of other vendors),
 * and pictures in between made from it.
 *
 * For every new picture: RecordInput() in a command list, then Estimate() once that list has been submitted.
 * Interpolate() draws the picture halfway, in a later list of the same queue.
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#ifndef IM_MOTION_H
#define IM_MOTION_H

#include "im_d3d12.h"
#include <d3d12video.h>

class MotionEstimator {
public:
    ~MotionEstimator () { Destroy(); }
    /* for pictures of w x h (8-bit RGB). false: the hardware or the driver cannot do it */
    bool Create (ID3D12Device *dev, int w, int h);
    void Destroy ();
    bool Ready () const { return ready; }

    /* list must be a direct or compute one; picture must be readable by shaders; heaps and pipeline are changed.
     * gain: makes up for the flatter curve of HDR pictures */
    void RecordInput (ID3D12GraphicsCommandList *list, ID3D12Resource *picture, float gain);
    /* queue: where the list with RecordInput() went; what follows on it waits for the search */
    bool Estimate (ID3D12CommandQueue *queue);
    /* the next picture has nothing to do with the last one */
    void SceneCut () { pictures = 0; }
    /* there are two consecutive pictures to go between */
    bool Valid () const { return ready && pictures >= 2; }

    /* Halfway between before and after: both in SRV-readable state, output in UNORDERED_ACCESS; all of the size
     * given to Create. The area outside rect is copied from after. */
    void Interpolate (ID3D12GraphicsCommandList *list, ID3D12Resource *before, ID3D12Resource *after,
                      ID3D12Resource *output, const RECT &rect);

private:
    static const int kFrames = 4;
    enum { PASSES = 4, SRVS = 4, DESCRIPTORS_PER_PASS = SRVS + 1 };

    ID3D12Device *dev = nullptr;
    bool ready = false;
    int picture_w = 0, picture_h = 0, width = 0, height = 0, block = 8;
    int pictures = 0;
    unsigned frame = 0;

    ComPtr<ID3D12VideoMotionEstimator> estimator;
    ComPtr<ID3D12VideoMotionVectorHeap> heap;
    ComPtr<ID3D12CommandQueue> video_queue;
    ComPtr<ID3D12CommandAllocator> allocators[kFrames];
    ComPtr<ID3D12VideoEncodeCommandList> list_video;
    ComPtr<ID3D12Fence> fence;
    UINT64 fence_value = 0, allocator_fence[kFrames] = {};
    HANDLE event = nullptr;

    ComPtr<ID3D12Resource> luma[2];            /* NV12: this picture and the last one */
    ComPtr<ID3D12Resource> raw;                /* what the hardware found: a vector per block, in quarter pixels */
    ComPtr<ID3D12Resource> vectors[2];         /* per pixel, at the halfway point: chosen, refined; + how bad it is */
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> pso_luma, pso_choose, pso_refine, pso_blend;
    ComPtr<ID3D12DescriptorHeap> descriptors;
    UINT descriptor_size = 0;

    bool CreatePipelines ();
    void Pass (ID3D12GraphicsCommandList *list, int index, ID3D12PipelineState *pso, ID3D12Resource *const srv[SRVS],
               ID3D12Resource *uav, DXGI_FORMAT uav_format, int w, int h, const float *more);
};

#endif
