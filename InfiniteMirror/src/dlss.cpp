// Infinite Mirror - DLSS 5.
// Each user brings their own NVIDIA DLSS 5 Neural Rendering runtime (nvngx_dlssnr.dll): this window lets them pick
// it, copies it to %LOCALAPPDATA%\InfiniteMirror\dlss, shows what it is (version, signature) and tries it.
// Nothing from NVIDIA is shipped with Infinite Mirror. The engine is in the receiver (renderers/im_dlssnr.cpp).
#include "app.h"
#include <dxgi.h>
#include <commdlg.h>
#include <shellapi.h>
#include <wintrust.h>
#include <softpub.h>
#include <wincrypt.h>
#include <cstdio>

namespace dlss {

static const wchar_t *kFileName = L"nvngx_dlssnr.dll";
enum { ID_GPU = 2001, ID_FILE, ID_VERSION, ID_SIGN, ID_RESULT, ID_PICK, ID_TEST, ID_FOLDER, ID_REMOVE, ID_CLOSE };
static const int kW = 620, kH = 372;

static HWND hDlg = nullptr;
static bool testing = false;

static std::wstring Folder() { return dataDir + L"\\dlss"; }
std::wstring InstalledPath() { return Folder() + L"\\" + kFileName; }

// ---------------------------------------------------------------- graphics card
struct GpuInfo {
    bool nvidia = false;
    std::wstring name;     // e.g. "NVIDIA GeForce RTX 4070"
    int rtx = 0;           // RTX series (20, 30, 40, 50), 0 = not an RTX card
};

static GpuInfo DetectGpu() {
    GpuInfo best;
    IDXGIFactory1 *f = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void **)&f))) return best;
    IDXGIAdapter1 *a = nullptr;
    for (UINT i = 0; f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; i++) {
        DXGI_ADAPTER_DESC1 d;
        a->GetDesc1(&d);
        a->Release();
        if (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
        GpuInfo g;
        g.name = d.Description;
        g.nvidia = d.VendorId == 0x10DE;
        if (g.nvidia) {
            // RTX model numbers: 2xxx Turing, 3xxx Ampere, 4xxx Ada, 5xxx Blackwell; also workstation RTX names
            size_t p = g.name.find(L"RTX ");
            if (p != std::wstring::npos) {
                const wchar_t *rest = g.name.c_str() + p + 4;
                int n = _wtoi(rest);
                // workstation names first: "Quadro RTX 4000" (Turing) would otherwise read as an RTX 40
                if (g.name.find(L"Quadro RTX") != std::wstring::npos) {
                    g.rtx = 20;                                     // Quadro RTX 3000-8000: Turing
                } else if (wcsncmp(rest, L"PRO ", 4) == 0) {
                    g.rtx = 50;                                     // RTX PRO 4000-6000 Blackwell
                } else if (rest[0] == L'A' && iswdigit(rest[1])) {
                    g.rtx = 30;                                     // RTX A2000-A6000: Ampere
                } else if (n >= 2000 && n < 10000) {
                    if (g.name.find(L" Ada") != std::wstring::npos) g.rtx = 40;  // RTX 2000-6000 Ada
                    else g.rtx = (n / 1000) * 10;                   // GeForce RTX 2060 ... 5090
                }
            }
        }
        if (best.name.empty() || (g.nvidia && !best.nvidia) || (g.rtx > best.rtx)) best = g;
    }
    f->Release();
    return best;
}

static std::wstring DescribeGpu(const GpuInfo &g) {
    if (g.name.empty()) return L"Nessuna scheda video trovata";
    if (!g.nvidia) return g.name + L" — DLSS funziona solo su schede NVIDIA RTX";
    switch (g.rtx) {
    case 50: return g.name + L" — RTX 50 (Blackwell): supportata dal file originale di NVIDIA";
    case 40: return g.name + L" — RTX 40 (Ada): NVIDIA l'ha promessa ma non ancora attivata: serve un file modificato";
    case 30: return g.name + L" — RTX 30 (Ampere): non prevista da NVIDIA, serve un file modificato";
    case 20: return g.name + L" — RTX 20 (Turing): non prevista da NVIDIA, i file modificati noti non la supportano";
    default: return g.name + L" — senza RTX (niente Tensor Core): DLSS non è possibile";
    }
}

