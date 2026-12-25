// Infinite Mirror - the main window.
#include "app.h"

enum { NET_TIMER = 1, VIDEO_TIMER };
const int kClientW = 772, kClientH = 712;

// ------------------------------------------------------------------ reading and enabling
void ReadUi() {
    g.name = Trim(GetText(CTL_NAME));
    g.usePin = Checked(CTL_PIN_CHECK);
    g.pin = GetText(CTL_PIN);
    g.res = ComboSel(CTL_RES);
    g.fps = ComboSel(CTL_FPS);
    g.codec = ComboSel(CTL_CODEC);
    g.engine = ComboSel(CTL_ENGINE);
    g.hdr = Checked(CTL_HDR);
    g.upscale = Checked(CTL_UPSCALE);
    g.framegen = Checked(CTL_FRAMEGEN);
    g.toHdr = Checked(CTL_TO_HDR);
    g.neural = Checked(CTL_NEURAL);
    if (!running) g.fullscreen = Checked(CTL_FULLSCREEN);
    g.aspect = ComboSel(CTL_ASPECT);
    g.osd = Checked(CTL_OSD);
    g.latency = ComboSel(CTL_LATENCY);
    g.bufferMs = (int)SendDlgItemMessageW(hMain, CTL_BUFFER, TBM_GETPOS, 0, 0) * 10;
    g.audio = Checked(CTL_AUDIO);
    g.input = Checked(CTL_INPUT);
    g.source = ComboSel(CTL_SOURCE);
    g.nxLink = ComboSel(CTL_NX_LINK);
    g.nxIp = Trim(GetText(CTL_NXIP));
    g.androidMode = ComboSel(CTL_ANDROID_MODE);
}

void UpdateDependentControls() {
    const int source = ComboSel(CTL_SOURCE);
    const bool idle = !running, nx = source == SRC_SWITCH;
    // 1440p / 4K need H.265; HDR needs H.265 and a GPU engine
    int res = ComboSel(CTL_RES);
    bool highRes = res >= 0 && res < (int)kRes.size() && kRes[res].h > 1080;
    bool h264only = ComboSel(CTL_CODEC) == 1;
    if (highRes && h264only) ComboSet(CTL_CODEC, 0), h264only = false;
    // only the iPhone sends HDR; our effects run in our own Direct3D 12 window (8-bit): not with HDR, nor with D3D11/CPU
    const bool hdrPossible = !h264only && ComboSel(CTL_ENGINE) != ENGINE_CPU && source == SRC_IPHONE;
    const bool d3d12 = ComboSel(CTL_ENGINE) == ENGINE_D3D12;
    static const int boxes[] = { CTL_UPSCALE, CTL_FRAMEGEN, CTL_TO_HDR, CTL_NEURAL };
    if (!d3d12) for (int id : boxes) Check(id, false);
    bool effects = false;
    for (int id : boxes) effects |= Checked(id);
    if (effects || !hdrPossible) Check(CTL_HDR, false);
    Enable(CTL_HDR, idle && hdrPossible && !effects);
    for (int id : boxes) Enable(id, idle && d3d12 && !Checked(CTL_HDR));
    // the Switch chooses resolution, frame rate and codec itself (720p/1080p, up to 60 fps, H.264)
    for (int id : { CTL_RES, CTL_FPS, CTL_CODEC }) Enable(id, idle && !nx);
    Enable(CTL_NXIP, idle && ComboSel(CTL_NX_LINK) != NX_USB);
    Enable(CTL_INPUT, !nx);                    // also while running, like F5
    const bool smooth = ComboSel(CTL_LATENCY) == LAT_SMOOTH;
    Enable(CTL_BUFFER, idle && smooth);
    Enable(CTL_PIN, idle && Checked(CTL_PIN_CHECK));
    int ms = (int)SendDlgItemMessageW(hMain, CTL_BUFFER, TBM_GETPOS, 0, 0) * 10;
    SetText(CTL_BUFFER_VAL, smooth ? std::to_wstring(ms) + L" ms" : L"—");
    static const wchar_t *hints[2][3] = { {
        L"Ogni fotogramma va a schermo appena decodificato, nessun ritardo accumulato, priorità alta. "
        L"Audio non allineato. Ancora meglio a schermo intero.",
        L"Audio e video allineati con i tempi dell'iPhone. Buona per uso generale.",
        L"Aggiunge un buffer: più ritardo ma niente scatti su Wi-Fi instabile. Ideale per film."
    }, {
        L"Ogni fotogramma va a schermo appena arriva: il minimo ritardo per giocare dal PC. "
        L"Audio con 40 ms di margine. Ancora meglio a schermo intero.",
        L"Fotogrammi a ritmo regolare con 40 ms di margine, audio allineato. Più fluida su Wi-Fi.",
        L"Aggiunge un buffer: più ritardo ma niente scatti su Wi-Fi instabile. Per guardare, non per giocare."
    } };
    int l = ComboSel(CTL_LATENCY);
    SetText(CTL_LAT_HINT, l >= 0 && l < 3 ? hints[source == SRC_IPHONE ? 0 : 1][l] : L"");
}

