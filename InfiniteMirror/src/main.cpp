// Infinite Mirror - Windows front-end for the (patched) UxPlay AirPlay receiver core.
// Native Win32, no runtime dependencies besides the files shipped next to it.
//
// Talks to uxplay.exe through pipes:
//   stdout  "@@STATS ...", "@@SOURCE <caps>", "@@DISPLAY <caps>", "@@CLIENT ...", "@@KEY <name>", "@@DISCONNECTED"
//           Nintendo Switch source (-nx): "@@NXSEARCH <what>", "@@NXFOUND <ip>", "@@NXSTATUS <reason>|<head>|<detail>"
//   stdin   "prop <name> <value>"  (video sink properties: fullscreen, force-aspect-ratio, scale-x/y)

#ifndef UNICODE
#define UNICODE
#endif
#define _UNICODE
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <wlanapi.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <netfw.h>
#include <share.h>
#include <string>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <cmath>
#include <cwctype>

// ------------------------------------------------------------------ ids
enum {
    CTL_NAME = 100, CTL_PIN_CHECK, CTL_PIN, CTL_RES, CTL_FPS, CTL_CODEC, CTL_ENGINE,
    CTL_HDR, CTL_FULLSCREEN, CTL_LATENCY, CTL_BUFFER, CTL_BUFFER_VAL, CTL_LAT_HINT,
    CTL_AUDIO, CTL_START, CTL_STOP, CTL_FIREWALL, CTL_LOG,
    CTL_ST_STATE, CTL_ST_DEVICE, CTL_ST_CODEC, CTL_ST_RES, CTL_ST_COLOR, CTL_ST_HDR,
    CTL_ST_BITRATE, CTL_ST_FPS, CTL_ST_NET, CTL_ST_GAP, CTL_ST_DROP, CTL_ST_PC,
    CTL_ASPECT, CTL_OSD, CTL_HOTSPOT,
    CTL_SOURCE, CTL_NXIP, CTL_LBL_NAME, CTL_NX_HINT, CTL_LBL_GAP, CTL_BITRATE_NOTE, CTL_HELP,
    CTL_UPSCALE, CTL_FRAMEGEN, CTL_DLSS
};
#define WM_APP_LINE    (WM_APP + 1)
#define WM_APP_EXIT    (WM_APP + 2)
#define WM_APP_HOTSPOT (WM_APP + 3)
#define WM_APP_HOTKEY  (WM_APP + 4)
#define NET_TIMER   1
#define VIDEO_TIMER 2

// ------------------------------------------------------------------ settings
struct Settings {
    std::wstring name = L"Infinite Mirror";
    bool usePin = false;
    std::wstring pin = L"1234";
    int res = 1;          // index in kRes
    int fps = 1;          // 0 = 30, 1 = 60
    int codec = 0;        // 0 = H.265+H.264, 1 = H.264 only
    int engine = 0;       // 0 = D3D12, 1 = D3D11, 2 = software
    bool hdr = false;
    bool upscale = false;   // AMD FSR 1 upscaling when the picture is shown bigger than it arrives
    bool framegen = false;  // AMD FSR 3 frame generation (x2)
    bool fullscreen = false;
    int aspect = 0;       // 0 = fit (black bars), 1 = fill (crop), 2 = stretch
    bool osd = false;     // statistics drawn over the video
    int latency = 1;      // 0 = ultra low latency, 1 = synced, 2 = smooth
    int bufferMs = 200;
    bool audio = true;
    int source = 0;       // 0 = iPhone / iPad (AirPlay), 1 = Nintendo Switch (Switch Frame Tap / NXBeam)
    std::wstring nxIp;    // Switch address typed by the user; empty = find it automatically
    std::wstring nxLast;  // address where the Switch was found last time (tried first)
};

struct ResOption { int w, h; const wchar_t *label; };
static std::vector<ResOption> kRes;  // filled at startup (first entry = native screen)
static const wchar_t *kAspectNames[] = { L"Adatta (bande nere)", L"Riempi (taglia i bordi)", L"Stira (deforma)" };

static Settings g;
static bool gFgActive = false;  // FSR 3 frame generation is generating frames
static bool gImSink = false;    // the running receiver uses Infinite Mirror's own D3D12 window (FSR switchable)
static std::wstring gUpState, gFgState;  // FSR 1 / FSR 3 state, shown in the on-screen statistics
static std::wstring gOsdBase;            // statistics part of the on-screen text
static ULONGLONG gOsdFlashUntil = 0;     // F3/F4 show the statistics for a moment even when F1 is off
static int gFgSlowSeconds = 0;           // seconds in a row with FSR 3 on and real frames being dropped
static int gFgOut = 0;          // frames shown per second while generating (0 = not measured)
static bool IsSwitch() { return g.source == 1; }
static bool gSwitchHint720 = false;         // the "720p -> how to get 1080p" tip was shown this session
static HINSTANCE hInst;
static HWND hMain, hLog, hOsd;
static HFONT hFont, hFontBold, hFontOsd;
static int dpi = 96;
static std::wstring exeDir, dataDir, iniPath;
static PROCESS_INFORMATION child = {};
static HANDLE hJob = nullptr;
static HANDLE hReadPipe = nullptr;   // child's stdout/stderr
static HANDLE hCmdPipe = nullptr;    // child's stdin
static bool running = false;
static std::vector<double> gRecentNetMins;  // per-second best iPhone->PC delay, last ~30 s
static FILE *gLogFile = nullptr;            // %LOCALAPPDATA%\InfiniteMirror\log.txt, rewritten at each start
static int gVideoW = 0, gVideoH = 0;        // size of the stream the iPhone sends

static std::wstring gOsdText;
static bool gHotspotOn = false;
static bool gHotspotBusy = false;
static bool gRestartPending = false;        // start again as soon as the current receiver has exited
static std::string gHotspotSsid;
static std::string gHotspotBand;            // band reported by Windows, e.g. "FiveGigahertz"
static std::string gHotspotIp;              // PC address on its own hotspot (usually 192.168.137.1)
static std::string gLastLocalIp;            // PC IP reported by uxplay ("Local : <ip>") for network diagnostics

static int S(int v) { return MulDiv(v, dpi, 96); }