// ---------------------------------------------------------------- the chosen file
static std::wstring VersionString(const std::wstring &path, const wchar_t *field) {
    DWORD h = 0, n = GetFileVersionInfoSizeW(path.c_str(), &h);
    if (!n) return L"";
    std::vector<BYTE> buf(n);
    if (!GetFileVersionInfoW(path.c_str(), 0, n, buf.data())) return L"";
    if (!field) {  // numeric file version
        VS_FIXEDFILEINFO *fi = nullptr;
        UINT len = 0;
        if (!VerQueryValueW(buf.data(), L"\\", (void **)&fi, &len) || !fi) return L"";
        wchar_t v[64];
        swprintf(v, 64, L"%u.%u.%u.%u", HIWORD(fi->dwFileVersionMS), LOWORD(fi->dwFileVersionMS),
                 HIWORD(fi->dwFileVersionLS), LOWORD(fi->dwFileVersionLS));
        return v;
    }
    struct Lang { WORD lang, cp; } *langs = nullptr;
    UINT len = 0;
    if (!VerQueryValueW(buf.data(), L"\\VarFileInfo\\Translation", (void **)&langs, &len) || !len) return L"";
    for (UINT i = 0; i < len / sizeof(Lang); i++) {
        wchar_t key[128];
        swprintf(key, 128, L"\\StringFileInfo\\%04x%04x\\%ls", langs[i].lang, langs[i].cp, field);
        wchar_t *val = nullptr;
        UINT vl = 0;
        if (VerQueryValueW(buf.data(), key, (void **)&val, &vl) && vl > 1) return val;
    }
    return L"";
}

// 64-bit Windows DLL?
static bool IsX64Dll(const std::wstring &path) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    IMAGE_DOS_HEADER dos = {};
    IMAGE_NT_HEADERS64 nt = {};
    DWORD r = 0;
    bool ok = ReadFile(f, &dos, sizeof(dos), &r, nullptr) && r == sizeof(dos) && dos.e_magic == IMAGE_DOS_SIGNATURE &&
              SetFilePointer(f, dos.e_lfanew, nullptr, FILE_BEGIN) != INVALID_SET_FILE_POINTER &&
              ReadFile(f, &nt, sizeof(nt), &r, nullptr) && r == sizeof(nt) && nt.Signature == IMAGE_NT_SIGNATURE &&
              nt.FileHeader.Machine == IMAGE_FILE_MACHINE_AMD64 && (nt.FileHeader.Characteristics & IMAGE_FILE_DLL);
    CloseHandle(f);
    return ok;
}

// digital signature: who signed it, and is the file intact? (offline check, no internet)
static std::wstring DescribeSignature(const std::wstring &path, bool *byNvidia) {
    *byNvidia = false;
    WINTRUST_FILE_INFO fi = { sizeof(fi) };
    fi.pcwszFilePath = path.c_str();
    WINTRUST_DATA wd = { sizeof(wd) };
    wd.dwUIChoice = WTD_UI_NONE;
    wd.fdwRevocationChecks = WTD_REVOKE_NONE;
    wd.dwUnionChoice = WTD_CHOICE_FILE;
    wd.pFile = &fi;
    wd.dwStateAction = WTD_STATEACTION_VERIFY;
    wd.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    LONG st = WinVerifyTrust(nullptr, &action, &wd);
    std::wstring signer;
    if (wd.hWVTStateData) {
        CRYPT_PROVIDER_DATA *pd = WTHelperProvDataFromStateData(wd.hWVTStateData);
        CRYPT_PROVIDER_SGNR *sg = pd ? WTHelperGetProvSignerFromChain(pd, 0, FALSE, 0) : nullptr;
        if (sg && sg->csCertChain && sg->pasCertChain && sg->pasCertChain[0].pCert) {
            wchar_t n[256] = {};
            CertGetNameStringW(sg->pasCertChain[0].pCert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, n, 256);
            signer = n;
        }
    }
    wd.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(nullptr, &action, &wd);
    if (st == ERROR_SUCCESS) {
        *byNvidia = signer.find(L"NVIDIA") != std::wstring::npos;
        return L"firmato da " + signer + (*byNvidia ? L" (originale)" : L"");
    }
    if (st == TRUST_E_NOSIGNATURE) return L"non firmato (file modificato o non ufficiale)";
    if (!signer.empty()) return L"firma di " + signer + L" NON valida: il file è stato modificato";
    return L"firma non valida: il file è stato modificato";
}

