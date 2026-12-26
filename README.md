# Infinite Mirror

**iPhone, Android e Nintendo Switch su Windows con un ritardo minimo, fino al 4K. Ti mostra anche *perché* scatta, quando scatta.**

Tre sorgenti, la stessa finestra video e la stessa diagnostica: **iPhone e iPad** (AirPlay), **Android** (con il desktop di Samsung DeX senza fili) e **Nintendo Switch** (con Atmosphère e Switch Frame Tap o NXBeam). Mouse e tastiera del PC possono comandare il telefono.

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
Con un clic il PC crea la propria rete Wi-Fi (Hotspot mobile di Windows, a 5 GHz quando possibile; a 2,4 GHz con la Switch, che non vede l'hotspot di Windows a 5 GHz) e l'iPhone o la Switch si collegano direttamente al PC. Il ricevitore si annuncia sull'indirizzo dell'hotspot, così il video non fa giri inutili. L'app ti conferma se il collegamento è davvero diretto, e l'iPhone resta su Internet tramite il PC.

### 🎨 Qualità: 4K, H.265, HDR10 a 10 bit
- Decodifica **interamente sulla GPU** (Direct3D 12 o 11): il video non passa mai dalla CPU.
- Fino a **3840×2160** in H.265.
- Percorso **HDR10 a 10 bit** dalla decodifica allo schermo, pronto se l'iPhone invia HDR. L'app ti dice in tempo reale se l'HDR sta arrivando davvero.

### ✨ Upscaling, HDR, frame generation e DLSS 5
Infinite Mirror mostra il video in una **finestra DirectX 12 propria**, uguale per tutte le sorgenti. Gli effetti si accendono anche mentre guardi:

- **F3, upscaling**: quando la finestra è più grande del video. Con una NVIDIA RTX usa **RTX Video Super Resolution**, l'IA del driver, che pulisce anche i difetti di compressione; altrimenti **AMD FSR 1**, che va su qualsiasi scheda.
- **F8, nitidezza** dell'immagine ingrandita: spenta, leggera, media o forte. A *media*, da 1080p a 4K, c'è circa un quarto di dettaglio fine in più rispetto a RTX da solo, con la stessa fedeltà all'originale; *forte* è più incisa ma meno fedele.
- **F4, frame generation (x2)**: un fotogramma in più tra ogni coppia, calcolato con il **motore di ricerca del movimento della scheda video** (flusso ottico, Direct3D 12). Dove manca si usa AMD FSR 3. Si attiva da sola quando lo schermo va almeno a 1,7 volte gli FPS del video: 30 → 60 su uno schermo a 60 Hz, 60 → 120 su uno a 120 Hz.
- **F7, da SDR a HDR**: per chi ha uno schermo HDR con l'HDR acceso in Windows. Con una NVIDIA RTX usa **RTX Video HDR**, l'IA del driver; altrimenti un convertitore di Infinite Mirror, che lascia l'immagine alla luminosità normale e fa splendere solo ciò che brilla (lampade, cielo, riflessi). Se l'HDR di Windows è spento il video resta com'è, e la conversione parte da sola quando lo accendi.
- **F6, DLSS 5 Neural Rendering** (sperimentale): ognuno porta il proprio `nvngx_dlssnr.dll`, perché Infinite Mirror non include file NVIDIA. Il pulsante **DLSS 5…** mostra versione e firma, chiede conferma se il file non è firmato da NVIDIA e lo **prova** in un processo separato, dicendo quanti millisecondi impiega. Se è troppo lento per gli FPS del video lavora a una risoluzione più bassa.

Misure su RTX 3080 Ti, con scene di prova sintetiche (PSNR rispetto all'immagine vera, più alto è meglio):

| Upscaling, 720p H.264 → 4K | Qualità | Tempo |
|---|---|---|
| Ingrandimento normale (bilineare) | 25,2 dB | – |
| AMD FSR 1 | 25,7 dB | 0,4 ms |
| **RTX Video Super Resolution** | **27,6 dB** | circa 1,3 ms |

| Fotogramma generato, 1080p | Movimento veloce | Movimento lento | Corsa in prospettiva | Tempo a 4K |
|---|---|---|---|---|
| Media dei due fotogrammi | 16,9 dB | 20,3 dB | 23,9 dB | – |
| AMD FSR 3 da solo | 18,3 dB | 22,6 dB | 24,7 dB | 3,9 ms |
| **Infinite Mirror (flusso ottico)** | **27,0 dB** | **33,9 dB** | **28,9 dB** | **1,9 ms** |

Un video 1080p60 a 190 Mbit/s con RTX a 4K e frame generation insieme va a 59 → 118 FPS, con al massimo un fotogramma perso al secondo. Se un gioco sul PC occupa già la scheda video, questi numeri scendono.

### 🤖 Android, e DeX senza fili
- Scegli **Sorgente → Android / Samsung DeX**. Con il cavo USB basta il debug USB; **senza cavo** si abbina una volta sola con il codice a 6 cifre del *Debug wireless* (pulsante **Telefoni…**). Sul telefono non si installa niente.
- **Lo schermo del telefono**: fino a 4K60 in H.265 o H.264, audio compreso (Android 11 o successivo), volendo con lo schermo del telefono spento.
- **Desktop wireless (DeX)**: il telefono apre un secondo schermo per il PC e resta libero. Con **Android 17** è il desktop completo; da Android 10 a 16 è un secondo schermo con le app, senza la barra di DeX.
- Usa il server di **[scrcpy](https://github.com/Genymobile/scrcpy)**, non modificato, con un ricevitore scritto da zero che entra nella stessa finestra video di iPhone e Switch.

### ⌨️ Mouse e tastiera del PC sul telefono (F5)
- **Android**: clic, trascinamento, rotella, tastiera con accenti e simboli, appunti condivisi. Nello specchio il tasto destro è *Indietro* e la rotella premuta è *Home*; nel desktop i tasti sono quelli di un PC.
- **iPhone e iPad**: AirPlay non ha un canale di ritorno, quindi il PC si presenta come **tastiera e mouse Bluetooth**. Si abbina da Impostazioni → Bluetooth; per il puntatore serve AssistiveTouch (Accessibilità → Tocco). Serve un adattatore Bluetooth che possa fare da periferica: se non può, l'app lo dice. **Funzione nuova, non ancora provata con un iPhone vero.**

### 🎮 Nintendo Switch (firmware modificato)
- Scegli **Sorgente → Nintendo Switch** e premi Avvia: l'app **trova la console da sola** (annuncio della console, poi ricerca nella rete locale, e ricorda l'ultimo indirizzo). Puoi anche scrivere l'IP a mano.
- Riceve lo stream di **[Switch Frame Tap](https://github.com/TomasUribe/switch-frame-tap)** (protocollo SFTR v2, compatibile anche con **NXBeam**): H.264 fino a 1080p60 più audio 48 kHz, con le modalità Ultra / Sincronizzata / Fluida.
- Si riconnette da sola, segue i cambi di risoluzione (dock ↔ portatile) e chiede subito un fotogramma chiave per partire in circa un secondo.
- Nel pannello Stato la riga **Switch** mostra il ritardo console→PC.
- **Cavo USB o rete**: in *Automatico* prova prima il cavo, poi la rete. **Con il cavo la qualità resta sempre piena**, perché il modulo la abbassa da solo soltanto in rete. Serve un cavo da **USB-A a USB-C** e la console fuori dal dock; la prima volta l'app assegna alla Switch il driver WinUSB, già presente in Windows, dopo la tua conferma.
- **Qualità vera, non solo bitrate**: accanto al bitrate c'è il **QP** con cui la console comprime (più basso è meglio), letto dal suo rapporto a ogni gioco. Il modulo lavora a QP fisso e **lo alza da solo quando la rete non regge**; con il cavo resta quello impostato.
- **Il 1080p finto torna nitido**: molti giochi disegnano a 1280x720 o 1600x900 e la console li ingrandisce a 1080p con un filtro semplice, che sfoca e lascia poco a RTX e FSR. L'app se ne accorge dal rapporto della console e dall'immagine stessa, **ricalcola quella disegnata dal gioco** e fa partire l'upscaling da lì. In una scena di prova portata a 4K, il dettaglio fine rispetto all'originale passa dal 32 al 54% (gioco a 720p) e dal 40 al 58% (900p). Un vero 1080p non viene toccato.
- **Qualità e 1080p…**: il pulsante legge le impostazioni della console (Switch Frame Tap 0.7.24 o successivo), spiega **perché il video è a 720p** e scrive sulla scheda SD il QP scelto (da 10 a 40: è il "bitrate manuale"), il massimo di 1080p e `scale_to_1080`.
- **1080p**: nel dock è automatico per i giochi che disegnano a 1080p. Quelli che si fermano prima (per esempio a 1600x900) arrivano a 720p finché non accendi *Scale other docked sizes up to 1080p* in Switch Frame Tap → Picture: con Infinite Mirror conviene, perché l'ingrandimento viene annullato e resta il 900p intero. In portatile serve [ReverseNX-RT](https://github.com/masagrator/ReverseNX-RT) su *Docked*, poi va riavviato il gioco.

### 🖥️ Comodità
- **F11** / doppio clic / Alt+Invio: schermo intero. **Esc**: esci.
- **F2**: adattamento *Adatta* (bande nere), *Riempi* (taglia i bordi) o *Stira*.
- **F3** / **F4** / **F6** / **F7**: upscaling, frame generation, DLSS 5, HDR sì o no, mentre guardi. **F8**: nitidezza. **F5**: mouse e tastiera al telefono o al PC.
- Lo schermo del PC non si spegne mentre guardi.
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
- **L'HDR dipende dall'iPhone.** Nella duplicazione dello schermo l'iPhone di solito invia SDR verso ricevitori che non sono Apple TV: il percorso a 10 bit è pronto (casella *HDR originale dell'iPhone*), e la riga *HDR* ti dice cosa arriva. Per avere comunque l'HDR c'è la conversione con F7, che vale per tutte le sorgenti.
- **Il collegamento peer-to-peer di Apple (AWDL) esiste solo sui dispositivi Apple.** La modalità diretta usa l'hotspot di Windows, che è l'equivalente più vicino.
- **Switch: massimo 1080p, solo H.264 e SDR.** Lo decide il modulo sulla console, che non accetta dal PC né un altro codec né un altro bitrate: per questo la qualità si cambia nel suo file.
- **Switch via USB: solo in portatile**, perché nel dock la porta è occupata; per il 1080p serve ReverseNX-RT. Il collegamento via cavo è provato su una console vera, a 720p e a 1080p.
- **Nessun upscaling recupera un video troppo compresso, o dettagli che il gioco non disegna.** Prima viene la sorgente (QP basso, gioco in modalità dock, rete buona), poi RTX o FSR. DLSS 5 su un video compresso può anche peggiorare.
- **La frame generation aggiunge ritardo**: circa un fotogramma reale (≈33 ms a 30 FPS). Rende il movimento più fluido, ma non più reattivo. I fotogrammi generati possono mostrare piccoli difetti nei movimenti rapidi.
- **DLSS 5 è fatto per i giochi, non per i video**, e ufficialmente solo per le RTX 50. Su altre schede servono file modificati da altri: eseguono codice sul tuo PC e Infinite Mirror non può controllarli. Il motore è stato verificato con un file di prova, non con quelli che circolano in rete.
- **DeX completo senza fili chiede Android 17.** Con One UI 7 o precedenti la strada è lo *Schermo wireless* di Windows (Miracast), con DeX avviato dal telefono.
- **Le app protette restano nere** (film in streaming, alcune banche): lo decide il telefono.
- **Il firmware modificato usato online può portare al ban** dell'account o della console da parte di Nintendo: è una tua scelta e un tuo rischio.
- **L'iPhone ha un ritardo suo**, per catturare e comprimere lo schermo (tipicamente 80–150 ms totali). Infinite Mirror elimina il ritardo aggiunto dal PC, non quello del telefono.

## Come si usa

1. **[Scarica l'ultima versione](https://github.com/rikyroky91-commits/infinite-mirror/releases/latest)** (`InfiniteMirror-…-windows-x64.zip`, circa 90 MB) ed estrai la cartella dove vuoi. In alternativa compilala (vedi sotto).
2. Apri `InfiniteMirror.exe` e la prima volta premi **Sblocca firewall**. L'app non è firmata digitalmente: se Windows mostra "Windows ha protetto il PC", scegli *Ulteriori informazioni → Esegui comunque*.
3. Premi **Avvia ricevitore**.
4. Sull'iPhone: Centro di Controllo → **Duplica schermo** → scegli *Infinite Mirror*.

**Android:** *Sorgente → Android / Samsung DeX*, poi **Telefoni…** la prima volta (le istruzioni sono nella finestra) e **Avvia (Android)**.

Requisiti: Windows 10/11 a 64 bit, iPhone o iPad con iOS recente, stessa rete Wi-Fi oppure modalità diretta (serve una scheda Wi-Fi nel PC).

**Nintendo Switch:** console con [Atmosphère](https://github.com/Atmosphere-NX/Atmosphere) e Switch Frame Tap (o NXBeam) in modalità USB o Rete. Nell'app scegli *Sorgente → Nintendo Switch (CFW, USB o rete)*, premi **Avvia (Switch)** e avvia un gioco.

## Compilare

Serve [MSYS2](https://www.msys2.org). Nel terminale **UCRT64**:

```bash
pacman -S --needed mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,pkgconf,libplist,openssl,gstreamer,gst-plugins-base,gst-plugins-good,gst-plugins-bad,gst-libav,cppwinrt}
cd InfiniteMirror
bash build.sh
```

`build.sh` scarica anche, una sola volta e controllandone l'impronta SHA-256, le due DLL firmate da AMD (FidelityFX SDK 2.4.0) e il pacchetto ufficiale di scrcpy 5.2 (server Android e adb).

Il risultato è la cartella portatile `InfiniteMirror/dist/InfiniteMirror`, che funziona anche su PC senza MSYS2.

## Come è fatta

```
InfiniteMirror/src/         app Windows (Win32, C++): app.h elenca le parti
UxPlay/                     nucleo: UxPlay 1.74 (AirPlay) con le modifiche di Infinite Mirror
  renderers/im_live.c         parte comune alle sorgenti non AirPlay (tempi, audio, statistiche)
  renderers/nx_source.c       Nintendo Switch (nx_usb.c: cavo USB)
  renderers/android_source.c  Android (adb_client.c, scrcpy_proto.c)
  renderers/im_sink.cpp       finestra video: im_window (finestra e input), im_present (disegno),
                              im_unscale (annulla l'ingrandimento della console), im_rtxvsr / im_fsr1 / im_sharpen (upscaling), im_hdr (da SDR a HDR), im_motion / im_framegen (frame generation),
                              im_dlssnr (DLSS 5)
  renderers/ble_hid.cpp       tastiera e mouse Bluetooth per l'iPhone
  dlss_bridge/                piccola DLL che chiama il file DLSS 5 dell'utente
  tests/                      test automatici, Switch simulata, file DLSS 5 finto
```

L'elenco completo delle modifiche a UxPlay è in `InfiniteMirror/uxplay-modifiche.diff`. Test: `ninja -C UxPlay/build im_tests && ctest --test-dir UxPlay/build`; `build.sh` esegue anche quelli in `InfiniteMirror/tests`.

L'app avvia il nucleo come processo separato e dialoga con lui tramite righe di testo:
- **dal nucleo all'app:** statistiche, formato del video, tasti premuti nella finestra video;
- **dall'app al nucleo:** comandi come schermo intero, adattamento e zoom.

## Crediti

- **[UxPlay](https://github.com/FDH2/UxPlay)** di FDH2 e collaboratori (GPL-3.0): il protocollo AirPlay, compresa l'implementazione open source di FairPlay. Infinite Mirror non esisterebbe senza questo lavoro.
- **[Switch Frame Tap](https://github.com/TomasUribe/switch-frame-tap)** di TomasUribe: il protocollo di rete che la sorgente Switch riceve (client scritto da zero, nessun codice copiato). Grazie anche a NXBeam, SysDVR e ReverseNX-RT per le idee e gli strumenti della scena.
- **[GStreamer](https://gstreamer.freedesktop.org)** e **[FFmpeg](https://ffmpeg.org)** (LGPL): decodifica e riproduzione.
- **[AMD FidelityFX](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK)** (MIT): FSR 1 ([FidelityFX-FSR](https://github.com/GPUOpen-Effects/FidelityFX-FSR)) e FSR 3 Frame Generation (DLL firmate da AMD, non modificate).
- **[scrcpy](https://github.com/Genymobile/scrcpy)** di Romain Vimont e Genymobile (Apache-2.0): il server che gira sul telefono Android, non modificato, e il suo protocollo.
- **[video2dlssnr](https://github.com/DaniilSokolyuk/video2dlssnr)** di Daniil Sokolyuk (MIT): ha mostrato come si usa DLSS 5 su un video.

## Licenza

GPL-3.0, vedi [LICENSE](LICENSE).

"AirPlay", "iPhone" e "iPad" sono marchi di Apple Inc.; "Nintendo Switch" è un marchio di Nintendo, "Samsung DeX" di Samsung, "RTX" e "DLSS" di NVIDIA, "Android" di Google. Questo progetto è indipendente e non è affiliato, approvato o sponsorizzato da nessuno di loro.

---

### In English

**Infinite Mirror** is a free, open-source, portable screen-mirroring receiver for Windows: iPhone/iPad (AirPlay, built on the UxPlay core), Android and Nintendo Switch. It offers:
- an *Ultra* low-latency mode that never builds up delay;
- live diagnostics showing whether a stutter comes from the network, the iPhone or the PC;
- a *direct mode* through the PC's own Wi-Fi hotspot;
- GPU-only H.265 decoding up to 4K, with an end-to-end 10-bit HDR10 path;
- an on-screen stats overlay, full screen, and fit/fill/stretch modes;
- a Nintendo Switch source (Atmosphère + Switch Frame Tap / NXBeam) over a USB cable or the network, with auto-discovery;
- an Android source over USB or Wi-Fi (scrcpy's unmodified server), including a wireless desktop on a separate display (Samsung DeX on Android 17);
- the PC's mouse and keyboard on Android, and on the iPhone as a Bluetooth keyboard and mouse (experimental);
- its own Direct3D 12 video window with RTX Video Super Resolution or FSR 1 upscaling, SDR to HDR conversion (RTX Video HDR or its own converter), and x2 frame generation driven by the GPU's hardware motion search;
- an experimental DLSS 5 Neural Rendering engine for a runtime file supplied by the user.

The UI and documentation are in Italian.
