// Infinite Mirror - what the receiver says. Lines that start with "@@" are for this program, the rest goes to the log.
//   all sources    @@STATS, @@QP <average> <worst> (Android; what the Switch writes there is always 24), @@SOURCE <caps>, @@DISPLAY <caps>, @@CLIENT <ok|denied>|<name>|<model>, @@DISCONNECTED,
//                  @@STATUS <n>|<title>|<detail> (why there is no picture; empty title = it is back), @@KEY DoubleClick
//   Switch         @@NXSEARCH <what>, @@NXFOUND <ip>|usb, @@NXINI <setting>, @@NXLOG <line>, @@NXEND
//   Android        @@ANDROID searching | serial=.. sdk=.. dex=0|1
//   video window   @@UPSCALE, @@UNSCALE on <sent> <drawn> ..|mismatch ..|off, @@SLOW <where the time goes>,
//                  @@HDR on rtx|own <white> <peak>|off|unavailable screen|converter, @@FG, @@FGRATE, @@NR, @@INPUT captured|released
//   iPhone input   @@HID waiting|connected|off|unavailable <why>
#include "app.h"
#include <cstdio>
#include <algorithm>

Live live;
std::wstring gUpState, gFgState, gHdrState, gNrState;
static std::string lastSource;                 // what the last @@SOURCE said: a device that comes back with the same picture gets no new one
static std::wstring hdrFromSource, hdrConverter;   // whether the device sends HDR; what makes HDR of its SDR, "" = nothing
static std::vector<double> recentNetMins;      // per-second best delay on the way here, last ~30 s

// the state a new receiver starts with
void NewSession() {
    live = Live();
    recentNetMins.clear();
    lastSource.clear();
    hdrConverter.clear();
    nx::NewSession();
    const wchar_t *no = L"non disponibile (decodifica/HDR)";
    gUpState = !OwnSink() ? no : g.upscale ? L"acceso" : L"spento";
    gFgState = !OwnSink() ? no : g.framegen ? L"accesa" : L"spenta";
    gHdrState = !OwnSink() ? no : g.toHdr ? L"acceso" : L"spento";
    gNrState = !OwnSink() ? no : g.neural ? L"acceso" : L"spento";
    SetOsdStats(L"");
}

// what follows the prefix, or null
static const char *After(const std::string &line, const char *prefix) {
    size_t n = strlen(prefix);
    return line.compare(0, n, prefix) == 0 ? line.c_str() + n : nullptr;
}

// "a|b|c" -> three parts, the last one takes the rest
static std::vector<std::string> Split(const std::string &s, size_t parts) {
    std::vector<std::string> v;
    size_t p = 0;
    while (v.size() + 1 < parts) {
        size_t e = s.find('|', p);
        if (e == std::string::npos) break;
        v.push_back(s.substr(p, e - p));
        p = e + 1;
    }
    v.push_back(s.substr(p));
    v.resize(parts);
    return v;
}

static std::string CapsField(const std::string &caps, const std::string &key) {
    size_t p = caps.find(key + "=");
    if (p == std::string::npos) return "";
    p += key.size() + 1;
    if (p < caps.size() && caps[p] == '(') { size_t q = caps.find(')', p); if (q != std::string::npos) p = q + 1; }
    if (p >= caps.size()) return "";
    size_t e = caps.find_first_of(",;", p);
    std::string v = caps.substr(p, e == std::string::npos ? std::string::npos : e - p);
    if (v.size() >= 2 && v.front() == '"') v = v.substr(1, v.size() - 2);
    return v;
}

static bool IsHdrColorimetry(const std::string &c) {
    if (c.find("pq") != std::string::npos || c.find("hlg") != std::string::npos ||
        c.find("2084") != std::string::npos || c.find("arib") != std::string::npos) return true;
    // numeric form range:matrix:transfer:primaries — transfer 14 = SMPTE 2084 (PQ), 15 = ARIB STD-B67 (HLG)
    int r, m, t, p;
    if (sscanf(c.c_str(), "%d:%d:%d:%d", &r, &m, &t, &p) == 4) return t == 14 || t == 15;
    return false;
}

