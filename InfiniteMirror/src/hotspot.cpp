// Infinite Mirror - direct mode: the PC's own Wi-Fi hotspot.
#include "app.h"
#include <cstdio>

// AirPlay's real peer-to-peer link (AWDL) only exists on Apple hardware. The practical equivalent on
// Windows is the Mobile Hotspot: the phone joins the PC's own Wi-Fi, so no router sits in between.
bool gHotspotOn = false;
std::string gHotspotSsid, gHotspotIp;          // address of the PC on it (usually 192.168.137.1)
static bool gHotspotBusy = false;
static std::string gHotspotBand;               // band reported by Windows, e.g. "FiveGigahertz"

static const char *kHotspotScript = R"PS(
param([string]$Action)
$ErrorActionPreference = 'Stop'
try {
  Add-Type -AssemblyName System.Runtime.WindowsRuntime
  $m = [System.WindowsRuntimeSystemExtensions].GetMethods()
  $asTaskOp = ($m | Where-Object { $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 -and $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1' })[0]
  $asTaskAct = ($m | Where-Object { $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 -and $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncAction' })[0]
  function Await($op, $type) { $t = $asTaskOp.MakeGenericMethod($type).Invoke($null, @($op)); $t.Wait(-1) | Out-Null; $t.Result }
  function AwaitAction($op) { $t = $asTaskAct.Invoke($null, @($op)); $t.Wait(-1) | Out-Null }
  [Windows.Networking.Connectivity.NetworkInformation,Windows.Networking.Connectivity,ContentType=WindowsRuntime] | Out-Null
  [Windows.Networking.NetworkOperators.NetworkOperatorTetheringManager,Windows.Networking.NetworkOperators,ContentType=WindowsRuntime] | Out-Null
  $resultType = [Windows.Networking.NetworkOperators.NetworkOperatorTetheringOperationResult]
  $profile = [Windows.Networking.Connectivity.NetworkInformation]::GetInternetConnectionProfile()
  if (-not $profile) { 'ERR Il PC non ha una connessione Internet da condividere: Windows la richiede per creare l''hotspot.'; exit 1 }
  $tm = [Windows.Networking.NetworkOperators.NetworkOperatorTetheringManager]::CreateFromConnectionProfile($profile)
  if ($Action -like 'start*') {
    # iPhone: 5 GHz (faster). Switch: 2.4 GHz, because the console does not see the Windows hotspot on 5 GHz.
    $cfg = $tm.GetCurrentAccessPointConfiguration()
    $bands = [Windows.Networking.NetworkOperators.TetheringWiFiBand]
    if ($Action -eq 'start24') { $want = $bands::TwoPointFourGigahertz; $wantName = '2,4 GHz' } else { $want = $bands::FiveGigahertz; $wantName = '5 GHz' }
    try {
      if ($cfg.IsBandSupported($want) -and $cfg.Band -ne $want) {
        $cfg.Band = $want
        AwaitAction ($tm.ConfigureAccessPointAsync($cfg))
        # a hotspot that is already on keeps its old band until it is restarted
        if ($tm.TetheringOperationalState -eq 'On') { Await ($tm.StopTetheringAsync()) $resultType | Out-Null; Start-Sleep -Seconds 2 }
      }
    } catch { "WARN Banda $wantName non impostabile: $($_.Exception.Message)" }
    if ($tm.TetheringOperationalState -ne 'On') {
      $r = Await ($tm.StartTetheringAsync()) $resultType
      if ("$($r.Status)" -ne 'Success') { "ERR Windows non ha avviato l'hotspot: $($r.Status) $($r.AdditionalErrorMessage)"; exit 1 }
    }
  } elseif ($Action -eq 'stop') {
    if ($tm.TetheringOperationalState -ne 'Off') { Await ($tm.StopTetheringAsync()) $resultType | Out-Null }
  }
  $cfg = $tm.GetCurrentAccessPointConfiguration()
  "STATE $($tm.TetheringOperationalState)"
  "SSID $($cfg.Ssid)"
  "PASS $($cfg.Passphrase)"
  "BAND $($cfg.Band)"
} catch { "ERR $($_.Exception.Message)"; exit 1 }
)PS";

static DWORD WINAPI HotspotThread(LPVOID param) {
    std::wstring action = (const wchar_t *)param;
    std::wstring script = dataDir + L"\\hotspot.ps1";
    if (FILE *f = _wfopen(script.c_str(), L"wb")) {
        fputs("\xEF\xBB\xBF", f);  // UTF-8 BOM so PowerShell 5 reads accents correctly
        fputs(kHotspotScript, f);
        fclose(f);
    }
    int code = 0;
    std::string out = RunProgram(L"powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File " + Quote(script) +
                                 L" " + action, 90000, &code);
    if (code < 0 && out.empty()) out = "ERR PowerShell non è partito o non ha risposto";
    PostMessageW(hMain, WM_APP_HOTSPOT, action == L"status", (LPARAM)new std::string(out));
    return 0;
}

// the Switch does not see the Windows hotspot on 5 GHz
static void HotspotBandTip() {
    AppendLog(L"[hotspot] l'hotspot del PC è a 5 GHz e la Switch non lo vede: disattiva e riattiva la modalità "
              L"diretta con Sorgente Switch, e l'app lo porta a 2,4 GHz.");
}

void ToggleHotspot() {
    if (gHotspotBusy) return;
    if (!gHotspotOn) {
        const wchar_t *dev = IsSwitch() ? L"la Switch" : IsAndroid() ? L"il telefono" : L"l'iPhone";
        int ok = MessageBoxW(hMain,
            (std::wstring(L"Il PC creerà una propria rete Wi-Fi (Hotspot mobile di Windows) a cui collegare ") + dev + L": "
            L"il video non passa più dal router.\n\n"
            L"• " + (IsSwitch() ? L"La Switch" : IsAndroid() ? L"Il telefono" : L"L'iPhone") + L" resta su Internet tramite la connessione del PC.\n"
            + (IsSwitch() ? L"• La rete viene impostata a 2,4 GHz: la Switch non vede l'hotspot di Windows a 5 GHz "
                            L"(modifica le impostazioni dell'hotspot di Windows).\n"
                          : L"• Se possibile la rete viene impostata a 5 GHz (modifica le impostazioni dell'hotspot di Windows).\n") +
            L"• Il ricevitore viene riavviato per farsi trovare sulla nuova rete.\n\nAttivare l'hotspot?").c_str(),
            L"Modalità diretta", MB_OKCANCEL | MB_ICONINFORMATION);
        if (ok != IDOK) return;
    }
    gHotspotBusy = true;
    EnableWindow(GetDlgItem(hMain, CTL_HOTSPOT), FALSE);
    SetText(CTL_HOTSPOT, gHotspotOn ? L"Spegnimento hotspot…" : L"Avvio hotspot…");
    RunThread(HotspotThread, (LPVOID)(gHotspotOn ? L"stop" : IsSwitch() ? L"start24" : L"start"));
}

void HotspotResult(const std::string &out, bool silent) {
    gHotspotBusy = false;
    EnableWindow(GetDlgItem(hMain, CTL_HOTSPOT), TRUE);
    std::string state, ssid, pass, band, err;
    size_t p = 0;
    while (p < out.size()) {
        size_t e = out.find('\n', p);
        std::string l = out.substr(p, e == std::string::npos ? std::string::npos : e - p);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        if (l.rfind("STATE ", 0) == 0) state = l.substr(6);
        else if (l.rfind("SSID ", 0) == 0) ssid = l.substr(5);
        else if (l.rfind("PASS ", 0) == 0) pass = l.substr(5);
        else if (l.rfind("BAND ", 0) == 0) band = l.substr(5);
        else if (l.rfind("ERR ", 0) == 0) err = l.substr(4);
        else if (l.rfind("WARN ", 0) == 0) AppendLog(L"[hotspot] " + Widen(l.substr(5)));
        if (e == std::string::npos) break;
        p = e + 1;
    }
    bool wasOn = gHotspotOn;
    gHotspotOn = (state == "On");
    if (!ssid.empty()) gHotspotSsid = ssid;
    SetText(CTL_HOTSPOT, gHotspotOn ? L"Disattiva modalità diretta" : L"Modalità diretta (hotspot PC)");
    if (!band.empty()) gHotspotBand = band;
    if (silent) {  // startup check only: reflect the current state, no dialogs
        if (gHotspotOn) AppendLog(L"[hotspot] l'hotspot del PC è già attivo (rete \"" + Widen(ssid) + L"\")");
        if (gHotspotOn && IsSwitch() && band == "FiveGigahertz") HotspotBandTip();
        return;
    }
    if (!err.empty()) {
        AppendLog(L"[hotspot] errore: " + Widen(err));
        MessageBoxW(hMain, (L"Hotspot non disponibile:\n" + Widen(err)).c_str(), L"Modalità diretta", MB_ICONWARNING);
        return;
    }
    std::wstring bandName = band == "FiveGigahertz" ? L"5 GHz" : band == "TwoPointFourGigahertz" ? L"2,4 GHz" :
                            band == "SixGigahertz" ? L"6 GHz" : L"automatica";
    if (gHotspotOn) {
        AppendLog(L"[hotspot] attivo: rete \"" + Widen(ssid) + L"\", banda " + bandName);
        if (running) { AppendLog(L"[hotspot] riavvio del ricevitore sulla nuova rete…"); RestartReceiver(); }
        std::wstring how = IsSwitch()
            ? L"Sulla Switch: Impostazioni di sistema → Internet → Impostazioni Internet → \"" + Widen(ssid) +
              L"\"\nPassword: " + Widen(pass) + L"\nBanda: " + bandName +
              L"\n\nL'app trova la Switch da sola sulla nuova rete."
            : IsAndroid()
            ? L"Sul telefono: Impostazioni → Wi-Fi → \"" + Widen(ssid) +
              L"\"\nPassword: " + Widen(pass) + L"\nBanda: " + bandName +
              L"\n\nPoi riattiva il Debug wireless: Android lo spegne quando cambia rete."
            : L"Sull'iPhone: Impostazioni → Wi-Fi → \"" + Widen(ssid) +
              L"\"\nPassword: " + Widen(pass) + L"\nBanda: " + bandName +
              L"\n\nPoi Centro di Controllo → Duplica schermo.";
        MessageBoxW(hMain, (L"Hotspot attivo.\n\n" + how).c_str(), L"Modalità diretta", MB_ICONINFORMATION);
    } else if (wasOn) {
        AppendLog(L"[hotspot] disattivato: ricollega " + std::wstring(IsSwitch() ? L"la Switch" : IsAndroid() ? L"il telefono" : L"l'iPhone") +
                  L" alla tua rete Wi-Fi.");
        RestartReceiver();
    }
    UpdateNetwork(false);
}

void HotspotSourceChanged() {
    if (IsSwitch() && gHotspotOn && gHotspotBand == "FiveGigahertz") HotspotBandTip();
}

void ReadHotspotState() {
    gHotspotBusy = true;
    RunThread(HotspotThread, (LPVOID)L"status");
}