void ShowPhoneChoice() {
    SetText(CTL_PHONE, g.androidDevice.empty() ? L"automatico (il primo trovato)" : g.androidDevice);
}

// texts and fields that depend on the source
static void ApplySourceUi() {
    g.source = ComboSel(CTL_SOURCE);
    const bool ios = g.source == SRC_IPHONE, nx = IsSwitch(), droid = IsAndroid();
    HotspotSourceChanged();
    SetText(CTL_LBL_NAME, nx ? L"Collegamento" : droid ? L"Telefono" : L"Nome sull'iPhone");
    for (int id : { CTL_NAME, CTL_PIN_CHECK, CTL_PIN }) Show(id, ios);
    for (int id : { CTL_NX_LINK, CTL_NXIP, CTL_NX_HINT, CTL_NX_QUALITY }) Show(id, nx);
    for (int id : { CTL_PHONE, CTL_PHONES, CTL_LBL_MODE, CTL_ANDROID_MODE }) Show(id, droid);
    SetText(CTL_LBL_GAP, nx ? L"Switch" : droid ? L"Android→PC" : L"iPhone→PC");
    SetText(CTL_BITRATE_NOTE, nx ? L"Qui vedi bitrate e qualità reali. Li decide la console: si cambiano con il pulsante Qualità e 1080p…"
                            : droid ? L"Bitrate scelto in base a risoluzione e FPS. Con lo schermo fermo Android non invia niente."
                                    : L"Il bitrate lo decide l'iPhone (in base a risoluzione, FPS e rete): qui vedi quello reale.");
    std::wstring help = nx ?
        L"Sulla Switch, in Switch Frame Tap o NXBeam, scegli USB (cavo da USB-A a USB-C, console fuori dal dock: qualità "
        L"sempre piena) o Rete, riavvia la console e apri un gioco. Immagine a 720p: Qualità e 1080p…" : droid ?
        L"La prima volta: pulsante Telefoni…, per il cavo USB o per abbinare il telefono senza cavo. "
        L"\"Desktop wireless\" apre DeX su uno schermo a parte: il telefono resta libero." :
        L"Sull'iPhone: Centro di Controllo → Duplica schermo → scegli il nome. Stessa rete o modalità diretta. "
        L"Mouse e tastiera: l'iPhone li vede come accessorio Bluetooth con il nome del PC.";
    SetText(CTL_HELP, help + L"\nNella finestra video: F11 schermo intero · F1 statistiche · F2 adattamento · "
                             L"F3 upscaling · F4 frame gen · F6 DLSS 5 · F7 HDR" + (nx ? L"" : L" · F5 mouse e tastiera"));
    SetText(CTL_START, nx ? L"Avvia (Switch)" : droid ? L"Avvia (Android)" : L"Avvia ricevitore");
    UpdateDependentControls();
}

