/*
 * Infinite Mirror - the video window: its own thread, borderless full screen, and the PC's mouse and keyboard
 * turned into im_input events when they control the mirrored device.
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#ifndef IM_WINDOW_H
#define IM_WINDOW_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include "im_input.h"

class VideoWindow {
public:
    /* both called from the window's thread */
    class Owner {
    public:
        virtual void WindowRedraw () = 0;      /* draw the last picture again; must not block */
        virtual void WindowClosed () = 0;
    protected:
        ~Owner () {}
    };

    ~VideoWindow () { Close(); }
    /* w, h: the video's size; the window is made smaller if that does not fit the screen */
    bool Open (Owner *owner, const std::wstring &title, int w, int h, bool fullscreen);
    void Close ();

    HWND Handle () const { return hwnd; }
    int Width () const { return client_w; }
    int Height () const { return client_h; }
    bool TakeResize () { return resized.exchange(false); }
    bool Fullscreen () const { return fullscreen; }
    void SetFullscreen (bool on);
    /* asks for WindowRedraw() soon */
    void Redraw (UINT after_ms = 0);
    /* where the video is drawn, in client pixels: the pointer is relative to it */
    void SetPicture (float x, float y, float w, float h);

private:
    std::atomic<HWND> hwnd{nullptr};
    std::thread thread;
    HANDLE ready = nullptr;
    Owner *owner = nullptr;
    std::wstring title;
    std::atomic<int> client_w{0}, client_h{0};
    std::atomic<bool> resized{false}, fullscreen{false};
    bool close_sent = false;
    RECT saved_rect = {};
    LONG saved_style = 0;

    std::mutex picture_lock;
    float pic_x = 0, pic_y = 0, pic_w = 0, pic_h = 0;

    /* input (window thread only) */
    unsigned buttons = 0;
    unsigned short held[512] = {};             /* virtual key held, by scan code */
    int held_keys = 0;
    float last_x = 0.5f, last_y = 0.5f;
    bool captured = false;                     /* relative mode: the pointer belongs to the device */
    bool altgr = false, dead_key = false, composing = false;
    wchar_t high_surrogate = 0;
    LONG abs_x = -1, abs_y = -1;               /* last position of an absolute device in raw input */

    void Loop (int w, int h, bool start_fullscreen);
    static LRESULT CALLBACK Proc (HWND h, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT Handle (HWND h, UINT msg, WPARAM wp, LPARAM lp);
    void ApplyFullscreen (bool on);

    bool Input (HWND h, UINT msg, WPARAM wp, LPARAM lp);
    bool PointerEvent (HWND h, UINT msg, WPARAM wp, LPARAM lp);
    bool KeyEvent (HWND h, UINT msg, WPARAM wp, LPARAM lp);
    void RawInput (LPARAM lp);
    bool Locate (POINT client, float *x, float *y);
    im_input_event_t Event (im_input_type_t type);
    void ReleaseAll ();
    void Capture (HWND h);
    void EndCapture ();
};

#endif