// ------------------------------------------------------------------ statistics, once a second
// Best delay on the way here in the last ~30 s = the normal one; anything well above it is a frame that got stuck
// (Wi-Fi or device side).
static std::wstring NetworkDelay(double netmin, double netmax) {
    recentNetMins.push_back(netmin);
    if (recentNetMins.size() > 30) recentNetMins.erase(recentNetMins.begin());
    double base = *std::min_element(recentNetMins.begin(), recentNetMins.end()), extra = netmax - base;
    const wchar_t *warn = extra >= 150 ? L"  ⚠" : L"";
    // Android measures only how much later than the best one a frame is: its clock is not ours
    if (IsAndroid()) SetText(CTL_ST_GAP, Format(L"picco +%.0f ms%ls", extra, warn));
    else SetText(CTL_ST_GAP, Format(L"normale %.0f ms, picco +%.0f ms%ls", base, extra, warn));
    if (extra >= 150) {
        // Switch: the value is the console's own delay (game frame -> sent), network not included
        AppendLog(Format(IsSwitch() ? L"[Switch] fotogramma pronto con %.0f ms di ritardo in più del normale (cattura/codifica sulla console)"
                                    : L"[rete] fotogramma arrivato con %.0f ms di ritardo in più del normale", extra));
    }
    return Format(L"picco +%.0f ms%ls", extra, warn);
}

static void OnSource(const std::string &caps);

static void OnStats(const std::string &line) {
    if (!live.videoH && !lastSource.empty()) OnSource(std::string(lastSource));
    LogRaw(line);  // raw numbers for diagnosis
    double kbps = 0, fps = 0, gap = 0, netmin = -1, netmax = -1;
    unsigned dropped = 0;
    int pc = -1;
    char codec[16] = {0};
    sscanf(line.c_str(), "@@STATS kbps=%lf fps=%lf codec=%15s gap=%lf dropped=%u netmin=%lf netmax=%lf pc=%d",
           &kbps, &fps, codec, &gap, &dropped, &netmin, &netmax, &pc);
    const bool ultra = g.latency == LAT_ULTRA;
    const bool starting = ++live.seconds <= 2;  // the first pictures wait for window and decoder: normal
    const std::wstring quality = IsSwitch() ? nx::QpText() : live.qp > 0 ? Format(L"  ·  qualità %ls (QP %.0f)", nx::QualityName(live.qp), live.qp) : L"";
    SetText(CTL_ST_BITRATE, Format(L"%.1f Mbit/s", kbps / 1000.0) + quality);
    if (IsSwitch()) nx::EverySecond();
    // a still Android screen sends nothing at all: that is not a problem
    std::wstring fpsText = fps < 0.5 ? (IsAndroid() ? L"0 (schermo fermo)" : L"0")
                         : live.fgActive && live.fgOut > fps ? Format(L"%.0f → %d (generati)", fps, live.fgOut)
                         : live.fgActive ? Format(L"%.0f, x2 generati", fps) : Format(L"%.0f", fps);
    SetText(CTL_ST_FPS, fpsText);
    std::wstring osdNet = L"—", osdPc = L"—";
    if (netmax >= 0) osdNet = NetworkDelay(netmin, netmax);
    if (pc >= 0) {
        osdPc = Format(L"max %d ms%ls", pc, pc >= 100 && !starting ? L"  ⚠ PC lento" : L"");
        SetText(CTL_ST_PC, osdPc);
        if (pc >= 100 && !starting) AppendLog(Format(L"[PC] decodifica + schermo hanno impiegato %d ms", pc));
    } else {
        SetText(CTL_ST_PC, ultra ? L"—" : L"— (solo in Ultra)");
    }
    // generating costs GPU time: on a slow GPU (integrated graphics, big window) real frames get dropped
    if (live.fgActive && ultra && dropped >= 3 && !starting && GetTickCount64() > live.settling) {
        if (++live.fgSlowSeconds == 5)
            AppendLog(Format(L"[frame gen] la scheda video non tiene il passo: si perdono %u fotogrammi reali al secondo. "
                             L"Spegni DLSS 5 (F6), l'upscaling (F3) o la frame generation (F4), oppure usa una finestra più piccola.", dropped));
    } else if (live.fgSlowSeconds < 5) {
        live.fgSlowSeconds = 0;  // warned at most once per session
    }
    SetText(CTL_ST_DROP, ultra ? Format(L"%u/s (vecchi, saltati per non accumulare ritardo)", dropped) : L"— (solo in Ultra)");
    SetText(CTL_ST_CODEC, Widen(codec));
    SetText(CTL_ST_STATE, L"In trasmissione");
    SetOsdStats(Format(L"FPS            %ls\n"
                       L"Bitrate        %.1f Mbit/s%ls\n"
                       L"Video          %ls  %ls\n"
                       L"%ls%ls\n"
                       L"Ritardo PC     %ls\n"
                       L"Scartati       %ls\n"
                       L"Adattamento    %ls",
                       fpsText.c_str(), kbps / 1000.0, quality.c_str(), Widen(codec).c_str(), nx::SizeText().c_str(),
                       IsSwitch() ? L"Switch         " : IsAndroid() ? L"Android→PC     " : L"iPhone→PC      ", osdNet.c_str(),
                       osdPc.c_str(), ultra ? (std::to_wstring(dropped) + L"/s").c_str() : L"—", kAspectNames[g.aspect]));
}

