// Infinite Mirror - strings, controls, log, running programs.
#include "app.h"
#include <share.h>
#include <cstdio>
#include <cwctype>

static FILE *gLogFile = nullptr;               // %LOCALAPPDATA%\InfiniteMirror\log.txt, rewritten at each start

std::wstring Widen(const std::string &s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}
std::string Narrow(const std::wstring &w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

std::wstring Format(const wchar_t *f, ...) {
    wchar_t b[512];
    va_list a;
    va_start(a, f);
    vswprintf(b, 512, f, a);
    va_end(a);
    return b;
}
std::wstring GetText(int id) {
    HWND h = GetDlgItem(hMain, id);
    int n = GetWindowTextLengthW(h);
    std::wstring s(n, 0);
    if (n) GetWindowTextW(h, &s[0], n + 1);
    return s;
}
void SetText(int id, const std::wstring &s) { SetWindowTextW(GetDlgItem(hMain, id), s.c_str()); }
bool Checked(int id) { return SendDlgItemMessageW(hMain, id, BM_GETCHECK, 0, 0) == BST_CHECKED; }
void Check(int id, bool v) { SendDlgItemMessageW(hMain, id, BM_SETCHECK, v ? BST_CHECKED : BST_UNCHECKED, 0); }
int ComboSel(int id) { return (int)SendDlgItemMessageW(hMain, id, CB_GETCURSEL, 0, 0); }
void ComboSet(int id, int i) { SendDlgItemMessageW(hMain, id, CB_SETCURSEL, i, 0); }

void AppendLog(const std::wstring &line) {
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

std::wstring Quote(const std::wstring &a) {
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

std::wstring Trim(const std::wstring &s) {
    size_t a = 0, b = s.size();
    while (a < b && iswspace(s[a])) a++;
    while (b > a && iswspace(s[b - 1])) b--;
    return s.substr(a, b - a);
}

void Enable(int id, bool v) { EnableWindow(GetDlgItem(hMain, id), v); }
void Show(int id, bool v) { ShowWindow(GetDlgItem(hMain, id), v ? SW_SHOW : SW_HIDE); }

bool FileExists(const std::wstring &path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

void LogRaw(const std::string &line) {
    if (!gLogFile) return;
    fprintf(gLogFile, "%s\n", line.c_str());
    fflush(gLogFile);
}

void OpenLogFile() {
    if (gLogFile) { fclose(gLogFile); gLogFile = nullptr; }
    std::wstring path = dataDir + L"\\log.txt";
    gLogFile = _wfsopen(path.c_str(), L"w", _SH_DENYNO);
    if (!gLogFile) {  // e.g. still open in an editor: use a second name
        path = dataDir + L"\\log-" + std::to_wstring(GetCurrentProcessId()) + L".txt";
        gLogFile = _wfsopen(path.c_str(), L"w", _SH_DENYNO);
    }
    if (!gLogFile) AppendLog(L"Attenzione: impossibile salvare il log su file.");
}

void RunThread(LPTHREAD_START_ROUTINE f, void *param) {
    if (HANDLE h = CreateThread(nullptr, 0, f, param, 0, nullptr)) CloseHandle(h);
}

std::string RunProgram(const std::wstring &cmd, int timeoutMs, int *code) {
    std::string out;
    if (code) *code = -1;
    SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
    HANDLE r = nullptr, w = nullptr;
    if (!CreatePipe(&r, &w, &sa, 0)) return out;
    SetHandleInformation(r, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOEXW si = {};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdOutput = si.StartupInfo.hStdError = w;
    // only this pipe is inherited, not those of the receiver
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<BYTE> list(size);
    si.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)list.data();
    InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size);
    UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &w, sizeof(w), nullptr, nullptr);
    PROCESS_INFORMATION pi = {};
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    BOOL ok = CreateProcessW(nullptr, buf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT,
                             nullptr, exeDir.c_str(), &si.StartupInfo, &pi);
    DeleteProcThreadAttributeList(si.lpAttributeList);
    CloseHandle(w);
    if (!ok) {
        CloseHandle(r);
        return out;
    }
    AssignProcessToJobObject(hJob, pi.hProcess);
    ResumeThread(pi.hThread);
    // not until the pipe closes: adb leaves its server behind, which may keep it open
    ULONGLONG end = GetTickCount64() + (ULONGLONG)timeoutMs;
    for (bool ended = false;;) {
        DWORD n = 0;
        while (PeekNamedPipe(r, nullptr, 0, nullptr, &n, nullptr) && n > 0) {
            char b[4096];
            if (!ReadFile(r, b, sizeof b, &n, nullptr) || !n) break;
            out.append(b, n);
        }
        if (ended) break;
        ended = WaitForSingleObject(pi.hProcess, 20) == WAIT_OBJECT_0;
        if (!ended && GetTickCount64() > end) {
            TerminateProcess(pi.hProcess, 1);
            break;
        }
        DWORD c = 0;
        if (ended && code && GetExitCodeProcess(pi.hProcess, &c)) *code = (int)c;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(r);
    return out;
}