// ---------------------------------------------------------------- may it run?
// SHA-256, hexadecimal; "" if the file cannot be read
static std::wstring Hash(const std::wstring &path) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) return L"";
    HCRYPTPROV prov = 0;
    HCRYPTHASH hash = 0;
    std::wstring hex;
    if (CryptAcquireContextW(&prov, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT) && CryptCreateHash(prov, CALG_SHA_256, 0, 0, &hash)) {
        std::vector<BYTE> buf(1 << 20);
        DWORD n = 0;
        bool ok = true;
        while ((ok = ReadFile(f, buf.data(), (DWORD)buf.size(), &n, nullptr)) && n) CryptHashData(hash, buf.data(), n, 0);
        BYTE h[32];
        DWORD len = sizeof h;
        if (ok && CryptGetHashParam(hash, HP_HASHVAL, h, &len, 0))
            for (BYTE b : h) { wchar_t t[3]; swprintf(t, 3, L"%02x", b); hex += t; }
    }
    if (hash) CryptDestroyHash(hash);
    if (prov) CryptReleaseContext(prov, 0);
    CloseHandle(f);
    return hex;
}

struct Identity { std::wstring hash; bool byNvidia = false; };

// reading 100 MB takes a moment: done again only when the file has changed
static const Identity &Identify() {
    static Identity id;
    static WIN32_FILE_ATTRIBUTE_DATA seen = {};
    WIN32_FILE_ATTRIBUTE_DATA now = {};
    if (!GetFileAttributesExW(InstalledPath().c_str(), GetFileExInfoStandard, &now)) {
        id = Identity();
        seen = {};
    } else if (memcmp(&now.ftLastWriteTime, &seen.ftLastWriteTime, sizeof(FILETIME)) || now.nFileSizeLow != seen.nFileSizeLow) {
        seen = now;
        DescribeSignature(InstalledPath(), &id.byNvidia);
        id.hash = Hash(InstalledPath());
    }
    return id;
}

