// Infinite Mirror - the receiver process (uxplay.exe): command line, start, stop.
//
// It talks through pipes: stdout carries "@@" lines (see reports.cpp) and its log, stdin takes commands:
//   prop <name> <value>   property of the video window: fullscreen, upscaling, frame-generation, neural-rendering...
//   aspect <keep> <x> <y> · input on|off · hid on|off · key · quit
#include "app.h"

HANDLE hJob = nullptr;
bool running = false;
static PROCESS_INFORMATION child = {};
static HANDLE hReadPipe = nullptr;             // child's stdout/stderr
static HANDLE hCmdPipe = nullptr;              // child's stdin
static bool restartPending = false;            // start again as soon as the current receiver has exited
static bool ownSink = false;

DWORD ReceiverPid() { return child.dwProcessId; }
bool OwnSink() { return ownSink; }

void SendCmd(const std::string &cmd) {
    if (!running || !hCmdPipe) return;
    std::string l = cmd + "\n";
    DWORD n;
    WriteFile(hCmdPipe, l.data(), (DWORD)l.size(), &n, nullptr);
}

static std::wstring BuildArgs() {
    std::vector<std::wstring> a;
    auto add = [&](std::initializer_list<std::wstring> words) { a.insert(a.end(), words); };
    const bool airplay = g.source == SRC_IPHONE;
    // the name is also the title of the video window
    add({ L"-n", IsSwitch() ? L"Nintendo Switch - Infinite Mirror" : IsAndroid() ? L"Android - Infinite Mirror"
                 : g.name.empty() ? L"Infinite Mirror" : g.name, L"-nh", L"-stats" });

    bool h265 = false;
    if (IsSwitch()) {
        // on the network it is found by its broadcast or a scan; the last address is tried first
        const std::wstring last = !g.nxIp.empty() ? g.nxIp : g.nxLast, first = last.empty() ? L"" : L":" + last;
        add({ L"-nx", g.nxLink == NX_USB ? L"usb" : g.nxLink == NX_ANY ? L"any" + first : !g.nxIp.empty() ? g.nxIp : L"auto" + first });
    } else {
        const ResOption &r = kRes[g.res];
        const std::wstring fps = g.fps == 0 ? L"30" : L"60";
        h265 = g.codec == 0 || r.h > 1080;
        if (h265) add({ L"-h265" });
        if (IsAndroid()) add({ L"-android", android::Options() });
        else add({ L"-s", std::to_wstring(r.w) + L"x" + std::to_wstring(r.h) + L"@" + fps, L"-fps", fps });
    }

    // decoding / display path. UxPlay rewrites "h264" -> "h265" in these names for the H.265 pipeline.
    std::wstring sink;
    const bool hdr = g.hdr && h265 && airplay && g.engine != ENGINE_CPU;
    if (g.engine == ENGINE_D3D12) {
        add({ L"-vd", L"d3d12h264dec", L"-vc", L"d3d12convert" });
        if (!hdr) {
            // our own Direct3D 12 window, the same for every source: F3, F4, F6, F7, F8 switch its effects while playing
            sink = L"imd3d12sink";
            if (g.upscale) sink += L" upscaling=true";
            sink += std::wstring(L" sharpness=") + kSharpness[g.sharpness];
            if (!g.rtx) sink += L" rtx-upscaling=false";
            if (g.framegen) sink += L" frame-generation=true";
            if (g.toHdr) sink += L" sdr-to-hdr=true";
            if (g.neural) sink += L" neural-rendering=true";
            if (g.neuralIntensity != 100) sink += L" neural-intensity=" + std::to_wstring(g.neuralIntensity / 100) + L"." +
                                                  std::to_wstring(100 + g.neuralIntensity % 100).substr(1);
        } else {
            sink = L"d3d12videosink fullscreen-on-alt-enter=true";  // HDR10 output (10 bit), no effects
        }
    } else {
        if (g.engine == ENGINE_D3D11) add({ L"-vd", L"d3d11h264dec", L"-vc", L"d3d11convert" });
        else add({ L"-avdec" });
        sink = L"d3d11videosink fullscreen-toggle-mode=alt-enter+property";
    }
    ownSink = sink.rfind(L"imd3d12sink", 0) == 0;
    if (g.fullscreen) sink += L" fullscreen=true";
    if (g.aspect == 2) sink += L" force-aspect-ratio=false";
    if (hdr) sink += L" display-format=r10g10b10a2-unorm";
    // QoS lets the sink tell the decoder to skip "late" frames: on Wi-Fi jitter that shows up as stutter
    sink += L" qos=false";
    if (g.latency == LAT_ULTRA) sink += L" max-lateness=-1";  // never discard a frame for being late: show it now
    if (g.latency == LAT_SMOOTH) sink += L" ts-offset=" + std::to_wstring((long long)g.bufferMs * 1000000LL);
    add({ L"-vs", sink });

    if (g.latency == LAT_ULTRA) {
        // no waiting on timestamps, only the newest decoded frame kept. Audio alone keeps 40 ms against Wi-Fi
        // jitter (plus ~43 ms of sink latency): in tests this absorbed 45 ms stalls without crackling
        add({ L"-vsync", L"no", L"-lowlat", L"-ajitter", L"40" });
    } else if (g.latency == LAT_SMOOTH) {
        add({ L"-vsync", std::to_wstring(g.bufferMs) });       // delay audio by the same amount
    }
    if (!g.audio) add({ L"-as", L"0" });
    // Ultra: a 50 ms device buffer with 10 ms periods. "low-latency=true" (3 ms periods) made the
    // timestamped audio realign about every 2 s in tests (7 discontinuities in 12 s, each a click).
    else if (g.latency == LAT_ULTRA) add({ L"-as", L"wasapi2sink buffer-time=50000 latency-time=10000" });

    if (airplay) {
        if (g.usePin) {
            std::wstring pin;
            for (wchar_t c : g.pin) if (c >= L'0' && c <= L'9') pin += c;
            add({ L"-pin" });
            if (pin.size() == 4 && pin != L"0000") add({ pin });  // otherwise UxPlay picks a random PIN (shown in the log)
            add({ L"-reg", dataDir + L"\\register.txt" });
        }
        add({ L"-key", dataDir + L"\\identity.pem" });   // stable identity across restarts
    }

    std::wstring cmd = Quote(exeDir + L"\\uxplay.exe");
    for (auto &s : a) cmd += L" " + Quote(s);
    return cmd;
}