// ------------------------------------------------------------------ the stream
static void ShowHdr() {
    SetText(CTL_ST_HDR, hdrConverter.empty() ? hdrFromSource : L"SÌ — da SDR a HDR, " + hdrConverter);
}

static void OnSource(const std::string &caps) {
    lastSource = caps;
    std::string w = CapsField(caps, "width"), h = CapsField(caps, "height");
    if (!w.empty()) {
        SetText(CTL_ST_RES, Widen(w + " x " + h));
        live.videoW = atoi(w.c_str()); live.videoH = atoi(h.c_str());
        ApplyAspect(true);  // orientation changed: recompute the fill zoom
    }
    std::string depth = CapsField(caps, "bit-depth-luma"), prof = CapsField(caps, "profile"), col = CapsField(caps, "colorimetry");
    std::string bits = !depth.empty() ? depth : (prof.find("10") != std::string::npos ? "10" : "8");
    SetText(CTL_ST_COLOR, Widen(bits + " bit" + (prof.empty() ? "" : "  (" + prof + ")")));
    if (IsSwitch()) hdrFromSource = L"No — la Switch invia SDR";
    else if (IsAndroid()) hdrFromSource = L"No — Android invia SDR";
    else if (IsHdrColorimetry(col)) hdrFromSource = L"SÌ — inviato dall'iPhone (" + Widen(col) + L")";
    else hdrFromSource = L"No — l'iPhone invia SDR" + (col.empty() ? std::wstring() : L" (" + Widen(col) + L")");
    ShowHdr();
    AppendLog(L"[stream] " + Widen(caps.substr(0, caps.find(", codec_data"))));
}

static void OnStatus(const std::string &rest) {
    auto p = Split(rest, 3);
    if (p[1].empty()) return;                  // the picture is back: the statistics will say so
    const wchar_t *who = IsSwitch() ? L"[Switch] " : L"[Android] ";
    SetText(CTL_ST_STATE, Widen(p[1]));
    if (IsSwitch()) nx::OnGame();
    AppendLog(who + Widen(p[1]) + (p[2].empty() ? L"" : L" — " + Widen(p[2])));
}

static void OnSwitchSearch(const std::string &w) {
    std::wstring s;
    if (w == "usb none") s = L"In attesa della Switch sul cavo USB…";
    else if (w == "usb driver") {
        SetText(CTL_ST_STATE, L"Switch sul cavo: manca il driver");
        OfferSwitchDriver();
        return;
    } else if (w == "usb webcam") {
        s = L"La Switch è in modalità webcam";
        AppendLog(L"[Switch] sul cavo c'è la modalità webcam. Sulla console: app Switch Frame Tap → Stream → Connection → USB - PC viewer, poi riavviala.");
    } else if (w == "usb busy") {
        s = L"Switch sul cavo: già in uso";
        AppendLog(L"[Switch] un altro programma usa la Switch sul cavo: chiudi il visualizzatore di Switch Frame Tap o NXBeam.");
    }
    else if (w == "beacon") s = L"Cerco la Switch in rete…";
    else if (const char *net = After(w, "scan ")) s = L"Cerco la Switch sulla rete " + Widen(net) + L"…";
    else if (const char *ip = After(w, "connect ")) s = L"Collegamento a " + Widen(ip) + L"…";
    else if (const char *bad = After(w, "invalid ")) {
        s = L"Indirizzo della Switch non valido";
        AppendLog(L"[Switch] indirizzo non valido: \"" + Widen(bad) + L"\" (esempio: 192.168.1.50)");
    } else s = Widen(w);
    SetText(CTL_ST_STATE, s);
}