// ------------------------------------------------------------------ utils
static std::wstring Widen(const std::string &s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}
static std::string Narrow(const std::wstring &w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

static std::wstring GetText(int id) {
    HWND h = GetDlgItem(hMain, id);
    int n = GetWindowTextLengthW(h);
    std::wstring s(n, 0);
    if (n) GetWindowTextW(h, &s[0], n + 1);
    return s;
}
static void SetText(int id, const std::wstring &s) { SetWindowTextW(GetDlgItem(hMain, id), s.c_str()); }
static bool Checked(int id) { return SendDlgItemMessageW(hMain, id, BM_GETCHECK, 0, 0) == BST_CHECKED; }
static void Check(int id, bool v) { SendDlgItemMessageW(hMain, id, BM_SETCHECK, v ? BST_CHECKED : BST_UNCHECKED, 0); }
static int ComboSel(int id) { return (int)SendDlgItemMessageW(hMain, id, CB_GETCURSEL, 0, 0); }
static void ComboSet(int id, int i) { SendDlgItemMessageW(hMain, id, CB_SETCURSEL, i, 0); }

static void AppendLog(const std::wstring &line) {
    int len = GetWindowTextLengthW(hLog);
    if (len > 200000) {  // keep the log bounded
        SendMessageW(hLog, EM_SETSEL, 0, 100000);
        SendMessageW(hLog, EM_REPLACESEL, FALSE, (LPARAM)L"");
        len = GetWindowTextLengthW(hLog);
    }
    SendMessageW(hLog, EM_SETSEL, len, len);
    std::wstring l = line + L"\r\n";
    SendMessageW(hLog, EM_REPLACESEL, FALSE, (LPARAM)l.c_str());
    if (gLogFile) {
        SYSTEMTIME t; GetLocalTime(&t);
        fprintf(gLogFile, "%02d:%02d:%02d.%03d %s\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, Narrow(line).c_str());
        fflush(gLogFile);
    }
}

static std::wstring Quote(const std::wstring &a) {
    if (!a.empty() && a.find_first_of(L" \t\"") == std::wstring::npos) return a;
    std::wstring r = L"\"";
    size_t bs = 0;
    for (wchar_t c : a) {
        if (c == L'\\') {
            bs++;
        } else if (c == L'"') {
            r.append(bs * 2 + 1, L'\\');
            r += L'"';
            bs = 0;
        } else {
            r.append(bs, L'\\');
            r += c;
            bs = 0;
        }
    }
    r.append(bs * 2, L'\\');
    return r + L"\"";
}

// sends one command line to the receiver (see header)
static void SendCmd(const std::string &cmd) {
    if (!running || !hCmdPipe) return;
    std::string l = cmd + "\n";
    DWORD n;
    WriteFile(hCmdPipe, l.data(), (DWORD)l.size(), &n, nullptr);
}

// ------------------------------------------------------------------ persistence
static void LoadSettings() {
    auto gi = [](const wchar_t *k, int d) { return (int)GetPrivateProfileIntW(L"s", k, d, iniPath.c_str()); };
    wchar_t buf[256];
    GetPrivateProfileStringW(L"s", L"name", g.name.c_str(), buf, 256, iniPath.c_str()); g.name = buf;
    if (g.name == L"AirPlay PC") g.name = L"Infinite Mirror";  // old default name -> new default name
    GetPrivateProfileStringW(L"s", L"pin", g.pin.c_str(), buf, 256, iniPath.c_str()); g.pin = buf;
    g.usePin = gi(L"usePin", g.usePin);
    g.res = gi(L"res", g.res);
    g.fps = gi(L"fps", g.fps);
    g.codec = gi(L"codec", g.codec);
    g.engine = gi(L"engine", g.engine);
    g.hdr = gi(L"hdr", g.hdr);
    g.upscale = gi(L"upscale", g.upscale);
    g.framegen = gi(L"framegen", g.framegen);
    g.fullscreen = gi(L"fullscreen", g.fullscreen);
    g.aspect = gi(L"aspect", g.aspect);
    g.osd = gi(L"osd", g.osd);
    g.latency = gi(L"latency", g.latency);
    g.bufferMs = gi(L"bufferMs", g.bufferMs);
    g.audio = gi(L"audio", g.audio);
    g.source = gi(L"source", g.source);
    GetPrivateProfileStringW(L"s", L"nxIp", L"", buf, 256, iniPath.c_str()); g.nxIp = buf;
    GetPrivateProfileStringW(L"s", L"nxLast", L"", buf, 256, iniPath.c_str()); g.nxLast = buf;
    if (g.source < 0 || g.source > 1) g.source = 0;
    if (g.res < 0 || g.res >= (int)kRes.size()) g.res = 1;
    if (g.aspect < 0 || g.aspect > 2) g.aspect = 0;
}

static void SaveSettings() {
    auto wi = [](const wchar_t *k, int v) { WritePrivateProfileStringW(L"s", k, std::to_wstring(v).c_str(), iniPath.c_str()); };
    WritePrivateProfileStringW(L"s", L"name", g.name.c_str(), iniPath.c_str());
    WritePrivateProfileStringW(L"s", L"pin", g.pin.c_str(), iniPath.c_str());
    wi(L"usePin", g.usePin); wi(L"res", g.res); wi(L"fps", g.fps); wi(L"codec", g.codec);
    wi(L"engine", g.engine); wi(L"hdr", g.hdr); wi(L"fullscreen", g.fullscreen);
    wi(L"upscale", g.upscale); wi(L"framegen", g.framegen);
    wi(L"aspect", g.aspect); wi(L"osd", g.osd);
    wi(L"latency", g.latency); wi(L"bufferMs", g.bufferMs); wi(L"audio", g.audio);
    wi(L"source", g.source);
    WritePrivateProfileStringW(L"s", L"nxIp", g.nxIp.c_str(), iniPath.c_str());
    WritePrivateProfileStringW(L"s", L"nxLast", g.nxLast.c_str(), iniPath.c_str());
}

static void ReadUi() {
    g.name = GetText(CTL_NAME);
    g.usePin = Checked(CTL_PIN_CHECK);
    g.pin = GetText(CTL_PIN);
    g.res = ComboSel(CTL_RES);
    g.fps = ComboSel(CTL_FPS);
    g.codec = ComboSel(CTL_CODEC);
    g.engine = ComboSel(CTL_ENGINE);
    g.hdr = Checked(CTL_HDR);
    g.upscale = Checked(CTL_UPSCALE);
    g.framegen = Checked(CTL_FRAMEGEN);
    g.fullscreen = Checked(CTL_FULLSCREEN);
    g.aspect = ComboSel(CTL_ASPECT);
    g.osd = Checked(CTL_OSD);
    g.latency = ComboSel(CTL_LATENCY);
    g.bufferMs = (int)SendDlgItemMessageW(hMain, CTL_BUFFER, TBM_GETPOS, 0, 0) * 10;
    g.audio = Checked(CTL_AUDIO);
    g.source = ComboSel(CTL_SOURCE) == 1 ? 1 : 0;
    g.nxIp = GetText(CTL_NXIP);
    while (!g.nxIp.empty() && iswspace(g.nxIp.back())) g.nxIp.pop_back();
    while (!g.nxIp.empty() && iswspace(g.nxIp.front())) g.nxIp.erase(0, 1);
}

// ------------------------------------------------------------------ UI rules
static void UpdateDependentControls() {
    bool nx = ComboSel(CTL_SOURCE) == 1;
    // 1440p / 4K need H.265; HDR needs H.265 and a GPU engine
    int res = ComboSel(CTL_RES);
    bool highRes = res >= 0 && res < (int)kRes.size() && kRes[res].h > 1080;
    bool h264only = ComboSel(CTL_CODEC) == 1;
    if (highRes && h264only) ComboSet(CTL_CODEC, 0), h264only = false;
    bool gpu = ComboSel(CTL_ENGINE) != 2;
    if (h264only || !gpu) Check(CTL_HDR, false);
    bool hdrPossible = !h264only && gpu && !nx;   // the Switch sends 8-bit SDR H.264 only
    bool idle = !running;
    // AMD FSR runs in Infinite Mirror's own Direct3D 12 window (8-bit): not with HDR, nor with the D3D11/CPU paths
    bool d3d12 = ComboSel(CTL_ENGINE) == 0;
    if (!d3d12) Check(CTL_UPSCALE, false), Check(CTL_FRAMEGEN, false);
    bool fsr = Checked(CTL_UPSCALE) || Checked(CTL_FRAMEGEN);
    if (fsr || !hdrPossible) Check(CTL_HDR, false);
    EnableWindow(GetDlgItem(hMain, CTL_HDR), idle && hdrPossible && !fsr);
    for (int id : { CTL_UPSCALE, CTL_FRAMEGEN }) EnableWindow(GetDlgItem(hMain, id), idle && d3d12 && !Checked(CTL_HDR));
    // the Switch chooses resolution, frame rate and codec itself (720p/1080p, up to 60 fps, H.264)
    for (int id : { CTL_RES, CTL_FPS, CTL_CODEC }) EnableWindow(GetDlgItem(hMain, id), idle && !nx);
    bool smooth = ComboSel(CTL_LATENCY) == 2;
    EnableWindow(GetDlgItem(hMain, CTL_BUFFER), idle && smooth);
    EnableWindow(GetDlgItem(hMain, CTL_PIN), idle && Checked(CTL_PIN_CHECK));
    int ms = (int)SendDlgItemMessageW(hMain, CTL_BUFFER, TBM_GETPOS, 0, 0) * 10;
    SetText(CTL_BUFFER_VAL, smooth ? std::to_wstring(ms) + L" ms" : L"—");
    static const wchar_t *hints[] = {
        L"Ogni fotogramma va a schermo appena decodificato, nessun ritardo accumulato, priorità alta. "
        L"Audio non allineato. Ancora meglio a schermo intero.",
        L"Audio e video allineati con i tempi dell'iPhone. Buona per uso generale.",
        L"Aggiunge un buffer: più ritardo ma niente scatti su Wi-Fi instabile. Ideale per film."
    };
    static const wchar_t *nxHints[] = {
        L"Ogni fotogramma va a schermo appena arriva: il minimo ritardo per giocare dal PC. "
        L"Audio con 40 ms di margine. Ancora meglio a schermo intero.",
        L"Fotogrammi a ritmo regolare con 40 ms di margine, audio allineato. Più fluida su Wi-Fi.",
        L"Aggiunge un buffer: più ritardo ma niente scatti su Wi-Fi instabile. Per guardare, non per giocare."
    };
    int l = ComboSel(CTL_LATENCY);
    SetText(CTL_LAT_HINT, (l >= 0 && l < 3) ? (nx ? nxHints[l] : hints[l]) : L"");
}

static void HotspotBandTip();

// texts and fields that depend on the source (iPhone or Switch)
static void ApplySourceUi() {
    bool nx = ComboSel(CTL_SOURCE) == 1;
    g.source = nx ? 1 : 0;
    if (nx && gHotspotOn && gHotspotBand == "FiveGigahertz") HotspotBandTip();
    SetText(CTL_LBL_NAME, nx ? L"IP della Switch" : L"Nome sull'iPhone");
    ShowWindow(GetDlgItem(hMain, CTL_NAME), nx ? SW_HIDE : SW_SHOW);
    ShowWindow(GetDlgItem(hMain, CTL_NXIP), nx ? SW_SHOW : SW_HIDE);
    for (int id : { CTL_PIN_CHECK, CTL_PIN }) ShowWindow(GetDlgItem(hMain, id), nx ? SW_HIDE : SW_SHOW);
    ShowWindow(GetDlgItem(hMain, CTL_NX_HINT), nx ? SW_SHOW : SW_HIDE);
    SetText(CTL_LBL_GAP, nx ? L"Switch" : L"iPhone→PC");
    SetText(CTL_BITRATE_NOTE, nx ? L"Bitrate e qualità li decide la Switch (impostazioni di Switch Frame Tap): qui vedi quelli reali."
                                 : L"Il bitrate lo decide l'iPhone (in base a risoluzione, FPS e rete): qui vedi quello reale.");
    SetText(CTL_HELP, nx ?
        L"Sulla Switch: Switch Frame Tap (o NXBeam) con Connessione: Rete, stessa rete del PC o modalità diretta. "
        L"Avvia un gioco. 1080p: console nel dock, oppure ReverseNX-RT → Docked.\n"
        L"Nella finestra video: F11 / doppio clic schermo intero · Esc esci · F1 statistiche · F2 adattamento · F3 upscaling · F4 frame gen" :
        L"Sull'iPhone: Centro di Controllo → Duplica schermo → scegli il nome. Stessa rete o modalità diretta.\n"
        L"Nella finestra video: F11 / doppio clic schermo intero · Esc esci · F1 statistiche · F2 adattamento · F3 upscaling · F4 frame gen");
    SetText(CTL_START, nx ? L"Avvia (Switch)" : L"Avvia ricevitore");
    UpdateDependentControls();
}

static void SetSettingsEnabled(bool enable) {
    // aspect and on-screen statistics stay changeable while running
    int ids[] = { CTL_SOURCE, CTL_NAME, CTL_NXIP, CTL_PIN_CHECK, CTL_PIN, CTL_RES, CTL_FPS, CTL_CODEC, CTL_ENGINE, CTL_HDR,
                  CTL_UPSCALE, CTL_FRAMEGEN, CTL_LATENCY, CTL_BUFFER, CTL_AUDIO };
    for (int id : ids) EnableWindow(GetDlgItem(hMain, id), enable);
    EnableWindow(GetDlgItem(hMain, CTL_START), enable);
    EnableWindow(GetDlgItem(hMain, CTL_STOP), !enable);
    SetText(CTL_FULLSCREEN, enable ? L"Schermo intero all'avvio" : L"Schermo intero (F11)");
    UpdateDependentControls();
}

static const wchar_t *WaitingText() { return IsSwitch() ? L"In attesa della Switch…" : L"In attesa dell'iPhone…"; }

static void ResetStatus(const wchar_t *state) {
    SetText(CTL_ST_STATE, state);
    gFgOut = 0;
    gFgActive = false;
    for (int id : { CTL_ST_DEVICE, CTL_ST_CODEC, CTL_ST_RES, CTL_ST_COLOR, CTL_ST_HDR, CTL_ST_BITRATE, CTL_ST_FPS,
                    CTL_ST_GAP, CTL_ST_DROP, CTL_ST_PC })
        SetText(id, L"—");
    gOsdText.clear();
    gOsdBase.clear();
    gFgSlowSeconds = 0;
}

// ------------------------------------------------------------------ network diagnostics
// Which adapter carries the traffic (Wi-Fi or cable) and, for Wi-Fi, band and signal:
// 2.4 GHz and weak signal are the usual causes of stutter in screen mirroring.
static std::wstring DescribeNetwork(bool *warn) {
    *warn = false;
    if (gHotspotOn) return L"Hotspot diretto del PC (senza router)";
    const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    ULONG len = 0;
    GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, nullptr, &len);
    std::vector<BYTE> buf(len ? len : 1);
    auto *list = (IP_ADAPTER_ADDRESSES *)buf.data();
    if (GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, list, &len) != NO_ERROR)
        return L"non rilevata";

    IP_ADAPTER_ADDRESSES *match = nullptr;
    if (!gLastLocalIp.empty()) {
        std::string want = gLastLocalIp;
        size_t pct = want.find('%');
        if (pct != std::string::npos) want.resize(pct);
        for (auto *a = list; a && !match; a = a->Next) {
            if (a->OperStatus != IfOperStatusUp) continue;
            for (auto *u = a->FirstUnicastAddress; u; u = u->Next) {
                char s[64] = {0};
                int fam = u->Address.lpSockaddr->sa_family;
                if (fam != AF_INET && fam != AF_INET6) continue;
                const void *addr = fam == AF_INET ? (const void *)&((sockaddr_in *)u->Address.lpSockaddr)->sin_addr
                                                 : (const void *)&((sockaddr_in6 *)u->Address.lpSockaddr)->sin6_addr;
                if (inet_ntop(fam, addr, s, sizeof s) && _stricmp(s, want.c_str()) == 0) { match = a; break; }
            }
        }
    }
    if (!match) {
        DWORD ifIndex = 0;
        if (GetBestInterface(inet_addr("192.168.1.1"), &ifIndex) != NO_ERROR) return L"non rilevata";
        for (auto *a = list; a; a = a->Next) {
            if (a->IfIndex == ifIndex) { match = a; break; }
        }
    }
    if (match) {
        auto *a = match;
        if (a->IfType != IF_TYPE_IEEE80211) return L"Cavo Ethernet (ottimo)";
        std::wstring out = L"Wi-Fi";
        HANDLE wlan = nullptr; DWORD ver = 0;
        if (WlanOpenHandle(2, nullptr, &ver, &wlan) == ERROR_SUCCESS) {
            WLAN_INTERFACE_INFO_LIST *ifs = nullptr;
            if (WlanEnumInterfaces(wlan, nullptr, &ifs) == ERROR_SUCCESS) {
                for (DWORD i = 0; i < ifs->dwNumberOfItems; i++) {
                    if (ifs->InterfaceInfo[i].isState != wlan_interface_state_connected) continue;
                    GUID *g2 = &ifs->InterfaceInfo[i].InterfaceGuid;
                    DWORD sz = 0; PVOID data = nullptr;
                    ULONG channel = 0, quality = 0;
                    if (WlanQueryInterface(wlan, g2, wlan_intf_opcode_channel_number, nullptr, &sz, &data, nullptr) == ERROR_SUCCESS) {
                        channel = *(ULONG *)data; WlanFreeMemory(data);
                    }
                    if (WlanQueryInterface(wlan, g2, wlan_intf_opcode_current_connection, nullptr, &sz, &data, nullptr) == ERROR_SUCCESS) {
                        quality = ((WLAN_CONNECTION_ATTRIBUTES *)data)->wlanAssociationAttributes.wlanSignalQuality;
                        WlanFreeMemory(data);
                    }
                    if (channel) {
                        bool g24 = channel <= 14;
                        out += g24 ? L" 2,4 GHz" : L" 5/6 GHz";
                        out += L" (canale " + std::to_wstring(channel) + L"), segnale " + std::to_wstring(quality) + L"%";
                        if (g24) { out += L" — usa 5 GHz"; *warn = true; }
                        else if (quality < 60) { out += L" — segnale debole"; *warn = true; }
                    }
                    break;
                }
                WlanFreeMemory(ifs);
            }
            WlanCloseHandle(wlan, nullptr);
        }
        return out;
    }
    return L"non rilevata";
}

