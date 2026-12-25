// Infinite Mirror - Windows front-end for the (patched) UxPlay receiver core. app.h lists the parts.
// Native Win32, no runtime dependencies besides the files shipped next to it.
#include "app.h"
#include <shellapi.h>
#include <shlobj.h>

Settings g;
std::vector<ResOption> kRes;
HINSTANCE hInst;
HWND hMain, hLog, hOsd;
HFONT hFont, hFontBold, hFontOsd;
int dpi = 96;
std::wstring exeDir, dataDir, iniPath;

static void FindFolders() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    exeDir = path;
    exeDir = exeDir.substr(0, exeDir.find_last_of(L"\\/"));
    // another place for settings and log: for tests, or for a copy on a USB stick
    wchar_t own[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"INFINITE_MIRROR_DATA", own, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        dataDir = own;
        CreateDirectoryW(own, nullptr);
    } else {
        PWSTR appdata = nullptr;
        SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &appdata);
        const std::wstring base = appdata ? appdata : exeDir;
        CoTaskMemFree(appdata);
        dataDir = base + L"\\InfiniteMirror";
        if (CreateDirectoryW(dataDir.c_str(), nullptr)) {
            // first start under the new name: keep settings, receiver identity (no re-pairing) and PIN registrations
            for (const wchar_t *f : { L"\\settings.ini", L"\\identity.pem", L"\\register.txt" })
                CopyFileW((base + L"\\AirPlayPC" + f).c_str(), (dataDir + f).c_str(), TRUE);
        }
    }
    iniPath = dataDir + L"\\settings.ini";
}

static void ReadScreen() {
    HDC dc = GetDC(nullptr);
    int sw = GetDeviceCaps(dc, DESKTOPHORZRES), sh = GetDeviceCaps(dc, DESKTOPVERTRES);
    dpi = GetDeviceCaps(dc, LOGPIXELSY);
    ReleaseDC(nullptr, dc);
    kRes = { { sw, sh, L"Come questo schermo (" + std::to_wstring(sw) + L" x " + std::to_wstring(sh) + L")" },
             { 1920, 1080, L"1920 x 1080 (Full HD)" },
             { 1280, 720, L"1280 x 720 (HD, più reattivo)" },
             { 2560, 1440, L"2560 x 1440 (QHD, serve H.265)" },
             { 3840, 2160, L"3840 x 2160 (4K, serve H.265)" } };
}

static void CreateFonts() {
    NONCLIENTMETRICSW ncm = { sizeof(ncm) };
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);
    hFont = CreateFontIndirectW(&ncm.lfMessageFont);
    ncm.lfMessageFont.lfWeight = FW_BOLD;
    hFontBold = CreateFontIndirectW(&ncm.lfMessageFont);
    hFontOsd = CreateFontW(-S(15), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY,
                           FIXED_PITCH, L"Consolas");
}

static void CreateMainWindow() {
    WNDCLASSEXW wc = { sizeof(wc) };
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"InfiniteMirrorWindow";
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(1));
    wc.hIconSm = wc.hIcon;
    RegisterClassExW(&wc);
    RECT rc = { 0, 0, S(kClientW), S(kClientH) };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&rc, style, FALSE);
    hMain = CreateWindowExW(0, wc.lpszClassName, L"Infinite Mirror — iPhone, Android e Nintendo Switch su Windows", style,
                            CW_USEDEFAULT, CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top,
                            nullptr, nullptr, hInst, nullptr);
}

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, PWSTR, int show) {
    hInst = hi;
    FindFolders();

    // elevated helpers: the firewall rule for uxplay.exe next to this program, the USB driver of the Switch
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool firewallHelper = argv && argc == 2 && wcscmp(argv[1], L"--firewall") == 0;
    bool driverHelper = argv && argc == 2 && wcscmp(argv[1], L"--switch-driver") == 0;
    if (argv) LocalFree(argv);
    if (firewallHelper) {
        HRESULT hr = AddFirewallRule(exeDir + L"\\uxplay.exe");
        return SUCCEEDED(hr) ? 0 : (int)hr;
    }
    if (driverHelper) {
        HRESULT hr = InstallSwitchDriver();
        return SUCCEEDED(hr) ? 0 : (int)hr;
    }

    // one instance only: a second launch brings the existing window to the front. A copy with a data folder of its
    // own is another program.
    std::wstring only = L"InfiniteMirror-single-instance";
    if (GetEnvironmentVariableW(L"INFINITE_MIRROR_DATA", nullptr, 0) > 1)
        for (wchar_t c : dataDir) only += c == L'\\' ? L'/' : (wchar_t)towlower(c);
    HANDLE single = CreateMutexW(nullptr, TRUE, only.c_str());
    if (single && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = FindWindowW(L"InfiniteMirrorWindow", nullptr);
        if (other) { ShowWindow(other, SW_RESTORE); SetForegroundWindow(other); }
        return 0;
    }

    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_STANDARD_CLASSES | ICC_BAR_CLASSES };
    InitCommonControlsEx(&icc);

    // the receiver and adb end with this app, whatever the reason
    hJob = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION jl = {};
    jl.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &jl, sizeof(jl));

    ReadScreen();
    LoadSettings();
    CreateFonts();
    CreateOsd();
    CreateMainWindow();
    BuildUi();
    ShowWindow(hMain, show);
    InstallShortcuts();
    ReadHotspotState();

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0)) {
        HWND top = GetAncestor(m.hwnd, GA_ROOT);
        if (!IsDialogMessageW(top ? top : hMain, &m)) { TranslateMessage(&m); DispatchMessageW(&m); }
    }
    return 0;
}
