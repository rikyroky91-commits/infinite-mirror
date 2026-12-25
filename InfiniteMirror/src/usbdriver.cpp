// Infinite Mirror - the USB driver of the Switch. The console does not tell Windows which driver it wants, so the first
// time it has none. The right one, WinUSB, is part of Windows and signed by Microsoft: this puts it on the console, as
// Device Manager does with "Let me pick from a list > Universal Serial Bus devices > WinUsb Device". No file is added
// to Windows. It takes an elevated copy of this program ("InfiniteMirror.exe --switch-driver", see main.cpp).
#include "app.h"
#include <setupapi.h>
#include <newdev.h>
#include <shellapi.h>
#include <cstdio>

static const wchar_t kDevice[] = L"USB\\VID_1209&PID_5F1E";                                 // Switch Frame Tap, NXBeam
static const wchar_t kInterface[] = L"{6D1F2C1B-7B0B-4B5C-9C39-0F5C1B8F3A52}\0";            // where uxplay.exe finds it
static const GUID kUsbDeviceClass = { 0x88BAE032, 0x5A81, 0x49F0, { 0xBC, 0x3D, 0xA4, 0xFF, 0x13, 0x82, 0x16, 0xD6 } };

static HRESULT LastError() { return HRESULT_FROM_WIN32(GetLastError() ? GetLastError() : ERROR_GEN_FAILURE); }