static DWORD WINAPI ReaderThread(LPVOID) {
    std::string pending;
    char buf[4096];
    DWORD n;
    while (ReadFile(hReadPipe, buf, sizeof(buf), &n, nullptr) && n > 0) {
        pending.append(buf, n);
        size_t pos;
        while ((pos = pending.find('\n')) != std::string::npos) {
            std::string line = pending.substr(0, pos);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            pending.erase(0, pos + 1);
            PostMessageW(hMain, WM_APP_LINE, 0, (LPARAM)new std::string(line));
        }
    }
    if (!pending.empty()) PostMessageW(hMain, WM_APP_LINE, 0, (LPARAM)new std::string(pending));
    PostMessageW(hMain, WM_APP_EXIT, 0, 0);
    return 0;
}

// null value = remove it
static void SetEnv(const wchar_t *k, const std::wstring *v) { SetEnvironmentVariableW(k, v ? v->c_str() : nullptr); }

static void SetEnvironment() {
    // portable GStreamer: plugins shipped in .\lib\gstreamer-1.0
    const std::wstring plugins = exeDir + L"\\lib\\gstreamer-1.0", registry = dataDir + L"\\gst-registry.bin", no = L"no";
    if (FileExists(plugins)) {
        SetEnv(L"GST_PLUGIN_PATH_1_0", &plugins);
        SetEnv(L"GST_PLUGIN_SYSTEM_PATH_1_0", &plugins);
        SetEnv(L"GST_REGISTRY_1_0", &registry);
        SetEnv(L"GST_REGISTRY_FORK", &no);
    }
    SetEnv(L"HOME", &dataDir);

    const std::wstring adb = android::Adb();
    SetEnv(L"IM_ADB", IsAndroid() && !adb.empty() ? &adb : nullptr);

    // the user's DLSS 5 file, also when the effect starts switched off: F6 may switch it on
    const std::wstring runtime = dlss::InstalledPath();
    SetEnv(L"IM_DLSSNR_RUNTIME", dlss::Allowed(hMain, false) ? &runtime : nullptr);

    // direct mode: announce the hotspot address, so the iPhone connects straight to it
    // (the other sources need nothing: they search the hotspot network too)
    gHotspotIp = gHotspotOn ? FindHotspotIPv4() : "";
    const std::wstring ip = Widen(gHotspotIp);
    const bool announce = g.source == SRC_IPHONE && !ip.empty();
    SetEnv(L"INFINITE_MIRROR_MDNS_IPV4", announce ? &ip : nullptr);
    if (announce) AppendLog(L"[hotspot] il ricevitore si annuncia sull'hotspot (" + ip + L")");
    else if (gHotspotOn && g.source == SRC_IPHONE) AppendLog(L"[hotspot] indirizzo dell'hotspot non trovato: annuncio sulla rete normale");
}

