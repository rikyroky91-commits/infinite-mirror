// Infinite Mirror - picture quality of the Nintendo Switch. The console decides it: Switch Frame Tap codes H.264 with a
// fixed quantiser (QP) instead of a bitrate, and makes it coarser by itself when the network does not keep up. No
// message from the PC changes that; its settings file on the SD card does. Here: what it is doing now and why, from the
// report the module sends on request (0.7.24 and later), and a window that writes the file. The stream itself does not tell
// the quantiser: the headers of its pictures always say 24, and the encoder departs from it block by block.
#include "app.h"
#include "nx_config.h"
#include <algorithm>

namespace nx {

static std::string settings;                   // the console's own, "" = not known
static std::vector<std::string> logLines;      // what its log says about size and quality
static enum { IDLE, WAITING, DONE } report;    // since the console connected
static int askedAt;                            // live.seconds
static bool silent;                            // it did not answer: an older module
static std::wstring explained;                 // what was last said about 720p
static const int kSettle = 3;                  // seconds: the console first settles on a size
static int askAt = kSettle;                    // live.seconds
static int askedW, askedH;                     // the size of the video the report is about
static int again;                              // times it was asked once more because the picture did not match
static HWND dlg = nullptr;

enum { ID_NOW = 1, ID_QP, ID_QP_TEXT, ID_CAP, ID_SCALE, ID_SD, ID_COPY, ID_RESULT, ID_CLOSE };
static const int kW = 600, kH = 500;
static const wchar_t *kFiles[] = { L"config\\switch-frame-tap\\config.ini", L"NXBeam\\console-settings\\config.ini" };

const wchar_t *QualityName(double qp) {
    return qp < 19 ? L"altissima" : qp < 24 ? L"alta" : qp < 28.5 ? L"media" : qp < 33 ? L"bassa" : qp < 39 ? L"molto bassa" : L"pessima";
}

void Reset() {
    settings.clear();
    logLines.clear();
    report = IDLE;
    silent = false;
    askedAt = askedW = askedH = again = 0;
    askAt = kSettle;
}

static void Ask() {
    settings.clear();
    logLines.clear();
    report = WAITING;
    silent = false;
    askedAt = live.seconds;
    SendCmd("report");
}

void NewSession() {
    Reset();
    explained.clear();
}

void OnGame() {
    report = IDLE;
    again = 0;
    askAt = live.seconds + kSettle;
}

static bool Low() { return live.videoH > 0 && live.videoH <= 720; }

// why the picture is 720p, and what to do
static std::wstring Why720() {
    const std::wstring app = L"sulla console: app Switch Frame Tap → Picture → ";
    int w, h;
    const nxcfg::Why why = nxcfg::Why720(settings, logLines, w, h);
    if (why == nxcfg::CAPPED) return L"la console è impostata per non superare 720p. Rimedio " + app + L"Maximum resolution → 1080p.";
    if (why == nxcfg::NO_MEMORY) return L"il gioco disegna più di 720p ma alla cattura manca memoria: riavvia il gioco.";
    if (why == nxcfg::DRAWS_LESS)
        return (w ? Format(L"il gioco disegna a %dx%d, non a 1080p", w, h) : std::wstring(L"il gioco disegna meno di 1080p (per esempio 1600x900)")) +
               L", e la console in quel caso manda 720p. ReverseNX e overclock non lo cambiano. Rimedio " + app +
               L"Scale other docked sizes up to 1080p → acceso.";
    if (live.usb)
        return L"con il cavo la console è in modalità portatile, e lì i giochi disegnano a 720p. Per il 1080p serve ReverseNX-RT su Docked per "
               L"questo gioco: salva, poi chiudi e riapri il gioco (serve SaltyNX attivo).";
    if (why == nxcfg::HANDHELD)
        return L"il gioco disegna l'immagine della modalità portatile: ReverseNX qui non sta avendo effetto. Mettilo su Docked per questo gioco, "
               L"salva, poi chiudi e riapri il gioco (serve SaltyNX attivo). Con la console nel dock non serve ReverseNX.";
    return L"il gioco disegna l'immagine della modalità portatile, oppure una dimensione diversa da 1080p. Nel dock il 1080p è automatico; in "
           L"portatile serve ReverseNX-RT su Docked, poi chiudi e riapri il gioco. Se resta a 720p, " + app +
           L"Maximum resolution → 1080p e Scale other docked sizes up to 1080p → acceso.";
}

// the same in a few words, next to the size
std::wstring SizeText() {
    std::wstring size = Format(L"%d x %d", live.videoW, live.videoH);
    if (!IsSwitch()) return size;
    if (live.drawnW) return size + Format(L"  ·  il gioco disegna %d x %d", live.drawnW, live.drawnH);
    if (!Low() || report != DONE) return size;
    int w, h;
    switch (nxcfg::Why720(settings, logLines, w, h)) {
    case nxcfg::CAPPED: return size + L"  ·  limite impostato sulla console";
    case nxcfg::HANDHELD: return size + L"  ·  il gioco è in modalità portatile";
    case nxcfg::DRAWS_LESS: return size + (w ? Format(L"  ·  il gioco disegna %d x %d", w, h) : L"  ·  il gioco disegna meno di 1080p");
    case nxcfg::NO_MEMORY: return size + L"  ·  memoria insufficiente, riavvia il gioco";
    default: return size;
    }
}

// what the video window found in the picture itself
void OnUnscale(const std::string &rest) {
    int w = 0, h = 0;
    live.drawnW = live.drawnH = 0;
    if (sscanf(rest.c_str(), "on %*dx%*d %dx%d", &w, &h) == 2) {
        live.drawnW = w;
        live.drawnH = h;
        std::wstring text = Format(L"il gioco disegna a %dx%d e la console lo ingrandisce a 1080p, sfocandolo: qui l'immagine torna quella del gioco, "
                                   L"e l'upscaling parte da lì.", w, h);
        if (w <= 1280 && live.usb) text += L" È la misura della modalità portatile: se il gioco nel dock disegna di più, serve ReverseNX-RT su Docked "
                                           L"per questo gioco (salva, poi chiudi e riapri il gioco).";
        if (text != explained) AppendLog(L"[Switch] " + (explained = text));
    } else if (!rest.compare(0, 8, "mismatch") && again < 3) {
        again++;                               // the game changed size, perhaps: ask what it draws now
        report = IDLE;
        askAt = live.seconds + kSettle;
    }
    SetText(CTL_ST_RES, SizeText());
}

static void Refresh();

// the answer is complete
static void Conclude() {
    report = DONE;
    int w = 0, h = 0;
    if (!Low() && OwnSink())
        SendCmd(nxcfg::Enlarged(settings, logLines, w, h) ? "prop drawn-size " + std::to_string(w) + "x" + std::to_string(h) : "prop drawn-size 0x0");
}

// once a second while the console sends
void EverySecond() {
    if (live.videoW != askedW || live.videoH != askedH) {      // another game, or docked and undocked
        askedW = live.videoW;
        askedH = live.videoH;
        report = IDLE;
        again = 0;
        askAt = live.seconds + kSettle;
        live.drawnW = live.drawnH = 0;
        explained.clear();
    }
    if (report == WAITING && live.seconds - askedAt >= 5) {
        report = DONE;
        silent = true;
    }
    if (Low() && report == DONE && explained != Why720()) {
        explained = Why720();
        for (auto &l : logLines) AppendLog(L"[console] " + Widen(l));
        AppendLog(L"[Switch] video a 720p: " + explained);
    }
    SetText(CTL_ST_RES, SizeText());
    if (report == IDLE && live.videoH && live.seconds >= askAt) Ask();
    Refresh();
}

static int Qp() {
    return settings.empty() ? 0 : std::max(nxcfg::Qp(settings), nxcfg::QpNow(logLines));
}

std::wstring QpText() {
    return Qp() ? Format(L"  ·  qualità %ls (QP %d)", QualityName(Qp()), Qp()) : L"";
}

void OnReport(const char *setting, const char *logLine) {
    if (setting) settings += std::string(setting) + "\n";
    else if (logLine) logLines.push_back(logLine);
    else {
        Conclude();
        if (dlg && !settings.empty()) {
            SendDlgItemMessageW(dlg, ID_QP, TBM_SETPOS, TRUE, nxcfg::Qp(settings));
            CheckDlgButton(dlg, ID_CAP, nxcfg::Get(settings, "max_resolution") == "720" ? BST_CHECKED : BST_UNCHECKED);
        }
        Refresh();
    }
}

// ------------------------------------------------------------------ the window
static void Set(int id, const std::wstring &s) { SetDlgItemTextW(dlg, id, s.c_str()); }
// only when it changes: no flicker
static void Update(int id, const std::wstring &s) {
    wchar_t old[1024] = L"";
    GetDlgItemTextW(dlg, id, old, 1024);
    if (s != old) Set(id, s);
}
static int ChosenQp() { return (int)SendDlgItemMessageW(dlg, ID_QP, TBM_GETPOS, 0, 0); }

static std::string Apply(std::string ini) {
    const int qp = ChosenQp();
    // the nearest level too: it is what remains if the console's own app rewrites the file
    ini = nxcfg::Set(ini, "quality", qp <= 21 ? "high" : qp <= 25 ? "medium" : "low");
    ini = nxcfg::Set(ini, "qp", std::to_string(qp));
    ini = nxcfg::Set(ini, "max_resolution", IsDlgButtonChecked(dlg, ID_CAP) == BST_CHECKED ? "720" : "1080");
    return nxcfg::Set(ini, "scale_to_1080", IsDlgButtonChecked(dlg, ID_SCALE) == BST_CHECKED ? "1" : "0");
}

static void Refresh() {
    if (!dlg) return;
    std::wstring now;
    if (!running || !live.videoH) now = L"Avvia la Switch e un gioco: qui compaiono qualità e impostazioni reali della console.";
    else {
        now = Format(L"Arriva %d x %d", live.videoW, live.videoH) + QpText() + L". ";
        if (!settings.empty())
            now += Format(L"Sulla console: QP %d, massimo %ls, ingrandimento a 1080p %ls. ", nxcfg::Qp(settings),
                          nxcfg::Get(settings, "max_resolution") == "720" ? L"720p" : L"1080p",
                          nxcfg::Get(settings, "scale_to_1080") == "1" ? L"acceso" : L"spento");
        else if (silent) now += L"La console non dice le sue impostazioni (serve Switch Frame Tap 0.7.24 o successivo). ";
        if (live.videoH <= 720 && report == DONE) now += L"\nPerché 720p: " + Why720();
        else if (live.drawnW) now += Format(L"\nIl gioco disegna a %dx%d: l'ingrandimento della console viene annullato e lo rifà il PC, meglio.", live.drawnW, live.drawnH);
    }
    Update(ID_NOW, now);
    const int qp = ChosenQp();
    const bool cap = IsDlgButtonChecked(dlg, ID_CAP) == BST_CHECKED;
    std::wstring text = Format(L"QP %d, qualità %ls: circa %.0f Mbit/s in un gioco veloce a %ls60.", qp, QualityName(qp),
                               nxcfg::Mbps(qp, !cap), cap ? L"720p" : L"1080p");
    const bool usb = live.usb || g.nxLink == NX_USB;
    if (nxcfg::Mbps(qp, !cap) > (usb ? 260 : 45))
        text += usb ? L" È vicino al limite del cavo USB." : L" Di solito è troppo per il Wi-Fi della console: meglio il cavo USB, o un adattatore LAN nel dock.";
    Update(ID_QP_TEXT, text);
    EnableWindow(GetDlgItem(dlg, ID_SCALE), !cap);
}

static bool ReadAll(const std::wstring &path, std::string &out) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    char buf[65536];
    DWORD n = 0;
    bool ok = GetFileSize(f, nullptr) < sizeof buf && ReadFile(f, buf, sizeof buf, &n, nullptr);
    CloseHandle(f);
    if (ok) out.assign(buf, n);
    return ok;
}