// IPv4 address of the PC on its own Mobile Hotspot ("Wi-Fi Direct Virtual Adapter"), "" if not up
static std::string FindHotspotIPv4() {
    ULONG len = 0;
    GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, nullptr, &len);
    std::vector<BYTE> buf(len ? len : 1);
    auto *list = (IP_ADAPTER_ADDRESSES *)buf.data();
    if (GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, list, &len) != NO_ERROR)
        return "";
    for (auto *a = list; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || !a->FirstUnicastAddress) continue;
        if (!wcsstr(a->Description, L"Wi-Fi Direct Virtual")) continue;
        char ip[64] = {0};
        auto *sin = (sockaddr_in *)a->FirstUnicastAddress->Address.lpSockaddr;
        inet_ntop(AF_INET, &sin->sin_addr, ip, sizeof ip);
        return ip;
    }
    return "";
}

// true if ip (IPv4, or IPv6 with an optional "%scope" suffix) belongs to the PC's hotspot adapter.
// The iPhone may reach the receiver over IPv6 link-local on the hotspot, not only via 192.168.137.1.
static bool IsHotspotAddress(std::string ip) {
    size_t pct = ip.find('%');
    if (pct != std::string::npos) ip.resize(pct);
    ULONG len = 0;
    const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, nullptr, &len);
    std::vector<BYTE> buf(len ? len : 1);
    auto *list = (IP_ADAPTER_ADDRESSES *)buf.data();
    if (GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, list, &len) != NO_ERROR) return false;
    for (auto *a = list; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || !wcsstr(a->Description, L"Wi-Fi Direct Virtual")) continue;
        for (auto *u = a->FirstUnicastAddress; u; u = u->Next) {
            char s[64] = {0};
            int fam = u->Address.lpSockaddr->sa_family;
            const void *addr = fam == AF_INET ? (const void *)&((sockaddr_in *)u->Address.lpSockaddr)->sin_addr
                                             : (const void *)&((sockaddr_in6 *)u->Address.lpSockaddr)->sin6_addr;
            if (inet_ntop(fam, addr, s, sizeof s) && _stricmp(s, ip.c_str()) == 0) return true;
        }
    }
    return false;
}

static void UpdateNetwork(bool log) {
    bool warn = false;
    std::wstring s = DescribeNetwork(&warn);
    SetText(CTL_ST_NET, s);
    if (log && warn) AppendLog(L"[rete] " + s + L": è la causa più comune di scatti.");
}

// ------------------------------------------------------------------ video window: fit / fill / stretch, OSD
struct FindCtx { DWORD pid; HWND best; int area; };
static BOOL CALLBACK FindVideoProc(HWND h, LPARAM lp) {
    FindCtx *c = (FindCtx *)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != c->pid || !IsWindowVisible(h)) return TRUE;
    RECT r; GetClientRect(h, &r);
    int area = (r.right - r.left) * (r.bottom - r.top);
    if (area > c->area) { c->area = area; c->best = h; }
    return TRUE;
}
// the receiver's video window (created by the Direct3D sink inside uxplay.exe)
static HWND FindVideoWindow() {
    if (!running || !child.dwProcessId) return nullptr;
    FindCtx c = { child.dwProcessId, nullptr, 0 };
    EnumWindows(FindVideoProc, (LPARAM)&c);
    return c.best;
}

// Fit = keep proportions (black bars). Stretch = cover the window, distorted.
// Fill = cover the window (no aspect) and scale back to the right proportions: the axis that
// overflows is cropped by the window. A scale with aspect kept would only zoom *inside* the
// black-bar rectangle, which is what produced the wrong, still-letterboxed picture before.
static std::string gAppliedAspect;
static void ApplyAspect(bool force) {
    if (!running) return;
    int keep = g.aspect == 0;
    double sx = 1.0, sy = 1.0;
    if (g.aspect == 1) {
        HWND video = FindVideoWindow();
        RECT r = {};
        if (video) GetClientRect(video, &r);
        double W = r.right, H = r.bottom;
        if (W > 0 && H > 0 && gVideoW > 0 && gVideoH > 0) {
            double s = std::max(W / gVideoW, H / gVideoH);
            sx = gVideoW * s / W;
            sy = gVideoH * s / H;
        } else {
            keep = 1;  // window or video size not known yet: fit for now, the timer retries
        }
    }
    char b[80];
    snprintf(b, sizeof b, "aspect %d %.4f %.4f", keep, sx, sy);
    if (!force && gAppliedAspect == b) return;
    SendCmd(b);  // one command: the receiver applies it with a single redraw
    gAppliedAspect = b;
}

static bool OsdWanted() { return g.osd || GetTickCount64() < gOsdFlashUntil; }

// statistics + FSR lines
static void ComposeOsd() {
    std::wstring fsr = L"Upscaling F3   " + gUpState + L"\nFrame gen F4   " + gFgState;
    gOsdText = gOsdBase.empty() ? fsr : gOsdBase + L"\n" + fsr + L"\nF1 statistiche · F2 adattamento · F11 schermo intero";
}

static void UpdateOsd() {
    if (!hOsd) return;
    HWND video = OsdWanted() ? FindVideoWindow() : nullptr;
    if (!video || IsIconic(video) || gOsdText.empty()) { ShowWindow(hOsd, SW_HIDE); return; }
    POINT p = { S(16), S(16) };
    ClientToScreen(video, &p);
    SetWindowPos(hOsd, HWND_TOPMOST, p.x, p.y, S(490), S(236), SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(hOsd, nullptr, TRUE);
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
        DrawTextW(dc, gOsdText.c_str(), -1, &t, DT_LEFT | DT_TOP | DT_NOPREFIX);
        EndPaint(hw, &ps);
        return 0;
    }
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    return DefWindowProcW(hw, msg, wp, lp);
}

static void SetAspect(int a) {
    g.aspect = (a % 3 + 3) % 3;
    ComboSet(CTL_ASPECT, g.aspect);
    ApplyAspect(true);
    AppendLog(std::wstring(L"[video] adattamento: ") + kAspectNames[g.aspect]);
}

static void SetOsd(bool on) {
    g.osd = on;
    Check(CTL_OSD, on);
    UpdateOsd();
}

// events from the video window (forwarded by uxplay as "@@KEY <name>"): only the double click is
// used. Keys are caught by the keyboard hook below, which works whatever the video window reports.
static void HandleKey(const std::string &k) {
    if (k == "DoubleClick") SendCmd("prop fullscreen toggle");
}

// Shortcuts: F11 full screen, Esc leave full screen, F1 statistics, F2 fit mode, F3 FSR 1 upscaling,
// F4 FSR 3 frame generation.
// Active while the video window or this app is in front. A low-level hook is used because the
// Direct3D video window does not reliably forward function keys.
static HHOOK gKbHook = nullptr;
static bool gKeyHeld[256];
static LRESULT CALLBACK KeyboardHook(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && running) {
        const KBDLLHOOKSTRUCT *k = (const KBDLLHOOKSTRUCT *)lp;
        DWORD vk = k->vkCode & 0xff;
        bool down = (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN);
        bool mod = (k->flags & LLKHF_ALTDOWN) ||
                   (GetAsyncKeyState(VK_CONTROL) & 0x8000) ||
                   (GetAsyncKeyState(VK_SHIFT) & 0x8000);
        if (!mod && (vk == VK_F11 || vk == VK_F1 || vk == VK_F2 || vk == VK_F3 || vk == VK_F4 || vk == VK_ESCAPE)) {
            DWORD pid = 0;
            GetWindowThreadProcessId(GetForegroundWindow(), &pid);
            bool onVideo = pid == child.dwProcessId;
            bool onApp = pid == GetCurrentProcessId();
            if (onVideo || (onApp && vk != VK_ESCAPE)) {
                if (down && !gKeyHeld[vk]) PostMessageW(hMain, WM_APP_HOTKEY, vk, 0);  // ignore auto-repeat
                gKeyHeld[vk] = down;
                return 1;  // handled: don't pass it on
            }
        }
        if (!down) gKeyHeld[vk] = false;
    }
    return CallNextHookEx(gKbHook, code, wp, lp);
}

// F3 / F4: switch FSR 1 upscaling / FSR 3 frame generation while the video plays
static void ToggleFsr(bool fg) {
    gOsdFlashUntil = GetTickCount64() + 4000;
    if (!gImSink) {
        AppendLog(L"[FSR] F3/F4 funzionano con Motore video \"Direct3D 12\" e HDR spento");
    } else if (fg) {
        g.framegen = !g.framegen;
        Check(CTL_FRAMEGEN, g.framegen);
        SendCmd(g.framegen ? "prop frame-generation true" : "prop frame-generation false");
        gFgState = g.framegen ? L"accesa…" : L"spenta";
        AppendLog(g.framegen ? L"[FSR 3] frame generation accesa (F4)" : L"[FSR 3] frame generation spenta (F4)");
    } else {
        g.upscale = !g.upscale;
        Check(CTL_UPSCALE, g.upscale);
        SendCmd(g.upscale ? "prop upscaling true" : "prop upscaling false");
        gUpState = g.upscale ? L"acceso…" : L"spento";
        AppendLog(g.upscale ? L"[FSR 1] upscaling acceso (F3)" : L"[FSR 1] upscaling spento (F3)");
    }
    SaveSettings();
    ComposeOsd();
    UpdateOsd();
}

static void HandleHotkey(DWORD vk) {
    if (vk == VK_F11) SendCmd("prop fullscreen toggle");
    else if (vk == VK_ESCAPE) SendCmd("prop fullscreen false");
    else if (vk == VK_F1) SetOsd(!g.osd);
    else if (vk == VK_F2) SetAspect(g.aspect + 1);
    else if (vk == VK_F3) ToggleFsr(false);
    else if (vk == VK_F4) ToggleFsr(true);
}

