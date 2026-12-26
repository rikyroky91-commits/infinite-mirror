/*
 * Infinite Mirror - Direct3D 12 video presenter: draws every decoded frame into the video window.
 *
 * Why it exists: GStreamer's d3d12videosink owns its swap chain, so nothing can be inserted between the decoded
 * frame and the screen. This one makes room for undoing the console's enlargement, DLSS 5, upscaling, SDR to HDR and
 * frame generation, in this order.
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#ifndef IM_PRESENT_H
#define IM_PRESENT_H

#include "im_d3d12.h"

#define GST_USE_UNSTABLE_API
#include <gst/gst.h>
#include <gst/video/video.h>
#include <gst/video/gstvideosink.h>
#include <gst/d3d12/gstd3d12.h>

#include <atomic>
#include <mutex>
#include <string>
#include "im_dlssnr.h"
#include "im_framegen.h"
#include "im_fsr1.h"
#include "im_hdr.h"
#include "im_rtxvsr.h"
#include "im_sharpen.h"
#include "im_unscale.h"
#include "im_window.h"

class Presenter : private VideoWindow::Owner {
public:
    struct Options {
        bool frame_generation = false, upscaling = false, neural_rendering = false, fullscreen = false;
        bool rtx = true;                       /* upscaling: RTX Video Super Resolution where it works, else FSR 1 */
        bool hdr = false;                      /* SDR to HDR, while the screen has HDR switched on */
        bool show_at_once = false;             /* lowest latency: tearing allowed, no wait for the screen */
        float neural_intensity = 1.0f;
        float sharpness = 1.0f;                /* of the upscaled picture: 0 = none */
        int drawn_w = 0, drawn_h = 0;          /* what the console enlarged before sending; 0 = nothing */
    };

    explicit Presenter (GstElement *sink) : sink(sink) {}
    ~Presenter ();

    bool Init (GstD3D12Device *device, int video_w, int video_h, const Options &o);
    /* What Init() and the first frame spend most of their time on - shaders, the test of RTX - done beforehand and
     * thrown away: the results stay in memory. From any thread. */
    static void WarmUp (GstD3D12Device *device, const Options &o);
    void Frame (GstD3D12Frame *frame);
    void SetView (bool keep, float sx, float sy, bool redraw);
    void SetFullscreen (bool on) { window.SetFullscreen(on); }
    /* switched while the video plays (F3, F4, F6, F7, F8 in Infinite Mirror) */
    void SetUpscaling (bool on);
    void SetRtx (bool on);
    void SetFrameGeneration (bool on);
    void SetHdr (bool on);
    void SetSharpness (float v);
    void SetDrawnSize (int w, int h);
    void SetNeuralRendering (bool on);
    void SetNeuralIntensity (float v);
    bool Closed () const { return closed; }
    bool Fullscreen () const { return window.Fullscreen(); }