static bool WriteAll(const std::wstring &path, const std::string &data) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0;
    bool ok = WriteFile(f, data.data(), (DWORD)data.size(), &n, nullptr) && n == data.size() && FlushFileBuffers(f);
    CloseHandle(f);
    return ok;
}

// the settings file on whichever drive is the console's SD card
static std::wstring FindCard() {
    wchar_t forced[MAX_PATH];                  // for tests: a folder that stands for the card
    if (GetEnvironmentVariableW(L"INFINITE_MIRROR_SD", forced, MAX_PATH))
        for (auto f : kFiles) if (FileExists(std::wstring(forced) + L"\\" + f)) return std::wstring(forced) + L"\\" + f;
    const DWORD drives = GetLogicalDrives();
    for (int i = 0; i < 26; i++) {
        if (!(drives & (1u << i))) continue;
        std::wstring root = std::wstring(1, (wchar_t)(L'A' + i)) + L":\\";
        const UINT type = GetDriveTypeW(root.c_str());
        if (type != DRIVE_REMOVABLE && type != DRIVE_FIXED) continue;
        for (auto f : kFiles) if (FileExists(root + f)) return root + f;
    }
    return L"";
}

static void WriteCard() {
    const std::wstring path = FindCard();
    if (path.empty()) {
        Set(ID_RESULT, L"Non vedo la scheda SD della console. A console spenta mettila nel lettore del PC, oppure usa Hekate → Tools → USB Tools → "
                       L"SD Card con il cavo USB; poi ripremi il pulsante.");
        return;
    }
    std::string before, check;
    if (!ReadAll(path, before)) { Set(ID_RESULT, L"Non riesco a leggere " + path); return; }
    const std::string after = Apply(before);
    if (!CopyFileW(path.c_str(), (path + L".bak").c_str(), FALSE) || !WriteAll(path, after) || !ReadAll(path, check) || check != after) {
        Set(ID_RESULT, L"Scrittura non riuscita su " + path + L" (scheda protetta?). L'originale è in config.ini.bak.");
        return;
    }
    Set(ID_RESULT, L"Scritto in " + path + L"\nEspelli la scheda, rimettila e avvia la console. L'originale è accanto, in config.ini.bak.");
    AppendLog(Format(L"[Switch] impostazioni scritte sulla scheda SD: QP %d", ChosenQp()));
}