// ------------------------------------------------------------------ receiver process
static std::wstring BuildArgs() {
    std::vector<std::wstring> a;
    bool nx = IsSwitch();
    // ASCII only: the core rejects other characters in the name (it is the video window title)
    std::wstring name = nx ? L"Nintendo Switch - Infinite Mirror" : (g.name.empty() ? L"Infinite Mirror" : g.name);
    a.push_back(L"-n"); a.push_back(name); a.push_back(L"-nh");
    a.push_back(L"-stats");

    bool h265 = false;
    if (nx) {
        // the Switch is found by its broadcast or a scan of the local network; the last address is tried first
        a.push_back(L"-nx");
        a.push_back(!g.nxIp.empty() ? g.nxIp : (g.nxLast.empty() ? L"auto" : L"auto:" + g.nxLast));
    } else {
        const ResOption &r = kRes[g.res];
        int fps = g.fps == 0 ? 30 : 60;
        a.push_back(L"-s"); a.push_back(std::to_wstring(r.w) + L"x" + std::to_wstring(r.h) + L"@" + std::to_wstring(fps));
        a.push_back(L"-fps"); a.push_back(std::to_wstring(fps));
        h265 = g.codec == 0 || r.h > 1080;
        if (h265) a.push_back(L"-h265");
    }

    // decoding / display path. UxPlay rewrites "h264" -> "h265" in these names for the H.265 pipeline.
    std::wstring sink;
    if (g.engine == 0) {
        a.push_back(L"-vd"); a.push_back(L"d3d12h264dec");
        a.push_back(L"-vc"); a.push_back(L"d3d12convert");
        if (!(g.hdr && h265)) {
            // own Direct3D 12 window with AMD FSR (same for iPhone and Switch): F3/F4 switch it while playing
            sink = L"imd3d12sink";
            if (g.upscale) sink += L" upscaling=true";
            if (g.framegen) sink += L" frame-generation=true";
        } else {
            sink = L"d3d12videosink fullscreen-on-alt-enter=true";  // HDR10 output (10 bit), no FSR
        }
    } else if (g.engine == 1) {
        a.push_back(L"-vd"); a.push_back(L"d3d11h264dec");
        a.push_back(L"-vc"); a.push_back(L"d3d11convert");
        sink = L"d3d11videosink fullscreen-toggle-mode=alt-enter+property";
    } else {
        a.push_back(L"-avdec");
        sink = L"d3d11videosink fullscreen-toggle-mode=alt-enter+property";
    }
    if (g.fullscreen) sink += L" fullscreen=true";
    if (g.aspect == 2) sink += L" force-aspect-ratio=false";
    gImSink = sink.rfind(L"imd3d12sink", 0) == 0;
    gUpState = !gImSink ? L"non disponibile (motore/HDR)" : g.upscale ? L"acceso" : L"spento";
    gFgState = !gImSink ? L"non disponibile (motore/HDR)" : g.framegen ? L"accesa" : L"spenta";
    if (g.hdr && h265 && g.engine != 2 && !gImSink) sink += L" display-format=r10g10b10a2-unorm";
    // QoS lets the sink tell the decoder to skip "late" frames: on Wi-Fi jitter that shows up as stutter
    sink += L" qos=false";
    if (g.latency == 0) sink += L" max-lateness=-1";  // never discard a frame for being late: show it now
    if (g.latency == 2 && g.bufferMs > 0) sink += L" ts-offset=" + std::to_wstring((long long)g.bufferMs * 1000000LL);
    a.push_back(L"-vs"); a.push_back(sink);

    if (g.latency == 0) {
        a.push_back(L"-vsync"); a.push_back(L"no");  // no waiting on timestamps
        a.push_back(L"-lowlat");                     // keep only the newest decoded frame
        // audio alone keeps 40 ms against Wi-Fi jitter (plus ~43 ms of sink latency):
        // in tests this absorbed 45 ms stalls with no late samples, without crackling
        a.push_back(L"-ajitter"); a.push_back(L"40");
    } else if (g.latency == 2) {
        a.push_back(L"-vsync"); a.push_back(std::to_wstring(g.bufferMs));  // delay audio by the same amount
    }
    if (!g.audio) { a.push_back(L"-as"); a.push_back(L"0"); }
    // Ultra: a 50 ms device buffer with 10 ms periods. "low-latency=true" (3 ms periods) made the
    // timestamped audio realign about every 2 s in tests (7 discontinuities in 12 s, each a click).
    else if (g.latency == 0) { a.push_back(L"-as"); a.push_back(L"wasapi2sink buffer-time=50000 latency-time=10000"); }
    if (g.usePin && !nx) {
        std::wstring pin;
        for (wchar_t c : g.pin) if (c >= L'0' && c <= L'9') pin += c;
        a.push_back(L"-pin");
        if (pin.size() == 4 && pin != L"0000") a.push_back(pin);  // otherwise UxPlay picks a random PIN (shown in the log)
        a.push_back(L"-reg"); a.push_back(dataDir + L"\\register.txt");
    }
    if (!nx) { a.push_back(L"-key"); a.push_back(dataDir + L"\\identity.pem"); }  // stable identity across restarts

    std::wstring cmd = Quote(exeDir + L"\\uxplay.exe");
    for (auto &s : a) cmd += L" " + Quote(s);
    return cmd;
}

static DWORD WINAPI ReaderThread(LPVOID) {
    std::string pending;
    char buf[4096];
    DWORD n;
    while (ReadFile(hReadPipe, buf, sizeof(buf), &n, nullptr) && n > 0) {
        pending.append(buf, n);
        size_t pos;
        while ((pos = pending.find('\n')) != std::string::npos) {
            std::string line = pending.substr(0, pos);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            pending.erase(0, pos + 1);
            PostMessageW(hMain, WM_APP_LINE, 0, (LPARAM)new std::string(line));
        }
    }
    if (!pending.empty()) PostMessageW(hMain, WM_APP_LINE, 0, (LPARAM)new std::string(pending));
    PostMessageW(hMain, WM_APP_EXIT, 0, 0);
    return 0;
}

static void SetEnv(const wchar_t *k, const std::wstring &v) { SetEnvironmentVariableW(k, v.c_str()); }

static void OpenLogFile() {
    if (gLogFile) { fclose(gLogFile); gLogFile = nullptr; }
    std::wstring path = dataDir + L"\\log.txt";
    gLogFile = _wfsopen(path.c_str(), L"w", _SH_DENYNO);
    if (!gLogFile) {  // e.g. still open in an editor: use a second name
        path = dataDir + L"\\log-" + std::to_wstring(GetCurrentProcessId()) + L".txt";
        gLogFile = _wfsopen(path.c_str(), L"w", _SH_DENYNO);
    }
    if (!gLogFile) AppendLog(L"Attenzione: impossibile salvare il log su file.");
}

