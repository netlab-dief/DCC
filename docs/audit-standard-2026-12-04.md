# Audit del codice DCC rispetto ai riferimenti ETSI

Data: 4 dicembre 2026. Revisione analizzata: `633b96f23bced432567942ce043562b5eeec3e15`.

## Giudizio

Il codice implementa una base sperimentale riconoscibile del DCC ITS-G5 Release 1. Le equazioni dell'adattivo, la progressione del reattivo, la generazione CAM ordinaria e buona parte di DCC_NET sono coerenti con i riferimenti dichiarati. Questo non consente di dichiarare conforme l'intera implementazione: il percorso temporale HTT presenta difetti, la fase dell'adattivo con NET non è quella richiesta, esistono lacune GN/sicurezza e mancano verifiche RF essenziali.

Rispetto a **ETSI TR 104 073 V2.1.1**, il progetto realizza una parte delle funzionalità Release 1 riesaminate dal report. Non implementa il Resource Management di Facilities discusso per Release 2. Il TR è uno studio: le soluzioni che propone non vanno trasformate automaticamente in requisiti obbligatori, né la loro assenza va confusa con una violazione degli standard Release 1.

Sono stati distinti quattro esiti: difetto osservato nel software, scostamento normativo, scelta sperimentale dichiarata e requisito la cui verifica dipende dall'hardware. Non è attribuita una percentuale di conformità, che senza una PICS e un piano di prove applicabile sarebbe arbitraria.

## Perimetro e metodo

L'audit comprende tutti i moduli applicativi in `src/`, i dieci file C++/header direttamente sotto `cam/`, l'integrazione ASN.1 in `cam/UtilsEncode/utils.c`, i quattro strumenti in `tools/`, i test, il Makefile, le workflow CI e la documentazione di profilo/validazione. Sono stati esaminati anche gli schemi ASN.1 e il percorso di costruzione, codifica e decodifica CAM coperto dai test.

Il runtime e i tipi ASN.1 sotto `cam/UtilsEncode/` sono stati compilati e sottoposti ad analisi statica su **tutti i 201 file C**. Non si presenta questa verifica automatizzata come una dimostrazione formale dell'assenza di difetti in tutte le funzioni del runtime generato. Sono 395 file C/header, circa 38.163 righe, che includono codec non impiegati dal trasmettitore UPER.

| Area | Dimensione | Verifica svolta |
| --- | --- | --- |
| `src/` | 48 file, 5.249 righe | Revisione dei flussi, contratti, temporizzazione, I/O e gestione errori |
| File C++/header direttamente sotto `cam/` | 10 file, 1.392 righe | Generazione, GN/BTP, sorgente GPS, buffer, trasporto, storia, airtime e telemetria |
| `cam/UtilsEncode/` | 395 file C/header | Integrazione manuale, compilazione, analisi statica di tutti i C, test CAM con sanitizzatori |
| `tools/` | 4 file, 654 righe | Dashboard, generatore CBR, WMI EDCA e generatore di carico |
| `tests/` | 17 file C++/Python, 2.911 righe | Revisione della copertura e prova della suite portabile |
| Schemi, documentazione e build | 2 schemi ASN.1, documenti Markdown, Makefile, 2 workflow | Tracciabilità, profilo scelto, istruzioni e limiti delle evidenze storiche |

Ambiente delle prove attuali: **macOS/Darwin arm64**. Nel repository non sono presenti le patch del driver ath11k/mac80211 né il sorgente del firmware impiegato sulla scheda. Le affermazioni sul comportamento effettivo di quel driver non possono essere chiuse analizzando solo questo software utente.

I report radio precedenti sono documentazione storica: non sono stati ripetuti in questo audit. Non sono state eseguite trasmissioni radio né modifiche alle configurazioni di una scheda.

## Riferimenti e versioni

