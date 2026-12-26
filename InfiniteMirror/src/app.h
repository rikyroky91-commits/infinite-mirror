// Infinite Mirror - Windows front-end: what the parts share.
//
//   main.cpp       start-up            ui.cpp         main window
//   settings.cpp   saved settings      util.cpp       strings, controls, log, running programs
//   receiver.cpp   starts and stops uxplay.exe        reports.cpp   reads what it says ("@@" lines)
//   overlay.cpp    video window: fit, statistics, shortcuts
//   network.cpp    Wi-Fi / cable diagnostics          hotspot.cpp   direct mode      firewall.cpp
//   android.cpp    choosing and pairing phones        dlss.cpp      DLSS 5 file and test
//   switch.cpp     picture quality of the Switch      usbdriver.cpp   its USB driver
//
// Everything runs on the main window's thread; other threads only post messages (WM_APP_*) to it.
#pragma once

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <commctrl.h>
#include <string>
#include <vector>

enum {
    CTL_NAME = 100, CTL_PIN_CHECK, CTL_PIN, CTL_RES, CTL_FPS, CTL_CODEC, CTL_ENGINE,
    CTL_HDR, CTL_FULLSCREEN, CTL_LATENCY, CTL_BUFFER, CTL_BUFFER_VAL, CTL_LAT_HINT,
    CTL_AUDIO, CTL_START, CTL_STOP, CTL_FIREWALL, CTL_LOG,
    CTL_ST_STATE, CTL_ST_DEVICE, CTL_ST_CODEC, CTL_ST_RES, CTL_ST_COLOR, CTL_ST_HDR,
    CTL_ST_BITRATE, CTL_ST_FPS, CTL_ST_NET, CTL_ST_GAP, CTL_ST_DROP, CTL_ST_PC,
    CTL_ASPECT, CTL_OSD, CTL_HOTSPOT,
    CTL_SOURCE, CTL_NXIP, CTL_LBL_NAME, CTL_NX_HINT, CTL_LBL_GAP, CTL_BITRATE_NOTE, CTL_HELP,
    CTL_UPSCALE, CTL_FRAMEGEN, CTL_NEURAL, CTL_DLSS,
    CTL_INPUT, CTL_PHONE, CTL_PHONES, CTL_LBL_MODE, CTL_ANDROID_MODE,
    CTL_NX_QUALITY, CTL_NX_LINK,
    CTL_TO_HDR
};
enum {
    WM_APP_LINE = WM_APP + 1,      // lp = new std::string: one line from the receiver
    WM_APP_EXIT,                   // the receiver has ended
    WM_APP_HOTSPOT,                // wp = silent, lp = new std::string: output of the hotspot script
    WM_APP_HOTKEY,                 // wp = virtual key
    WM_APP_TASK                    // dialogs: a background task has ended, lp = new std::string
};

enum { SRC_IPHONE, SRC_SWITCH, SRC_ANDROID };
enum { LAT_ULTRA, LAT_SYNCED, LAT_SMOOTH };
enum { ENGINE_D3D12, ENGINE_D3D11, ENGINE_CPU };