static void StartReceiver() {
    ReadUi();
    SaveSettings();
    if (GetFileAttributesW((exeDir + L"\\uxplay.exe").c_str()) == INVALID_FILE_ATTRIBUTES) {
        MessageBoxW(hMain, L"uxplay.exe non trovato accanto ad InfiniteMirror.exe.", L"Infinite Mirror", MB_ICONERROR);
        return;
    }
    // portable GStreamer: plugins shipped in .\lib\gstreamer-1.0
    std::wstring plugins = exeDir + L"\\lib\\gstreamer-1.0";
    if (GetFileAttributesW(plugins.c_str()) != INVALID_FILE_ATTRIBUTES) {
        SetEnv(L"GST_PLUGIN_PATH_1_0", plugins);
        SetEnv(L"GST_PLUGIN_SYSTEM_PATH_1_0", plugins);
        SetEnv(L"GST_REGISTRY_1_0", dataDir + L"\\gst-registry.bin");
        SetEnv(L"GST_REGISTRY_FORK", L"no");
    }
    SetEnv(L"HOME", dataDir);

    OpenLogFile();
    // direct mode: announce the hotspot address, so the iPhone connects straight to it
    // (the Switch source needs nothing: it scans the hotspot network too)
    gHotspotIp = gHotspotOn ? FindHotspotIPv4() : "";
    if (IsSwitch()) {
        SetEnvironmentVariableW(L"INFINITE_MIRROR_MDNS_IPV4", nullptr);
    } else if (!gHotspotIp.empty()) {
        SetEnv(L"INFINITE_MIRROR_MDNS_IPV4", Widen(gHotspotIp));
        AppendLog(L"[hotspot] il ricevitore si annuncia sull'hotspot (" + Widen(gHotspotIp) + L")");
    } else {
        SetEnvironmentVariableW(L"INFINITE_MIRROR_MDNS_IPV4", nullptr);
        if (gHotspotOn) AppendLog(L"[hotspot] indirizzo dell'hotspot non trovato: annuncio sulla rete normale");
    }

    SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
    HANDLE hOutWrite, hInRead;
    if (!CreatePipe(&hReadPipe, &hOutWrite, &sa, 0)) return;
    SetHandleInformation(hReadPipe, HANDLE_FLAG_INHERIT, 0);
    if (!CreatePipe(&hInRead, &hCmdPipe, &sa, 0)) { CloseHandle(hReadPipe); CloseHandle(hOutWrite); return; }
    SetHandleInformation(hCmdPipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si = { sizeof(si) };
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = hOutWrite;
    si.hStdError = hOutWrite;
    si.hStdInput = hInRead;

    std::wstring cmd = BuildArgs();
    AppendLog(L"> " + cmd);
    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(0);
    // higher CPU priority so other programs cannot delay frame delivery
    DWORD prio = g.latency == 0 ? HIGH_PRIORITY_CLASS : ABOVE_NORMAL_PRIORITY_CLASS;
    BOOL ok = CreateProcessW(nullptr, cmdBuf.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW | CREATE_SUSPENDED | prio, nullptr, exeDir.c_str(), &si, &child);
    CloseHandle(hOutWrite);
    CloseHandle(hInRead);
    if (!ok) {
        AppendLog(L"Errore: impossibile avviare uxplay.exe (codice " + std::to_wstring(GetLastError()) + L")");
        CloseHandle(hReadPipe); hReadPipe = nullptr;
        CloseHandle(hCmdPipe); hCmdPipe = nullptr;
        return;
    }
    AssignProcessToJobObject(hJob, child.hProcess);  // receiver dies with the app
    ResumeThread(child.hThread);
    if (HANDLE hReader = CreateThread(nullptr, 0, ReaderThread, nullptr, 0, nullptr)) CloseHandle(hReader);
    running = true;
    gAppliedAspect.clear();
    gSwitchHint720 = false;
    SetSettingsEnabled(false);
    ResetStatus(WaitingText());
    UpdateNetwork(true);
    SetTimer(hMain, NET_TIMER, 5000, nullptr);
    SetTimer(hMain, VIDEO_TIMER, 250, nullptr);
}

static DWORD WINAPI StopWaiterThread(LPVOID param) {
    HANDLE hProc = (HANDLE)param;
    if (WaitForSingleObject(hProc, 2000) == WAIT_TIMEOUT) {
        TerminateProcess(hProc, 0);
    }
    CloseHandle(hProc);
    return 0;
}

static void StopReceiver() {
    if (!running || !child.hProcess) return;
    EnableWindow(GetDlgItem(hMain, CTL_STOP), FALSE);
    SendCmd("quit");
    if (hCmdPipe) { CloseHandle(hCmdPipe); hCmdPipe = nullptr; }
    HANDLE hDup = nullptr;
    if (DuplicateHandle(GetCurrentProcess(), child.hProcess, GetCurrentProcess(), &hDup,
                        SYNCHRONIZE | PROCESS_TERMINATE, FALSE, 0)) {
        HANDLE hThread = CreateThread(nullptr, 0, StopWaiterThread, hDup, 0, nullptr);
        if (hThread) CloseHandle(hThread);
        else { CloseHandle(hDup); TerminateProcess(child.hProcess, 0); }
    } else {
        TerminateProcess(child.hProcess, 0);
    }
}

// ------------------------------------------------------------------ parsing of "@@" reports
static std::string CapsField(const std::string &caps, const std::string &key) {
    size_t p = caps.find(key + "=");
    if (p == std::string::npos) return "";
    p += key.size() + 1;
    if (caps[p] == '(') { size_t q = caps.find(')', p); if (q != std::string::npos) p = q + 1; }
    size_t e = caps.find_first_of(",;", p);
    std::string v = caps.substr(p, e == std::string::npos ? std::string::npos : e - p);
    if (!v.empty() && v.front() == '"') v = v.substr(1, v.size() - 2);
    return v;
}

static bool IsHdrColorimetry(const std::string &c) {
    if (c.find("pq") != std::string::npos || c.find("hlg") != std::string::npos ||
        c.find("2084") != std::string::npos || c.find("arib") != std::string::npos) return true;
    // numeric form range:matrix:transfer:primaries — transfer 14 = SMPTE 2084 (PQ), 15 = ARIB STD-B67 (HLG)
    int r, m, t, p;
    if (sscanf(c.c_str(), "%d:%d:%d:%d", &r, &m, &t, &p) == 4) return t == 14 || t == 15;
    return false;
}

static void HandleLine(const std::string &line) {
    if (line.rfind("@@STATS ", 0) == 0) {
        if (gLogFile) { fprintf(gLogFile, "%s\n", line.c_str()); fflush(gLogFile); }  // raw numbers for diagnosis
        double kbps = 0, fps = 0, gap = 0, netmin = -1, netmax = -1; unsigned dropped = 0; int pc = -1;
        char codec[16] = {0};
        sscanf(line.c_str(), "@@STATS kbps=%lf fps=%lf codec=%15s gap=%lf dropped=%u netmin=%lf netmax=%lf pc=%d",
               &kbps, &fps, codec, &gap, &dropped, &netmin, &netmax, &pc);
        wchar_t b[160];
        swprintf(b, 160, L"%.1f Mbit/s", kbps / 1000.0); SetText(CTL_ST_BITRATE, b);
        std::wstring fpsText;
        if (gFgActive && gFgOut > fps) { swprintf(b, 160, L"%.0f → %d (FSR 3)", fps, gFgOut); fpsText = b; }
        else if (gFgActive) { swprintf(b, 160, L"%.0f, x2 con FSR 3", fps); fpsText = b; }
        else { swprintf(b, 160, L"%.0f", fps); fpsText = b; }
        SetText(CTL_ST_FPS, fpsText);
        std::wstring osdNet = L"—", osdPc = L"—";
        // iPhone capture -> arrival here. The best value of the last ~30 s is the normal delay;
        // anything well above it is a frame that got stuck on the way (Wi-Fi or iPhone side).
        if (netmax >= 0) {
            gRecentNetMins.push_back(netmin);
            if (gRecentNetMins.size() > 30) gRecentNetMins.erase(gRecentNetMins.begin());
            double base = netmin;
            for (double v : gRecentNetMins) if (v < base) base = v;
            double extra = netmax - base;
            swprintf(b, 160, L"normale %.0f ms, picco +%.0f ms%s", base, extra, extra >= 150 ? L"  ⚠" : L"");
            SetText(CTL_ST_GAP, b);
            swprintf(b, 160, L"picco +%.0f ms%s", extra, extra >= 150 ? L"  ⚠" : L"");
            osdNet = b;
            if (extra >= 150) {
                // Switch: the value is the console's own delay (game frame -> sent), network not included
                if (IsSwitch())
                    swprintf(b, 160, L"[Switch] fotogramma pronto con %.0f ms di ritardo in più del normale (cattura/codifica sulla console)", extra);
                else
                    swprintf(b, 160, L"[rete] fotogramma arrivato con %.0f ms di ritardo in più del normale", extra);
                AppendLog(b);
            }
        }
        if (pc >= 0) {
            swprintf(b, 160, L"max %d ms%s", pc, pc >= 100 ? L"  ⚠ PC lento" : L"");
            SetText(CTL_ST_PC, b);
            osdPc = b;
            if (pc >= 100) {
                swprintf(b, 160, L"[PC] decodifica + schermo hanno impiegato %d ms", pc);
                AppendLog(b);
            }
        } else {
            SetText(CTL_ST_PC, g.latency == 0 ? L"—" : L"— (solo in Ultra)");
        }
        // FSR 3 costs GPU time: on a slow GPU (integrated graphics, big window) real frames get dropped
        if (gFgActive && g.latency == 0 && dropped >= 3) {
            if (++gFgSlowSeconds == 5) {
                wchar_t w[320];
                swprintf(w, 320, L"[FSR 3] la scheda video non tiene il passo: si perdono %u fotogrammi reali al secondo. "
                                 L"Spegni FSR 1 (F3) o la frame generation (F4), oppure usa una finestra più piccola.", dropped);
                AppendLog(w);
            }
        } else if (gFgSlowSeconds < 5) {
            gFgSlowSeconds = 0;  // warned at most once per session
        }
        if (g.latency == 0) {
            swprintf(b, 160, L"%u/s (vecchi, saltati per non accumulare ritardo)", dropped);
            SetText(CTL_ST_DROP, b);
        } else {
            SetText(CTL_ST_DROP, L"— (solo in Ultra)");
        }
        SetText(CTL_ST_CODEC, Widen(codec));
        SetText(CTL_ST_STATE, L"In trasmissione");

        // on-screen statistics (F1)
        wchar_t o[600];
        swprintf(o, 600,
                 L"FPS            %ls\n"
                 L"Bitrate        %.1f Mbit/s\n"
                 L"Video          %ls  %dx%d\n"
                 L"%ls%ls\n"
                 L"Ritardo PC     %ls\n"
                 L"Scartati       %ls\n"
                 L"Adattamento    %ls",
                 fpsText.c_str(), kbps / 1000.0, Widen(codec).c_str(), gVideoW, gVideoH,
                 IsSwitch() ? L"Switch         " : L"iPhone→PC      ", osdNet.c_str(), osdPc.c_str(),
                 g.latency == 0 ? (std::to_wstring(dropped) + L"/s").c_str() : L"—", kAspectNames[g.aspect]);
        gOsdBase = o;
        ComposeOsd();
        if (OsdWanted()) UpdateOsd();
        return;
    }
    if (line.rfind("@@KEY ", 0) == 0) {
        HandleKey(line.substr(6));
        return;
    }
    if (line.rfind("@@SOURCE ", 0) == 0) {
        std::string caps = line.substr(9);
        std::string w = CapsField(caps, "width"), h = CapsField(caps, "height");
        if (!w.empty()) {
            SetText(CTL_ST_RES, Widen(w + " x " + h));
            gVideoW = atoi(w.c_str()); gVideoH = atoi(h.c_str());
            ApplyAspect(true);  // orientation changed: recompute the fill zoom
        }
        std::string depth = CapsField(caps, "bit-depth-luma");
        std::string prof = CapsField(caps, "profile");
        std::string col = CapsField(caps, "colorimetry");
        std::string bits = !depth.empty() ? depth : (prof.find("10") != std::string::npos ? "10" : "8");
        SetText(CTL_ST_COLOR, Widen(bits + " bit" + (prof.empty() ? "" : "  (" + prof + ")")));
        bool hdr = IsHdrColorimetry(col);
        if (IsSwitch())
            SetText(CTL_ST_HDR, L"No — la Switch invia SDR");
        else
            SetText(CTL_ST_HDR, hdr ? L"SÌ — inviato dall'iPhone (" + Widen(col) + L")"
                                    : L"No — l'iPhone invia SDR" + (col.empty() ? std::wstring() : L" (" + Widen(col) + L")"));
        AppendLog(L"[stream] " + Widen(caps.substr(0, caps.find(", codec_data"))));
        // handheld picture: tell once how to get the docked 1080p one
        if (IsSwitch() && gVideoH > 0 && gVideoH <= 720 && !gSwitchHint720) {
            gSwitchHint720 = true;
            AppendLog(L"[Switch] 720p: il gioco disegna l'immagine della modalità portatile. Per il 1080p metti la console "
                      L"nel dock (via rete), oppure in portatile apri l'overlay (Ultrahand/Tesla) → ReverseNX-RT o "
                      L"Switch Frame Tap → Docked e salva: da quel momento il gioco parte sempre in 1080p.");
        }
        return;
    }
    if (line.rfind("@@NXSEARCH ", 0) == 0) {
        std::string w = line.substr(11);
        std::wstring s;
        if (w == "beacon") s = L"Cerco la Switch in rete…";
        else if (w.rfind("scan ", 0) == 0) s = L"Cerco la Switch sulla rete " + Widen(w.substr(5)) + L"…";
        else if (w.rfind("connect ", 0) == 0) s = L"Collegamento a " + Widen(w.substr(8)) + L"…";
        else if (w.rfind("invalid ", 0) == 0) {
            s = L"Indirizzo della Switch non valido";
            AppendLog(L"[Switch] indirizzo non valido: \"" + Widen(w.substr(8)) + L"\" (esempio: 192.168.1.50)");
        } else s = Widen(w);
        SetText(CTL_ST_STATE, s);
        return;
    }
    if (line.rfind("@@NXFOUND ", 0) == 0) {
        std::wstring ip = Widen(line.substr(10));
        AppendLog(L"[Switch] collegata a " + ip);
        if (g.nxLast != ip) { g.nxLast = ip; SaveSettings(); }  // tried first next time
        return;
    }
    if (line.rfind("@@NXSTATUS ", 0) == 0) {
        // why the console sends no picture (e.g. no game running); empty = the picture is back
        std::string rest = line.substr(11);
        size_t p1 = rest.find('|'), p2 = p1 == std::string::npos ? p1 : rest.find('|', p1 + 1);
        std::string head = p1 == std::string::npos ? "" : rest.substr(p1 + 1, p2 == std::string::npos ? std::string::npos : p2 - p1 - 1);
        std::string detail = p2 == std::string::npos ? "" : rest.substr(p2 + 1);
        if (!head.empty()) {
            SetText(CTL_ST_STATE, L"Switch: " + Widen(head));
            AppendLog(L"[Switch] " + Widen(head) + (detail.empty() ? L"" : L" — " + Widen(detail)));
        }
        return;
    }
    // AMD FSR in the video window
    if (line.rfind("@@FGRATE ", 0) == 0) {           // real and shown frames per second while generating
        int in = 0, out = 0;
        sscanf(line.c_str(), "@@FGRATE %d %d", &in, &out);
        gFgOut = out;
        return;
    }
    if (line.rfind("@@FG ", 0) == 0) {
        std::string rest = line.substr(5), what = rest.substr(0, rest.find(' '));
        std::string arg = rest.find(' ') == std::string::npos ? "" : rest.substr(rest.find(' ') + 1);
        if (what == "ready") {
            gFgState = L"accesa";
            AppendLog(L"[FSR 3] frame generation pronta (AMD FidelityFX " + Widen(arg) + L")");
        } else if (what == "off") {
            gFgOut = 0;
            gFgActive = false;
            gFgState = L"spenta";
        } else if (what == "active") {
            gFgActive = true;
            int fps = 0, hz = 0;
            sscanf(arg.c_str(), "%d %d", &fps, &hz);
            gFgState = L"attiva: " + std::to_wstring(fps) + L" → " + std::to_wstring(2 * fps) + L" FPS";
            AppendLog(L"[FSR 3] frame generation attiva: ~" + std::to_wstring(fps) + L" FPS reali, schermo " +
                      std::to_wstring(hz) + L" Hz → un fotogramma generato tra ogni coppia");
        } else if (what == "standby") {
            int fps = 0, hz = 0;
            sscanf(arg.c_str(), "%d %d", &fps, &hz);
            gFgOut = 0;
            gFgActive = false;
            gFgState = L"in pausa (" + std::to_wstring(fps) + L" FPS su schermo " + std::to_wstring(hz) + L" Hz)";
            AppendLog(L"[FSR 3] frame generation in pausa: ~" + std::to_wstring(fps) + L" FPS su schermo a " +
                      std::to_wstring(hz) + L" Hz, raddoppiarli non si vedrebbe (serve uno schermo più veloce)");
        } else if (what == "unavailable") {
            gFgOut = 0;
            gFgActive = false;
            gFgState = L"non disponibile";
            AppendLog(L"[FSR 3] frame generation non disponibile: " + Widen(arg) +
                      L". Controlla che i file amd_fidelityfx_*.dll siano accanto a uxplay.exe.");
        }
        ComposeOsd();
        if (OsdWanted()) UpdateOsd();
        return;
    }
    if (line.rfind("@@UPSCALE ", 0) == 0) {
        std::string rest = line.substr(10);
        char what[16] = {0}, from[32] = {0}, to[32] = {0};
        sscanf(rest.c_str(), "%15s %31s %31s", what, from, to);
        if (!strcmp(what, "on")) {
            gUpState = L"attivo " + Widen(from) + L" → " + Widen(to);
            AppendLog(L"[FSR 1] upscaling attivo: " + Widen(from) + L" → " + Widen(to));
        } else if (!strcmp(what, "disabled")) gUpState = L"spento";
        else if (!strcmp(what, "off")) gUpState = L"acceso, video non ingrandito", AppendLog(L"[FSR 1] upscaling pronto: si attiva quando il video (" + Widen(from) +
                                                L") è mostrato più grande, per esempio a finestra grande o schermo intero");
        else gUpState = L"non disponibile", AppendLog(L"[FSR 1] upscaling non disponibile (shader non compilato)");
        ComposeOsd();
        if (OsdWanted()) UpdateOsd();
        return;
    }
    if (line.rfind("FSR warning", 0) == 0 || line.rfind("FSR error", 0) == 0) {
        AppendLog(L"[FSR 3] " + Widen(line));
        return;
    }
    if (line.rfind("@@DISPLAY ", 0) == 0) {
        std::string caps = line.substr(10);
        std::string fmt = CapsField(caps, "format");
        AppendLog(L"[schermo] formato " + Widen(fmt) + L", " + Widen(CapsField(caps, "colorimetry")));
        return;
    }
    if (line.rfind("@@CLIENT ", 0) == 0) {
        std::string rest = line.substr(9);
        std::string st = rest.substr(0, rest.find('|'));
        rest = rest.substr(rest.find('|') + 1);
        std::string name = rest.substr(0, rest.find('|'));
        std::string model = rest.substr(rest.find('|') + 1);
        SetText(CTL_ST_DEVICE, Widen(name + (model.empty() ? "" : " (" + model + ")")));
        SetText(CTL_ST_STATE, st == "ok" ? L"Connesso" : L"Connessione rifiutata");
        return;
    }
    if (line == "@@DISCONNECTED") {
        gRecentNetMins.clear();
        gLastLocalIp.clear();
        ResetStatus(WaitingText());
        UpdateOsd();
        return;
    }
    // "Local : <ip>" = the PC address the iPhone connected to: tells whether direct mode is really used
    if (line.rfind("Local : ", 0) == 0) {
        std::string ip = line.substr(8);
        while (!ip.empty() && (ip.back() == ' ' || ip.back() == '\r')) ip.pop_back();
        gLastLocalIp = ip;
        if (gHotspotOn) {
            if ((!gHotspotIp.empty() && ip == gHotspotIp) || IsHotspotAddress(ip)) {
                SetText(CTL_ST_NET, L"Diretta ✓ iPhone collegato all'hotspot del PC");
                AppendLog(L"[hotspot] collegamento diretto attivo: niente router in mezzo");
            } else {
                SetText(CTL_ST_NET, L"⚠ L'iPhone non passa dall'hotspot");
                AppendLog(L"[hotspot] l'iPhone si è collegato a " + Widen(ip) + L" e non all'hotspot: "
                          L"sull'iPhone scegli la rete Wi-Fi \"" + Widen(gHotspotSsid) + L"\"");
            }
        } else {
            UpdateNetwork(false);
        }
    }
    AppendLog(Widen(line));
}

// ------------------------------------------------------------------ firewall helper
// Adds the inbound rule for uxplay.exe through the Windows Firewall COM API. It runs in a second,
// elevated copy of this program ("InfiniteMirror.exe --firewall", see wWinMain): no shell, no script
// file, any character in the folder name, and the result is one clear HRESULT.
// the firewall GUIDs (MinGW's libuuid does not carry them)
static const CLSID kClsidFwPolicy2 = { 0xE2B3C97F, 0x6AE1, 0x41AC, { 0x81, 0x7A, 0xF6, 0xF9, 0x21, 0x66, 0xD7, 0xDD } };
static const IID kIidFwPolicy2 = { 0x98325047, 0xC671, 0x4174, { 0x8D, 0x81, 0xDE, 0xFC, 0xD3, 0xF0, 0x31, 0x86 } };
static const CLSID kClsidFwRule = { 0x2C5BC43E, 0x3369, 0x4C33, { 0xAB, 0x0C, 0xBE, 0x94, 0x69, 0x67, 0x7A, 0xF4 } };
static const IID kIidFwRule = { 0xAF230D27, 0xBABA, 0x4E42, { 0xAC, 0xED, 0xF5, 0x24, 0xF2, 0x2C, 0xFC, 0xE2 } };

static HRESULT AddFirewallRule(const std::wstring &program) {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(hr)) return hr;
    INetFwPolicy2 *policy = nullptr;
    INetFwRules *rules = nullptr;
    INetFwRule *rule = nullptr;
    hr = CoCreateInstance(kClsidFwPolicy2, nullptr, CLSCTX_INPROC_SERVER, kIidFwPolicy2, (void **)&policy);
    if (SUCCEEDED(hr)) hr = policy->get_Rules(&rules);
    if (SUCCEEDED(hr)) {
        // earlier rules of this app, also under its old name ("AirPlay PC"); Remove deletes one per call
        for (const wchar_t *name : { L"Infinite Mirror", L"AirPlay PC" }) {
            BSTR b = SysAllocString(name);
            for (int i = 0; i < 32; i++) {
                INetFwRule *old = nullptr;
                if (FAILED(rules->Item(b, &old)) || !old) break;  // none left
                old->Release();
                if (FAILED(rules->Remove(b))) break;
            }
            SysFreeString(b);
        }
        hr = CoCreateInstance(kClsidFwRule, nullptr, CLSCTX_INPROC_SERVER, kIidFwRule, (void **)&rule);
    }
    if (SUCCEEDED(hr)) {
        BSTR name = SysAllocString(L"Infinite Mirror");
        BSTR app = SysAllocString(program.c_str());
        rule->put_Name(name);
        rule->put_ApplicationName(app);
        rule->put_Direction(NET_FW_RULE_DIR_IN);
        rule->put_Action(NET_FW_ACTION_ALLOW);
        // all profiles: Windows often marks home networks (and the PC's own hotspot) as "Public"
        rule->put_Profiles(NET_FW_PROFILE2_ALL);
        rule->put_Enabled(VARIANT_TRUE);
        hr = rules->Add(rule);
        SysFreeString(name);
        SysFreeString(app);
    }
    if (rule) rule->Release();
    if (rules) rules->Release();
    if (policy) policy->Release();
    CoUninitialize();
    return hr;
}

