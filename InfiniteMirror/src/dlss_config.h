// Infinite Mirror - DLSS 5 configurator.
// Each user brings their own NVIDIA DLSS 5 Neural Rendering runtime (nvngx_dlssnr.dll): this window lets
// them pick it, copies it to %LOCALAPPDATA%\InfiniteMirror\dlss and shows what it is (version, signature)
// and what the graphics card can do. Nothing from NVIDIA is shipped with Infinite Mirror.
// Included once by main.cpp, after its helpers (hInst, hMain, hFont, S, Widen, dataDir, AppendLog).
#pragma once
#include <dxgi.h>
#include <commdlg.h>
#include <wintrust.h>
#include <softpub.h>
#include <wincrypt.h>

namespace dlss {

static const wchar_t *kFileName = L"nvngx_dlssnr.dll";
enum { ID_GPU = 2001, ID_FILE, ID_VERSION, ID_SIGN, ID_ENGINE, ID_PICK, ID_FOLDER, ID_REMOVE, ID_CLOSE, ID_INTRO };

static HWND hDlg = nullptr;

static std::wstring Folder() { return dataDir + L"\\dlss"; }
static std::wstring InstalledPath() { return Folder() + L"\\" + kFileName; }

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
    case 50: return g.name + L" — RTX 50 (Blackwell): supportata dal file ufficiale";
    case 40: return g.name + L" — RTX 40 (Ada): serve un file modificato (segnalata funzionante)";
    case 30: return g.name + L" — RTX 30 (Ampere): serve un file modificato (non verificata)";
    case 20: return g.name + L" — RTX 20 (Turing): segnalata non funzionante";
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

// ---------------------------------------------------------------- window
static void Set(int id, const std::wstring &t) { SetWindowTextW(GetDlgItem(hDlg, id), t.c_str()); }

static void Refresh() {
    if (!hDlg) return;
    Set(ID_GPU, DescribeGpu(DetectGpu()));
    std::wstring p = InstalledPath();
    bool present = GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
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
    EnableWindow(GetDlgItem(hDlg, ID_REMOVE), present);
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
    if (!CopyFileW(src.c_str(), InstalledPath().c_str(), FALSE)) {
        MessageBoxW(hDlg, L"Non riesco a copiare il file nella cartella DLSS di Infinite Mirror.", L"DLSS 5", MB_ICONERROR);
        return;
    }
    AppendLog(L"[DLSS 5] file scelto: " + src + L" (copiato in " + Folder() + L")");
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

static HWND Ctl(const wchar_t *cls, const wchar_t *text, DWORD style, int x, int y, int w, int h, int id) {
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h), hDlg,
                             (HMENU)(INT_PTR)id, hInst, nullptr);
    SendMessageW(c, WM_SETFONT, (WPARAM)hFont, TRUE);
    return c;
}

static const int kW = 560, kH = 376;

static LRESULT CALLBACK Proc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        hDlg = hw;
        Ctl(L"STATIC",
            L"Infinite Mirror non include file NVIDIA: qui scegli il tuo nvngx_dlssnr.dll (DLSS 5 Neural Rendering). "
            L"Viene copiato nella cartella DLSS di Infinite Mirror, solo per questo utente di Windows.",
            SS_LEFT, 14, 12, kW - 28, 36, ID_INTRO);
        const wchar_t *labels[] = { L"Scheda video", L"File", L"Versione", L"Firma", L"Motore" };
        int ids[] = { ID_GPU, ID_FILE, ID_VERSION, ID_SIGN, ID_ENGINE };
        int y = 58;
        for (int i = 0; i < 5; i++) {
            Ctl(L"STATIC", labels[i], SS_LEFT, 14, y, 90, 20, -1);
            Ctl(L"STATIC", L"—", SS_LEFT | (ids[i] == ID_FILE ? SS_PATHELLIPSIS : 0), 108, y, kW - 122, i == 4 ? 92 : 36,
                ids[i]);
            y += 40;
        }
        Set(ID_ENGINE,
            L"Non ancora attivo. Il motore di DLSS 5 (funzione NGX 18) non ha un'interfaccia pubblica: "
            L"NVIDIA non l'ha documentata nel suo SDK. Il file resta pronto qui e verrà usato appena "
            L"l'interfaccia sarà disponibile. Nel frattempo, per migliorare l'immagine c'è l'upscaling FSR 1.");
        int by = kH - 46;
        Ctl(L"BUTTON", L"Scegli file…", BS_DEFPUSHBUTTON | WS_TABSTOP, 14, by, 130, 32, ID_PICK);
        Ctl(L"BUTTON", L"Apri cartella", BS_PUSHBUTTON | WS_TABSTOP, 152, by, 120, 32, ID_FOLDER);
        Ctl(L"BUTTON", L"Togli file", BS_PUSHBUTTON | WS_TABSTOP, 280, by, 110, 32, ID_REMOVE);
        Ctl(L"BUTTON", L"Chiudi", BS_PUSHBUTTON | WS_TABSTOP, kW - 124, by, 110, 32, ID_CLOSE);
        Refresh();
        return 0;
    }
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_PICK: PickFile(); break;
        case ID_FOLDER:
            CreateDirectoryW(Folder().c_str(), nullptr);
            ShellExecuteW(hw, L"open", Folder().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            break;
        case ID_REMOVE: RemoveFile(); break;
        case ID_CLOSE: case IDCANCEL: SendMessageW(hw, WM_CLOSE, 0, 0); break;
        }
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wp) != WA_INACTIVE) Refresh();  // the user may have put the file in the folder by hand
        return 0;
    case WM_CLOSE:
        EnableWindow(hMain, TRUE);
        DestroyWindow(hw);
        SetForegroundWindow(hMain);
        return 0;
    case WM_DESTROY:
        hDlg = nullptr;
        return 0;
    }
    return DefWindowProcW(hw, msg, wp, lp);
}

static void Open() {
    if (hDlg) { SetForegroundWindow(hDlg); return; }
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc = { sizeof(wc) };
        wc.lpfnWndProc = Proc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"InfiniteMirrorDlss";
        wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(1));
        RegisterClassExW(&wc);
        registered = true;
    }
    RECT rc = { 0, 0, S(kW), S(kH) }, mr;
    DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    AdjustWindowRect(&rc, style, FALSE);
    GetWindowRect(hMain, &mr);
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    HWND hw = CreateWindowExW(WS_EX_DLGMODALFRAME, L"InfiniteMirrorDlss", L"Configuratore DLSS 5", style | WS_VISIBLE,
                    mr.left + (mr.right - mr.left - w) / 2, mr.top + (mr.bottom - mr.top - h) / 2, w, h,
                    hMain, nullptr, hInst, nullptr);
    if (hw) EnableWindow(hMain, FALSE);   // modal: back to the main window only through Chiudi
}

// short summary for the main window's log at startup
static std::wstring Summary() {
    std::wstring p = InstalledPath();
    if (GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES) return L"";
    std::wstring v = VersionString(p, nullptr);
    return L"[DLSS 5] file presente" + (v.empty() ? L"" : L" (versione " + v + L")") +
           L", motore non ancora attivo (vedi Configuratore DLSS 5)";
}

}  // namespace dlss
