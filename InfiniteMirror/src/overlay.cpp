// Infinite Mirror - the receiver's video window seen from here: fit / fill / stretch, statistics drawn over it,
// keyboard shortcuts.
#include "app.h"
#include <algorithm>
#include <cstdio>

const wchar_t *kAspectNames[3] = { L"Adatta (bande nere)", L"Riempi (taglia i bordi)", L"Stira (deforma)" };

struct FindCtx { DWORD pid; HWND best; int area; };
static BOOL CALLBACK FindVideoProc(HWND h, LPARAM lp) {
    FindCtx *c = (FindCtx *)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != c->pid || !IsWindowVisible(h)) return TRUE;
    wchar_t cls[64] = {};
    GetClassNameW(h, cls, 64);
    if (!wcscmp(cls, L"InfiniteMirrorVideo")) { c->best = h; return FALSE; }
    RECT r; GetClientRect(h, &r);              // GStreamer's own windows have no fixed name: the biggest one
    int area = (r.right - r.left) * (r.bottom - r.top);
    if (area > c->area) { c->area = area; c->best = h; }
    return TRUE;
}
HWND FindVideoWindow() {
    if (!running || !ReceiverPid()) return nullptr;
    FindCtx c = { ReceiverPid(), nullptr, 0 };
    EnumWindows(FindVideoProc, (LPARAM)&c);
    return c.best;
}

// Fit = keep proportions (black bars). Stretch = cover the window, distorted.
// Fill = cover the window (no aspect) and scale back to the right proportions: the axis that
// overflows is cropped by the window. A scale with aspect kept would only zoom *inside* the
// black-bar rectangle, which is what produced the wrong, still-letterboxed picture before.
void ApplyAspect(bool force) {
    static std::string applied;
    if (!running) return;
    int keep = g.aspect == 0;
    double sx = 1.0, sy = 1.0;
    if (g.aspect == 1) {
        HWND video = FindVideoWindow();
        RECT r = {};
        if (video) GetClientRect(video, &r);
        double W = r.right, H = r.bottom;
        if (W > 0 && H > 0 && live.videoW > 0 && live.videoH > 0) {
            double s = std::max(W / live.videoW, H / live.videoH);
            sx = live.videoW * s / W;
            sy = live.videoH * s / H;
        } else {
            keep = 1;  // window or video size not known yet: fit for now, the timer retries
        }
    }
    char b[80];
    snprintf(b, sizeof b, "aspect %d %.4f %.4f", keep, sx, sy);
    if (!force && applied == b) return;
    SendCmd(b);  // one command: the receiver applies it with a single redraw
    applied = b;
}

void SetAspect(int a) {
    g.aspect = (a % 3 + 3) % 3;
    ComboSet(CTL_ASPECT, g.aspect);
    ApplyAspect(true);
    AppendLog(std::wstring(L"[video] adattamento: ") + kAspectNames[g.aspect]);
}

// ------------------------------------------------------------------ statistics
static std::wstring osdStats, osdText;
static ULONGLONG flashUntil = 0;               // F3-F8 show the statistics for a moment even when F1 is off

bool OsdWanted() { return g.osd || GetTickCount64() < flashUntil; }

// amount of sharpening for the core, and its name
const wchar_t *const kSharpness[4] = { L"0", L"0.5", L"1", L"2" };
static const wchar_t *const kSharpnessNames[4] = { L"spenta", L"leggera", L"media", L"forte" };

static void ComposeOsd() {
    std::wstring fx = L"Upscaling F3   " + gUpState + L"\nFrame gen F4   " + gFgState + L"\nDLSS 5 F6      " + gNrState + L"\nSDR→HDR F7     " + gHdrState +
                      L"\nNitidezza F8   " + (!OwnSink() ? L"non disponibile" : !g.upscale ? L"con l'upscaling acceso" : kSharpnessNames[g.sharpness]);
    if (!IsSwitch()) fx += std::wstring(L"\nMouse/tast. F5 ") + (!g.input ? L"spenti" : IsAndroid() || live.hidConnected ? L"attivi sul telefono" : L"in attesa del Bluetooth");
    osdText = osdStats.empty() ? fx : osdStats + L"\n" + fx + L"\nF1 statistiche · F2 adattamento · F11 schermo intero";
}

