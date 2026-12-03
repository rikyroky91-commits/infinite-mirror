# Infinite Mirror

**Duplica lo schermo dell'iPhone su Windows con un ritardo minimo, fino al 4K e con l'HDR già predisposto. Ti mostra anche *perché* scatta, quando scatta.**

Gratis, open source, portatile: niente installazione, niente pubblicità, niente account.

![Infinite Mirror](docs/screenshot.png)

---

## Perché è diversa

Molti ricevitori AirPlay per Windows ti danno una finestra e basta: se il video scatta, non sai se è colpa del Wi-Fi, dell'iPhone o del PC. Infinite Mirror nasce per la bassa latenza e per la trasparenza.

### ⚡ Modalità Ultra: il ritardo non si accumula mai
- Ogni fotogramma va a schermo **appena è decodificato**, senza aspettare.
- Se lo schermo resta indietro tiene solo il fotogramma più recente. Scarta **solo fotogrammi già decodificati**, mai quelli compressi: così non compaiono artefatti né immagini "sporche".
- Conferme TCP immediate sul flusso video (Windows di norma le ritarda fino a 200 ms), ricevitore a priorità alta e audio WASAPI a bassa latenza.

### 🔬 Diagnostica in tempo reale che dice *dove* nasce lo scatto
| Misura | Cosa ti dice |
|---|---|
| **iPhone→PC** | Per ogni fotogramma, quanto ci mette dall'iPhone al PC, usando l'orologio sincronizzato di AirPlay. Un picco qui è un problema di rete o dell'iPhone. |
| **Ritardo PC** | Quanto impiega il PC a decodificare e mostrare il fotogramma. Un picco qui è un problema del PC. |
| **Scartati** | Fotogrammi vecchi saltati per non accumulare ritardo. |
| **Rete PC** | Cavo o Wi-Fi, banda (2,4 / 5 GHz), canale e segnale, con avvisi se sono la causa degli scatti. |

Tutto anche **sopra al video** con F1, e salvato in un log con l'ora di ogni evento.

### 📡 Modalità diretta: niente router in mezzo
Con un clic il PC crea la propria rete Wi-Fi (Hotspot mobile di Windows, a 5 GHz quando possibile) e l'iPhone si collega direttamente al PC. Il ricevitore si annuncia sull'indirizzo dell'hotspot, così il video non fa giri inutili. L'app ti conferma se il collegamento è davvero diretto, e l'iPhone resta su Internet tramite il PC.

### 🎨 Qualità: 4K, H.265, HDR10 a 10 bit
- Decodifica **interamente sulla GPU** (Direct3D 12 o 11): il video non passa mai dalla CPU.
- Fino a **3840×2160** in H.265.
- Percorso **HDR10 a 10 bit** dalla decodifica allo schermo, pronto se l'iPhone invia HDR. L'app ti dice in tempo reale se l'HDR sta arrivando davvero.

### 🖥️ Comodità
- **F11** / doppio clic / Alt+Invio: schermo intero. **Esc**: esci.
- **F2**: adattamento *Adatta* (bande nere), *Riempi* (taglia i bordi) o *Stira*.
- Risoluzione, FPS, codec e latenza (Ultra, Sincronizzata, Fluida con buffer regolabile) configurabili, con impostazioni salvate.
- PIN opzionale, regola del firewall con un clic, una sola istanza alla volta.

## Numeri reali

Sessione di 2 minuti in modalità Ultra e modalità diretta, su un PC con grafica integrata Intel UHD e un iPhone 15 Pro Max:

| | |
|---|---|
| Fotogrammi al secondo | **58** di media |
| Bitrate inviato dall'iPhone | **21,6 Mbit/s** di media, picchi di 37,7 (tramite router: 4–19 Mbit/s) |
| Ritardo del PC (decodifica + schermo) | **sotto i 20 ms nel 96% dei secondi** |
| Fotogrammi scartati | 48 su circa 7.500 (0,6%) |

I valori dipendono da iPhone, rete e PC: l'app li mostra per la tua configurazione.

## Onestà prima di tutto