bool Allowed(HWND owner, bool ask) {
    if (!FileExists(InstalledPath())) return false;
    const Identity &id = Identify();
    if (id.byNvidia) return true;
    if (id.hash.empty()) return false;
    if (g.neuralTrusted == id.hash) return true;
    if (!ask || MessageBoxW(owner,
            L"Il file DLSS 5 scelto non ha una firma valida di NVIDIA: è stato modificato, oppure non è ufficiale.\n\n"
            L"Un file così esegue codice sul tuo PC con i tuoi permessi, come qualsiasi programma scaricato, e Infinite Mirror "
            L"non può controllare cosa fa. Usalo solo se ti fidi di chi te l'ha dato.\n\n"
            L"Usare questo file? (Non te lo chiederò più, a meno che il file cambi.)",
            L"DLSS 5", MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES) return false;
    g.neuralTrusted = id.hash;
    SaveSettings();
    return true;
}

std::wstring Explain(const std::string &step, const std::string &code, const std::string &why) {
    if (why.find("crashed") != std::string::npos)
        return L"il file scelto si è bloccato e DLSS 5 è stato spento (il video continua): probabilmente è fatto per altre schede video";
    std::wstring s = step == "file" ? L"nessun file scelto (pulsante DLSS 5…)"
                   : step == "driver" ? L"il driver NVIDIA non ha dato quello che serve: aggiornalo"
                   : step == "bridge" ? L"manca nvngx.dll_dlssnr.dll accanto a uxplay.exe: riscarica la cartella completa del programma"
                   : step == "load" ? L"il file scelto non si è avviato su questa scheda video"
                   : step == "create" || step == "build" ? L"il file si è avviato, ma non ha creato il modello"
                   : step == "evaluate" ? L"il modello è partito, ma non ha elaborato l'immagine"
                   : step == "textures" || step == "queue" ? L"memoria della scheda video insufficiente"
                   : L"non riuscito";
    std::wstring detail = Widen(why);
    if (code != "0" && !code.empty()) detail += (detail.empty() ? L"" : L", ") + Widen(code);
    return s + (detail.empty() ? L"" : L" [" + detail + L"]");
}

// ---------------------------------------------------------------- window
static void Set(int id, const std::wstring &t) { SetDlgItemTextW(hDlg, id, t.c_str()); }

static void Refresh() {
    if (!hDlg) return;
    Set(ID_GPU, DescribeGpu(DetectGpu()));
    std::wstring p = InstalledPath();
    bool present = FileExists(p);
    if (!present) {
        Set(ID_FILE, L"nessun file scelto");
        Set(ID_VERSION, L"—");
        Set(ID_SIGN, L"—");
    } else {
        Set(ID_FILE, p);
        std::wstring ver = VersionString(p, nullptr), prod = VersionString(p, L"ProductName"),
                     desc = VersionString(p, L"FileDescription"), arch = VersionString(p, L"NGXGpuArchitecture");
        std::wstring v = ver.empty() ? L"versione sconosciuta" : ver;
        if (!desc.empty()) v += L" — " + desc;
        else if (!prod.empty()) v += L" — " + prod;
        if (!arch.empty()) v += L" (architettura minima dichiarata: " + arch + L")";
        Set(ID_VERSION, v);
        bool nv = false;
        Set(ID_SIGN, DescribeSignature(p, &nv));
    }
    EnableWindow(GetDlgItem(hDlg, ID_REMOVE), present && !testing);
    EnableWindow(GetDlgItem(hDlg, ID_TEST), present && !testing);
    EnableWindow(GetDlgItem(hDlg, ID_PICK), !testing);
}

static void PickFile() {
    wchar_t file[MAX_PATH] = L"nvngx_dlssnr.dll";
    OPENFILENAMEW of = { sizeof(of) };
    of.hwndOwner = hDlg;
    of.lpstrFilter = L"DLSS 5 Neural Rendering (nvngx_dlssnr.dll)\0nvngx_dlssnr*.dll\0Tutte le DLL (*.dll)\0*.dll\0";
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH;
    of.lpstrTitle = L"Scegli il file DLSS 5 (nvngx_dlssnr.dll)";
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&of)) return;
    std::wstring src = file;
    if (!IsX64Dll(src)) {
        MessageBoxW(hDlg, L"Questo file non è una DLL di Windows a 64 bit, quindi non può essere il runtime DLSS 5.",
                    L"DLSS 5", MB_ICONWARNING);
        return;
    }
    std::wstring prod = VersionString(src, L"ProductName") + L" " + VersionString(src, L"FileDescription");
    std::wstring lower = src;
    for (auto &c : lower) c = (wchar_t)towlower(c);
    if (prod.find(L"NVIDIA") == std::wstring::npos && prod.find(L"NGX") == std::wstring::npos &&
        lower.find(L"nvngx") == std::wstring::npos &&
        MessageBoxW(hDlg, L"Il file non sembra un runtime NVIDIA NGX (nome e descrizione non lo indicano).\n"
                          L"Usarlo comunque?", L"DLSS 5", MB_ICONQUESTION | MB_YESNO) != IDYES)
        return;
    CreateDirectoryW(Folder().c_str(), nullptr);
    if (_wcsicmp(src.c_str(), InstalledPath().c_str()) && !CopyFileW(src.c_str(), InstalledPath().c_str(), FALSE)) {
        MessageBoxW(hDlg, L"Non riesco a copiare il file nella cartella DLSS di Infinite Mirror.", L"DLSS 5", MB_ICONERROR);
        return;
    }
    AppendLog(L"[DLSS 5] file scelto: " + src + L" (copiato in " + Folder() + L")");
    Set(ID_RESULT, L"File copiato. Premi \"Prova\" per vedere se funziona su questa scheda video.");
    Refresh();
}