enum { NX_ANY = 0, NX_USB = 1, NX_NETWORK = 2 };       // how the Switch is connected
struct Settings {
    std::wstring name = L"Infinite Mirror";
    bool usePin = false;
    std::wstring pin = L"1234";
    int res = 1;                  // index in kRes
    int fps = 1;                  // 0 = 30, 1 = 60
    int codec = 0;                // 0 = H.265+H.264, 1 = H.264 only
    int engine = ENGINE_D3D12;
    bool hdr = false;
    bool upscale = false;         // RTX Video Super Resolution or AMD FSR 1, when the picture is shown bigger than it arrives
    bool rtx = true;              // settings.ini only: false = always FSR 1
    bool framegen = false;        // frame generation (x2)
    bool toHdr = false;           // SDR to HDR: RTX Video HDR or our own converter, on a screen with HDR switched on
    int sharpness = 2;            // of the upscaled picture: 0 = none, 1 light, 2 medium, 3 strong (F8)
    bool neural = false;          // DLSS 5 Neural Rendering, with the user's own file
    int neuralIntensity = 100;    // settings.ini only: per cent, 0-200
    std::wstring neuralTrusted;   // SHA-256 of the unofficial file the user agreed to run
    bool fullscreen = false;
    int aspect = 0;               // 0 = fit (black bars), 1 = fill (crop), 2 = stretch
    bool osd = false;             // statistics drawn over the video
    int latency = LAT_SYNCED;
    int bufferMs = 200;
    bool audio = true;
    bool input = false;           // the PC's mouse and keyboard control the phone
    int source = SRC_IPHONE;
    int nxLink = NX_ANY;
    std::wstring nxIp;            // Switch address typed by the user; empty = find it automatically
    std::wstring nxLast;          // address where the Switch was found last time (tried first)
    std::wstring androidDevice;   // phone chosen by the user; empty = the first one found
    std::wstring androidLast;     // the last one used (tried first)
    int androidMode = 0;          // 0 = mirror, 1 = wireless desktop (Samsung DeX)
    bool androidScreenOff = false;
};

struct ResOption { int w, h; std::wstring label; };

// ---- main.cpp
extern Settings g;
extern std::vector<ResOption> kRes;            // filled at start-up (first entry = this screen)
extern HINSTANCE hInst;
extern HWND hMain, hLog, hOsd;
extern HFONT hFont, hFontBold, hFontOsd;
extern int dpi;
extern std::wstring exeDir, dataDir, iniPath;
inline int S(int v) { return MulDiv(v, dpi, 96); }
inline bool IsSwitch() { return g.source == SRC_SWITCH; }
inline bool IsAndroid() { return g.source == SRC_ANDROID; }

// ---- util.cpp
std::wstring Widen(const std::string &s);
std::string Narrow(const std::wstring &w);
std::wstring Trim(const std::wstring &s);
std::wstring Format(const wchar_t *f, ...);    // up to 511 characters
std::wstring GetText(int id);
void SetText(int id, const std::wstring &s);
bool Checked(int id);
void Check(int id, bool v);
int ComboSel(int id);
void ComboSet(int id, int i);
void Enable(int id, bool v);
void Show(int id, bool v);
bool FileExists(const std::wstring &path);
std::wstring Quote(const std::wstring &arg);
void AppendLog(const std::wstring &line);
void OpenLogFile();
void LogRaw(const std::string &line);          // to the file only
void RunThread(LPTHREAD_START_ROUTINE f, void *param);
// Runs a program without a window and waits; returns its output (stdout + stderr). code = exit code, -1 = not
// started or too slow. For threads other than the window's.
std::string RunProgram(const std::wstring &cmd, int timeoutMs, int *code = nullptr);

// ---- settings.cpp
void LoadSettings();
void SaveSettings();

// ---- ui.cpp
extern const int kClientW, kClientH;
extern const wchar_t *kAspectNames[3];
void BuildUi();
LRESULT CALLBACK WndProc(HWND hw, UINT msg, WPARAM wp, LPARAM lp);
HWND MakeIn(HWND parent, const wchar_t *cls, const wchar_t *text, DWORD style, int x, int y, int w, int h, int id, DWORD ex = 0);
HWND OpenDialog(const wchar_t *cls, WNDPROC proc, const wchar_t *title, int w, int h);  // modal: disables the main window
void CloseDialog(HWND hw);
void ReadUi();
void UpdateDependentControls();
void SetSettingsEnabled(bool enable);
void ResetStatus(const wchar_t *state);
const wchar_t *WaitingText();
void ShowPhoneChoice();                        // after a change of g.androidDevice

// ---- receiver.cpp
extern HANDLE hJob;                            // everything in it ends with this program
extern bool running;
DWORD ReceiverPid();
void StartReceiver();
void StopReceiver();
void RestartReceiver();                        // if it is running
void ReceiverExited();                         // WM_APP_EXIT
void CloseReceiver();                          // this program is closing: waits for it up to 2 s
void SendCmd(const std::string &cmd);          // one command line to the receiver
bool OwnSink();                                // the running receiver uses our own video window (FSR, DLSS)