void SetSettingsEnabled(bool enable) {
    // aspect, on-screen statistics and mouse and keyboard stay changeable while running
    for (int id : { CTL_SOURCE, CTL_NAME, CTL_NX_LINK, CTL_NXIP, CTL_PHONES, CTL_ANDROID_MODE, CTL_PIN_CHECK, CTL_PIN, CTL_RES, CTL_FPS, CTL_CODEC,
                    CTL_ENGINE, CTL_HDR, CTL_UPSCALE, CTL_FRAMEGEN, CTL_TO_HDR, CTL_NEURAL, CTL_LATENCY, CTL_BUFFER, CTL_AUDIO, CTL_START })
        Enable(id, enable);
    Enable(CTL_STOP, !enable);
    SetText(CTL_FULLSCREEN, enable ? L"Schermo intero all'avvio" : L"Schermo intero (F11)");
    UpdateDependentControls();
}

const wchar_t *WaitingText() {
    return IsSwitch() ? L"In attesa della Switch…" : IsAndroid() ? L"In attesa del telefono…" : L"In attesa dell'iPhone…";
}

void ResetStatus(const wchar_t *state) {
    SetText(CTL_ST_STATE, state);
    for (int id : { CTL_ST_DEVICE, CTL_ST_CODEC, CTL_ST_RES, CTL_ST_COLOR, CTL_ST_HDR, CTL_ST_BITRATE, CTL_ST_FPS,
                    CTL_ST_GAP, CTL_ST_DROP, CTL_ST_PC })
        SetText(id, L"—");
}

// ------------------------------------------------------------------ construction
HWND MakeIn(HWND parent, const wchar_t *cls, const wchar_t *text, DWORD style, int x, int y, int w, int h, int id, DWORD ex) {
    HWND hw = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h),
                              parent, (HMENU)(INT_PTR)id, hInst, nullptr);
    SendMessageW(hw, WM_SETFONT, (WPARAM)hFont, TRUE);
    return hw;
}
static HWND Make(const wchar_t *cls, const wchar_t *text, DWORD style, int x, int y, int w, int h, int id, DWORD ex = 0) {
    return MakeIn(hMain, cls, text, style, x, y, w, h, id, ex);
}
static void Label(const wchar_t *t, int x, int y, int w, int id = -1) { Make(L"STATIC", t, SS_LEFT, x, y + 3, w, 20, id); }
static void Group(const wchar_t *t, int x, int y, int w, int h) { Make(L"BUTTON", t, BS_GROUPBOX, x, y, w, h, -1); }
static void Box(const wchar_t *t, int x, int y, int w, int id) { Make(L"BUTTON", t, BS_AUTOCHECKBOX | WS_TABSTOP, x, y, w, 22, id); }
static void Button(const wchar_t *t, int x, int y, int w, int h, int id) { Make(L"BUTTON", t, BS_PUSHBUTTON | WS_TABSTOP, x, y, w, h, id); }
static HWND Combo(int id, int x, int y, int w, std::initializer_list<std::wstring> items) {
    HWND c = Make(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, x, y, w, 300, id);
    for (auto &s : items) SendMessageW(c, CB_ADDSTRING, 0, (LPARAM)s.c_str());
    return c;
}

HWND OpenDialog(const wchar_t *cls, WNDPROC proc, const wchar_t *title, int cw, int ch) {
    WNDCLASSEXW wc = { sizeof(wc) };
    if (!GetClassInfoExW(hInst, cls, &wc)) {
        wc = { sizeof(wc) };
        wc.lpfnWndProc = proc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = cls;
        wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(1));
        RegisterClassExW(&wc);
    }
    RECT rc = { 0, 0, S(cw), S(ch) }, mr;
    DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    AdjustWindowRect(&rc, style, FALSE);
    GetWindowRect(hMain, &mr);
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    HWND hw = CreateWindowExW(WS_EX_DLGMODALFRAME, cls, title, style | WS_VISIBLE,
                              mr.left + (mr.right - mr.left - w) / 2, mr.top + (mr.bottom - mr.top - h) / 2, w, h,
                              hMain, nullptr, hInst, nullptr);
    if (hw) EnableWindow(hMain, FALSE);        // back to the main window only by closing it
    return hw;
}

void CloseDialog(HWND hw) {
    EnableWindow(hMain, TRUE);
    DestroyWindow(hw);
    SetForegroundWindow(hMain);
}