| Documento | Uso nell'audit |
| --- | --- |
| [ETSI TR 104 073 V2.1.1](https://www.etsi.org/deliver/etsi_tr/104000_104099/104073/02.01.01_60/tr_104073v020101p.pdf) | Documento fornito; §§5.2–5.5, 6 e 7 e allegati sull'analisi dei controllori |
| [TS 102 687 V1.2.1](https://www.etsi.org/deliver/etsi_ts/102600_102699/102687/01.02.01_60/ts_102687v010201p.pdf) | Requisiti DCC_ACC, reattivo §5.3, adattivo §5.4; allegati A/B informativi |
| [TS 103 175 V1.1.1](https://www.etsi.org/deliver/etsi_ts/103100_103199/103175/01.01.01_60/ts_103175v010101p.pdf) | Architettura, contratti CROSS, disponibilità delle risorse e limiti |
| [TS 102 636-4-2 V1.4.1](https://www.etsi.org/deliver/etsi_ts/102600_102699/1026360402/01.04.01_60/ts_1026360402v010401p.pdf) | DCC_NET, aggregazione, SHB e mappatura TC/UP/AC |
| [EN 302 636-4-1 V1.4.1](https://www.etsi.org/deliver/etsi_en/302600_302699/3026360401/01.04.01_60/en_3026360401v010401p.pdf) | Formato GN, posizione, timestamp e flag di mobilità |
| [EN 302 637-2 V1.4.1](https://www.etsi.org/deliver/etsi_en/302600_302699/30263702/01.04.01_60/en_30263702v010401p.pdf) | Generazione, contenitori, timestamp e firma CAM |
| [EN 302 571 V2.1.1](https://www.etsi.org/deliver/etsi_en/302500_302599/302571/02.01.01_60/en_302571v020101p.pdf) | Definizione e accuratezza CBR, Ton, Toff e duty cycle |
| [EN 302 663 V1.3.1](https://www.etsi.org/deliver/etsi_en/302600_302699/302663/01.03.01_60/en_302663v010301p.pdf) | Accesso ITS-G5, tempi PHY ed EDCA |

La valutazione usa queste edizioni, corrispondenti al profilo del repository. Non presume che una dichiarazione relativa a queste versioni valga automaticamente per altre release.

## Difetti e scostamenti del software

Le priorità indicano l'ordine suggerito di intervento. P1 identifica problemi che compromettono la validità della misura/controllo o possono bloccare il percorso operativo; P2 identifica problemi di profilo, interoperabilità o robustezza; P3 identifica problemi circoscritti degli strumenti o di codice non usato nel percorso attuale.

### F01 — P1: timestamp HTT attribuito alla lettura successiva

**Codice:** `src/radio/CBRReader.cpp:369–405`, `:431–505`; `src/radio/cbr_sampler.cpp:73–93`; contratto `src/radio/cbr_sampler.h:41–43`.

Il callback HTT consuma il risultato della richiesta avviata dalla chiamata precedente e avvia quella successiva. Restituisce però soltanto un `float`. Il sampler assegna al valore `measured_at = read_started` e lo slot UTC della chiamata corrente, come se il valore provenisse dalla misura corrente.

`completed_at` è il completamento della richiesta debugfs, non il termine della finestra firmware. Il controllo dei 150 ms in `read_cbr_from_htt()` limita l'età dalla ricezione del risultato, non l'età della misura radio. Anche la finestra 90–110 ms del sampler controlla in questo caso la distanza tra due consumi della pipeline, non la collocazione delle finestre HTT.

**Effetto:** il dato può essere più vecchio di quanto dichiarato; il controllore e il gate possono trattarlo come fresco e associare coppie ai confini UTC sbagliati. La documentazione HTT stessa dichiara un ritardo della finestra rispetto allo slot di pubblicazione, ma tale ritardo non è rappresentato nel contratto.

**Riferimenti:** TS 102 687 §5.4; TS 103 175 REQ006; EN 302 571 §4.2.10.1.

**Intervento:** restituire un oggetto misura con origine, sequenza, intervallo temporale e incertezza della finestra. Separare acquisizione, ricezione firmware e consegna al controllore. Quando la fase della finestra non è dimostrabile, non dichiararla allineata alla misura UTC locale. Per una valutazione algoritmica rigorosa la sola periodicità del polling non basta.

### F02 — P1: le finestre HTT perse non invalidano la continuità del controllo

**Codice:** `src/radio/CBRReader.cpp:487–505`; `src/radio/htt_cca.cpp:251–285`; `src/dcc/dcc_cross.cpp:51–59`.

Il tracker riconosce quanti record nuovi sono comparsi. Tuttavia, `advanced` con `new_windows > 1` e `unverified` passano entrambi a `evaluate_window()`. Se i contatori del record sono plausibili, il risultato diventa valido. `lost_windows` viene usato per il log, senza raggiungere il sampler o CROSS.

Il sampler produce una sequenza locale crescente di uno a ogni chiamata. CROSS vede quindi campioni consecutivi anche quando le finestre firmware non lo sono. Questo può falsare sia la coppia dell'adattivo sia la persistenza osservata dal reattivo.

**Riproduzione eseguita:** fixture `a → b → c`; il passaggio `b → c` avanza di due finestre:

```text
HTT lost=1 accepted=1 window_valid=1
```

Il test Linux `tests/test_radio_netlink.cpp:132` si aspetta esplicitamente un valore valido dopo la finestra persa. È quindi un comportamento codificato nei test, non un guasto casuale. La frase di `docs/cbr-htt.md` secondo cui duplicate e lost window producono entrambe un campione invalido non corrisponde al codice.

**Intervento:** distinguere la validità numerica del singolo record dalla continuità necessaria al controllore; propagare gap e sequenza firmware, interrompendo coppie/persistenza quando la continuità manca. Aggiornare test e documentazione insieme.

### F03 — P1: invio AF_PACKET senza limite di attesa

**Stato aggiornato il 4 dicembre 2026: corretto nel working tree dopo l'audit.**
Entrambi i trasporti usano socket non bloccanti e `MSG_DONTWAIT`. Il retry
ha un budget di 50 ms, con attese di 5 ms fuori dal mutex radio; ogni tentativo
rientra nel dispatch per ricontrollare DCC, arresto, deadline e lifetime CAM.
Il timeout produce un errore TX e mantiene la prenotazione chiusa senza
contabilizzazione; l'arresto prima dell'invio annulla l'attesa, mentre un invio
già riuscito viene contabilizzato una sola volta. I test su socket datagram
saturati coprono timeout, cancellazione, recupero e scadenza. Un test con
`DccAccess` verifica riconfigurazione concorrente e rivalidazione del gate.
Le operazioni di configurazione del driver mantengono i propri limiti I/O:
il budget del retry non costituisce una garanzia real-time su tutto l'arresto.

Il rilievo originario, riferito alla revisione indicata all'inizio del report, è
conservato di seguito.

**Codice:** `cam/cam_sender.cpp:118`, `:140`, `:241–245`; `src/dcc/dcc_access.cpp:74–83`; arresto `cam/cam_sender.cpp:38–40`.

I socket TX sono bloccanti e `sendto()` usa flag zero. Non viene configurato `SO_SNDTIMEO` sul socket CAM. L'invio avviene mantenendo `radio_mutex_` dentro `DccAccess::dispatch()`.

**Condizione:** se il percorso driver/socket resta congestionato e l'invio attende spazio, non esiste nel software un limite dell'attesa. Il controllo di validità avviene prima dell'attesa, mentre l'arresto deve attendere il thread TX. L'applicazione può quindi restare bloccata e impedire ulteriori configurazioni radio. Non si afferma che ciò sia accaduto nelle prove attuali: è un percorso non limitato identificato nel codice.

**Intervento:** invio non bloccante o timeout esplicito, gestione di `EAGAIN`/`EINTR` e cancellazione. Prima di ogni nuovo tentativo rivalutare scadenza del messaggio e validità del controllo. La prenotazione deve restare chiusa se l'esito di un invio è incerto.

### F04 — P2: l'adattivo con NET eredita la fase casuale di NET

**Codice:** `src/net/gn_receiver.cpp:87–96`; `src/dcc/dcc_manager.cpp:181–188`; `src/dcc/dcc_adaptive.h:14–24`.

L'aggregazione NET usa correttamente un offset casuale. Lo stesso evento sveglia però il controllore, che aggiorna delta se lo slot intero è pari. Verificare che `floor(UTC_ms/100)` sia pari non significa eseguire quando `UTC_ms mod 200 = 0`, come richiesto dal §5.4 della TS 102 687.

**Riproduzione eseguita:** due campioni NET validi associati agli slot 1 e 2, pubblicati a 173 e 273 ms, provocano l'aggiornamento al secondo evento:

```text
NET_phase_ms=73 adaptive_updated=1
```

Questa è una riproduzione deterministica del consumo dei campioni, non una misura del jitter del ricevitore Linux su hardware. La fase casuale nel ricevitore è visibile direttamente nel codice. Anche nel percorso locale resta il normale ritardo di lettura/scheduling, ma NET aggiunge una fase intenzionale indipendente.

**Intervento:** mantenere l'offset casuale per NET e un timer distinto per il controllore adattivo sui confini UTC di 200 ms, con una politica esplicita per la selezione delle misure disponibili.

### F05 — P2: controllo di PHY/canale incompleto nel trasporto monitor

**Codice:** `src/app/main.cpp:195–226`; `cam/cam_sender.cpp:115–134`; `src/radio/dcc_radio.cpp:18–23`; `src/net/gn_receiver.cpp:30–37`.

La validazione OCB controlla PHY, tipo e canale. Nel percorso monitor, senza NET, viene controllato che l'interfaccia sia un monitor attivo, ma non il legame con la radio misurata/controllata. Con NET è verificata l'identità del PHY, senza una verifica equivalente completa della configurazione del canale nel percorso monitor.

**Effetto:** un errore nei nomi delle interfacce può far usare il CBR di una radio per governare trasmissioni su un'altra. Inoltre, il modello airtime a 10 MHz può essere usato con una configurazione monitor non verificata; a 5 MHz sottostimerebbe il tempo in aria.

Questo rilievo **non richiede la stessa interfaccia virtuale** per misura e iniezione. Interfacce differenti sul medesimo PHY e canale sono compatibili con l'architettura dell'hardware.

**Intervento:** estendere al percorso monitor la validazione read-only di PHY, frequenza, banda e relazione con l'interfaccia di controllo. Considerare anche cambi di canale durante l'esecuzione, non solo il controllo iniziale.

### F06 — P2: il Common Header GN dichiara sempre stazione fissa

**Codice:** `cam/cam_message.cpp:171`; `cam/cam_message.h:22–23`.

Il byte Flags GN è sempre zero. Il bit di mobilità è quindi zero anche quando i CAM descrivono un veicolo in movimento. EN 302 636-4-1 §9.7.2, tabella 8, e le impostazioni del Common Header richiedono la rappresentazione di `itsGnIsMobile`.

**Riproduzione eseguita:** posizione con velocità 10 m/s e heading valido:

```text
Moving_GN_flags=0
```

**Intervento:** rappresentare la natura mobile/fissa della stazione nel profilo e serializzarla nel bit corretto. La mobilità è una proprietà della stazione: non va fatta oscillare automaticamente a ogni velocità istantanea nulla.

### F07 — P2: timestamp GN rinnovato senza nuova acquisizione della posizione

**Codice:** `cam/cam_message.cpp:114–115`, `:176`; `cam/cam_sender.cpp:303–325`.

Il timestamp CAM conserva il tempo del fix RMC, correttamente. Il TST della LPV GN viene invece preso dal tempo di generazione. Se il medesimo fix viene riutilizzato per più CAM, il TST GN cambia senza una nuova acquisizione della posizione.

EN 302 636-4-1 §9.5.2.2 definisce il TST come tempo di acquisizione della posizione da parte del router GN. Il tempo di misura GPS e quello di ricezione del fix possono essere distinti, ma il software dovrebbe mantenerli entrambi quando necessario; il tempo di ricostruzione del pacchetto non è automaticamente una nuova acquisizione.

**Riproduzione eseguita:** fix a 60.000 ms e costruzione a 60.500 ms:

```text
GN_TST=60500 source_sample_ms=60000
```

**Intervento:** conservare il timestamp EPV/acquisizione associato al fix e applicare le regole del profilo GN, incluse quelle della stazione ferma. Il precedente report di novembre lasciava già aperta questa semantica; questo audit conferma che il comportamento è ancora presente.

### F08 — P2 condizionale: stima OCB basata sul rate DCC esposta a cambi concorrenti

**Codice:** `cam/cam_sender.cpp:255–274`; `cam/cam_sender.h:43–57`; `src/dcc/dcc_access.cpp:42–56`, `:74–83`.

Con `--cam-ocb-airtime-rate dcc`, il rate usato per la stima viene letto prima della prenotazione. Prima del dispatch, il controllore può cambiare il multicast rate radio. Sul percorso OCB non esiste un RATE radiotap congelato per quel pacchetto.

**Esempio:** stima al rate nominale 24, aggiornamento radio a 12 prima dell'invio. Anche assumendo che il driver rispetti entrambe le configurazioni, la prenotazione usa il rate precedente più veloce e può sottostimare l'airtime.

La configurazione predefinita OCB stima al minimo rate nominale 6, con modello a 10 MHz: questo specifico problema non invalida automaticamente quel default conservativo. Rate numerici elevati selezionati manualmente richiedono anch'essi una giustificazione della stima.

**Intervento:** legare atomicamente rate, stima e prenotazione al dispatch, oppure mantenere una stima conservativa indipendente dal rate richiesto. Resta necessaria una verifica dell'effettivo rate sul mezzo.

### F09 — P3: reset incompleto del tracker HTT

**Codice:** `src/radio/htt_cca.h:119`; `src/radio/htt_cca.cpp:275–285`.

`reset()` svuota `previous_` ma non azzera `order_confirmed_`. Dopo aver confermato una volta l'ordine, una nuova storia senza overlap può quindi passare come `unverified` anche dopo il reset. La riproduzione stampa `HTT order_confirmed_after_reset=1`.

L'ordine del formato potrebbe effettivamente restare costante sul firmware, quindi questo rilievo è secondario rispetto a F01/F02. Tuttavia, un reset usato per ristabilire le garanzie di acquisizione dovrebbe dichiarare chiaramente quali evidenze conserva e quali cancella.

### F10 — P3: generatore CBR e lettore hanno default differenti

**Codice:** `tools/cbr_generator.py:93`; `src/radio/dcc_radio.cpp:29`.

Il generatore scrive in `cbr`, mentre `--fake-cbr` legge `fake_cbr_value`. Lanciando entrambi con i default non si ottiene il test sintetico atteso: il lettore tenta invece il backend radio. La documentazione principale fornisce già il parametro `--output` corretto, ma i default degli strumenti rimangono incompatibili.

**Intervento:** uniformare il default o aggiungere un parametro esplicito anche al lettore. Validare inoltre intervalli e periodi positivi: ad esempio `--osc-period 0` può produrre una divisione per zero. Alla fine del generatore il file resta presente con l'ultimo valore, senza un timestamp di scadenza: evitare di scambiarlo per una misura viva.

### F11 — P3: problemi reali nelle utility legacy, non nel percorso DCC attuale

**Codice:** `src/common/utils.cpp:240–373`, `:375–461`, `:464–556`, `:573–577`.

- `get_rssi_from_netlink()` e `get_all_rssi_from_netlink()` allocano messaggi senza liberarli; mancano verifiche sistematiche delle lunghezze degli attributi e degli esiti di parsing.
- `get_rssi_from_iw()` non chiude il processo con `pclose()`, concatena il nome interfaccia in una shell e non associa correttamente la successiva riga `signal` al MAC selezionato. Alcuni token sono usati senza controllare `nullptr`.
- `setNewTxPower()` non verifica socket/messaggio prima dell'uso e non libera il messaggio.
- `getTxPower()` restituisce la costante 24: non è una lettura hardware.

La ricerca dei riferimenti non ha trovato chiamate a queste funzioni nel percorso applicativo corrente. Il controllo potenza effettivo passa da `TxPowerManager`; l'RSSI dei vicini NET proviene dal radiotap. Questi problemi non vanno descritti come guasti attualmente attivi del controllore, ma il codice non dovrebbe essere riutilizzato senza correggerli.

### F12 — P2: il readback di potenza non viene confrontato con il limite richiesto

**Codice:** `src/dcc/dcc_access.cpp:42–56`.

Quando il readback è richiesto, il codice controlla soltanto che esista e sia finito. Non verifica che la potenza configurata sia minore o uguale al limite richiesto. Se il backend accetta il comando ma restituisce una potenza superiore, l'ammissione rimane abilitata. Senza NET il readback non è richiesto nel percorso di produzione.

**Riproduzione eseguita:** usando la vera `DccAccess` con un backend radio simulato che restituisce 30 dBm dopo una richiesta di 10 dBm:

```text
Power_requested=10 readback=30 ready=1
```

La prova dimostra l'assenza del controllo nel software, non che la scheda reale abbia trasmesso a 30 dBm. Il diagnostico hardware separato confronta invece richiesta e readback, ma quel controllo non è presente nel percorso operativo ordinario.

**Intervento:** verificare il readback rispetto all'upper limit con una tolleranza esplicita, chiudendo il gate su superamento. Una riduzione imposta dal driver può essere accettabile; un superamento deve essere distinto da un valore semplicemente disponibile. La verifica della potenza irradiata rimane un'altra misura.

## Lacune di profilo e aspetti non dimostrati

### G01 — Sicurezza CAM e ricezione secured GN

`cam/cam_message.cpp:171` genera GN non protetto; `src/net/dcc_net.cpp:24` accetta solo il Basic Header con NH=Common Header. I pacchetti secured richiederebbero decapsulamento e non vengono interpretati come chiaro, correttamente per evitare parsing scorretto.

Mancano firma CAM, Authorization Tickets, BitmapSsp, validazione e decapsulamento dei messaggi protetti. EN 302 637-2 §6.2.2.2 richiede la firma. La lacuna impedisce una dichiarazione di conformità completa CAM e limita l'interoperabilità NET con stazioni che trasmettono GN protetto. È una limitazione dichiarata già nel repository, tuttora presente.

### G02 — NET facoltativo nella CLI, condizionalmente obbligatorio nel profilo

`src/app/main.cpp:72` inizializza NET disattivato. Tutti i CAM prodotti contengono comunque GN SHB.

TS 103 175 REQ002 e TS 102 636-4-2 §5.4 richiedono DCC_NET quando è usato GeoNetworking su ITS-G5. Il default locale è utilizzabile come esperimento, ma non soddisfa da solo quel profilo. L'esistenza del flag `--dcc-net` non rende facoltativo il requisito nel caso in cui è applicabile.

### G03 — Il Toff esposto è quello derivato da delta, non tutto il vincolo applicato dal gate

`src/dcc/dcc_cross.cpp:120–123` applica la formula di TS 103 175 REQ015 a `airtime_fraction`. Nel reattivo tale frazione è sempre 0,03, mentre l'intervallo e il guard radio possono essere molto più restrittivi.

Riproduzione con CBR 0,9 e Ton stimato 500 µs:

```text
CROSS idle_us=16167 required_radio_idle_us=621723 admission_us=1000000
```

La formula in sé è quella citata dal requisito. Il problema è la semantica del contratto complessivo: `estimated_idle_time` non rappresenta il Toff effettivamente imposto da tutti i vincoli. Il mittente corrente usa `suggested_admission_interval` e il gate applica il guard, quindi questo esempio **non dimostra** un invio anticipato del CAM. Serve però completare la corrispondenza tra CBRa, risorsa effettivamente concessa e Toff prima di presentare il contratto come interfaccia CROSS/NET pienamente equivalente allo standard.

### G04 — CBR RF non calibrato

Il backend survey usa `deltaBusy/deltaActive`; HTT usa `rx_clear/cnt`. Sono rapporti plausibili, ma i nomi dei contatori non dimostrano l'equivalenza con la misura ETSI.

EN 302 571 §4.2.10.1 richiede misura su 100 ms con soglia −85 dBm, oppure un metodo equivalente con deviazione entro ±3%. Il codice non dimostra tale equivalenza e non configura/verifica quella soglia RF. Le fixture HTT dichiarano esplicitamente contatori sintetici.

Occorre misurare sensibilità al traffico non indirizzato al DUT, interferenza, busy esterno e contributo della TX propria. Non aggiungere semplicemente RX/TX a `rx_clear`: prima bisogna verificare se i contatori includono già quelle componenti, evitando doppi conteggi.

### G05 — Limiti garantiti nel modello, non ancora sul mezzo

Il gate applica Ton massimo di 4 ms, ledger di 30 ms su un secondo e Toff dipendente dal CBR. Queste protezioni sono implementate sulle stime del processo.

Il successo di `sendto()` indica consegna al kernel; `ACCOUNT` registra airtime stimato. Nessuno dei due prova l'inizio/fine della TX, la ricezione su un altro nodo o la potenza irradiata. Una coda kernel/firmware può alterare gli intervalli effettivi. Readback nl80211 e ACK di configurazione non misurano EIRP o PHY del singolo pacchetto.

La scelta di applicare il minimo fra tutti i vincoli è utile e i test la coprono, ma serve una misura indipendente over-air di Ton/Toff/duty cycle per chiudere EN 302 571. Questo audit non sostituisce le prove di conformità §5.3.11.

### G06 — EDCA: tabella corretta, applicazione sperimentale

`edca::ocb_defaults()` contiene AIFSN/CW coerenti con il profilo 802.11p: VO 2/3/7, VI 3/7/15, BE 6/15/1023, BK 9/15/1023, TXOP zero. A 10 MHz, con slot 13 µs e SIFS 32 µs, gli AIFS corrispondenti sono 58/71/110/149 µs.

`--cam-edca vo` copia però la riga VO nella **coda BE**, perché la documentazione hardware del progetto riporta l'uso di BE per i frame di gruppo di questa implementazione ath11k. È una modifica intenzionale dei parametri di BE; non trasforma il frame in un CAM normativo TC0/VO. Analogamente `--cam-priority` può deviare dal mapping mentre GN resta TC2.

L'ID vdev WMI è passato esplicitamente e di default è zero; la corrispondenza con l'interfaccia non viene ricavata automaticamente. La restituzione dei default non è uno snapshot di una configurazione arbitraria precedente. Vanno conservati tra le condizioni dell'esperimento il vdev corretto, la versione delle patch e il firmware, oltre all'assenza di readback EDCA.

### G07 — Budget relativo al processo

Un unico gate è condiviso dai produttori che passano attraverso la relativa istanza. Traffico di altri processi, altre istanze DCC, iperf, altri servizi o traffico autonomo del firmware non viene contabilizzato in quel gate. Il limite dello standard riguarda la stazione/radio sul canale, non soltanto i CAM di un processo.

Pertanto, anche una stima corretta del singolo CAM non basta per affermare che tutta la radio rispetti il duty cycle quando esiste altro traffico TX. L'aggregazione di tutti i trasmettitori deve essere parte del profilo di sistema.

### G08 — Facilities e Release 2

`src/dcc/dcc_facilities.h` adatta l'intervallo disponibile a un solo generatore CAM. Non contiene registrazione dei servizi, richieste per flusso, allocazione CAM/CPM/DENM, priorità tra servizi, ALI/ALI group, gestione multicanale o notifiche degli eventi di coda/drop a RM.

Il TR 104 073 §§5.5, 6 e 7 studia queste funzionalità. Il gate per singolo pacchetto non equivale all'Admission Control dei servizi della BME. La dimensione variabile dei CAM e il modello airtime sono elementi utili verso RM, ma non costituiscono l'allocatore descritto nel report.

La mancanza di un allocatore completo Release 2 è fuori dal profilo dichiarato: non è una regressione del DCC Release 1. Analogamente, nessuno specifico algoritmo di fairness o tutte le tecniche elencate nel TR diventano obbligatorie perché citate nello studio.

### G09 — Altri confini di conformità

- PathHistory: selezione geometrica, unità e limiti sono testati; l'equivalenza integrale al riferimento SAE J2735 del 2009 non è dimostrata. Il metro di errore è una calibrazione, non un requisito ETSI universale.
- Il generatore descrive una passenger car anche in modalità statica. Un CAM di veicolo sintetico generato fisicamente da una RSU non è automaticamente il CAM proprio di una RSU; quest'ultimo richiederebbe i contenitori e le regole pertinenti.
- La verifica del solo DCC non copre tutti i requisiti RF della EN 302 571, ad esempio emissioni, sensibilità, potenza irradiata e coesistenza/protected zones.
- L'accettazione sperimentale di 20 MHz o frequenze fuori dal canale ITS-G5 operativo non è una dimostrazione del profilo ITS-G5 a 10 MHz.
- Le regole CAM usano un controllo ogni 10 ms senza garanzia real-time: jitter e carico possono superare l'intervallo ideale di 1.000 ms. Il precedente report registra già circa 1.006–1.009 ms da fermo. Non sono stati prodotti nuovi dati di latenza radio in questo audit.

## Elementi coerenti e scelte che non sono errori

| Elemento | Esito |
| --- | --- |
| Equazioni adattive | Filtro su coppia, α=0,016, β=0,0012, target 0,68, limiti dell'offset −0,00025/+0,0005 e delta 0,0006–0,03 corrispondono alla TS 102 687 §5.4. Le criticità sono nell'origine/temporizzazione degli ingressi, non in quelle formule. |
| Reattivo | Dopo l'inizializzazione si muove solo fra stati adiacenti; i timer vengono interrotti su osservazioni non valide. |
| Tabella reattiva | 50/100/200/400/1000 ms, 23/19/16/13/10 dBm e rate nominali 6/12/18/24/24 sono policy del progetto. L'allegato A della TS 102 687 è informativo: una tabella differente non prova da sola una violazione. |
| Soglia RESTRICTIVE | Nel codice corrente è **65%**, non 60%. Le soglie 30/40/50/65% devono essere usate nelle descrizioni dei risultati di questa revisione. |
| Target 0,62 e 0,68 | Non costituiscono automaticamente un errore: TS 102 636-4-2 allegato A distingue la costante GN/CTH dai target di particolari algoritmi DCC. |
| Limiti del gate | Formula Toff, massimo Ton, controllo duty cycle su finestra mobile e conservazione del debito sono presenti e testati nel modello. |
| Campioni non validi | Il gate viene chiuso; NET non passa silenziosamente al solo CBR locale. Rimangono le eccezioni HTT descritte in F01/F02. |
| Generazione CAM ordinaria | Limiti 100–1000 ms, dinamica >4 m/>4°/>0,5 m/s, N_GenCam=3 e LF iniziale/ogni almeno 500 ms seguono la struttura della EN 302 637-2. |
| Modalità forzata | `--cam-force-100ms` forza la generazione, mantenendo il gate. È un esperimento dichiarato; non va usato come evidenza dell'algoritmo ordinario di generazione. |
| Buffer CAM | Conserva il messaggio pendente più recente, evita burst di recupero, controlla lifetime/scadenza e non cancella una versione nuova quando termina l'invio di una vecchia. |
| GN/BTP/CAM | Struttura SHB, BTP-B porta 2001, hop limit e campi CAM sono coperti dai test. Restano F06/F07 e la sicurezza G01. |
| TC/UP/AC predefinito | TC2 → UP3 → AC_BE è corretto come mapping logico. Il comportamento reale delle code ath11k richiede le cautele di G06. |
| Airtime | Il modello conta il frame MAC completo, FCS e simboli OFDM, escludendo radiotap. I rate sono etichette Linux nominali a 20 MHz: a 10 MHz il PHY corrispondente è dimezzato. Non sono indici MCS HT/HE. |
| DCC_NET numerico | Sono implementati aggregazione, massimo/secondo massimo, termine locale dell'intervallo precedente, scadenza, duplicati e wrap del timestamp. La convenzione del secondo massimo mancante resta documentata. |
| ITS time | La conversione comune include le inserzioni di leap second note ed è testata sui confini; non risolve da sola la semantica di acquisizione della LPV. |
| Telemetria | Distingue invii al kernel e contabilizzazione stimata: non spaccia i contatori software per conferme hardware. |

## Verifiche eseguite

### Suite del progetto

Comando: `make test`.

- **12 eseguibili C++ superati:** state machine, controllo/gate, sampler CBR, CAM, PathHistory, console, NET, architettura, manager, HTT, topologia OCB, WMI EDCA.
- **Python:** 17 test scoperti, 10 eseguiti e superati, 7 test CLI saltati perché il binario Linux non è presente.
- Il test C++ `test_radio_netlink` è escluso dal Makefile su macOS e **non è stato eseguito**. Le sue aspettative sono state lette durante l'audit.
- I test del manager sostituiscono il backend radio con un fake; non verificano il driver Linux reale.

### Riproduzioni mirate

Un harness temporaneo, collegato alle implementazioni effettive di CROSS, tracker HTT e costruttore GN/CAM, ha prodotto:

```text
HTT lost=1 accepted=1 window_valid=1
HTT order_confirmed_after_reset=1
CROSS idle_us=16167 required_radio_idle_us=621723 admission_us=1000000
NET_phase_ms=73 adaptive_updated=1
Moving_GN_flags=0 GN_TST=60500 source_sample_ms=60000
Power_requested=10 readback=30 ready=1
```

Per il caso HTT sono state usate le fixture esistenti a/b/c. Per CROSS è stata iniettata una misura 0,9 con feedback di 500 µs. Per la fase NET sono stati forniti campioni agli slot 1 e 2 con timestamp di pubblicazione a 173/273 ms. Per GN è stata costruita una posizione con velocità 10 m/s, fix a 60.000 ms e generazione a 60.500 ms. Per la potenza è stata usata `DccAccess` con backend simulato e acquisizione CBR valida.

### Codec e sanitizzatori

- `clang --analyze` su tutti i 201 sorgenti C del codec: nessun errore di analisi/compilazione, **17 warning in 7 file**.
- I warning riguardano soprattutto codec BER/OER, accessi potenzialmente null e operazioni bit del runtime. Sono segnalazioni da qualificare, non 17 vulnerabilità dimostrate nel trasmettitore CAM.
- Ricompilazione separata di tutti i C del codec e di `test_cam`/dipendenze con **AddressSanitizer e UndefinedBehaviorSanitizer**, quindi esecuzione: `CAM tests passed`, senza segnalazioni ASan/UBSan nel percorso coperto. LeakSanitizer non è stato usato.
- Queste prove non equivalgono a fuzzing esaustivo di tutti i decoder. Prima di usare i codec su input radio non fidato, andrebbero qualificati i warning e aggiunto fuzzing sul decoder effettivamente esposto.

Nessuna prova attuale ha misurato RF, realizzato peer NET indipendenti o compilato/eseguito il backend completo su Linux. Non viene attribuito a questo audit un esito positivo su tali attività.

## Ordine di intervento suggerito

1. Correggere insieme F01/F02: contratto di misura HTT, età reale/incertezza, sequenza e gap. Sono prioritari prima di usare i risultati per rivendicare accuratezza del DCC su ath11k.
2. Limitare l'attesa TX e rendere affidabile l'arresto anche con code bloccate (F03).
3. Separare il timer adattivo dalla fase casuale NET (F04).
4. Completare i controlli radio del percorso monitor, il confronto della potenza letta con il limite richiesto e i campi GN di mobilità/acquisizione (F05–F07, F12).
5. Rendere esplicita la coerenza tra rate OCB, stima, risorse CROSS e vincoli del gate; correggere gli strumenti/utility secondari.
6. Eseguire build e test Linux, poi prove indipendenti su CBR RF, rate, airtime, Toff, duty cycle, EDCA e peer DCC_NET.
7. Integrare sicurezza se l'obiettivo è la conformità completa CAM/GN. Aggiungere un vero allocatore Facilities solo se l'obiettivo si estende al Resource Management Release 2.

La descrizione sostenibile allo stato attuale è: **implementazione sperimentale DCC/CAM su ath11k, basata sui meccanismi ETSI Release 1, con limiti software stimati e funzionalità NET opzionali**. Prima di una dichiarazione di conformità completa servono le correzioni e le evidenze indicate sopra.
