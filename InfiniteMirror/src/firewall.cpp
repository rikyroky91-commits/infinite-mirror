// Infinite Mirror - Windows firewall.
#include "app.h"
#include <shellapi.h>
#include <netfw.h>
#include <cstdio>

// Adds the inbound rule for uxplay.exe through the Windows Firewall COM API. It runs in a second,
// elevated copy of this program ("InfiniteMirror.exe --firewall", see main.cpp): no shell, no script
// file, any character in the folder name, and the result is one clear HRESULT.
// the firewall GUIDs (MinGW's libuuid does not carry them)
static const CLSID kClsidFwPolicy2 = { 0xE2B3C97F, 0x6AE1, 0x41AC, { 0x81, 0x7A, 0xF6, 0xF9, 0x21, 0x66, 0xD7, 0xDD } };
static const IID kIidFwPolicy2 = { 0x98325047, 0xC671, 0x4174, { 0x8D, 0x81, 0xDE, 0xFC, 0xD3, 0xF0, 0x31, 0x86 } };
static const CLSID kClsidFwRule = { 0x2C5BC43E, 0x3369, 0x4C33, { 0xAB, 0x0C, 0xBE, 0x94, 0x69, 0x67, 0x7A, 0xF4 } };
static const IID kIidFwRule = { 0xAF230D27, 0xBABA, 0x4E42, { 0xAC, 0xED, 0xF5, 0x24, 0xF2, 0x2C, 0xFC, 0xE2 } };

HRESULT AddFirewallRule(const std::wstring &program) {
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

void OpenFirewall() {
    RunThread(FirewallThread, nullptr);
}