static bool FindSwitch(std::wstring &instance) {
    HDEVINFO set = SetupDiGetClassDevsW(nullptr, L"USB", nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (set == INVALID_HANDLE_VALUE) return false;
    SP_DEVINFO_DATA d = { sizeof d };
    const size_t n = wcslen(kDevice);
    for (DWORD i = 0; instance.empty() && SetupDiEnumDeviceInfo(set, i, &d); i++) {
        wchar_t ids[1024] = L"", id[512];
        if (SetupDiGetDeviceRegistryPropertyW(set, &d, SPDRP_HARDWAREID, nullptr, (BYTE *)ids, sizeof ids - 4, nullptr) &&
            !_wcsnicmp(ids, kDevice, n) && (!ids[n] || ids[n] == L'&') &&
            SetupDiGetDeviceInstanceIdW(set, &d, id, 512, nullptr)) instance = id;
    }
    SetupDiDestroyDeviceInfoList(set);
    return !instance.empty();
}

// "WinUsb Device" among the drivers of winusb.inf that suit the class of this device
static bool PickWinUsb(HDEVINFO set, SP_DEVINFO_DATA *d, SP_DRVINFO_DATA_W &driver) {
    SP_DEVINSTALL_PARAMS_W p = { sizeof p };
    if (!SetupDiGetDeviceInstallParamsW(set, d, &p)) return false;
    p.Flags |= DI_ENUMSINGLEINF;
    p.FlagsEx |= DI_FLAGSEX_ALLOWEXCLUDEDDRVS;
    const UINT len = GetWindowsDirectoryW(p.DriverPath, MAX_PATH);
    if (!len || len > MAX_PATH - 20) return false;
    wcscat(p.DriverPath, L"\\INF\\winusb.inf");
    if (!SetupDiSetDeviceInstallParamsW(set, d, &p) || !SetupDiBuildDriverInfoList(set, d, SPDIT_CLASSDRIVER)) return false;
    for (DWORD i = 0; ; i++) {
        driver = {};
        driver.cbSize = sizeof driver;
        if (!SetupDiEnumDriverInfoW(set, d, SPDIT_CLASSDRIVER, i, &driver)) break;
        std::vector<BYTE> room(4096);
        auto *detail = (SP_DRVINFO_DETAIL_DATA_W *)room.data();
        detail->cbSize = sizeof *detail;
        if ((SetupDiGetDriverInfoDetailW(set, d, &driver, detail, (DWORD)room.size(), nullptr) ||
             GetLastError() == ERROR_INSUFFICIENT_BUFFER) && !_wcsicmp(detail->HardwareID, L"USB\\MS_COMP_WINUSB")) return true;
    }
    SetupDiDestroyDriverInfoList(set, d, SPDIT_CLASSDRIVER);
    SetLastError(ERROR_NO_COMPAT_DRIVERS);
    return false;
}

HRESULT InstallSwitchDriver() {
    std::wstring instance;
    if (!FindSwitch(instance)) return HRESULT_FROM_WIN32(ERROR_DEVICE_NOT_CONNECTED);
    HRESULT hr = E_FAIL;
    for (int attempt = 0; attempt < 2 && FAILED(hr); attempt++) {
        HDEVINFO set = SetupDiCreateDeviceInfoList(nullptr, nullptr);
        if (set == INVALID_HANDLE_VALUE) return LastError();
        SP_DEVINFO_DATA d = { sizeof d };
        SP_DRVINFO_DATA_W driver = {};
        BOOL reboot = FALSE;
        if (!SetupDiOpenDeviceInfoW(set, instance.c_str(), nullptr, 0, &d)) hr = LastError();
        else if (!PickWinUsb(set, &d, driver)) {
            hr = LastError();
            // a device without a driver has no class, and one with another driver a different one: only the drivers of
            // its own class are offered, so give it the class of WinUSB and look again
            wchar_t cls[64];
            StringFromGUID2(kUsbDeviceClass, cls, 64);
            if (attempt == 0) SetupDiSetDeviceRegistryPropertyW(set, &d, SPDRP_CLASSGUID, (const BYTE *)cls, (DWORD)((wcslen(cls) + 1) * sizeof(wchar_t)));
        } else {
            // the name under which programs can open it; winusb.inf does not give one
            HKEY key = SetupDiCreateDevRegKeyW(set, &d, DICS_FLAG_GLOBAL, 0, DIREG_DEV, nullptr, nullptr);
            if (key == INVALID_HANDLE_VALUE) hr = LastError();
            else {
                const LSTATUS rc = RegSetValueExW(key, L"DeviceInterfaceGUIDs", 0, REG_MULTI_SZ, (const BYTE *)kInterface, sizeof kInterface);
                RegCloseKey(key);
                hr = HRESULT_FROM_WIN32(rc);
                if (rc == ERROR_SUCCESS)
                    hr = SetupDiSetSelectedDriverW(set, &d, &driver) && DiInstallDevice(nullptr, set, &d, &driver, 0, &reboot) ? S_OK : LastError();
            }
            attempt = 2;
        }
        SetupDiDestroyDeviceInfoList(set);
    }
    return hr;
}

static DWORD WINAPI DriverThread(LPVOID) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    SHELLEXECUTEINFOW sei = { sizeof(sei) };
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    sei.hwnd = hMain;
    sei.lpVerb = L"runas";
    sei.lpFile = self;
    sei.lpParameters = L"--switch-driver";
    sei.nShow = SW_HIDE;
    std::string msg = "[Switch] driver USB: operazione annullata.";
    if (ShellExecuteExW(&sei) && sei.hProcess) {
        DWORD code = (DWORD)E_FAIL;
        if (WaitForSingleObject(sei.hProcess, 60000) == WAIT_OBJECT_0) GetExitCodeProcess(sei.hProcess, &code);
        CloseHandle(sei.hProcess);
        char hex[16];
        snprintf(hex, sizeof hex, "0x%08lX", (unsigned long)code);
        msg = code == 0 ? "[Switch] driver USB installato."
                        : std::string("[Switch] driver USB non installato (codice ") + hex + "). In alternativa: programma Zadig, dispositivo 1209 5F1E, driver WinUSB.";
    }
    CoUninitialize();
    PostMessageW(hMain, WM_APP_LINE, 0, (LPARAM)new std::string(msg));
    return 0;
}

void OfferSwitchDriver() {
    static bool asking = false;
    if (asking) return;
    asking = true;
    const int answer = MessageBoxW(hMain,
        L"La Switch è collegata con il cavo, ma Windows non le ha ancora dato un driver.\n\n"
        L"Quello giusto (WinUSB, di Microsoft) è già in Windows: posso assegnarglielo adesso. Riguarda solo la Switch "
        L"e si fa una volta sola. Windows chiederà il permesso di amministratore.\n\nProcedere?",
        L"Switch via USB", MB_YESNO | MB_ICONQUESTION);
    asking = false;
    if (answer == IDYES) RunThread(DriverThread, nullptr);
    else AppendLog(L"[Switch] senza driver USB non posso ricevere il video dal cavo. Premi Ferma e Avvia per riprovare.");
}