static DWORD WINAPI FirewallThread(LPVOID) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);  // recommended for ShellExecuteEx
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    SHELLEXECUTEINFOW sei = { sizeof(sei) };
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    sei.hwnd = hMain;
    sei.lpVerb = L"runas";
    sei.lpFile = self;
    sei.lpParameters = L"--firewall";
    sei.nShow = SW_HIDE;
    std::string msg;
    if (ShellExecuteExW(&sei) && sei.hProcess) {
        DWORD code = 1;
        if (WaitForSingleObject(sei.hProcess, 15000) == WAIT_OBJECT_0) GetExitCodeProcess(sei.hProcess, &code);
        CloseHandle(sei.hProcess);
        char hex[16];
        snprintf(hex, sizeof hex, "0x%08lX", (unsigned long)code);
        msg = code == 0 ? "Firewall: regola \"Infinite Mirror\" aggiunta (tutte le reti). Su reti non tue attiva il PIN."
                        : std::string("Firewall: impossibile aggiungere la regola (codice ") + hex + ").";
    } else {
        msg = "Firewall: operazione annullata.";
    }
    CoUninitialize();
    PostMessageW(hMain, WM_APP_LINE, 0, (LPARAM)new std::string(msg));
    return 0;
}

static void OpenFirewall() {
    if (HANDLE h = CreateThread(nullptr, 0, FirewallThread, nullptr, 0, nullptr)) CloseHandle(h);
}