static void ApplySettings() {
    Check(CTL_PIN_CHECK, g.usePin);
    ComboSet(CTL_RES, g.res);
    ComboSet(CTL_FPS, g.fps);
    ComboSet(CTL_CODEC, g.codec);
    ComboSet(CTL_ENGINE, g.engine);
    ComboSet(CTL_ASPECT, g.aspect);
    Check(CTL_HDR, g.hdr);
    Check(CTL_UPSCALE, g.upscale);
    Check(CTL_FRAMEGEN, g.framegen);
    Check(CTL_TO_HDR, g.toHdr);
    Check(CTL_NEURAL, g.neural);
    Check(CTL_FULLSCREEN, g.fullscreen);
    Check(CTL_OSD, g.osd);
    ComboSet(CTL_LATENCY, g.latency);
    SendDlgItemMessageW(hMain, CTL_BUFFER, TBM_SETPOS, TRUE, g.bufferMs / 10);
    Check(CTL_AUDIO, g.audio);
    Check(CTL_INPUT, g.input);
    ComboSet(CTL_ANDROID_MODE, g.androidMode);
    ShowPhoneChoice();
    ComboSet(CTL_SOURCE, g.source);
}

void BuildUi() {
    const int L = 12, R = 392, W = 368;        // left and right column
    const int F = L + 125;                     // fields of the left column
    // --- receiver
    Group(L"Ricevitore", L, 8, W, 146);
    Label(L"Sorgente", L + 12, 30, 110);
    Combo(CTL_SOURCE, F, 28, 230, { L"iPhone / iPad (AirPlay)", L"Nintendo Switch (CFW, USB o rete)", L"Android / Samsung DeX" });
    Label(L"Nome sull'iPhone", L + 12, 60, 110, CTL_LBL_NAME);
    Make(L"EDIT", g.name.c_str(), ES_AUTOHSCROLL | WS_TABSTOP, F, 58, 230, 24, CTL_NAME, WS_EX_CLIENTEDGE);
    Combo(CTL_NX_LINK, F, 58, 108, { L"Automatico", L"Cavo USB", L"Rete" });
    ComboSet(CTL_NX_LINK, g.nxLink);
    Make(L"EDIT", g.nxIp.c_str(), ES_AUTOHSCROLL | WS_TABSTOP, F + 114, 58, 116, 24, CTL_NXIP, WS_EX_CLIENTEDGE);
    SendDlgItemMessageW(hMain, CTL_NXIP, EM_SETCUEBANNER, TRUE, (LPARAM)L"IP: lo cerca lui");
    Make(L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS, F, 62, 138, 20, CTL_PHONE);
    Button(L"Telefoni…", F + 142, 57, 88, 26, CTL_PHONES);
    Box(L"Richiedi PIN", L + 12, 92, 110, CTL_PIN_CHECK);
    Make(L"EDIT", g.pin.c_str(), ES_NUMBER | WS_TABSTOP, F, 90, 60, 24, CTL_PIN, WS_EX_CLIENTEDGE);
    SendDlgItemMessageW(hMain, CTL_PIN, EM_LIMITTEXT, 4, 0);
    Make(L"STATIC", L"Sulla console: Atmosphère, con Switch Frame Tap o NXBeam.", SS_LEFT, L + 12, 86, 196, 34, CTL_NX_HINT);
    Button(L"Qualità e 1080p…", F + 90, 88, 140, 28, CTL_NX_QUALITY);
    Label(L"Cosa mostrare", L + 12, 92, 110, CTL_LBL_MODE);
    Combo(CTL_ANDROID_MODE, F, 90, 230, { L"Lo schermo del telefono", L"Desktop wireless (DeX)" });
    Box(L"Audio sul PC", L + 12, 122, 110, CTL_AUDIO);
    Box(L"Mouse e tastiera sul telefono (F5)", F, 122, 232, CTL_INPUT);

    // --- video
    Group(L"Video", L, 162, W, 258);
    Label(L"Risoluzione", L + 12, 184, 110);
    HWND res = Combo(CTL_RES, F, 182, 230, {});
    for (auto &r : kRes) SendMessageW(res, CB_ADDSTRING, 0, (LPARAM)r.label.c_str());
    Label(L"FPS massimi", L + 12, 214, 110);
    Combo(CTL_FPS, F, 212, 230, { L"30", L"60" });
    Label(L"Codec", L + 12, 244, 110);
    Combo(CTL_CODEC, F, 242, 230, { L"H.265 + H.264 (consigliato)", L"Solo H.264 (max 1080p)" });
    Label(L"Decodifica", L + 12, 274, 110);
    Combo(CTL_ENGINE, F, 272, 230, { L"GPU Direct3D 12 (consigliato)", L"GPU Direct3D 11", L"CPU (software)" });
    Label(L"Adattamento", L + 12, 304, 110);
    Combo(CTL_ASPECT, F, 302, 230, { kAspectNames[0], kAspectNames[1], kAspectNames[2] });
    Box(L"Schermo intero all'avvio", L + 12, 330, 175, CTL_FULLSCREEN);
    Box(L"Statistiche sul video (F1)", L + 192, 330, 170, CTL_OSD);
    Box(L"Upscaling RTX / FSR (F3)", L + 12, 352, 175, CTL_UPSCALE);
    Box(L"Frame generation (F4)", L + 192, 352, 170, CTL_FRAMEGEN);
    Box(L"Da SDR a HDR (F7)", L + 12, 374, 175, CTL_TO_HDR);
    Box(L"HDR originale dell'iPhone", L + 12, 396, 175, CTL_HDR);
    Box(L"DLSS 5 (F6)", L + 192, 374, 88, CTL_NEURAL);
    Button(L"DLSS 5…", L + 282, 376, 76, 26, CTL_DLSS);

    // --- latency
    Group(L"Latenza", L, 428, W, 150);
    Label(L"Modalità", L + 12, 450, 110);
    Combo(CTL_LATENCY, F, 448, 230, { L"Ultra – ritardo minimo (giochi)", L"Sincronizzata (uso generale)", L"Fluida con buffer (film)" });
    Label(L"Buffer", L + 12, 480, 110);
    HWND tb = Make(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_NOTICKS | WS_TABSTOP, L + 120, 478, 180, 26, CTL_BUFFER);
    SendMessageW(tb, TBM_SETRANGE, TRUE, MAKELPARAM(5, 50));  // 50..500 ms in steps of 10
    Label(L"", L + 305, 480, 55, CTL_BUFFER_VAL);
    Make(L"STATIC", L"", SS_LEFT, L + 12, 510, 345, 64, CTL_LAT_HINT);

    // --- status
    Group(L"Stato", R, 8, W, 374);
    const struct { const wchar_t *name; int id; } rows[] = {
        { L"Stato", CTL_ST_STATE }, { L"Dispositivo", CTL_ST_DEVICE }, { L"Rete PC", CTL_ST_NET }, { L"Codec", CTL_ST_CODEC },
        { L"Risoluzione", CTL_ST_RES }, { L"Colore", CTL_ST_COLOR }, { L"HDR", CTL_ST_HDR }, { L"Bitrate", CTL_ST_BITRATE },
        { L"FPS", CTL_ST_FPS }, { L"iPhone→PC", CTL_ST_GAP }, { L"Ritardo PC", CTL_ST_PC }, { L"Scartati", CTL_ST_DROP } };
    int y = 28;
    for (auto &r : rows) {
        Label(r.name, R + 12, y, 85, r.id == CTL_ST_GAP ? CTL_LBL_GAP : -1);
        Label(L"—", R + 100, y, 262, r.id);
        y += 26;
    }
    SendDlgItemMessageW(hMain, CTL_ST_STATE, WM_SETFONT, (WPARAM)hFontBold, TRUE);
    Make(L"STATIC", L"", SS_LEFT, R + 12, 344, 345, 34, CTL_BITRATE_NOTE);

    Make(L"BUTTON", L"Avvia ricevitore", BS_DEFPUSHBUTTON | WS_TABSTOP, R, 390, 180, 40, CTL_START);
    Button(L"Ferma", R + 188, 390, 180, 40, CTL_STOP);
    Button(L"Sblocca firewall", R, 436, 140, 30, CTL_FIREWALL);
    Button(L"Modalità diretta (hotspot PC)", R + 148, 436, 220, 30, CTL_HOTSPOT);
    Make(L"STATIC", L"", SS_LEFT, R, 474, 368, 106, CTL_HELP);

    // --- log
    hLog = Make(L"EDIT", L"", ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL, L, 588, 748, 114, CTL_LOG, WS_EX_CLIENTEDGE);

    ApplySettings();
    SetSettingsEnabled(true);
    ApplySourceUi();
    ResetStatus(L"Fermo");
    std::wstring dl = dlss::Summary();
    if (!dl.empty()) AppendLog(dl);
    SetTimer(hMain, NET_TIMER, 5000, nullptr);
    SetTimer(hMain, VIDEO_TIMER, 250, nullptr);
}