static void OnAndroid(const std::string &rest) {
    if (rest == "searching") {
        SetText(CTL_ST_STATE, L"Cerco il telefono…");
        return;
    }
    char serial[128] = {0};
    int sdk = 0, dex = 0;
    if (sscanf(rest.c_str(), "serial=%127s sdk=%d dex=%d", serial, &sdk, &dex) < 1) return;
    live.connected = true;
    if (g.androidLast != Widen(serial)) { g.androidLast = Widen(serial); SaveSettings(); }  // tried first next time
    if (g.androidMode == 1 && sdk < 37)
        AppendLog(L"[Android] il desktop completo (DeX o Desktop Android) richiede Android 17. Prima di Android 17 il telefono apre "
                  L"un secondo schermo con le app, senza la barra di DeX.");
    if (g.input) AppendLog(L"[input] mouse e tastiera controllano il telefono: tasto destro = Indietro, rotella premuta = Home "
                           L"(nel desktop i tasti sono quelli del PC). F5 per riprenderli.");
}

static void OnClient(const std::string &rest) {
    auto p = Split(rest, 3);
    SetText(CTL_ST_DEVICE, Widen(p[1] + (p[2].empty() ? "" : " (" + p[2] + ")")));
    SetText(CTL_ST_STATE, p[0] == "ok" ? L"Connesso" : L"Connessione rifiutata");
}

static void OnDisconnected() {
    bool hid = live.hidConnected;              // Bluetooth has a life of its own
    live = Live();
    live.hidConnected = hid;
    recentNetMins.clear();
    nx::Reset();
    ResetStatus(WaitingText());
    SetOsdStats(L"");
    UpdateOsd();
}

// "Local : <ip>" = the PC address the iPhone connected to: tells whether direct mode is really used
static void OnLocalAddress(std::string ip) {
    while (!ip.empty() && (ip.back() == ' ' || ip.back() == '\r')) ip.pop_back();
    live.localIp = ip;
    if (!gHotspotOn) {
        UpdateNetwork(false);
    } else if ((!gHotspotIp.empty() && ip == gHotspotIp) || IsHotspotAddress(ip)) {
        SetText(CTL_ST_NET, L"Diretta ✓ iPhone collegato all'hotspot del PC");
        AppendLog(L"[hotspot] collegamento diretto attivo: niente router in mezzo");
    } else {
        SetText(CTL_ST_NET, L"⚠ L'iPhone non passa dall'hotspot");
        AppendLog(L"[hotspot] l'iPhone si è collegato a " + Widen(ip) + L" e non all'hotspot: "
                  L"sull'iPhone scegli la rete Wi-Fi \"" + Widen(gHotspotSsid) + L"\"");
    }
}

// ------------------------------------------------------------------ effects of the video window
static void OnFrameGen(const std::string &rest) {
    std::string what = rest.substr(0, rest.find(' '));
    std::string arg = rest.find(' ') == std::string::npos ? "" : rest.substr(rest.find(' ') + 1);
    int fps = 0, hz = 0;
    if (what == "active" || what == "standby") sscanf(arg.c_str(), "%d %d", &fps, &hz);
    if (what != "ready") live.fgActive = what == "active", live.fgOut = 0;
    if (what == "ready") {
        gFgState = L"accesa";
        AppendLog(arg == "flow" ? L"[frame gen] pronta: movimento calcolato dal motore dedicato della scheda video"
                                : L"[frame gen] pronta: AMD FSR " + Widen(arg) + L" (questa scheda non ha il calcolo del movimento dedicato)");
    } else if (what == "off") {
        gFgState = L"spenta";
    } else if (what == "active") {
        gFgState = Format(L"attiva: %d → %d FPS", fps, 2 * fps);
        AppendLog(Format(L"[frame gen] attiva: ~%d FPS reali, schermo %d Hz → un fotogramma generato tra ogni coppia", fps, hz));
    } else if (what == "standby") {
        gFgState = Format(L"in pausa (%d FPS su schermo %d Hz)", fps, hz);
        AppendLog(Format(L"[frame gen] in pausa: ~%d FPS su schermo a %d Hz, raddoppiarli non si vedrebbe (serve uno schermo più veloce)", fps, hz));
    } else if (what == "unavailable") {
        gFgState = L"non disponibile";
        AppendLog(L"[frame gen] non disponibile: " + Widen(arg) + L". Controlla che i file amd_fidelityfx_*.dll siano accanto a uxplay.exe.");
    }
    RefreshOsd();
}