// ------------------------------------------------------------------ direct mode: the PC's own Wi-Fi hotspot
// AirPlay's real peer-to-peer link (AWDL) only exists on Apple hardware. The practical equivalent on
// Windows is the Mobile Hotspot: the iPhone joins the PC's own Wi-Fi, so no router sits in between.
static const char *kHotspotScript = R"PS(
param([string]$Action)
$ErrorActionPreference = 'Stop'
try {
  Add-Type -AssemblyName System.Runtime.WindowsRuntime
  $m = [System.WindowsRuntimeSystemExtensions].GetMethods()
  $asTaskOp = ($m | Where-Object { $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 -and $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1' })[0]
  $asTaskAct = ($m | Where-Object { $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 -and $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncAction' })[0]
  function Await($op, $type) { $t = $asTaskOp.MakeGenericMethod($type).Invoke($null, @($op)); $t.Wait(-1) | Out-Null; $t.Result }
  function AwaitAction($op) { $t = $asTaskAct.Invoke($null, @($op)); $t.Wait(-1) | Out-Null }
  [Windows.Networking.Connectivity.NetworkInformation,Windows.Networking.Connectivity,ContentType=WindowsRuntime] | Out-Null
  [Windows.Networking.NetworkOperators.NetworkOperatorTetheringManager,Windows.Networking.NetworkOperators,ContentType=WindowsRuntime] | Out-Null
  $resultType = [Windows.Networking.NetworkOperators.NetworkOperatorTetheringOperationResult]
  $profile = [Windows.Networking.Connectivity.NetworkInformation]::GetInternetConnectionProfile()
  if (-not $profile) { 'ERR Il PC non ha una connessione Internet da condividere: Windows la richiede per creare l''hotspot.'; exit 1 }
  $tm = [Windows.Networking.NetworkOperators.NetworkOperatorTetheringManager]::CreateFromConnectionProfile($profile)
  if ($Action -like 'start*') {
    # iPhone: 5 GHz (faster). Switch: 2.4 GHz, because the console does not see the Windows hotspot on 5 GHz.
    $cfg = $tm.GetCurrentAccessPointConfiguration()
    $bands = [Windows.Networking.NetworkOperators.TetheringWiFiBand]
    if ($Action -eq 'start24') { $want = $bands::TwoPointFourGigahertz; $wantName = '2,4 GHz' } else { $want = $bands::FiveGigahertz; $wantName = '5 GHz' }
    try {
      if ($cfg.IsBandSupported($want) -and $cfg.Band -ne $want) {
        $cfg.Band = $want
        AwaitAction ($tm.ConfigureAccessPointAsync($cfg))
        # a hotspot that is already on keeps its old band until it is restarted
        if ($tm.TetheringOperationalState -eq 'On') { Await ($tm.StopTetheringAsync()) $resultType | Out-Null; Start-Sleep -Seconds 2 }
      }
    } catch { "WARN Banda $wantName non impostabile: $($_.Exception.Message)" }
    if ($tm.TetheringOperationalState -ne 'On') {
      $r = Await ($tm.StartTetheringAsync()) $resultType
      if ("$($r.Status)" -ne 'Success') { "ERR Windows non ha avviato l'hotspot: $($r.Status) $($r.AdditionalErrorMessage)"; exit 1 }
    }
  } elseif ($Action -eq 'stop') {
    if ($tm.TetheringOperationalState -ne 'Off') { Await ($tm.StopTetheringAsync()) $resultType | Out-Null }
  }
  $cfg = $tm.GetCurrentAccessPointConfiguration()
  "STATE $($tm.TetheringOperationalState)"
  "SSID $($cfg.Ssid)"
  "PASS $($cfg.Passphrase)"
  "BAND $($cfg.Band)"
} catch { "ERR $($_.Exception.Message)"; exit 1 }
)PS";

static void RestartReceiver() {
    if (!running) return;
    gRestartPending = true;
    StopReceiver();
}

static DWORD WINAPI HotspotThread(LPVOID param) {
    std::wstring action = (const wchar_t *)param;
    std::wstring script = dataDir + L"\\hotspot.ps1";
    if (FILE *f = _wfopen(script.c_str(), L"wb")) {
        fputs("\xEF\xBB\xBF", f);  // UTF-8 BOM so PowerShell 5 reads accents correctly
        fputs(kHotspotScript, f);
        fclose(f);
    }
    std::wstring cmd = L"powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File " + Quote(script) + L" " + action;
    SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
    HANDLE r, w;
    std::string out;
    if (CreatePipe(&r, &w, &sa, 0)) {
        SetHandleInformation(r, HANDLE_FLAG_INHERIT, 0);
        STARTUPINFOW si = { sizeof(si) };
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = w; si.hStdError = w;
        PROCESS_INFORMATION pi = {};
        std::vector<wchar_t> buf(cmd.begin(), cmd.end()); buf.push_back(0);
        if (CreateProcessW(nullptr, buf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            CloseHandle(w); w = nullptr;
            char b[1024]; DWORD n;
            while (ReadFile(r, b, sizeof b, &n, nullptr) && n > 0) out.append(b, n);
            WaitForSingleObject(pi.hProcess, 60000);
            CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
        } else {
            out = "ERR impossibile avviare PowerShell";
        }
        if (w) CloseHandle(w);
        CloseHandle(r);
    }
    PostMessageW(hMain, WM_APP_HOTSPOT, action == L"status", (LPARAM)new std::string(out));
    return 0;
}

// the Switch does not see the Windows hotspot on 5 GHz
static void HotspotBandTip() {
    AppendLog(L"[hotspot] l'hotspot del PC è a 5 GHz e la Switch non lo vede: disattiva e riattiva la modalità "
              L"diretta con Sorgente Switch, e l'app lo porta a 2,4 GHz.");
}

static void ToggleHotspot() {
    if (gHotspotBusy) return;
    if (!gHotspotOn) {
        const wchar_t *dev = IsSwitch() ? L"la Switch" : L"l'iPhone";
        int ok = MessageBoxW(hMain,
            (std::wstring(L"Il PC creerà una propria rete Wi-Fi (Hotspot mobile di Windows) a cui collegare ") + dev + L": "
            L"il video non passa più dal router.\n\n"
            L"• " + (IsSwitch() ? L"La Switch" : L"L'iPhone") + L" resta su Internet tramite la connessione del PC.\n"
            + (IsSwitch() ? L"• La rete viene impostata a 2,4 GHz: la Switch non vede l'hotspot di Windows a 5 GHz "
                            L"(modifica le impostazioni dell'hotspot di Windows).\n"
                          : L"• Se possibile la rete viene impostata a 5 GHz (modifica le impostazioni dell'hotspot di Windows).\n") +
            L"• Il ricevitore viene riavviato per farsi trovare sulla nuova rete.\n\nAttivare l'hotspot?").c_str(),
            L"Modalità diretta", MB_OKCANCEL | MB_ICONINFORMATION);
        if (ok != IDOK) return;
    }
    gHotspotBusy = true;
    EnableWindow(GetDlgItem(hMain, CTL_HOTSPOT), FALSE);
    SetText(CTL_HOTSPOT, gHotspotOn ? L"Spegnimento hotspot…" : L"Avvio hotspot…");
    if (HANDLE h = CreateThread(nullptr, 0, HotspotThread, (LPVOID)(gHotspotOn ? L"stop" : IsSwitch() ? L"start24" : L"start"), 0, nullptr)) CloseHandle(h);
}

static void HotspotResult(const std::string &out, bool silent) {
    gHotspotBusy = false;
    EnableWindow(GetDlgItem(hMain, CTL_HOTSPOT), TRUE);
    std::string state, ssid, pass, band, err;
    size_t p = 0;
    while (p < out.size()) {
        size_t e = out.find('\n', p);
        std::string l = out.substr(p, e == std::string::npos ? std::string::npos : e - p);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        if (l.rfind("STATE ", 0) == 0) state = l.substr(6);
        else if (l.rfind("SSID ", 0) == 0) ssid = l.substr(5);
        else if (l.rfind("PASS ", 0) == 0) pass = l.substr(5);
        else if (l.rfind("BAND ", 0) == 0) band = l.substr(5);
        else if (l.rfind("ERR ", 0) == 0) err = l.substr(4);
        else if (l.rfind("WARN ", 0) == 0) AppendLog(L"[hotspot] " + Widen(l.substr(5)));
        if (e == std::string::npos) break;
        p = e + 1;
    }
    bool wasOn = gHotspotOn;
    gHotspotOn = (state == "On");
    if (!ssid.empty()) gHotspotSsid = ssid;
    SetText(CTL_HOTSPOT, gHotspotOn ? L"Disattiva modalità diretta" : L"Modalità diretta (hotspot PC)");
    if (!band.empty()) gHotspotBand = band;
    if (silent) {  // startup check only: reflect the current state, no dialogs
        if (gHotspotOn) AppendLog(L"[hotspot] l'hotspot del PC è già attivo (rete \"" + Widen(ssid) + L"\")");
        if (gHotspotOn && IsSwitch() && band == "FiveGigahertz") HotspotBandTip();
        return;
    }
    if (!err.empty()) {
        AppendLog(L"[hotspot] errore: " + Widen(err));
        MessageBoxW(hMain, (L"Hotspot non disponibile:\n" + Widen(err)).c_str(), L"Modalità diretta", MB_ICONWARNING);
        return;
    }
    std::wstring bandName = band == "FiveGigahertz" ? L"5 GHz" : band == "TwoPointFourGigahertz" ? L"2,4 GHz" :
                            band == "SixGigahertz" ? L"6 GHz" : L"automatica";
    if (gHotspotOn) {
        AppendLog(L"[hotspot] attivo: rete \"" + Widen(ssid) + L"\", banda " + bandName);
        if (running) { AppendLog(L"[hotspot] riavvio del ricevitore sulla nuova rete…"); RestartReceiver(); }
        std::wstring how = IsSwitch()
            ? L"Sulla Switch: Impostazioni di sistema → Internet → Impostazioni Internet → \"" + Widen(ssid) +
              L"\"\nPassword: " + Widen(pass) + L"\nBanda: " + bandName +
              L"\n\nL'app trova la Switch da sola sulla nuova rete."
            : L"Sull'iPhone: Impostazioni → Wi-Fi → \"" + Widen(ssid) +
              L"\"\nPassword: " + Widen(pass) + L"\nBanda: " + bandName +
              L"\n\nPoi Centro di Controllo → Duplica schermo.";
        MessageBoxW(hMain, (L"Hotspot attivo.\n\n" + how).c_str(), L"Modalità diretta", MB_ICONINFORMATION);
    } else if (wasOn) {
        AppendLog(IsSwitch() ? L"[hotspot] disattivato: ricollega la Switch alla tua rete Wi-Fi."
                             : L"[hotspot] disattivato: ricollega l'iPhone alla tua rete Wi-Fi.");
        RestartReceiver();
    }
    UpdateNetwork(false);
}

// ------------------------------------------------------------------ window construction
static HWND Make(const wchar_t *cls, const wchar_t *text, DWORD style, int x, int y, int w, int h, int id, DWORD ex = 0) {
    HWND hw = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h),
                              hMain, (HMENU)(INT_PTR)id, hInst, nullptr);
    SendMessageW(hw, WM_SETFONT, (WPARAM)hFont, TRUE);
    return hw;
}
static void Label(const wchar_t *t, int x, int y, int w, int id = -1) { Make(L"STATIC", t, SS_LEFT, x, y + 3, w, 20, id); }
static void Group(const wchar_t *t, int x, int y, int w, int h) { Make(L"BUTTON", t, BS_GROUPBOX, x, y, w, h, -1); }
static HWND Combo(int id, int x, int y, int w, std::initializer_list<std::wstring> items) {
    HWND c = Make(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, x, y, w, 300, id);
    for (auto &s : items) SendMessageW(c, CB_ADDSTRING, 0, (LPARAM)s.c_str());
    return c;
}

#include "dlss_config.h"

static const int kClientW = 772, kClientH = 712;

static void BuildUi() {
    const int L = 12, R = 392, W = 368;
    const int D = 30;  // left column below the receiver box, moved down by its extra "source" row
    // --- receiver
    Group(L"Ricevitore", L, 8, W, 118);
    Label(L"Sorgente", L + 12, 30, 110);
    Combo(CTL_SOURCE, L + 125, 28, 230, { L"iPhone / iPad (AirPlay)", L"Nintendo Switch (CFW, via rete)" });
    Label(L"Nome sull'iPhone", L + 12, 60, 110, CTL_LBL_NAME);
    Make(L"EDIT", g.name.c_str(), ES_AUTOHSCROLL | WS_TABSTOP, L + 125, 58, 230, 24, CTL_NAME, WS_EX_CLIENTEDGE);
    Make(L"EDIT", g.nxIp.c_str(), ES_AUTOHSCROLL | WS_TABSTOP, L + 125, 58, 230, 24, CTL_NXIP, WS_EX_CLIENTEDGE);
    SendDlgItemMessageW(hMain, CTL_NXIP, EM_SETCUEBANNER, TRUE, (LPARAM)L"automatico (lascia vuoto)");
    Make(L"BUTTON", L"Richiedi PIN", BS_AUTOCHECKBOX | WS_TABSTOP, L + 12, 92, 110, 22, CTL_PIN_CHECK);
    Make(L"EDIT", g.pin.c_str(), ES_NUMBER | WS_TABSTOP, L + 125, 90, 60, 24, CTL_PIN, WS_EX_CLIENTEDGE);
    SendDlgItemMessageW(hMain, CTL_PIN, EM_LIMITTEXT, 4, 0);
    Make(L"STATIC", L"Sulla console: Atmosphère + Switch Frame Tap o NXBeam.", SS_LEFT, L + 12, 94, 345, 20, CTL_NX_HINT);

    // --- video
    Group(L"Video", L, 104 + D, W, 258);
    Label(L"Risoluzione", L + 12, 126 + D, 110);
    HWND res = Combo(CTL_RES, L + 125, 124 + D, 230, {});
    for (auto &r : kRes) SendMessageW(res, CB_ADDSTRING, 0, (LPARAM)r.label);
    Label(L"FPS massimi", L + 12, 156 + D, 110);
    Combo(CTL_FPS, L + 125, 154 + D, 230, { L"30", L"60" });
    Label(L"Codec", L + 12, 186 + D, 110);
    Combo(CTL_CODEC, L + 125, 184 + D, 230, { L"H.265 + H.264 (consigliato)", L"Solo H.264 (max 1080p)" });
    Label(L"Decodifica", L + 12, 216 + D, 110);
    Combo(CTL_ENGINE, L + 125, 214 + D, 230, { L"GPU Direct3D 12 (consigliato)", L"GPU Direct3D 11", L"CPU (software)" });
    Label(L"Adattamento", L + 12, 246 + D, 110);
    Combo(CTL_ASPECT, L + 125, 244 + D, 230, { kAspectNames[0], kAspectNames[1], kAspectNames[2] });
    Make(L"BUTTON", L"HDR 10-bit (H.265 + schermo HDR)", BS_AUTOCHECKBOX | WS_TABSTOP, L + 12, 278 + D, 250, 22, CTL_HDR);
    Make(L"BUTTON", L"DLSS 5…", BS_PUSHBUTTON | WS_TABSTOP, L + 270, 275 + D, 90, 26, CTL_DLSS);  // configurator
    Make(L"BUTTON", L"Schermo intero all'avvio", BS_AUTOCHECKBOX | WS_TABSTOP, L + 12, 304 + D, 180, 22, CTL_FULLSCREEN);
    Make(L"BUTTON", L"Statistiche sul video (F1)", BS_AUTOCHECKBOX | WS_TABSTOP, L + 192, 304 + D, 170, 22, CTL_OSD);
    Make(L"BUTTON", L"Upscaling AMD FSR 1", BS_AUTOCHECKBOX | WS_TABSTOP, L + 12, 330 + D, 180, 22, CTL_UPSCALE);
    Make(L"BUTTON", L"Frame generation FSR 3", BS_AUTOCHECKBOX | WS_TABSTOP, L + 192, 330 + D, 170, 22, CTL_FRAMEGEN);
    const int E = D + 26;  // sections below the video box

    // --- latency
    Group(L"Latenza", L, 344 + E, W, 150);
    Label(L"Modalità", L + 12, 366 + E, 110);
    Combo(CTL_LATENCY, L + 125, 364 + E, 230, { L"Ultra – ritardo minimo (giochi)", L"Sincronizzata (uso generale)", L"Fluida con buffer (film)" });
    Label(L"Buffer", L + 12, 396 + E, 110);
    HWND tb = Make(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_NOTICKS | WS_TABSTOP, L + 120, 394 + E, 180, 26, CTL_BUFFER);
    SendMessageW(tb, TBM_SETRANGE, TRUE, MAKELPARAM(5, 50));  // 50..500 ms in steps of 10
    Label(L"", L + 305, 396 + E, 55, CTL_BUFFER_VAL);
    Make(L"STATIC", L"", SS_LEFT, L + 12, 426 + E, 345, 64, CTL_LAT_HINT);

    // --- audio
    Group(L"Audio", L, 502 + E, W, 56);
    Make(L"BUTTON", L"Riproduci l'audio sul PC", BS_AUTOCHECKBOX | WS_TABSTOP, L + 12, 526 + E, 300, 22, CTL_AUDIO);

    // --- status
    Group(L"Stato", R, 8, W, 374);
    const wchar_t *names[] = { L"Stato", L"Dispositivo", L"Rete PC", L"Codec", L"Risoluzione", L"Colore", L"HDR",
                               L"Bitrate", L"FPS", L"iPhone→PC", L"Ritardo PC", L"Scartati" };
    int ids[] = { CTL_ST_STATE, CTL_ST_DEVICE, CTL_ST_NET, CTL_ST_CODEC, CTL_ST_RES, CTL_ST_COLOR, CTL_ST_HDR,
                  CTL_ST_BITRATE, CTL_ST_FPS, CTL_ST_GAP, CTL_ST_PC, CTL_ST_DROP };
    for (int i = 0; i < 12; i++) {
        Label(names[i], R + 12, 28 + i * 26, 85, ids[i] == CTL_ST_GAP ? CTL_LBL_GAP : -1);
        Label(L"—", R + 100, 28 + i * 26, 262, ids[i]);
    }
    SendDlgItemMessageW(hMain, CTL_ST_STATE, WM_SETFONT, (WPARAM)hFontBold, TRUE);
    Make(L"STATIC", L"", SS_LEFT, R + 12, 344, 345, 34, CTL_BITRATE_NOTE);

    Make(L"BUTTON", L"Avvia ricevitore", BS_DEFPUSHBUTTON | WS_TABSTOP, R, 390, 180, 40, CTL_START);
    Make(L"BUTTON", L"Ferma", BS_PUSHBUTTON | WS_TABSTOP, R + 188, 390, 180, 40, CTL_STOP);
    Make(L"BUTTON", L"Sblocca firewall", BS_PUSHBUTTON | WS_TABSTOP, R, 436, 140, 30, CTL_FIREWALL);
    Make(L"BUTTON", L"Modalità diretta (hotspot PC)", BS_PUSHBUTTON | WS_TABSTOP, R + 148, 436, 220, 30, CTL_HOTSPOT);
    Make(L"STATIC", L"", SS_LEFT, R, 476, 368, 112, CTL_HELP);

    // --- log
    hLog = Make(L"EDIT", L"", ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL, L, 624, 748, 80, CTL_LOG, WS_EX_CLIENTEDGE);

    // apply settings
    Check(CTL_PIN_CHECK, g.usePin);
    ComboSet(CTL_RES, g.res);
    ComboSet(CTL_FPS, g.fps);
    ComboSet(CTL_CODEC, g.codec);
    ComboSet(CTL_ENGINE, g.engine);
    ComboSet(CTL_ASPECT, g.aspect);
    Check(CTL_HDR, g.hdr);
    Check(CTL_UPSCALE, g.upscale);
    Check(CTL_FRAMEGEN, g.framegen);
    Check(CTL_FULLSCREEN, g.fullscreen);
    Check(CTL_OSD, g.osd);
    ComboSet(CTL_LATENCY, g.latency);
    SendMessageW(tb, TBM_SETPOS, TRUE, g.bufferMs / 10);
    Check(CTL_AUDIO, g.audio);
    ComboSet(CTL_SOURCE, g.source);
    SetSettingsEnabled(true);
    ApplySourceUi();
    ResetStatus(L"Fermo");
    std::wstring dl = dlss::Summary();
    if (!dl.empty()) AppendLog(dl);
}

// ------------------------------------------------------------------ window proc
static LRESULT CALLBACK WndProc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_COMMAND: {
        int id = LOWORD(wp), code = HIWORD(wp);
        if (id == CTL_START) { if (!running) StartReceiver(); }
        else if (id == CTL_STOP) StopReceiver();
        else if (id == CTL_FIREWALL) OpenFirewall();
        else if (id == CTL_HOTSPOT) ToggleHotspot();
        else if (id == CTL_DLSS) dlss::Open();
        else if (id == CTL_FULLSCREEN && running) {
            Check(CTL_FULLSCREEN, !Checked(CTL_FULLSCREEN));  // undo the auto-check: it's a live toggle now
            SendCmd("prop fullscreen toggle");
        }
        else if (id == CTL_OSD) SetOsd(Checked(CTL_OSD));
        else if (id == CTL_ASPECT && code == CBN_SELCHANGE) SetAspect(ComboSel(CTL_ASPECT));
        else if (id == CTL_SOURCE && code == CBN_SELCHANGE) ApplySourceUi();
        else if ((code == CBN_SELCHANGE) || id == CTL_PIN_CHECK || id == CTL_HDR || id == CTL_UPSCALE || id == CTL_FRAMEGEN)
            UpdateDependentControls();
        return 0;
    }
    case WM_HSCROLL:
        UpdateDependentControls();
        return 0;
    case WM_TIMER:
        if (wp == NET_TIMER && running) UpdateNetwork(false);
        if (wp == VIDEO_TIMER && running) {
            if (g.aspect == 1) ApplyAspect(false);  // window resized / fullscreen toggled
            if (OsdWanted() || IsWindowVisible(hOsd)) UpdateOsd();  // also hides it when an F3/F4 flash ends
        }
        return 0;
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        SetBkMode(dc, TRANSPARENT);
        if ((HWND)lp == hLog) { SetBkColor(dc, GetSysColor(COLOR_WINDOW)); return (LRESULT)GetSysColorBrush(COLOR_WINDOW); }
        return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
    }
    case WM_APP_LINE: {
        std::string *s = (std::string *)lp;
        HandleLine(*s);
        delete s;
        return 0;
    }
    case WM_APP_HOTKEY:
        HandleHotkey((DWORD)wp);
        return 0;
    case WM_APP_HOTSPOT: {
        std::string *s = (std::string *)lp;
        HotspotResult(*s, wp != 0);
        delete s;
        return 0;
    }
    case WM_APP_EXIT: {
        DWORD code = 0;
        GetExitCodeProcess(child.hProcess, &code);
        CloseHandle(child.hProcess); CloseHandle(child.hThread);
        CloseHandle(hReadPipe); hReadPipe = nullptr;
        if (hCmdPipe) { CloseHandle(hCmdPipe); hCmdPipe = nullptr; }
        child = {};
        running = false;
        gLastLocalIp.clear();
        KillTimer(hMain, NET_TIMER);
        KillTimer(hMain, VIDEO_TIMER);
        ShowWindow(hOsd, SW_HIDE);
        SetSettingsEnabled(true);
        Check(CTL_FULLSCREEN, g.fullscreen);
        ResetStatus(L"Fermo");
        AppendLog(L"Ricevitore fermato (codice " + std::to_wstring((long)code) + L").");
        if (gRestartPending) { gRestartPending = false; StartReceiver(); }
        return 0;
    }
    case WM_CLOSE:
        gRestartPending = false;
        ReadUi();
        SaveSettings();
        if (running && child.hProcess) {
            // let uxplay quit on its own (mDNS goodbye: the iPhone stops listing this PC at once) before
            // the job object kills it with this app: up to 2 s, with the window already hidden
            HANDLE proc = child.hProcess;
            StopReceiver();
            ShowWindow(hw, SW_HIDE);
            ShowWindow(hOsd, SW_HIDE);
            if (gKbHook) { UnhookWindowsHookEx(gKbHook); gKbHook = nullptr; }  // don't delay keys while waiting
            WaitForSingleObject(proc, 2000);
        }
        DestroyWindow(hw);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hw, msg, wp, lp);
}