static void RemoveFile() {
    if (MessageBoxW(hDlg, L"Togliere il file DLSS 5 da Infinite Mirror?\n"
                          L"Viene cancellata solo la copia nella cartella di Infinite Mirror, non il file originale.",
                    L"DLSS 5", MB_ICONQUESTION | MB_YESNO) != IDYES)
        return;
    if (DeleteFileW(InstalledPath().c_str())) AppendLog(L"[DLSS 5] file tolto");
    Refresh();
}

// "uxplay.exe -nrtest": a picture through the model, in a process of its own (a bad file can only crash that one)
static DWORD WINAPI TestThread(LPVOID param) {
    int code = -1;
    std::string *out = new std::string(RunProgram(Quote(exeDir + L"\\uxplay.exe") + L" -nrtest", 90000, &code));
    *out += "\n@@CODE " + std::to_string(code);
    if (!PostMessageW((HWND)param, WM_APP_TASK, 0, (LPARAM)out)) delete out;
    return 0;
}

static void Test() {
    if (testing || !Allowed(hDlg, true)) return;
    if (running) {
        Set(ID_RESULT, L"Prima ferma il ricevitore: la prova usa tutta la scheda video.");
        return;
    }
    testing = true;
    Refresh();
    Set(ID_RESULT, L"Prova in corso: la prima volta possono servire alcune decine di secondi…");
    SetEnvironmentVariableW(L"IM_DLSSNR_RUNTIME", InstalledPath().c_str());
    RunThread(TestThread, hDlg);
}

static void Tested(const std::string &out) {
    testing = false;
    Refresh();
    double ms = 0, change = 0;
    char size[32] = {0};
    std::wstring text;
    size_t ok = out.find("@@NRTEST ok "), failed = out.find("@@NR failed "), end = out.find("@@CODE ");
    if (ok != std::string::npos && sscanf(out.c_str() + ok, "@@NRTEST ok %lf %31s %lf", &ms, size, &change) == 3) {
        wchar_t b[400];
        swprintf(b, 400, L"Funziona: %.1f ms per fotogramma a %ls. %ls", ms, Widen(size).c_str(),
                 change < 0.5 ? L"Però l'immagine esce quasi identica: con questo file l'effetto potrebbe non vedersi."
                 : ms < 8 ? L"Adatto anche a 60 FPS. Accendilo con la casella DLSS 5 o con F6 mentre guardi."
                          : L"A 60 FPS verrà usato a una risoluzione più bassa, per non aggiungere ritardo. Si accende con F6.");
        text = b;
    } else if (failed != std::string::npos) {
        std::string l = out.substr(failed + 12, out.find('\n', failed) - failed - 12);
        while (!l.empty() && l.back() == '\r') l.pop_back();
        size_t a = l.find('|'), b = a == std::string::npos ? a : l.find('|', a + 1);
        text = L"Non funziona: " + (b == std::string::npos ? Widen(l) : Explain(l.substr(0, a), l.substr(a + 1, b - a - 1), l.substr(b + 1)));
    } else {
        int code = end == std::string::npos ? -1 : atoi(out.c_str() + end + 7);
        wchar_t b[200];
        swprintf(b, 200, code == -1 ? L"Non funziona: la prova non è finita entro 90 secondi."
                                    : L"Non funziona: il file ha bloccato il programma di prova (codice 0x%08X).", (unsigned)code);
        text = b;
    }
    Set(ID_RESULT, text);
    AppendLog(L"[DLSS 5] prova: " + text);
}

