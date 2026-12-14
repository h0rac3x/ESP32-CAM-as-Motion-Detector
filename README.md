# ESP32-CAM as Motion Detector (No-PSRAM)

> **Language / Lingua:** [English](#english-documentation) | [Italiano](#documentazione-in-italiano)

---

<a name="english-documentation"></a>
## English Documentation

### Overview
**ESP32-CAM as Motion Detector** is a project born to bring back to life a faulty ESP32-CAM board with non-functioning (or missing) PSRAM. While this is not the typical use case for this board, the firmware can also be useful on fully functional boards.

The system is designed to interface with a **Telegram Bot** for remote control, status monitoring, and motion alerts.

The architecture leverages **both cores** of the ESP32:
* **Core 0** handles all network operations, web setup, and Telegram API calls.
* **Core 1** handles image acquisition, processing, and two-stage motion detection.

Synchronization between the two cores is designed so that HTTP/HTTPS traffic never blocks image processing on Core 1:
* Lightweight `volatile` flags are used to share essential states safely without compiler register caching across cores (for more complex structures or concurrent writes, mutexes or semaphores could be considered).
* When Core 1 detects motion, it pushes an alert message into Core 0's FreeRTOS queue using a non-blocking send. Core 0 retrieves the message and dispatches the Telegram notification.

The firmware is heavily optimized for constrained internal memory: under normal full-load operation, the system retains around **100 KB of free internal DRAM** with a **largest free contiguous block of ~50 KB**, leaving headroom for future features.

---

### User Guide

#### 1. Initial Setup (Access Point Mode)
On the first boot after flashing, the board starts an Access Point to collect your Wi-Fi credentials, Telegram Bot Token, and `chat_id`:
* **Default SSID:** `ESP32CAM-AS-MOTION-DETECTOR`
* **Default Password:** `12345678`

Once connected to your Wi-Fi network, the board shuts down the AP and, if the bot parameters are valid, begins accepting commands via Telegram.

> **Important:** At every boot/reboot, motion detection notifications are **DISARMED** by default.

#### 2. Telegram Commands
By default, incoming commands are polled every **5 seconds**, introducing a slight delay between sending a command and receiving a response. You can adjust this interval by modifying `POLL_INTERVAL_MS` in `connectivity.cpp`.

* **`/start`**: Arms motion detection notifications.  
  *(Note: After every boot, the very first command received is ignored because it is used to synchronize the Telegram `update_id` offset. This minor inconvenience will be addressed in a future release.)*
* **`/stop`**: Disarms motion detection notifications.
* **`/status`**: Returns the current system diagnostics:
  * `Status: ARMED / DISARMED` — Indicates whether motion alerts are currently active.
  * `Sensor: OK / NEEDS RESTART` — Indicates whether the camera sensor is capturing frames properly. Occasionally, the board may require a reboot due to the camera acquisition driver (independent of this application code); this only happens at startup and has never occurred unexpectedly during runtime tests.
  * `Uptime` — Time elapsed since boot.
  * `DRAM` — Currently available internal heap memory.
  * `Max block` — Largest contiguous free memory block.

Every valid command generates a confirmation reply.

#### 3. Notification Cooldown
To prevent repeated notifications for the same motion event, a **cooldown timer of 8 seconds** (default) is enforced. You can customize this duration via `COOLDOWN_MS` in `connectivity.cpp`.

---

### Architecture & Operation

#### Core 1 — Image Acquisition & Two-Stage Detection
By default, Core 1 captures **96x96 grayscale frames** sampled every **100 ms**. Motion analysis is performed in two stages:

1. **Zone Average Detection:**  
   Designed to catch intense localized changes in a small portion of the frame. The image is divided into a grid of $(2^n) \times (2^n)$ sectors, where $n$ is configurable via `GRID_POWER_X` in `main.cpp` to tune spatial sensitivity. Motion is triggered if, for at least one sector:
   * The absolute difference between current and previous sector averages exceeds `MIN_ZONE_DELTA` (default: `4`), **and**
   * The ratio between the averages exceeds `RATIO_NUM / RATIO_DENUM` (default: `27 / 20`, i.e., a `1.35x` factor).

2. **Pixel Difference Detection:**  
   Counts how many pixels differ from the previous frame by at least `PIXEL_DIFF_THRESHOLD` (default: `30`). If the count exceeds `PIXEL_COUNT_THRESHOLD` (default: `125`), motion is triggered.

All threshold parameters can be tuned to adjust detection sensitivity.

Inside `void loop()`, frame statistics are computed by `compute_fused_zone_stats()`. Despite appearing complex at first glance, it is essentially a structured nested `for` loop iterating across the frame—fast enough for 96x96 images as well as slightly higher resolutions. It divides the frame into sectors, calculates exploration bounds, sector averages, and changed-pixel counts, and stores the results in a dedicated helper `struct`.

Next, if the alarm is armed and the cooldown timer has elapsed, `void loop()` evaluates the two detection stages. If either stage triggers, `connectivity_send_alert()` enqueues the alert message for Core 0.

#### Core 0 — Network, Polling & TLS Management
* **Dedicated Task Stack:** Core 0's network task is initialized with a **10240-byte stack**, calibrated to safely isolate networking tasks from the detection loop.
* **Persistent Configuration:** Credentials collected via the initial AP web portal are saved to flash using `Preferences` and reloaded automatically on subsequent boots.
* **Telegram Polling:** Every `POLL_INTERVAL_MS` (default: 5 s), Core 0 queries the Telegram API using `getUpdates?timeout=0&limit=1` with offset tracking (`-1` on the first cycle, then `update_id + 1`). Responses are read into a bounded static buffer and parsed via `ArduinoJson` (extracting `update_id`, `message.chat.id`, and `message.text`), chosen as an optimal trade-off between architectural simplicity and minimal memory footprint. Messages from unauthorized chat IDs are ignored.
* **Alert Queue & URL Encoding:** When Core 1 queues an alert, Core 0 dequeues it and calls `send_telegram_now()`. Since Telegram API calls use HTTP `GET` requests, messages are properly URL-encoded and formatted on a single line to avoid invalid characters.
* **Strict TLS Resource Isolation:** Every HTTPS request is scoped inside an isolated block and explicitly closed with `https.end()` and `client.stop()` so `mbedTLS` buffers are released immediately when no longer needed.

---

### Performance
Careful management of TLS sessions, bounded static buffers, length checks, and lean `ArduinoJson` filtering keep memory usage low and stable over extended runs. Despite using low-resolution 96x96 grayscale frames, motion detection has proven remarkably effective even at a distance of several meters.

---

### Known Limitations & Future Improvements
* **No PSRAM:** The entire firmware runs within internal SRAM limits, restricting frame resolution (`96x96` grayscale), receive buffer size, and message complexity. Slightly higher resolutions could be tested within remaining heap margins, though they are not strictly necessary.
* **Initial Command Sync:** The startup offset synchronization ignores the first command sent after boot, requiring the user to send it again. Future versions aim to improve this behavior.
* **Camera Driver Startup Glitches:** On occasional boots, the camera driver may fail to initialize frames properly, requiring a reboot. This is a hardware/driver limitation rather than a firmware logic bug.
* **TLS Certificate Verification:** Full TLS certificate validation is omitted (`setInsecure()`) to avoid extra memory overhead and additional library/API dependencies. While this theoretically exposes connections to Man-in-the-Middle attacks along the network path, the practical risk for a hobbyist device of this kind is low; nevertheless, this firmware is not intended for critical or high-security deployments.

---

### Disclaimer & Author Notes
This firmware is provided for educational, hobbyist, and experimental purposes **"as is"**, without warranties of any kind. Its suitability for critical or commercial security applications is not guaranteed, and the author assumes no responsibility for any issues, missed alerts, or damages arising from its use.

**This is not a "vibecoded" project:** the system architecture, code implementation, testing, and documentation were crafted and verified by a human developer. AI tools were used as a learning, design, and review assistant to speed up repetitive tasks, with every single component analyzed and understood in full.

Suggestions, questions, and feedback are always welcome!

---
---

<a name="documentazione-in-italiano"></a>
## Documentazione in Italiano

### Panoramica
**ESP32-CAM as Motion Detector** è un progetto nato per ridare vita a una scheda ESP32-CAM difettosa con PSRAM non funzionante (o assente). Sebbene non sia il caso d'uso tradizionale per questa scheda, il firmware può risultare utile anche su schede perfettamente funzionanti.

Il sistema è inoltre progettato per interfacciarsi con un **bot Telegram** per lo scambio di comandi e informazioni.

L'architettura sfrutta **entrambi i core** della scheda:
* Il **Core 0** si occupa di tutte le operazioni riguardanti la connessione alla rete, la configurazione iniziale e la gestione delle chiamate API.
* Il **Core 1** si occupa dell'acquisizione delle immagini, del processamento e della rilevazione tramite due stadi diversi.

La sincronizzazione tra i core è progettata affinché la gestione HTTP/HTTPS non blocchi in alcun modo l'acquisizione e l'analisi delle immagini sul Core 1:
* Utilizza flag `volatile` per interfacciarsi in modo semplice e leggero su stati essenziali, evitando che il compilatore mantenga valori in cache tra i core (per flussi o strutture più complesse si potrebbe valutare l'uso di mutex o semafori).
* Quando il lato di acquisizione rileva un movimento, inserisce un messaggio nella coda FreeRTOS del Core 0 senza attesa bloccante; il Core 0 si occupa poi di estrarre il messaggio e inviare la notifica Telegram.

Il sistema è ottimizzato per sfruttare al meglio le poche risorse hardware disponibili: nella configurazione standard a pieno regime restano liberi circa **100 KB di memoria interna (DRAM)** con un **`largest free block` di circa 50 KB**, lasciando margine per aggiungere nuove funzionalità nelle prossime versioni.

---

### Guida all'uso

#### 1. Primo avvio e configurazione (Modalità Access Point)
Al primo avvio dopo il flash, la scheda apre un Access Point per acquisire le credenziali della rete Wi-Fi, il token del bot Telegram e il `chat_id`:
* **SSID di default:** `ESP32CAM-AS-MOTION-DETECTOR`
* **Password di default:** `12345678`

Una volta connessa correttamente al Wi-Fi, la scheda chiude l'AP e, se i parametri di configurazione del bot sono corretti, comincia ad accettare i comandi via chat.

> **Nota importante:** Ad ogni avvio o riavvio, le notifiche del motion detection sono **DISATTIVATE** di default.

#### 2. Comandi Telegram
Di default i comandi vengono letti ogni **5 secondi**, quindi c'è una leggera latenza tra l'invio di un comando e la sua esecuzione. Questo intervallo può essere modificato cambiando la costante `POLL_INTERVAL_MS` in `connectivity.cpp`.

* **`/start`**: Attiva le notifiche del motion detection.  
  *(NOTA: ad ogni avvio il primo comando ricevuto viene ignorato perché utilizzato per la sincronizzazione dell'indice `update_id` con il bot; in futuro questa piccola scomodità verrà sistemata.)*
* **`/stop`**: Disattiva le notifiche del motion detection.
* **`/status`**: Restituisce lo stato attuale del sistema:
  * `Status: ARMED / DISARMED` — Indica se l'allarme è armato o meno.
  * `Sensor: OK / NEEDS RESTART` — Indica se il sensore sta catturando correttamente le immagini; a volte la scheda richiede un riavvio a causa del driver di acquisizione (non dipende da questo codice). È un comportamento che si verifica solo all'avvio: nei test non si è mai presentato all'improvviso durante l'uso.
  * `Uptime` — Tempo di attività del sistema dall'avvio.
  * `DRAM` — Memoria interna disponibile.
  * `Max block` — Blocco contiguo più grande libero in memoria.

Per ogni comando valido ricevuto viene inviata una risposta di conferma.

#### 3. Cooldown delle notifiche
Per evitare notifiche ravvicinate per lo stesso evento di movimento, è stato implementato un **timer di cooldown di 8 secondi** di default. Per modificare questo valore è possibile cambiare la costante `COOLDOWN_MS` in `connectivity.cpp`.

---

### Architettura e funzionamento

#### Core 1 — Acquisizione e rilevazione a due stadi
La configurazione di default utilizza frame di risoluzione **96x96 in scala di grigi** campionati ogni **100 ms**. Il controllo dei frame avviene in due stadi:

1. **Rilevazione per media:**  
   Serve per rilevare differenze intense ma su una porzione limitata del frame. Il frame viene diviso in settori tramite una griglia $(2^n) \times (2^n)$, dove $n$ è il parametro modificabile `GRID_POWER_X` in `main.cpp` (utile per variare la sensibilità spaziale di cattura del movimento). Il movimento viene segnalato se, almeno per un settore:
   * La differenza tra le medie supera `MIN_ZONE_DELTA` (default = `4`), **e**
   * Il rapporto tra le medie supera quello definito da `RATIO_NUM` e `RATIO_DENUM` (default `27/20`, cioè un fattore `1.35x`).

2. **Rilevazione per differenza di pixel:**  
   Rileva il movimento contando quanti pixel presentano una differenza rispetto al frame precedente superiore o uguale alla soglia `PIXEL_DIFF_THRESHOLD` (default = `30`). Se il numero di questi pixel supera `PIXEL_COUNT_THRESHOLD` (default = `125`), viene rilevato movimento.

Tutte queste soglie sono modificabili per calibrare la sensibilità del sistema.

All'interno di `void loop()`, le statistiche necessarie ai controlli vengono calcolate dalla funzione `compute_fused_zone_stats()`. Sebbene possa sembrare complessa, è in realtà un doppio ciclo `for` strutturato che itera sull'intera immagine con una velocità ampiamente adeguata ai dati elaborati (e anche a risoluzioni leggermente superiori). La funzione divide il frame in settori, calcola gli indici di esplorazione, le medie e il numero di pixel diversi secondo la soglia configurata, salvando infine le informazioni di tutti i settori in una `struct` di supporto dedicata.

Successivamente, in `void loop()`, se l'allarme è armato e il tempo di cooldown è rispettato, vengono eseguiti i controlli a due stadi. Se uno dei due rileva movimento, viene chiamata `connectivity_send_alert()` per accodare il messaggio di segnalazione verso il Core 0.

#### Core 0 — Rete, polling e gestione TLS
* **Stack dedicato:** Lo stack del task su Core 0 viene inizializzato con **10240 byte**, un valore calibrato per gestire in sicurezza le operazioni di rete separatamente dal loop di rilevazione.
* **Configurazione persistente:** Al primo avvio in modalità AP vengono acquisiti i parametri necessari al funzionamento, salvati poi nella memoria flash tramite `Preferences` per essere riutilizzati ai riavvii successivi.
* **Polling Telegram:** Con periodicità `POLL_INTERVAL_MS` (5 s di default), il Core 0 interroga l'API Telegram tramite `getUpdates?timeout=0&limit=1` gestendo l'offset (`-1` al primo ciclo, poi `update_id + 1`). La risposta viene letta in un buffer statico con controllo della dimensione ed elaborata con `ArduinoJson` per estrarre `update_id`, `message.chat.id` e `message.text`: l'uso di questa libreria è stato attentamente valutato e scelto perché offre un ottimo compromesso tra semplicità architetturale e consumo di risorse molto contenuto. I messaggi provenienti da chat non autorizzate vengono ignorati.
* **Gestione coda e codifica URL:** Quando il Core 1 rileva un movimento, accoda un avviso nella coda FreeRTOS non bloccante; il task sul Core 0 estrae il messaggio e chiama `send_telegram_now()`. Poiché le API Telegram utilizzano richieste `GET`, il testo viene codificato nell'URL e mantenuto su una singola riga per evitare caratteri non validi.
* **Isolamento risorse TLS:** Ogni richiesta HTTPS è racchiusa in un blocco dedicato ed esplicitamente terminata con `https.end()` e `client.stop()` per rilasciare immediatamente le risorse `mbedTLS` quando non sono più necessarie.

---

### Performance
La gestione oculata delle sessioni TLS, l'uso di buffer statici limitati, i controlli di lunghezza e il filtraggio mirato con `ArduinoJson` hanno permesso un utilizzo efficiente e molto stabile della memoria disponibile. Nonostante la bassa risoluzione in scala di grigi, la rilevazione del movimento si è dimostrata sorprendentemente efficace anche a qualche metro di distanza.

---

### Limiti noti e sviluppi futuri
* **Assenza di PSRAM:** L'intero firmware deve operare entro i limiti della SRAM interna, imponendo vincoli su risoluzione dei frame (`96x96` in scala di grigi), dimensione dei buffer di ricezione e complessità dei messaggi. È possibile sperimentare risoluzioni leggermente superiori sfruttando il margine di memoria libera, ma non è strettamente necessario.
* **Allineamento iniziale dei comandi:** La sincronizzazione iniziale porta a ignorare il primo messaggio inviato dopo il boot, costringendo l'utente a inviarne un secondo. Nelle prossime versioni questo comportamento potrà essere migliorato.
* **Driver del sensore all'avvio:** Può capitare che in alcuni avvii il driver della camera restituisca errori di acquisizione, richiedendo un riavvio della scheda. Si tratta di un limite legato all'hardware/driver più che a questo firmware.
* **Certificati TLS:** Non è attiva la verifica completa dei certificati TLS (`setInsecure()`) per evitare un ulteriore consumo di memoria e l'aggiunta di altre librerie o API. In teoria la connessione può esporsi ad attacchi *Man-in-the-Middle* lungo il percorso di rete, sebbene il rischio pratico per un dispositivo hobbistico di questo tipo sia ridotto; per questo motivo non è la soluzione indicata per sistemi critici o molto sensibili.

---

### Disclaimer e commenti dell'autore
Questo firmware è rilasciato a scopo didattico, hobbistico e sperimentale **"as is"**. Non viene fornita alcuna garanzia di funzionamento in tutti i casi possibili e non è garantita l'idoneità per applicazioni critiche. L'autore non si assume alcuna responsabilità per qualsiasi evenienza riscontrata durante l'uso.

**Questo non è un progetto *vibecoded*:** l'architettura, la stesura del codice, i test e la documentazione sono stati realizzati e verificati da un essere umano. L'IA è stata utilizzata come strumento di supporto per imparare, progettare e revisionare il lavoro, analizzando sempre tutto in prima persona; aver velocizzato alcuni compiti più ripetitivi non rende il progetto un semplice copia e incolla.

Suggerimenti, richieste di chiarimenti e contributi sono sempre benvenuti!