/*
 * Infinite Mirror - the video window (see im_window.h).
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#include "im_window.h"

#include <windowsx.h>
#include <algorithm>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "im_d3d12.h"

#define WM_APP_FULLSCREEN (WM_APP + 1)
#define WM_APP_REDRAW     (WM_APP + 2)
#define WM_APP_QUIT       (WM_APP + 3)
enum { TIMER_REDRAW = 1, TIMER_CAPTURE = 2 };

/* ------------------------------------------------------------------ window */

LRESULT CALLBACK VideoWindow::Proc (HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    VideoWindow *w = (VideoWindow *) GetWindowLongPtrW(h, GWLP_USERDATA);
    if (msg == WM_NCCREATE) {
        w = (VideoWindow *) ((CREATESTRUCTW *) lp)->lpCreateParams;
        SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR) w);
    }
    return w ? w->Handle(h, msg, wp, lp) : DefWindowProcW(h, msg, wp, lp);
}

LRESULT VideoWindow::Handle (HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (Input(h, msg, wp, lp)) return msg == WM_SETCURSOR ? TRUE : 0;
    switch (msg) {
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) {
            client_w = LOWORD(lp);
            client_h = HIWORD(lp);
            resized = true;
            SetTimer(h, TIMER_REDRAW, 30, NULL);  /* redraw once the size settles */
        }
        return 0;
    case WM_TIMER:
        if (wp == TIMER_REDRAW) {
            KillTimer(h, TIMER_REDRAW);
            owner->WindowRedraw();
        }
        return 0;
    case WM_APP_REDRAW:
        if (wp) SetTimer(h, TIMER_REDRAW, (UINT) wp, NULL);
        else owner->WindowRedraw();
        return 0;
    case WM_APP_FULLSCREEN:
        ApplyFullscreen(wp != 0);
        return 0;
    case WM_LBUTTONDBLCLK:
        im_report("@@KEY DoubleClick");
        return 0;
    case WM_SYSKEYDOWN:
        if (wp == VK_RETURN) {  /* Alt+Enter */
            ApplyFullscreen(!fullscreen);
            return 0;
        }
        break;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        ValidateRect(h, NULL);
        SetTimer(h, TIMER_REDRAW, 15, NULL);
        return 0;
    case WM_CLOSE:
        if (!close_sent) {
            close_sent = true;
            ShowWindow(h, SW_HIDE);
            owner->WindowClosed();
        }
        return 0;
    case WM_APP_QUIT:
        ReleaseAll();
        EndCapture();
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void VideoWindow::ApplyFullscreen (bool on) {
    HWND h = hwnd;
    if (!h || on == fullscreen) return;
    if (on) {
        saved_style = GetWindowLongW(h, GWL_STYLE);
        GetWindowRect(h, &saved_rect);
        MONITORINFO mi = { sizeof(mi) };
        GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi);
        SetWindowLongW(h, GWL_STYLE, (saved_style & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
        SetWindowPos(h, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
    } else {
        SetWindowLongW(h, GWL_STYLE, saved_style);
        SetWindowPos(h, NULL, saved_rect.left, saved_rect.top, saved_rect.right - saved_rect.left,
                     saved_rect.bottom - saved_rect.top,
                     SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
    }
    fullscreen = on;
}

void VideoWindow::SetFullscreen (bool on) {
    if (HWND h = hwnd) PostMessageW(h, WM_APP_FULLSCREEN, on, 0);
}

void VideoWindow::Redraw (UINT after_ms) {
    if (HWND h = hwnd) PostMessageW(h, WM_APP_REDRAW, after_ms, 0);
}

void VideoWindow::SetPicture (float x, float y, float w, float h) {
    std::lock_guard<std::mutex> guard(picture_lock);
    pic_x = x;
    pic_y = y;
    pic_w = w;
    pic_h = h;
}

void VideoWindow::Loop (int w, int h, bool start_fullscreen) {
    /* real pixels on high-DPI screens (the process itself may be DPI-unaware) */
    typedef DPI_AWARENESS_CONTEXT (WINAPI *SetCtx)(DPI_AWARENESS_CONTEXT);
    SetCtx set_ctx = (SetCtx) (void *) GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext");
    if (set_ctx) set_ctx(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    static ATOM cls = 0;
    if (!cls) {
        WNDCLASSEXW wc = { sizeof(wc) };
        wc.style = CS_DBLCLKS;
        wc.lpfnWndProc = Proc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512));  /* IDC_ARROW */
        wc.hbrBackground = (HBRUSH) GetStockObject(BLACK_BRUSH);
        wc.lpszClassName = L"InfiniteMirrorVideo";
        cls = RegisterClassExW(&wc);
    }

    /* the video's size, made smaller if it does not fit the screen, centred */
    MONITORINFO mi = { sizeof(mi) };
    POINT cursor;
    GetCursorPos(&cursor);
    GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY), &mi);
    int area_w = mi.rcWork.right - mi.rcWork.left, area_h = mi.rcWork.bottom - mi.rcWork.top;
    double fit = std::min(1.0, std::min(0.85 * area_w / std::max(w, 1), 0.85 * area_h / std::max(h, 1)));
    RECT r = { 0, 0, (LONG) (w * fit), (LONG) (h * fit) };
    AdjustWindowRectEx(&r, WS_OVERLAPPEDWINDOW, FALSE, 0);
    int ww = r.right - r.left, wh = r.bottom - r.top;
    /* for tests, "x,y,w,h": there and without taking the focus, so that nobody at the PC is disturbed */
    int tx = 0, ty = 0, tw = 0, th = 0;
    const char *place = getenv("IM_WINDOW");
    const bool test = place && sscanf(place, "%d,%d,%d,%d", &tx, &ty, &tw, &th) == 4;
    HWND win = CreateWindowExW(0, L"InfiniteMirrorVideo", title.c_str(), WS_OVERLAPPEDWINDOW,
                               mi.rcWork.left + (area_w - ww) / 2, mi.rcWork.top + (area_h - wh) / 2, ww, wh,
                               NULL, NULL, GetModuleHandleW(NULL), this);
    if (win) {
        RECT c;
        GetClientRect(win, &c);
        client_w = c.right;
        client_h = c.bottom;
        hwnd = win;
        if (test) SetWindowPos(win, HWND_BOTTOM, tx, ty, tw, th, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        else ShowWindow(win, SW_SHOWNORMAL);
        if (start_fullscreen) ApplyFullscreen(true);
    }
    SetEvent(ready);
    if (!win) return;
    /* watching a video is not being away: neither the screen nor the PC may go to sleep while the window is open.
     * Lasts as long as this thread. */
    SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    hwnd = nullptr;
}

bool VideoWindow::Open (Owner *o, const std::wstring &t, int w, int h, bool start_fullscreen) {
    owner = o;
    title = t;
    ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    thread = std::thread(&VideoWindow::Loop, this, w, h, start_fullscreen);
    WaitForSingleObject(ready, INFINITE);
    return hwnd != nullptr;
}

void VideoWindow::Close () {
    if (thread.joinable()) {
        if (HWND h = hwnd) PostMessageW(h, WM_APP_QUIT, 0, 0);
        thread.join();
    }
    if (ready) CloseHandle(ready);
    ready = nullptr;
}

/* ------------------------------------------------------------------ mouse and keyboard of the device */

static unsigned modifiers (bool altgr) {
    unsigned m = 0;
    if (GetKeyState(VK_SHIFT) < 0) m |= IM_MOD_SHIFT;
    if (altgr) m |= IM_MOD_ALTGR;                         /* Windows shows it as Ctrl+Alt: it is neither */
    else {
        if (GetKeyState(VK_CONTROL) < 0) m |= IM_MOD_CTRL;
        if (GetKeyState(VK_MENU) < 0) m |= IM_MOD_ALT;
    }
    if (GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0) m |= IM_MOD_WIN;
    if (GetKeyState(VK_CAPITAL) & 1) m |= IM_MOD_CAPS;
    if (GetKeyState(VK_NUMLOCK) & 1) m |= IM_MOD_NUM;
    return m;
}

im_input_event_t VideoWindow::Event (im_input_type_t type) {
    im_input_event_t e;
    memset(&e, 0, sizeof(e));
    e.type = type;
    e.x = last_x;
    e.y = last_y;
    e.buttons = buttons;
    e.mods = modifiers(altgr);
    return e;
}

/* place in the picture, 0..1; false = outside of it (the nearest point is still returned) */
bool VideoWindow::Locate (POINT p, float *x, float *y) {
    std::lock_guard<std::mutex> guard(picture_lock);
    if (pic_w <= 0 || pic_h <= 0) return false;
    float u = ((float) p.x + 0.5f - pic_x) / pic_w, v = ((float) p.y + 0.5f - pic_y) / pic_h;
    *x = std::min(std::max(u, 0.0f), 1.0f);
    *y = std::min(std::max(v, 0.0f), 1.0f);
    return u >= 0 && u <= 1 && v >= 0 && v <= 1;
}

/* the device must never be left with a key or a button down */
void VideoWindow::ReleaseAll () {
    for (unsigned b = 1; buttons; b <<= 1) {
        if (!(buttons & b)) continue;
        buttons &= ~b;
        im_input_event_t e = Event(IM_INPUT_BUTTON);
        e.button = b;
        im_input_send(&e);
    }
    for (unsigned s = 0; held_keys && s < 512; s++) {
        if (!held[s]) continue;
        im_input_event_t e = Event(IM_INPUT_KEY);
        e.vk = held[s];
        e.scan = s;
        e.mods = 0;
        im_input_send(&e);
        held[s] = 0;
        held_keys--;
    }
    altgr = dead_key = composing = false;
}

/* relative devices (a Bluetooth mouse for the iPhone): the pointer lives on the device, ours is hidden and stays
 * in the window until Ctrl+Alt, F5 or a change of window */
void VideoWindow::Capture (HWND h) {
    if (captured) return;
    RAWINPUTDEVICE rid = { 0x01, 0x02, 0, h };           /* generic desktop, mouse */
    if (!RegisterRawInputDevices(&rid, 1, sizeof(rid))) return;
    RECT r;
    GetClientRect(h, &r);
    MapWindowPoints(h, NULL, (POINT *) &r, 2);
    ClipCursor(&r);
    captured = true;
    abs_x = abs_y = -1;
    SetCursor(NULL);
    SetTimer(h, TIMER_CAPTURE, 200, NULL);
    im_report("@@INPUT captured");
}

void VideoWindow::EndCapture () {
    if (!captured) return;
    captured = false;
    RAWINPUTDEVICE rid = { 0x01, 0x02, RIDEV_REMOVE, NULL };
    RegisterRawInputDevices(&rid, 1, sizeof(rid));
    ClipCursor(NULL);
    if (HWND h = hwnd) KillTimer(h, TIMER_CAPTURE);
    SetCursor(LoadCursorW(NULL, MAKEINTRESOURCEW(32512)));
    im_report("@@INPUT released");
}

void VideoWindow::RawInput (LPARAM lp) {
    RAWINPUT ri;
    UINT size = sizeof(ri);
    if (GetRawInputData((HRAWINPUT) lp, RID_INPUT, &ri, &size, sizeof(RAWINPUTHEADER)) == (UINT) -1 ||
        ri.header.dwType != RIM_TYPEMOUSE) return;
    LONG dx = ri.data.mouse.lLastX, dy = ri.data.mouse.lLastY;
    if (ri.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) {    /* remote desktop, tablets: 0..65535 over the screen */
        LONG x = MulDiv(dx, GetSystemMetrics(SM_CXSCREEN), 65535), y = MulDiv(dy, GetSystemMetrics(SM_CYSCREEN), 65535);
        dx = abs_x < 0 ? 0 : x - abs_x;
        dy = abs_y < 0 ? 0 : y - abs_y;
        abs_x = x;
        abs_y = y;
    }
    if (!dx && !dy) return;
    im_input_event_t e = Event(IM_INPUT_MOVE);
    e.dx = (int) dx;
    e.dy = (int) dy;
    im_input_send(&e);
}

bool VideoWindow::PointerEvent (HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    bool relative = im_input_wants_relative();
    if (msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL) {
        if (relative && !captured) return false;
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(h, &p);
        if (!relative && !Locate(p, &last_x, &last_y)) return true;
        im_input_event_t e = Event(IM_INPUT_WHEEL);
        float notches = (float) GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA;
        if (msg == WM_MOUSEWHEEL) e.wheel_y = notches;
        else e.wheel_x = notches;
        im_input_send(&e);
        return true;
    }
    unsigned button = 0;
    bool down = false;
    switch (msg) {
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: down = true; button = IM_BUTTON_LEFT; break;
    case WM_LBUTTONUP: button = IM_BUTTON_LEFT; break;
    case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK: down = true; button = IM_BUTTON_RIGHT; break;
    case WM_RBUTTONUP: button = IM_BUTTON_RIGHT; break;
    case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: down = true; button = IM_BUTTON_MIDDLE; break;
    case WM_MBUTTONUP: button = IM_BUTTON_MIDDLE; break;
    case WM_XBUTTONDOWN: case WM_XBUTTONDBLCLK: down = true; /* fall through */
    case WM_XBUTTONUP: button = GET_XBUTTON_WPARAM(wp) == XBUTTON1 ? IM_BUTTON_BACK : IM_BUTTON_FORWARD; break;
    }
    if (relative && !captured) {
        if (button == IM_BUTTON_LEFT && down) Capture(h);     /* this click only takes the mouse */
        return true;
    }
    POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
    if (!button) {
        if (relative) return true;                             /* raw input moves the pointer */
        float x = last_x, y = last_y;
        bool inside = Locate(p, &x, &y);
        if (!inside && !buttons) return true;
        last_x = x;
        last_y = y;
        im_input_event_t e = Event(IM_INPUT_MOVE);
        im_input_send(&e);
        return true;
    }
    if (down) {
        if (!relative && !Locate(p, &last_x, &last_y)) return true;    /* on the black bars */
        if (buttons & button) return true;
        if (!buttons) SetCapture(h);                                   /* a drag may leave the window */
        buttons |= button;
    } else {
        if (!(buttons & button)) return true;
        if (!relative) Locate(p, &last_x, &last_y);
        buttons &= ~button;
        if (!buttons) ReleaseCapture();
    }
    im_input_event_t e = Event(IM_INPUT_BUTTON);
    e.button = button;
    e.down = down;
    im_input_send(&e);
    return true;
}

bool VideoWindow::KeyEvent (HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_CHAR || msg == WM_SYSCHAR || msg == WM_DEADCHAR || msg == WM_SYSDEADCHAR) {
        if (msg == WM_DEADCHAR) dead_key = true;              /* ` waits for the letter it goes on */
        if (msg != WM_CHAR) return true;
        wchar_t c = (wchar_t) wp;
        if (IS_HIGH_SURROGATE(c)) {
            high_surrogate = c;
            return true;
        }
        im_input_event_t e = Event(IM_INPUT_TEXT);
        e.ch = IS_LOW_SURROGATE(c) && high_surrogate ? 0x10000 + ((high_surrogate - 0xD800) << 10) + (c - 0xDC00) : c;
        e.composing = composing;
        high_surrogate = 0;
        im_input_send(&e);
        return true;
    }
    unsigned vk = (unsigned) wp, scan = ((unsigned) (lp >> 16) & 0xff) | ((lp >> 24) & 1 ? 0x100 : 0);
    bool down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
    if (down && msg == WM_SYSKEYDOWN && (vk == VK_F4 || vk == VK_RETURN) && !altgr) return false;   /* ours */
    if (vk == VK_CONTROL && scan == 0x1D) {
        /* AltGr arrives as a false left Ctrl followed at once by the right Alt */
        MSG next;
        LONG time = GetMessageTime();
        if (down && PeekMessageW(&next, h, WM_KEYFIRST, WM_KEYLAST, PM_NOREMOVE) && next.wParam == VK_MENU &&
            (next.message == WM_KEYDOWN || next.message == WM_SYSKEYDOWN) && (next.lParam & (1 << 24)) &&
            (LONG) next.time == time) {
            altgr = true;
            return true;
        }
        if (!down && altgr) return true;
    }
    if (vk == VK_MENU && (scan & 0x100) && altgr && !down) {
        altgr = false;
        if (!held[scan]) return true;
    }
    if (captured && down && !altgr && ((vk == VK_MENU && GetKeyState(VK_CONTROL) < 0) ||
                                       (vk == VK_CONTROL && GetKeyState(VK_MENU) < 0))) {
        ReleaseAll();
        EndCapture();
        return true;
    }
    if (im_input_wants_relative() && !captured) return false;
    if (vk == VK_PROCESSKEY || vk == VK_PACKET) return true;    /* input methods: only their text matters */
    im_input_event_t e = Event(IM_INPUT_KEY);
    e.vk = vk;
    e.scan = scan;
    e.down = down;
    e.repeat = down && ((lp >> 30) & 1);
    if (down) {
        bool modifier = vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || vk == VK_CAPITAL;
        if (!modifier) {
            composing = dead_key;
            dead_key = false;
        }
        e.composing = composing && !modifier;
        if (e.repeat && !held[scan]) e.repeat = false;          /* was already down when control began */
        if (!held[scan]) held_keys++;
        held[scan] = (unsigned short) vk;
    } else {
        if (!held[scan]) return true;
        held[scan] = 0;
        held_keys--;
    }
    im_input_send(&e);
    return true;
}

/* true = the message was for the device */
bool VideoWindow::Input (HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KILLFOCUS || (msg == WM_ACTIVATE && LOWORD(wp) == WA_INACTIVE)) {
        ReleaseAll();
        EndCapture();
        return false;
    }
    if (!im_input_active()) {
        if (buttons || held_keys) ReleaseAll();
        EndCapture();
        return false;
    }
    if (msg == WM_INPUT && captured) RawInput(lp);              /* then DefWindowProc cleans up */
    if (msg == WM_SETCURSOR && captured) {
        SetCursor(NULL);
        return true;
    }
    if (msg == WM_SIZE || msg == WM_MOVE) EndCapture();         /* the clipping rectangle is no longer right */
    if (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) return PointerEvent(h, msg, wp, lp);
    if (msg >= WM_KEYFIRST && msg <= WM_KEYLAST) return KeyEvent(h, msg, wp, lp);
    return false;
}