// ------------------------------------------------------------------ window proc
static void OnCommand(int id, int code) {
    switch (id) {
    case CTL_START: StartReceiver(); return;
    case CTL_STOP: StopReceiver(); return;
    case CTL_FIREWALL: OpenFirewall(); return;
    case CTL_HOTSPOT: ToggleHotspot(); return;
    case CTL_DLSS: dlss::Open(); return;
    case CTL_PHONES: android::Open(); return;
    case CTL_NX_QUALITY: nx::Open(); return;
    case CTL_FULLSCREEN:
        if (running) {
            Check(CTL_FULLSCREEN, !Checked(CTL_FULLSCREEN));  // undo the auto-check: it's a live toggle now
            SendCmd("prop fullscreen toggle");
        }
        return;
    case CTL_OSD: SetOsd(Checked(CTL_OSD)); return;
    case CTL_INPUT: SetInput(Checked(CTL_INPUT)); SaveSettings(); return;
    case CTL_NEURAL:
        // the first time, or with a file not confirmed yet: straight to where it is chosen
        if (Checked(CTL_NEURAL) && !dlss::Allowed(hMain, true)) {
            Check(CTL_NEURAL, false);
            if (!FileExists(dlss::InstalledPath())) dlss::Open();
        }
        UpdateDependentControls();
        return;
    case CTL_ASPECT: if (code == CBN_SELCHANGE) SetAspect(ComboSel(CTL_ASPECT)); return;
    case CTL_SOURCE: if (code == CBN_SELCHANGE) ApplySourceUi(); return;
    }
    if (code == CBN_SELCHANGE || id == CTL_PIN_CHECK || id == CTL_HDR || id == CTL_UPSCALE || id == CTL_FRAMEGEN || id == CTL_TO_HDR)
        UpdateDependentControls();
}

