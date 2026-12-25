// Infinite Mirror - Android phones: which one to show, and pairing without a cable.
// The connection is Android's own debugging link (adb); the program on the phone is scrcpy's server, which leaves
// nothing installed. Both are in the "adb" folder next to this program.
#include "app.h"
#include <algorithm>
#include <cstdio>
#include <cwctype>

namespace android {

std::wstring Adb() {
    std::wstring p = exeDir + L"\\adb\\adb.exe";
    return FileExists(p) ? p : L"";
}

std::wstring Options() {
    const ResOption &r = kRes[g.res];
    const int fps = g.fps == 0 ? 30 : 60;
    const bool h265 = g.codec == 0 || r.h > 1080;
    // an "ip:port" is only a preference: Android changes the port every time wireless debugging is switched on
    const std::wstring &d = g.androidDevice.empty() ? g.androidLast : g.androidDevice;
    const bool exact = !g.androidDevice.empty() && d.find(L':') == std::wstring::npos;
    std::wstring o = L"device=" + (exact ? d : d.empty() ? L"auto" : L"auto:" + d);
    if (g.androidMode == 1) {
        // the size of texts and buttons a desktop monitor has: 160 dpi on 1080 lines
        int dpi = std::max(120, std::min(640, r.h * 160 / 1080));
        o += L",desktop=" + std::to_wstring(r.w) + L"x" + std::to_wstring(r.h) + L"/" + std::to_wstring(dpi);
    } else {
        o += L",maxsize=" + std::to_wstring(std::max(r.w, r.h));
        if (g.androidScreenOff) o += L",screenoff=1";
    }
    // 1080p60: 20 Mbit/s with H.264, 14 with H.265; it grows less than the number of pixels
    double mp = r.w * (double)r.h / (1920.0 * 1080.0), rate = (h265 ? 14000 : 20000) * (mp > 1 ? 1 + (mp - 1) * 0.6 : 0.4 + mp * 0.6);
    o += L",fps=" + std::to_wstring(fps) + L",bitrate=" + std::to_wstring((int)(fps == 30 ? rate * 0.65 : rate));
    return o + (h265 ? L",codec=h265" : L",codec=h264") + L",control=1";
}

// ------------------------------------------------------------------ window
enum { ID_LIST = 3001, ID_USE, ID_AUTO, ID_REFRESH, ID_CODE, ID_ADDRESS, ID_PAIR, ID_RESULT, ID_OFF, ID_CLOSE };
static HWND dlg = nullptr;
static bool busy = false;
static std::vector<std::wstring> serials;      // of the lines in the list
static const int kW = 600, kH = 452;

static void Set(int id, const std::wstring &t) { SetDlgItemTextW(dlg, id, t.c_str()); }
static std::wstring Get(int id) {
    wchar_t b[128] = L"";
    GetDlgItemTextW(dlg, id, b, 128);
    return Trim(b);
}

struct Task { HWND to; bool pair; std::wstring adb, code, address; };

static std::vector<std::string> Lines(const std::string &s) {
    std::vector<std::string> v;
    for (size_t p = 0; p < s.size();) {
        size_t e = s.find('\n', p);
        if (e == std::string::npos) e = s.size();
        std::string l = s.substr(p, e - p);
        while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back();
        v.push_back(l);
        p = e + 1;
    }
    return v;
}

// "ip:port" of the first phone that announces the service in "adb mdns services"
static std::string FindService(const std::wstring &adb, const char *service) {
    for (auto &l : Lines(RunProgram(Quote(adb) + L" mdns services", 6000))) {
        if (l.find(service) == std::string::npos) continue;
        size_t p = l.find_last_of(" \t");
        if (p != std::string::npos && l.find(':', p) != std::string::npos) return l.substr(p + 1);
    }
    return "";
}

// result: first line = message for the user ("" = none), then "adb devices -l"
static DWORD WINAPI Work(LPVOID param) {
    Task *t = (Task *)param;
    std::string message;
    if (t->pair) {
        std::string address = Narrow(t->address);
        for (int i = 0; i < 5 && address.empty(); i++) {
            address = FindService(t->adb, "_adb-tls-pairing._tcp");
            if (address.empty()) Sleep(1000);
        }
        if (address.empty()) {
            message = "Non vedo nessun telefono in attesa di abbinamento. Lascia aperta sul telefono la finestra con il codice; se non basta, "
                      "scrivi qui l'indirizzo IP:porta che mostra.";
        } else {
            int code = -1;
            std::string out = RunProgram(Quote(t->adb) + L" pair " + Widen(address) + L" " + t->code, 20000, &code);
            if (out.find("Successfully paired") != std::string::npos) {
                message = "Telefono abbinato: d'ora in poi basta che il Debug wireless sia acceso.";
                for (int i = 0; i < 6; i++) {  // it announces itself for the connection too
                    std::string at = FindService(t->adb, "_adb-tls-connect._tcp");
                    if (!at.empty()) { RunProgram(Quote(t->adb) + L" connect " + Widen(at), 10000); break; }
                    Sleep(500);
                }
            } else {
                message = "Abbinamento non riuscito: controlla il codice (cambia ogni volta che riapri la finestra sul telefono) e che PC e "
                          "telefono siano sulla stessa rete.";
            }
        }
    }
    int code = -1;
    std::string list = RunProgram(Quote(t->adb) + L" devices -l", 15000, &code);
    if (code != 0 && message.empty()) message = "adb non risponde: chiudi altri programmi che lo usano (Android Studio, scrcpy) e riprova.";
    std::string *result = new std::string(message + "\n" + list);
    if (!PostMessageW(t->to, WM_APP_TASK, 0, (LPARAM)result)) delete result;   // the window has been closed
    delete t;
    return 0;
}

static void Start(bool pair) {
    if (busy) return;
    Task *t = new Task{ dlg, pair, Adb(), Get(ID_CODE), Get(ID_ADDRESS) };
    if (t->adb.empty()) {
        Set(ID_RESULT, L"Manca adb\\adb.exe accanto al programma: riscarica la cartella completa.");
        delete t;
        return;
    }
    // both end up on a command line
    for (wchar_t c : t->code + t->address)
        if (!iswdigit(c) && c != L'.' && c != L':') t->code.clear();
    if (pair && t->code.size() != 6) {
        Set(ID_RESULT, L"Scrivi il codice di 6 cifre che il telefono mostra in \"Accoppia dispositivo con codice di accoppiamento\".");
        delete t;
        return;
    }
    busy = true;
    for (int id : { ID_PAIR, ID_REFRESH }) EnableWindow(GetDlgItem(dlg, id), FALSE);
    Set(ID_RESULT, pair ? L"Abbinamento in corso…" : L"Cerco i telefoni…");
    RunThread(Work, t);
}

static void Finished(const std::string &result) {
    busy = false;
    for (int id : { ID_PAIR, ID_REFRESH }) EnableWindow(GetDlgItem(dlg, id), TRUE);
    auto lines = Lines(result);
    SendDlgItemMessageW(dlg, ID_LIST, LB_RESETCONTENT, 0, 0);
    serials.clear();
    for (size_t i = 1; i < lines.size(); i++) {
        char serial[128] = {0}, state[32] = {0};
        if (lines[i].rfind("List of", 0) == 0 || lines[i].rfind("*", 0) == 0 ||
            sscanf(lines[i].c_str(), "%127s %31s", serial, state) != 2) continue;
        std::string model = "telefono";
        size_t p = lines[i].find("model:");
        if (p != std::string::npos) model = lines[i].substr(p + 6, lines[i].find(' ', p) - p - 6);
        for (auto &c : model) if (c == '_') c = ' ';
        const bool wifi = strchr(serial, ':') || strstr(serial, "_adb-tls");
        const std::string s = state;
        const wchar_t *link = wifi ? L"  ·  Wi-Fi  ·  " : !strncmp(serial, "emulator-", 9) ? L"  ·  emulatore  ·  " : L"  ·  cavo USB  ·  ";
        std::wstring text = Widen(model) + link + Widen(serial) + L"  ·  " +
            (s == "device" ? L"pronto" : s == "unauthorized" ? L"tocca Consenti sul telefono" : s == "offline" ? L"non risponde" : Widen(s));
        serials.push_back(Widen(serial));
        SendDlgItemMessageW(dlg, ID_LIST, LB_ADDSTRING, 0, (LPARAM)text.c_str());
        if (serials.back() == g.androidDevice) SendDlgItemMessageW(dlg, ID_LIST, LB_SETCURSEL, serials.size() - 1, 0);
    }
    if (!lines.empty() && !lines[0].empty()) Set(ID_RESULT, Widen(lines[0]));
    else Set(ID_RESULT, serials.empty() ? L"Nessun telefono trovato: segui uno dei due modi qui sopra." :
                        L"Con \"Automatico\" si usa il primo telefono pronto; altrimenti sceglilo e premi \"Usa questo\".");
}

static void Choose(const std::wstring &serial) {
    g.androidDevice = serial;
    SaveSettings();
    ShowPhoneChoice();
    Set(ID_RESULT, serial.empty() ? L"Scelta automatica: il primo telefono pronto." : L"Verrà usato " + serial);
}

static void Build() {
    auto text = [](const wchar_t *t, int x, int y, int w, int h, int id = -1) { MakeIn(dlg, L"STATIC", t, SS_LEFT, x, y, w, h, id); };
    auto button = [](const wchar_t *t, int x, int y, int w, int id, DWORD s = BS_PUSHBUTTON) { MakeIn(dlg, L"BUTTON", t, s | WS_TABSTOP, x, y, w, 28, id); };
    text(L"Prima, una volta sola: Impostazioni → Informazioni sul telefono → Informazioni software → tocca 7 volte \"Numero build\". "
         L"Compare la voce Opzioni sviluppatore.", 14, 12, kW - 28, 36);
    MakeIn(dlg, L"BUTTON", L"Con il cavo", BS_GROUPBOX, 14, 52, kW - 28, 50, -1);
    text(L"Opzioni sviluppatore → Debug USB. Collega il cavo e tocca Consenti sul telefono.", 28, 74, kW - 56, 20);
    MakeIn(dlg, L"BUTTON", L"Senza cavo (stessa rete Wi-Fi)", BS_GROUPBOX, 14, 108, kW - 28, 112, -1);
    text(L"Opzioni sviluppatore → Debug wireless → Accoppia dispositivo con codice di accoppiamento, poi scrivi qui il codice. "
         L"Si fa una volta sola.", 28, 130, kW - 56, 36);
    text(L"Codice", 28, 182, 46, 20);
    MakeIn(dlg, L"EDIT", L"", ES_NUMBER | WS_TABSTOP, 78, 178, 76, 24, ID_CODE, WS_EX_CLIENTEDGE);
    SendDlgItemMessageW(dlg, ID_CODE, EM_LIMITTEXT, 6, 0);
    text(L"IP:porta", 168, 182, 54, 20);
    MakeIn(dlg, L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, 224, 178, 180, 24, ID_ADDRESS, WS_EX_CLIENTEDGE);
    SendDlgItemMessageW(dlg, ID_ADDRESS, EM_SETCUEBANNER, TRUE, (LPARAM)L"automatico (lascia vuoto)");
    button(L"Abbina", 416, 176, 156, ID_PAIR);
    text(L"Telefoni", 14, 228, 200, 20);
    MakeIn(dlg, L"LISTBOX", L"", LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP, 14, 248, kW - 28, 78, ID_LIST, WS_EX_CLIENTEDGE);
    button(L"Usa questo", 14, 332, 120, ID_USE);
    button(L"Automatico", 140, 332, 120, ID_AUTO);
    button(L"Aggiorna", 266, 332, 100, ID_REFRESH);
    MakeIn(dlg, L"BUTTON", L"Schermo del telefono spento", BS_AUTOCHECKBOX | WS_TABSTOP, 384, 335, 204, 22, ID_OFF);
    CheckDlgButton(dlg, ID_OFF, g.androidScreenOff ? BST_CHECKED : BST_UNCHECKED);
    text(L"", 14, 370, kW - 28, 36, ID_RESULT);
    button(L"Chiudi", kW - 124, kH - 40, 110, ID_CLOSE);
}

static LRESULT CALLBACK Proc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        dlg = hw;
        busy = false;
        Build();
        Start(false);
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_PAIR: Start(true); break;
        case ID_REFRESH: Start(false); break;
        case ID_AUTO: Choose(L""); break;
        case ID_LIST: if (HIWORD(wp) != LBN_DBLCLK) break; [[fallthrough]];
        case ID_USE: {
            int i = (int)SendDlgItemMessageW(hw, ID_LIST, LB_GETCURSEL, 0, 0);
            if (i >= 0 && i < (int)serials.size()) Choose(serials[(size_t)i]);
            else Set(ID_RESULT, L"Prima scegli un telefono dall'elenco.");
            break;
        }
        case ID_OFF: g.androidScreenOff = IsDlgButtonChecked(hw, ID_OFF) == BST_CHECKED; SaveSettings(); break;
        case ID_CLOSE: case IDCANCEL: SendMessageW(hw, WM_CLOSE, 0, 0); break;
        }
        return 0;
    case WM_APP_TASK: {
        std::string *s = (std::string *)lp;
        Finished(*s);
        delete s;
        return 0;
    }
    case WM_CLOSE: CloseDialog(hw); return 0;
    case WM_DESTROY: dlg = nullptr; return 0;
    }
    return DefWindowProcW(hw, msg, wp, lp);
}

void Open() {
    if (dlg) SetForegroundWindow(dlg);
    else OpenDialog(L"InfiniteMirrorAndroid", Proc, L"Telefoni Android", kW, kH);
}

}  // namespace android