void SetOsdStats(const std::wstring &text) {
    osdStats = text;
    RefreshOsd();
}

void RefreshOsd() {
    ComposeOsd();
    if (OsdWanted()) UpdateOsd();
}

void UpdateOsd() {
    if (!hOsd) return;
    HWND video = running && OsdWanted() ? FindVideoWindow() : nullptr;
    if (!video || IsIconic(video) || osdText.empty()) { ShowWindow(hOsd, SW_HIDE); return; }
    POINT p = { S(16), S(16) };
    ClientToScreen(video, &p);
    int lines = 1 + (int)std::count(osdText.begin(), osdText.end(), L'\n');
    SetWindowPos(hOsd, HWND_TOPMOST, p.x, p.y, S(520), S(16) + lines * S(18), SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(hOsd, nullptr, TRUE);
}

void SetOsd(bool on) {
    g.osd = on;
    Check(CTL_OSD, on);
    ComposeOsd();
    UpdateOsd();
}

static LRESULT CALLBACK OsdProc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hw, &ps);
        RECT r; GetClientRect(hw, &r);
        FillRect(dc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
        SelectObject(dc, hFontOsd);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        RECT t = { S(12), S(8), r.right - S(8), r.bottom - S(4) };
        DrawTextW(dc, osdText.c_str(), -1, &t, DT_LEFT | DT_TOP | DT_NOPREFIX);
        EndPaint(hw, &ps);
        return 0;
    }
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    return DefWindowProcW(hw, msg, wp, lp);
}

// semi-transparent, always on top, ignores the mouse, never takes focus
void CreateOsd() {
    WNDCLASSEXW oc = { sizeof(oc) };
    oc.lpfnWndProc = OsdProc;
    oc.hInstance = hInst;
    oc.lpszClassName = L"InfiniteMirrorOsd";
    RegisterClassExW(&oc);
    hOsd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                           oc.lpszClassName, L"", WS_POPUP, 0, 0, S(360), S(196), nullptr, nullptr, hInst, nullptr);
    SetLayeredWindowAttributes(hOsd, 0, 200, LWA_ALPHA);
}

// ------------------------------------------------------------------ switches usable while playing
void SetInput(bool on) {
    g.input = on;
    Check(CTL_INPUT, on);
    if (running) {
        if (on && !IsAndroid()) SendCmd("hid on");   // stays on until the receiver stops: pausing with F5 is instant
        SendCmd(on ? "input on" : "input off");
        AppendLog(on ? L"[input] mouse e tastiera del PC sul telefono: attivi (F5 per riprenderli)"
                     : L"[input] mouse e tastiera tornano al PC (F5 per ridarli al telefono)");
    }
    RefreshOsd();
}

static void ToggleEffect(DWORD vk) {
    flashUntil = GetTickCount64() + 4000;
    live.settling = GetTickCount64() + 4000;
    if (!OwnSink()) {
        AppendLog(L"[video] F3, F4, F6, F7 e F8 funzionano con Decodifica \"GPU Direct3D 12\" e senza l'HDR originale dell'iPhone");
    } else if (vk == VK_F3) {
        g.upscale = !g.upscale;
        Check(CTL_UPSCALE, g.upscale);
        SendCmd(g.upscale ? "prop upscaling true" : "prop upscaling false");
        gUpState = g.upscale ? L"acceso…" : L"spento";
        AppendLog(g.upscale ? L"[upscaling] acceso (F3)" : L"[upscaling] spento (F3)");
    } else if (vk == VK_F4) {
        g.framegen = !g.framegen;
        Check(CTL_FRAMEGEN, g.framegen);
        SendCmd(g.framegen ? "prop frame-generation true" : "prop frame-generation false");
        gFgState = g.framegen ? L"accesa…" : L"spenta";
        AppendLog(g.framegen ? L"[frame gen] accesa (F4)" : L"[frame gen] spenta (F4)");
    } else if (vk == VK_F7) {
        g.toHdr = !g.toHdr;
        Check(CTL_TO_HDR, g.toHdr);
        SendCmd(g.toHdr ? "prop sdr-to-hdr true" : "prop sdr-to-hdr false");
        gHdrState = g.toHdr ? L"acceso…" : L"spento";
        AppendLog(g.toHdr ? L"[HDR] conversione accesa (F7)" : L"[HDR] conversione spenta (F7)");
    } else if (vk == VK_F8) {
        g.sharpness = (g.sharpness + 1) % 4;
        SendCmd("prop sharpness " + Narrow(kSharpness[g.sharpness]));
        AppendLog(std::wstring(L"[upscaling] nitidezza ") + kSharpnessNames[g.sharpness] + (g.upscale ? L" (F8)" : L" (F8): si vede con l'upscaling acceso (F3)"));
    } else if (!g.neural && !dlss::Allowed(hMain, false)) {
        gNrState = L"manca il file: pulsante DLSS 5…";
        AppendLog(L"[DLSS 5] prima scegli il file con il pulsante \"DLSS 5…\" e riavvia il ricevitore");
    } else {
        g.neural = !g.neural;
        Check(CTL_NEURAL, g.neural);
        SendCmd(g.neural ? "prop neural-rendering true" : "prop neural-rendering false");
        gNrState = g.neural ? L"acceso…" : L"spento";
        AppendLog(g.neural ? L"[DLSS 5] acceso (F6)" : L"[DLSS 5] spento (F6)");
    }
    SaveSettings();
    RefreshOsd();
}