static void OnHdr(const std::string &rest) {
    if (const char *how = After(rest, "on ")) {
        const bool rtx = !strncmp(how, "rtx", 3);
        gHdrState = rtx ? L"attivo (RTX Video HDR)" : L"attivo (convertitore interno)";
        hdrConverter = rtx ? L"RTX Video HDR" : L"convertitore interno";
        AppendLog(rtx ? L"[HDR] attivo: il video va allo schermo in HDR con RTX Video HDR"
                      : L"[HDR] attivo: il video va allo schermo in HDR con il convertitore di Infinite Mirror (RTX Video HDR qui non è disponibile)");
    } else if (rest == "off") {
        gHdrState = L"spento";
        hdrConverter.clear();
    } else if (rest == "unavailable converter") {
        gHdrState = L"non disponibile su questa scheda";
        hdrConverter.clear();
        AppendLog(L"[HDR] conversione non riuscita su questa scheda video: il video resta in SDR");
    } else {
        gHdrState = L"in attesa: HDR spento in Windows";
        hdrConverter.clear();
        AppendLog(L"[HDR] lo schermo non è in HDR: accendilo in Windows (Win + Alt + B, oppure Impostazioni → Sistema → Schermo → Usa HDR). "
                  L"La conversione parte da sola.");
    }
    if (live.videoH) ShowHdr();
    RefreshOsd();
}

static void OnUpscale(const std::string &rest) {
    char what[16] = {0}, from[32] = {0}, to[32] = {0}, how[16] = {0};
    sscanf(rest.c_str(), "%15s %31s %31s %15s", what, from, to, how);
    if (!strcmp(what, "on")) {
        const wchar_t *name = !strcmp(how, "rtx") ? L"RTX Super Resolution" : L"AMD FSR 1";
        gUpState = std::wstring(name) + L" " + Widen(from) + L" → " + Widen(to);
        AppendLog(L"[upscaling] " + gUpState);
    } else if (!strcmp(what, "disabled")) {
        gUpState = L"spento";
    } else if (!strcmp(what, "off")) {
        gUpState = L"acceso, video non ingrandito";
        AppendLog(L"[upscaling] pronto: si attiva quando il video (" + Widen(from) +
                  L") è mostrato più grande, per esempio a finestra grande o schermo intero");
    } else {
        gUpState = L"non disponibile";
        AppendLog(L"[upscaling] non disponibile (shader non compilato)");
    }
    RefreshOsd();
}

static void OnNeural(const std::string &rest) {
    double ms = 0;
    char size[32] = {0};
    if (rest == "loading" || After(rest, "building ")) {
        live.neuralStarting = true;
        gNrState = rest == "loading" ? L"carico il file…" : L"preparo il modello…";
        AppendLog(L"[DLSS 5] " + gNrState);
    } else if (const char *active = After(rest, "active ")) {
        live.neuralStarting = false;
        gNrState = L"attivo a " + Widen(active);
        AppendLog(L"[DLSS 5] attivo a " + Widen(active));
    } else if (sscanf(rest.c_str(), "time %lf %31s", &ms, size) == 2) {
        gNrState = Format(L"attivo a %ls, %.1f ms", Widen(size).c_str(), ms);
    } else if (sscanf(rest.c_str(), "slow %lf", &ms) == 1) {
        AppendLog(Format(L"[DLSS 5] la scheda video impiega %.1f ms per fotogramma: è troppo, alcuni fotogrammi restano senza DLSS", ms));
    } else if (const char *failed = After(rest, "failed ")) {
        live.neuralStarting = false;
        auto p = Split(failed, 3);
        gNrState = L"non riuscito (vedi registro)";
        AppendLog(L"[DLSS 5] " + dlss::Explain(p[0], p[1], p[2]));
    } else if (rest == "off") {
        live.neuralStarting = false;
        gNrState = L"spento";
    }
    RefreshOsd();
}