- **Il bitrate lo sceglie l'iPhone.** Nessun ricevitore AirPlay può imporlo: Infinite Mirror ti mostra quello reale.
- **L'HDR dipende dall'iPhone.** Nella duplicazione dello schermo l'iPhone di solito invia SDR verso ricevitori che non sono Apple TV: il percorso a 10 bit è pronto, e la riga *HDR* ti dice cosa arriva.
- **Il collegamento peer-to-peer di Apple (AWDL) esiste solo sui dispositivi Apple.** La modalità diretta usa l'hotspot di Windows, che è l'equivalente più vicino.
- **L'iPhone ha un ritardo suo**, per catturare e comprimere lo schermo (tipicamente 80–150 ms totali). Infinite Mirror elimina il ritardo aggiunto dal PC, non quello del telefono.

## Come si usa

1. **[Scarica l'ultima versione](https://github.com/rikyroky91-commits/infinite-mirror/releases/latest)** (`InfiniteMirror-…-windows-x64.zip`, circa 70 MB) ed estrai la cartella dove vuoi. In alternativa compilala (vedi sotto).
2. Apri `InfiniteMirror.exe` e la prima volta premi **Sblocca firewall**. L'app non è firmata digitalmente: se Windows mostra "Windows ha protetto il PC", scegli *Ulteriori informazioni → Esegui comunque*.
3. Premi **Avvia ricevitore**.
4. Sull'iPhone: Centro di Controllo → **Duplica schermo** → scegli *Infinite Mirror*.

Requisiti: Windows 10/11 a 64 bit, iPhone o iPad con iOS recente, stessa rete Wi-Fi oppure modalità diretta (serve una scheda Wi-Fi nel PC).

## Compilare

Serve [MSYS2](https://www.msys2.org). Nel terminale **UCRT64**:

```bash
pacman -S --needed mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,pkgconf,libplist,openssl,gstreamer,gst-plugins-base,gst-plugins-good,gst-plugins-bad,gst-libav}
cd InfiniteMirror
bash build.sh
```

Il risultato è la cartella portatile `InfiniteMirror/dist/InfiniteMirror`, che funziona anche su PC senza MSYS2.

## Come è fatta

```
InfiniteMirror/    app Windows nativa (Win32, C++): interfaccia, diagnostica, sovrimpressione, modalità diretta
UxPlay/       nucleo del ricevitore AirPlay (UxPlay 1.74) con le modifiche di Infinite Mirror
              (elenco completo in InfiniteMirror/uxplay-modifiche.diff)
```

L'app avvia il nucleo come processo separato e dialoga con lui tramite righe di testo:
- **dal nucleo all'app:** statistiche, formato del video, tasti premuti nella finestra video;
- **dall'app al nucleo:** comandi come schermo intero, adattamento e zoom.

## Crediti

- **[UxPlay](https://github.com/FDH2/UxPlay)** di FDH2 e collaboratori (GPL-3.0): il protocollo AirPlay, compresa l'implementazione open source di FairPlay. Infinite Mirror non esisterebbe senza questo lavoro.
- **[GStreamer](https://gstreamer.freedesktop.org)** e **[FFmpeg](https://ffmpeg.org)** (LGPL): decodifica e riproduzione.

## Licenza

GPL-3.0, vedi [LICENSE](LICENSE).

"AirPlay", "iPhone" e "iPad" sono marchi di Apple Inc. Questo progetto è indipendente e non è affiliato, approvato o sponsorizzato da Apple.

---

### In English

**Infinite Mirror** is a free, open-source, portable AirPlay screen-mirroring receiver for Windows, built on the UxPlay core. It adds:
- an *Ultra* low-latency mode that never builds up delay;
- live diagnostics showing whether a stutter comes from the network, the iPhone or the PC;
- a *direct mode* through the PC's own Wi-Fi hotspot;
- GPU-only H.265 decoding up to 4K, with an end-to-end 10-bit HDR10 path;
- an on-screen stats overlay, full screen, and fit/fill/stretch modes.

The UI and documentation are in Italian.