// ------------------------------------------------------------------ shortcuts
// F11 full screen, Esc leave full screen, F1 statistics, F2 fit mode, F3 upscaling, F4 frame generation,
// F5 mouse and keyboard on the phone, F6 DLSS 5, F7 SDR to HDR, F8 sharpness. Active while the video window or this app is in front.
// A low-level hook is used because GStreamer's video window does not reliably forward function keys.
static HHOOK hook = nullptr;
static bool held[256];

// Esc belongs to the phone when the keyboard is there: full screen ends with F11
static bool KeysGoToPhone() { return g.input && (IsAndroid() ? live.connected : live.hidConnected); }

static LRESULT CALLBACK KeyboardHook(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && running) {
        const KBDLLHOOKSTRUCT *k = (const KBDLLHOOKSTRUCT *)lp;
        DWORD vk = k->vkCode & 0xff;
        bool down = (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN);
        bool mod = (k->flags & LLKHF_ALTDOWN) ||
                   (GetAsyncKeyState(VK_CONTROL) & 0x8000) ||
                   (GetAsyncKeyState(VK_SHIFT) & 0x8000);
        if (!mod && ((vk >= VK_F1 && vk <= VK_F8) || vk == VK_F11 || (vk == VK_ESCAPE && !KeysGoToPhone()))) {
            DWORD pid = 0;
            GetWindowThreadProcessId(GetForegroundWindow(), &pid);
            bool onVideo = pid == ReceiverPid();
            bool onApp = pid == GetCurrentProcessId();
            if (onVideo || (onApp && vk != VK_ESCAPE)) {
                if (down && !held[vk]) PostMessageW(hMain, WM_APP_HOTKEY, vk, 0);  // ignore auto-repeat
                held[vk] = down;
                return 1;  // handled: don't pass it on
            }
        }
        if (!down) held[vk] = false;
    }
    return CallNextHookEx(hook, code, wp, lp);
}

void InstallShortcuts() {
    hook = SetWindowsHookExW(WH_KEYBOARD_LL, KeyboardHook, hInst, 0);
    if (!hook) AppendLog(L"Attenzione: scorciatoie da tastiera non disponibili (errore " + std::to_wstring(GetLastError()) + L")");
}

void RemoveShortcuts() {
    if (hook) UnhookWindowsHookEx(hook);
    hook = nullptr;
}

void HandleHotkey(DWORD vk) {
    switch (vk) {
    case VK_F11: SendCmd("prop fullscreen toggle"); break;
    case VK_ESCAPE: SendCmd("prop fullscreen false"); break;
    case VK_F1: SetOsd(!g.osd); break;
    case VK_F2: SetAspect(g.aspect + 1); break;
    case VK_F3: case VK_F4: case VK_F6: case VK_F7: case VK_F8: ToggleEffect(vk); break;
    case VK_F5:
        if (IsSwitch()) { AppendLog(L"[input] la Switch non accetta mouse e tastiera dal PC"); break; }
        flashUntil = GetTickCount64() + 4000;
        SetInput(!g.input);
        SaveSettings();
        break;
    }
}