// ------------------------------------------------------------------ iPhone: Bluetooth keyboard and mouse
static void OnHid(const std::string &rest) {
    bool was = live.hidConnected;
    live.hidConnected = rest == "connected";
    if (live.hidConnected) {
        AppendLog(L"[input] iPhone collegato: clicca nella finestra video per dargli mouse e tastiera, Ctrl+Alt per riprendere il mouse, "
                  L"F5 per riprendere tutto. Se il puntatore non appare: Impostazioni → Accessibilità → Tocco → AssistiveTouch.");
    } else if (rest == "waiting" && !was) {
        wchar_t pc[256] = L"";
        DWORD n = 256;
        GetComputerNameExW(ComputerNamePhysicalDnsHostname, pc, &n);
        AppendLog(std::wstring(L"[input] sull'iPhone: Impostazioni → Bluetooth → \"") + pc + L"\" → Abbina (solo la prima volta), "
                  L"poi Accessibilità → Tocco → AssistiveTouch per vedere il puntatore.");
    } else if (rest == "waiting") {
        AppendLog(L"[input] l'iPhone si è scollegato dal Bluetooth");
    } else if (const char *why = After(rest, "unavailable ")) {
        AppendLog(L"[input] tastiera e mouse Bluetooth non disponibili su questo PC: " + Widen(why));
    }
    RefreshOsd();
}

// ------------------------------------------------------------------
void HandleLine(const std::string &line) {
    const char *r;
    if (After(line, "@@STATS ")) OnStats(line);
    else if ((r = After(line, "@@KEY "))) { if (!strcmp(r, "DoubleClick")) SendCmd("prop fullscreen toggle"); }
    else if ((r = After(line, "@@SOURCE "))) OnSource(r);
    else if ((r = After(line, "@@STATUS "))) OnStatus(r);
    else if ((r = After(line, "@@CLIENT "))) OnClient(r);
    else if ((r = After(line, "@@NXSEARCH "))) OnSwitchSearch(r);
    else if ((r = After(line, "@@NXFOUND "))) {
        live.usb = !strcmp(r, "usb");
        AppendLog(live.usb ? L"[Switch] collegata con il cavo USB" : L"[Switch] collegata a " + Widen(r));
        if (!live.usb && g.nxLast != Widen(r)) { g.nxLast = Widen(r); SaveSettings(); }  // tried first next time
    }
    else if ((r = After(line, "@@QP "))) { if (!IsSwitch()) { live.qp = atof(r); LogRaw(line); } }
    else if ((r = After(line, "@@NXINI "))) { nx::OnReport(r, nullptr); LogRaw(line); }
    else if ((r = After(line, "@@NXLOG "))) { nx::OnReport(nullptr, r); LogRaw(line); }
    else if (line == "@@NXEND") nx::OnReport(nullptr, nullptr);
    else if ((r = After(line, "@@ANDROID "))) OnAndroid(r);
    else if ((r = After(line, "@@FGRATE "))) { int in = 0; sscanf(r, "%d %d", &in, &live.fgOut); }
    else if ((r = After(line, "@@FG "))) OnFrameGen(r);
    else if ((r = After(line, "@@UPSCALE "))) OnUpscale(r);
    else if ((r = After(line, "@@UNSCALE "))) { LogRaw(line); nx::OnUnscale(r); }
    else if (After(line, "@@SLOW ")) LogRaw(line);
    else if ((r = After(line, "@@HDR "))) OnHdr(r);
    else if ((r = After(line, "@@NR "))) OnNeural(r);
    else if ((r = After(line, "@@HID "))) OnHid(r);
    else if ((r = After(line, "@@INPUT "))) LogRaw(line);
    else if ((r = After(line, "@@DISPLAY ")))
        AppendLog(L"[schermo] formato " + Widen(CapsField(r, "format")) + L", " + Widen(CapsField(r, "colorimetry")));
    else if (line == "@@DISCONNECTED") OnDisconnected();
    else {
        if ((r = After(line, "Local : "))) OnLocalAddress(r);
        if (!line.empty()) AppendLog(Widen(line));
    }
}