LRESULT CALLBACK WndProc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_COMMAND: OnCommand(LOWORD(wp), HIWORD(wp)); return 0;
    case WM_HSCROLL: UpdateDependentControls(); return 0;
    case WM_TIMER:
        if (!running) return 0;
        if (wp == NET_TIMER && !(gHotspotOn && !live.localIp.empty())) UpdateNetwork(false);  // else keep the direct mode result
        if (wp == VIDEO_TIMER) {
            if (g.aspect == 1) ApplyAspect(false);  // window resized / fullscreen toggled
            if (OsdWanted() || IsWindowVisible(hOsd)) UpdateOsd();  // also hides it when a flash ends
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
    case WM_APP_HOTKEY: HandleHotkey((DWORD)wp); return 0;
    case WM_APP_HOTSPOT: {
        std::string *s = (std::string *)lp;
        HotspotResult(*s, wp != 0);
        delete s;
        return 0;
    }
    case WM_APP_EXIT: ReceiverExited(); return 0;
    case WM_CLOSE:
        ReadUi();
        SaveSettings();
        ShowWindow(hw, SW_HIDE);
        ShowWindow(hOsd, SW_HIDE);
        RemoveShortcuts();                     // don't delay keys while waiting
        CloseReceiver();
        DestroyWindow(hw);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hw, msg, wp, lp);
}