static LRESULT CALLBACK Proc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        hDlg = hw;
        testing = false;
        auto text = [&](const wchar_t *t, int x, int y, int w, int h, int id, DWORD s = 0) { MakeIn(hw, L"STATIC", t, SS_LEFT | s, x, y, w, h, id); };
        text(L"DLSS 5 ricrea luce e materiali di ogni fotogramma con l'IA. Infinite Mirror non include file NVIDIA: scegli qui il tuo "
             L"nvngx_dlssnr.dll, che viene copiato nella cartella DLSS del programma.", 14, 12, kW - 28, 38, -1);
        const struct { const wchar_t *name; int id; } rows[] = {
            { L"Scheda video", ID_GPU }, { L"File", ID_FILE }, { L"Versione", ID_VERSION }, { L"Firma", ID_SIGN }, { L"Prova", ID_RESULT } };
        int y = 60;
        for (auto &r : rows) {
            text(r.name, 14, y, 90, 20, -1);
            text(L"—", 108, y, kW - 122, r.id == ID_RESULT ? 86 : 36, r.id, r.id == ID_FILE ? SS_PATHELLIPSIS : 0);
            y += 40;
        }
        Set(ID_RESULT, L"Non ancora provato. \"Prova\" elabora un'immagine con il file scelto e dice se funziona e quanto è veloce.");
        const struct { const wchar_t *name; int id, w; } buttons[] = {
            { L"Scegli file…", ID_PICK, 110 }, { L"Prova", ID_TEST, 100 }, { L"Apri cartella", ID_FOLDER, 110 }, { L"Togli file", ID_REMOVE, 100 } };
        int x = 14;
        for (auto &b : buttons) {
            MakeIn(hw, L"BUTTON", b.name, (b.id == ID_PICK ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON) | WS_TABSTOP, x, kH - 44, b.w, 32, b.id);
            x += b.w + 8;
        }
        MakeIn(hw, L"BUTTON", L"Chiudi", BS_PUSHBUTTON | WS_TABSTOP, kW - 124, kH - 44, 110, 32, ID_CLOSE);
        Refresh();
        return 0;
    }
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_PICK: PickFile(); break;
        case ID_TEST: Test(); break;
        case ID_FOLDER:
            CreateDirectoryW(Folder().c_str(), nullptr);
            ShellExecuteW(hw, L"open", Folder().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            break;
        case ID_REMOVE: RemoveFile(); break;
        case ID_CLOSE: case IDCANCEL: SendMessageW(hw, WM_CLOSE, 0, 0); break;
        }
        return 0;
    case WM_APP_TASK: {
        std::string *s = (std::string *)lp;
        Tested(*s);
        delete s;
        return 0;
    }
    case WM_ACTIVATE:
        if (LOWORD(wp) != WA_INACTIVE) Refresh();  // the user may have put the file in the folder by hand
        return 0;
    case WM_CLOSE: CloseDialog(hw); return 0;
    case WM_DESTROY: hDlg = nullptr; return 0;
    }
    return DefWindowProcW(hw, msg, wp, lp);
}

void Open() {
    if (hDlg) SetForegroundWindow(hDlg);
    else OpenDialog(L"InfiniteMirrorDlss", Proc, L"DLSS 5", kW, kH);
}

std::wstring Summary() {
    std::wstring p = InstalledPath();
    if (!FileExists(p)) return L"";
    std::wstring v = VersionString(p, nullptr);
    return L"[DLSS 5] file scelto" + (v.empty() ? L"" : L": versione " + v) + (g.neural ? L", acceso" : L", spento (F6 per accenderlo mentre guardi)");
}

}  // namespace dlss
