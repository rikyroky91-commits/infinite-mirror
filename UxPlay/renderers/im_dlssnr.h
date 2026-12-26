/*
 * Infinite Mirror - DLSS 5 Neural Rendering on the video, with the runtime (nvngx_dlssnr.dll) the user provides.
 *
 * The runtime is loaded and its network built by a thread, so the video never waits. Its picture is computed at
 * the resolution the graphics card can afford; what it changes is then added to the full-resolution picture, so
 * no detail is lost. Reports to the GUI:
 *   "@@NR loading", "@@NR building <w>x<h>", "@@NR active <w>x<h>", "@@NR time <ms> <w>x<h>",
 *   "@@NR slow <ms>" (too heavy for this card: switched off), "@@NR failed <step>|<code>|<why>", "@@NR off"
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#ifndef IM_DLSSNR_H
#define IM_DLSSNR_H

#include "im_d3d12.h"
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

struct im_nr_bridge_s;
class NgxParameters;

class NeuralRenderer {
public:
    ~NeuralRenderer () { Stop(); }

    /* queue: the one that will run the recorded lists; fence: signalled on it after each of them */
    void Start (ID3D12Device *dev, ID3D12CommandQueue *queue, ID3D12Fence *fence, const std::wstring &runtime);
    /* the GPU must be idle */
    void Stop ();
    bool Running () const { return thread.joinable(); }
    void SetIntensity (float v) { intensity = v; }

    /* Records the work for a new picture (in IM_SHADER_READ, and left there). True = Output() holds the enhanced
     * picture, same size, in IM_SHADER_READ. False = not ready: show the original. The caller's pipeline, root
     * signature and heaps must be set again afterwards. fence_value: signalled when this list has run. */
    bool Record (ID3D12GraphicsCommandList *list, ID3D12Resource *picture, UINT64 fence_value);
    ID3D12Resource *Output () const { return set.enhanced.Get(); }
    /* changes whenever Output() is a new texture */
    unsigned Generation () const { return generation; }
    bool Failed () { std::lock_guard<std::mutex> guard(lock); return state == OFF; }
    /* time the graphics card takes for a picture, and the size the runtime works at */
    double Milliseconds (int *w, int *h) {
        std::lock_guard<std::mutex> guard(lock);
        *w = set.nr_w;
        *h = set.nr_h;
        return ms;
    }

    /* time the graphics card may spend on it, as part of the interval between pictures */
    static constexpr double kBudget = 0.5, kMaxBudgetMs = 9.0;

private:
    enum State { IDLE, BUILDING, READY, OFF };
    struct Job { int w, h; int nr_w, nr_h; };
    struct Set {                               /* everything that depends on the sizes */
        ComPtr<ID3D12Resource> color, depth, motion, result, enhanced;
        ComPtr<ID3D12DescriptorHeap> heap;
        void *feature = nullptr;
        int w = 0, h = 0, nr_w = 0, nr_h = 0;
        ID3D12Resource *picture = nullptr;     /* the one its first descriptor points to */
        bool first = true;
    };

    ID3D12Device *dev = nullptr;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12Fence> fence;
    std::wstring runtime;
    std::atomic<float> intensity{1.0f};

    std::thread thread;
    std::mutex lock;
    std::condition_variable wake;
    State state = IDLE;
    bool quit = false, have_job = false;
    Job job = {};
    UINT64 last_use = 0;                       /* fence value of the last list that used the set */
    Set set;
    unsigned generation = 0;

    const struct im_nr_bridge_s *bridge = nullptr;
    NgxParameters *params = nullptr;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> pso_prepare, pso_blend;

    /* measured on the graphics card */
    static const int kSlots = 4;
    ComPtr<ID3D12QueryHeap> queries;
    ComPtr<ID3D12Resource> query_buffer;
    UINT64 ticks_per_second = 0;
    UINT64 slot_fence[kSlots] = {};
    int slot = 0, samples = 0, changes = 0, since_report = 0;
    double ms = 0, area = 0;                   /* smoothed time; pixels computed by the runtime */
    LARGE_INTEGER last_record = {}, frequency = {};
    double interval_ms = 16.7;

    void Loop ();
    bool Load ();
    bool CreatePipelines ();
    bool Build (const Job &j);
    void FreeSet ();
    void Request (int w, int h);
    void Measure (int w, int h);
    void Fail (const char *step, unsigned code);
};

/* folder where the runtime may write (its own logs) */
std::wstring im_dlssnr_data_folder (const std::wstring &runtime);

#endif