// ------------------------------------------------------------------ entry
int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, PWSTR, int show) {
    hInst = hi;

    // elevated helper started by the Firewall button: add the rule for uxplay.exe next to this program and exit
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool firewallHelper = argv && argc == 2 && wcscmp(argv[1], L"--firewall") == 0;
    if (argv) LocalFree(argv);
    if (firewallHelper) {
        wchar_t self[MAX_PATH];
        DWORD n = GetModuleFileNameW(nullptr, self, MAX_PATH);
        std::wstring dir(self, n);
        dir = dir.substr(0, dir.find_last_of(L"\\/"));
        HRESULT hr = AddFirewallRule(dir + L"\\uxplay.exe");
        return SUCCEEDED(hr) ? 0 : (int)hr;
    }

    // one instance only: a second launch brings the existing window to the front
    HANDLE single = CreateMutexW(nullptr, TRUE, L"InfiniteMirror-single-instance");
    if (single && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = FindWindowW(L"InfiniteMirrorWindow", nullptr);
        if (other) { ShowWindow(other, SW_RESTORE); SetForegroundWindow(other); }
        return 0;
    }

    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_STANDARD_CLASSES | ICC_BAR_CLASSES };
    InitCommonControlsEx(&icc);

    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    exeDir = path;
    exeDir = exeDir.substr(0, exeDir.find_last_of(L"\\/"));
    PWSTR appdata = nullptr;
    SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &appdata);
    dataDir = std::wstring(appdata) + L"\\InfiniteMirror";
    std::wstring oldDataDir = std::wstring(appdata) + L"\\AirPlayPC";  // name used by earlier versions
    CoTaskMemFree(appdata);
    if (CreateDirectoryW(dataDir.c_str(), nullptr)) {
        // first start under the new name: keep settings, receiver identity (no re-pairing) and PIN registrations
        for (const wchar_t *f : { L"\\settings.ini", L"\\identity.pem", L"\\register.txt" })
            CopyFileW((oldDataDir + f).c_str(), (dataDir + f).c_str(), TRUE);
    }
    iniPath = dataDir + L"\\settings.ini";

    // resolution choices: first = this screen
    static std::wstring native;
    int sw, sh;
    {
        HDC dc = GetDC(nullptr);
        sw = GetDeviceCaps(dc, DESKTOPHORZRES); sh = GetDeviceCaps(dc, DESKTOPVERTRES);
        dpi = GetDeviceCaps(dc, LOGPIXELSY);
        ReleaseDC(nullptr, dc);
    }
    native = L"Come questo schermo (" + std::to_wstring(sw) + L" x " + std::to_wstring(sh) + L")";
    kRes = { { sw, sh, native.c_str() },
             { 1920, 1080, L"1920 x 1080 (Full HD)" },
             { 1280, 720, L"1280 x 720 (HD, più reattivo)" },
             { 2560, 1440, L"2560 x 1440 (QHD, serve H.265)" },
             { 3840, 2160, L"3840 x 2160 (4K, serve H.265)" } };
    LoadSettings();

    // kill the receiver if this app dies, whatever the reason
    hJob = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION jl = {};
    jl.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &jl, sizeof(jl));

    NONCLIENTMETRICSW ncm = { sizeof(ncm) };
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);
    hFont = CreateFontIndirectW(&ncm.lfMessageFont);
    ncm.lfMessageFont.lfWeight = FW_BOLD;
    hFontBold = CreateFontIndirectW(&ncm.lfMessageFont);
    hFontOsd = CreateFontW(-S(15), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY,
                           FIXED_PITCH, L"Consolas");

    WNDCLASSEXW wc = { sizeof(wc) };
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hi;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"InfiniteMirrorWindow";
    wc.hIcon = LoadIconW(hi, MAKEINTRESOURCEW(1));
    wc.hIconSm = wc.hIcon;
    RegisterClassExW(&wc);

    // statistics overlay: semi-transparent, always on top, ignores the mouse, never takes focus
    WNDCLASSEXW oc = { sizeof(oc) };
    oc.lpfnWndProc = OsdProc;
    oc.hInstance = hi;
    oc.lpszClassName = L"InfiniteMirrorOsd";
    RegisterClassExW(&oc);
    hOsd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                           oc.lpszClassName, L"", WS_POPUP, 0, 0, S(360), S(196), nullptr, nullptr, hi, nullptr);
    SetLayeredWindowAttributes(hOsd, 0, 200, LWA_ALPHA);

    RECT rc = { 0, 0, S(kClientW), S(kClientH) };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&rc, style, FALSE);
    hMain = CreateWindowExW(0, wc.lpszClassName, L"Infinite Mirror — iPhone e Nintendo Switch su Windows", style,
                            CW_USEDEFAULT, CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top,
                            nullptr, nullptr, hi, nullptr);
    BuildUi();
    ShowWindow(hMain, show);
    gKbHook = SetWindowsHookExW(WH_KEYBOARD_LL, KeyboardHook, hi, 0);
    if (!gKbHook) AppendLog(L"Attenzione: scorciatoie da tastiera non disponibili (errore " + std::to_wstring(GetLastError()) + L")");
    gHotspotBusy = true;  // read the current hotspot state in the background
    if (HANDLE h = CreateThread(nullptr, 0, HotspotThread, (LPVOID)L"status", 0, nullptr)) CloseHandle(h);

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0)) {
        if (!IsDialogMessageW(hMain, &m)) { TranslateMessage(&m); DispatchMessageW(&m); }
    }
    return 0;
}