// ---- reports.cpp
struct Live {                                  // state of the running receiver, reset at every start and disconnection
    int videoW = 0, videoH = 0;                // size of the stream
    bool connected = false;                    // Android: a phone is there
    bool usb = false;                          // Switch: on the cable
    bool hidConnected = false;                 // iPhone: it uses our Bluetooth keyboard and mouse
    bool fgActive = false;
    int fgOut = 0;                             // frames shown per second while generating (0 = not measured)
    int seconds = 0;                           // since the first picture
    double qp = 0;                             // Android: how coarsely the last second was coded; 0 = not known
    int drawnW = 0, drawnH = 0;                // Switch: the game's own picture, while the console's enlargement is undone
    int fgSlowSeconds = 0;                     // seconds in a row with generation on and real frames being dropped
    ULONGLONG settling = 0;                    // an effect has just been switched: until then lost frames mean nothing
    bool neuralStarting = false;               // the DLSS 5 file is being loaded: if the receiver dies now, it was that
    std::string localIp;                       // PC address the iPhone connected to
};
extern Live live;
extern std::wstring gUpState, gFgState, gHdrState, gNrState;      // shown in the on-screen statistics
void HandleLine(const std::string &line);
void NewSession();                             // a receiver is being started

// ---- overlay.cpp
HWND FindVideoWindow();
void ApplyAspect(bool force);
void SetAspect(int a);
void SetOsd(bool on);
void SetOsdStats(const std::wstring &text);    // empty = none
void RefreshOsd();
void UpdateOsd();
bool OsdWanted();
extern const wchar_t *const kSharpness[4];      // what g.sharpness means to the core
void CreateOsd();
void InstallShortcuts();
void RemoveShortcuts();
void HandleHotkey(DWORD vk);
void SetInput(bool on);                        // the PC's mouse and keyboard on the phone

// ---- network.cpp
void UpdateNetwork(bool log);
std::string FindHotspotIPv4();
bool IsHotspotAddress(std::string ip);

// ---- hotspot.cpp
extern bool gHotspotOn;
extern std::string gHotspotSsid, gHotspotIp;
void ReadHotspotState();                       // at start-up, in the background
void ToggleHotspot();
void HotspotResult(const std::string &out, bool silent);
void HotspotSourceChanged();

// ---- firewall.cpp
HRESULT AddFirewallRule(const std::wstring &program);
void OpenFirewall();

// ---- android.cpp
namespace android {
void Open();
std::wstring Adb();                            // full path of adb.exe, "" if missing
std::wstring Options();                        // for "-android"
}

// ---- switch.cpp
namespace nx {
void Open();
void Reset();                                  // a new connection
void NewSession();
void OnGame();                                 // the console starts on another game
std::wstring SizeText();                       // "1280 x 720  ·  il gioco disegna 1600 x 900"
void EverySecond();
void OnUnscale(const std::string &rest);       // "@@UNSCALE": the console's enlargement is being undone, or was not one
const wchar_t *QualityName(double qp);
std::wstring QpText();                         // "  ·  qualità alta (QP 20)", "" = unknown
void OnReport(const char *setting, const char *logLine);  // "@@NXINI", "@@NXLOG"; both null = the end
}

// ---- usbdriver.cpp
HRESULT InstallSwitchDriver();                 // needs elevation
void OfferSwitchDriver();

// ---- dlss.cpp
namespace dlss {
void Open();
std::wstring InstalledPath();
std::wstring Summary();                        // for the log at start-up, "" = no file
// may the chosen file be used? Asks once for a file that NVIDIA has not signed. ask = false: only look.
bool Allowed(HWND owner, bool ask);
std::wstring Explain(const std::string &step, const std::string &code, const std::string &why);  // "@@NR failed"
}