private:
    static const UINT kBuffers = 3;
    static const int kAllocators = 3;
    enum { SRV_SOURCE, SRV_UPSCALED, SRV_NEURAL, SRV_RTX, SRV_HDR, SRV_COUNT };
    enum Upscaler { UP_NONE, UP_FSR1, UP_RTX };

    GstElement *sink;
    GstD3D12Device *gdev = nullptr;
    ID3D12Device *dev = nullptr;
    VideoWindow window;
    Options want;
    std::atomic<bool> closed{false};
    std::mutex render_lock;                    /* everything below, except the view */

    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12Fence> fence;
    UINT64 fence_value = 0;
    HANDLE fence_event = nullptr;
    ComPtr<ID3D12CommandAllocator> allocators[kAllocators];
    UINT64 allocator_fence[kAllocators] = {};
    GstBuffer *held[kAllocators] = {};         /* decoder frames kept alive until our copy has run */
    int allocator_index = 0;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12RootSignature> root_signature;
    ComPtr<ID3DBlob> vs, ps;                   /* kept: pipeline_desc points into them */
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline_desc = {};
    ComPtr<ID3D12PipelineState> pso;
    ComPtr<ID3D12DescriptorHeap> srv_heap, rtv_heap;
    UINT rtv_size = 0, srv_size = 0;

    /* last frame, kept so the picture can be redrawn (resize, fit/fill) without a new frame */
    ComPtr<ID3D12Resource> src;
    int src_w = 0, src_h = 0;
    bool src_writable = false;
    DXGI_FORMAT src_format = DXGI_FORMAT_UNKNOWN;

    ComPtr<IDXGISwapChain4> swap;
    ComPtr<ID3D12Resource> back[kBuffers];
    UINT swap_flags = 0;
    HANDLE waitable = nullptr;
    bool tearing = false;
    int bb_w = 0, bb_h = 0;

    Unscaler unscaler;
    Fsr1 fsr1;
    Sharpener sharpener;                       /* after RTX; FSR 1 has its own */
    ComPtr<ID3D12Resource> upscaled;           /* as big as the picture is shown */
    int up_w = 0, up_h = 0;
    RtxUpscaler rtx;
    int rtx_does = 0;                          /* RtxUpscaler::ENLARGE, HDR */
    int rtx_failed = 0;                        /* the same: not on this card or driver, not tried again */
    int up_reported = -1;                      /* last Upscaler told to the GUI */
    HdrConverter hdr;
    HdrScreen screen;
    ComPtr<IDXGIFactory1> screen_factory;      /* tells when the screens change */
    HMONITOR screen_monitor = nullptr;
    int screen_check = 0;
    bool hdr_on = false;                       /* the back buffers are HDR10, everything after RTX or hdr is too */
    int hdr_reported = -1;
    FrameGeneration fg;
    NeuralRenderer nr;
    unsigned nr_generation = 0;
    bool nr_valid = false;                     /* its output shows the current source */

    std::mutex view_lock;
    bool keep_aspect = true;
    float scale_x = 1.0f, scale_y = 1.0f;

    /* where the time goes when pictures take too long: told once a second, a few times ("@@SLOW") */
    enum { TIME_CARD, TIME_DRAW, TIME_PRESENT, TIME_SCREEN, TIME_COUNT };
    double spent[TIME_COUNT] = {};             /* milliseconds, since the last account */
    LARGE_INTEGER clock_lap = {}, clock_start = {};
    int clock_frames = 0, clock_told = 0;
    void Lap (int what);
    void Account ();

    /* debugging: IM_PRESENTER_DUMP=<file.ppm> saves the 90th picture sent to the screen */
    int dump_frames = 0;
    ComPtr<ID3D12Resource> dump_buffer;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT dump_layout = {};

    void WindowRedraw () override;
    void WindowClosed () override;

    bool CreatePipeline ();
    bool CreateSwapChain (int w, int h);
    void ReleaseSwapChain ();
    bool GetBuffers ();
    void Resize (int w, int h);
    void RebuildSwapChain ();
    void SetColours ();
    void FollowScreen ();
    DXGI_FORMAT BackFormat () const { return hdr_on ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM; }
    bool CreateDrawing ();
    void CreateUpscaling ();
    bool EnsureSource (int w, int h, DXGI_FORMAT format, bool writable);
    bool EnsureUpscaled (int w, int h);
    Upscaler ChooseUpscaler (int w, int h);
    void ReportHdr (int how);
    void StartNeuralRendering ();
    void WaitIdle ();
    void Render (GstD3D12Frame *frame);
    void CopyFrame (GstD3D12Frame *frame, ID3D12Resource *to, int w, int h);
    bool Submit ();
    void Present (bool new_frame);
    bool RecordDump (ID3D12Resource *target);
    void SaveDump ();
    D3D12_CPU_DESCRIPTOR_HANDLE Rtv (UINT i) const;
    D3D12_CPU_DESCRIPTOR_HANDLE SrvCpu (UINT i) const;
    D3D12_GPU_DESCRIPTOR_HANDLE Srv (UINT i) const;
};

#endif