static void CopyLines() {
    std::wstring text;
    for (char c : Apply("")) text += c == '\n' ? L"\r\n" : std::wstring(1, (wchar_t)c);
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    bool ok = false;
    if (mem) {
        memcpy(GlobalLock(mem), text.c_str(), bytes);
        GlobalUnlock(mem);
        if (OpenClipboard(dlg)) {
            EmptyClipboard();
            ok = SetClipboardData(CF_UNICODETEXT, mem) != nullptr;
            CloseClipboard();
        }
        if (!ok) GlobalFree(mem);
    }
    Set(ID_RESULT, ok ? L"Copiate. Sostituisci con queste le righe con lo stesso nome in config/switch-frame-tap/config.ini sulla scheda (via FTP o MTP), "
                        L"poi riavvia la console." : L"Gli Appunti sono occupati da un altro programma: riprova.");
}

static void Build() {
    auto text = [](const wchar_t *t, int x, int y, int w, int h, int id = -1) { MakeIn(dlg, L"STATIC", t, SS_LEFT, x, y, w, h, id); };
    auto button = [](const wchar_t *t, int x, int y, int w, int id) { MakeIn(dlg, L"BUTTON", t, BS_PUSHBUTTON | WS_TABSTOP, x, y, w, 28, id); };
    auto group = [](const wchar_t *t, int y, int h) { MakeIn(dlg, L"BUTTON", t, BS_GROUPBOX, 14, y, kW - 28, h, -1); };
    group(L"Adesso", 8, 112);
    text(L"", 28, 30, kW - 56, 84, ID_NOW);
    group(L"Qualità (è il bitrate manuale della Switch)", 126, 152);
    text(L"Migliore", 28, 152, 60, 20);
    HWND tb = MakeIn(dlg, TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_AUTOTICKS | WS_TABSTOP, 86, 146, 400, 30, ID_QP);
    SendMessageW(tb, TBM_SETRANGE, TRUE, MAKELPARAM(10, 40));
    SendMessageW(tb, TBM_SETTICFREQ, 2, 0);
    SendMessageW(tb, TBM_SETPAGESIZE, 0, 2);
    SendMessageW(tb, TBM_SETPOS, TRUE, settings.empty() ? 20 : nxcfg::Qp(settings));
    text(L"Più leggera", 492, 152, 80, 20);
    text(L"", 28, 180, kW - 56, 36, ID_QP_TEXT);
    MakeIn(dlg, L"BUTTON", L"Porta a 1080p anche i giochi che nel dock disegnano meno (scale_to_1080)", BS_AUTOCHECKBOX | WS_TABSTOP, 28, 222, kW - 56, 22, ID_SCALE);
    MakeIn(dlg, L"BUTTON", L"Resta a 720p: meno dati, più regolare su un Wi-Fi lento", BS_AUTOCHECKBOX | WS_TABSTOP, 28, 248, kW - 56, 22, ID_CAP);
    CheckDlgButton(dlg, ID_SCALE, BST_CHECKED);
    CheckDlgButton(dlg, ID_CAP, nxcfg::Get(settings, "max_resolution") == "720" ? BST_CHECKED : BST_UNCHECKED);
    group(L"Come applicarla", 284, 112);
    text(L"Dal PC la console non accetta modifiche: vanno nel suo file, sulla scheda SD. Senza toccare la scheda, sulla console: app Switch Frame Tap "
         L"→ Picture → Quality High, Maximum resolution 1080p, Scale other docked sizes up to 1080p acceso (se poi salvi da lì, la riga qp si perde).",
         28, 304, kW - 56, 52);
    button(L"Scrivi sulla scheda SD", 28, 360, 180, ID_SD);
    button(L"Copia le righe", 216, 360, 130, ID_COPY);
    text(L"", 14, 404, kW - 28, 54, ID_RESULT);
    button(L"Chiudi", kW - 124, kH - 38, 110, ID_CLOSE);
}

static LRESULT CALLBACK Proc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        dlg = hw;
        Build();
        if (running && live.videoH) Ask();
        Refresh();
        return 0;
    case WM_HSCROLL: Refresh(); return 0;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_SD: WriteCard(); break;
        case ID_COPY: CopyLines(); break;
        case ID_CAP: Refresh(); break;
        case ID_CLOSE: case IDCANCEL: SendMessageW(hw, WM_CLOSE, 0, 0); break;
        }
        return 0;
    case WM_CLOSE: CloseDialog(hw); return 0;
    case WM_DESTROY: dlg = nullptr; return 0;
    }
    return DefWindowProcW(hw, msg, wp, lp);
}

void Open() {
    if (dlg) SetForegroundWindow(dlg);
    else OpenDialog(L"InfiniteMirrorSwitch", Proc, L"Qualità della Switch", kW, kH);
}

}  // namespace nx