void StartReceiver() {
    if (running) return;
    ReadUi();
    if (g.neural && !dlss::Allowed(hMain, true)) {
        g.neural = false;
        Check(CTL_NEURAL, false);
    }
    SaveSettings();
    if (!FileExists(exeDir + L"\\uxplay.exe")) {
        MessageBoxW(hMain, L"uxplay.exe non trovato accanto ad InfiniteMirror.exe.", L"Infinite Mirror", MB_ICONERROR);
        return;
    }
    if (IsAndroid() && android::Adb().empty()) {
        MessageBoxW(hMain, L"Manca adb\\adb.exe accanto a InfiniteMirror.exe: riscarica la cartella completa del programma.",
                    L"Infinite Mirror", MB_ICONERROR);
        return;
    }
    OpenLogFile();
    SetEnvironment();

    SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
    HANDLE hOutWrite, hInRead;
    if (!CreatePipe(&hReadPipe, &hOutWrite, &sa, 0)) return;
    SetHandleInformation(hReadPipe, HANDLE_FLAG_INHERIT, 0);
    if (!CreatePipe(&hInRead, &hCmdPipe, &sa, 0)) { CloseHandle(hReadPipe); CloseHandle(hOutWrite); return; }
    SetHandleInformation(hCmdPipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si = { sizeof(si) };
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = hOutWrite;
    si.hStdError = hOutWrite;
    si.hStdInput = hInRead;

    std::wstring cmd = BuildArgs();
    AppendLog(L"> " + cmd);
    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(0);
    // higher CPU priority so other programs cannot delay frame delivery
    DWORD prio = g.latency == LAT_ULTRA ? HIGH_PRIORITY_CLASS : ABOVE_NORMAL_PRIORITY_CLASS;
    BOOL ok = CreateProcessW(nullptr, cmdBuf.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW | CREATE_SUSPENDED | prio, nullptr, exeDir.c_str(), &si, &child);
    CloseHandle(hOutWrite);
    CloseHandle(hInRead);
    if (!ok) {
        AppendLog(L"Errore: impossibile avviare uxplay.exe (codice " + std::to_wstring(GetLastError()) + L")");
        CloseHandle(hReadPipe); hReadPipe = nullptr;
        CloseHandle(hCmdPipe); hCmdPipe = nullptr;
        return;
    }
    AssignProcessToJobObject(hJob, child.hProcess);  // receiver dies with the app
    ResumeThread(child.hThread);
    RunThread(ReaderThread, nullptr);
    running = true;
    NewSession();
    SetSettingsEnabled(false);
    ResetStatus(WaitingText());
    UpdateNetwork(true);
    if (g.input && !IsSwitch()) SetInput(true);
}

static DWORD WINAPI StopWaiterThread(LPVOID param) {
    HANDLE hProc = (HANDLE)param;
    if (WaitForSingleObject(hProc, 3000) == WAIT_TIMEOUT) TerminateProcess(hProc, 0);
    CloseHandle(hProc);
    return 0;
}

void StopReceiver() {
    if (!running || !child.hProcess) return;
    Enable(CTL_STOP, false);
    live.neuralStarting = false;               // it ends because we ask
    SendCmd("quit");
    if (hCmdPipe) { CloseHandle(hCmdPipe); hCmdPipe = nullptr; }
    HANDLE hDup = nullptr;
    if (DuplicateHandle(GetCurrentProcess(), child.hProcess, GetCurrentProcess(), &hDup,
                        SYNCHRONIZE | PROCESS_TERMINATE, FALSE, 0)) {
        HANDLE hThread = CreateThread(nullptr, 0, StopWaiterThread, hDup, 0, nullptr);
        if (hThread) CloseHandle(hThread);
        else { CloseHandle(hDup); TerminateProcess(child.hProcess, 0); }
    } else {
        TerminateProcess(child.hProcess, 0);
    }
}

void RestartReceiver() {
    if (!running) return;
    restartPending = true;
    StopReceiver();
}

void ReceiverExited() {
    DWORD code = 0;
    WaitForSingleObject(child.hProcess, 1000);  // its output has ended, it is about to
    GetExitCodeProcess(child.hProcess, &code);
    CloseHandle(child.hProcess); CloseHandle(child.hThread);
    CloseHandle(hReadPipe); hReadPipe = nullptr;
    if (hCmdPipe) { CloseHandle(hCmdPipe); hCmdPipe = nullptr; }
    child = {};
    running = false;
    const bool neuralCrash = live.neuralStarting && code != 0;
    NewSession();
    ShowWindow(hOsd, SW_HIDE);
    SetSettingsEnabled(true);
    Check(CTL_FULLSCREEN, g.fullscreen);
    ResetStatus(L"Fermo");
    wchar_t c[16];
    swprintf(c, 16, code > 0xFFFF ? L"0x%08lX" : L"%lu", code);
    AppendLog(std::wstring(L"Ricevitore fermato (codice ") + c + L").");
    if (neuralCrash) {
        g.neural = false;
        Check(CTL_NEURAL, false);
        SaveSettings();
        AppendLog(L"[DLSS 5] il file scelto ha bloccato il ricevitore: DLSS 5 spento, riparto senza.");
        restartPending = true;
    }
    if (restartPending) { restartPending = false; StartReceiver(); }
}

void CloseReceiver() {
    restartPending = false;
    if (!running || !child.hProcess) return;
    // let uxplay quit on its own (mDNS goodbye: the iPhone stops listing this PC at once) before
    // the job object kills it with this app
    HANDLE proc = child.hProcess;
    StopReceiver();
    WaitForSingleObject(proc, 2000);
}
