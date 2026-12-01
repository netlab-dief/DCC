#include "common/console_log.h"
#include <iostream>
#include <chrono>
#include <thread>
#include <csignal> // Necessario per std::signal e SIGINT
#include <atomic>
#include <string>
#include <stdexcept>
#include "dcc/dcc_manager.h"
#include "radio/ocb_topology.h"
#include "radio/cam_edca.h"
#include <memory>
#include <cmath>

// Variabile atomica globale per controllare il ciclo del main
std::atomic<bool> keep_running{true};

// Funzione di gestione del segnale (Signal Handler)
void signal_handler(int signal_num) {
    if (signal_num == SIGINT || signal_num == SIGTERM) {
        keep_running.store(false); // Rompe il ciclo del main
    }
}

// Funzione helper per stampare lo stato in formato testo
std::string to_string(DccState state, bool limeric_enabled) {
    if (limeric_enabled) {
        return "DYNAMIC (LIMERIC)";
    }
    switch (state) {
        case DccState::RELAXED:     return "RELAXED";
        case DccState::ACTIVE_1:    return "ACTIVE_1";
        case DccState::ACTIVE_2:    return "ACTIVE_2";
        case DccState::ACTIVE_3:    return "ACTIVE_3";
        case DccState::RESTRICTIVE: return "RESTRICTIVE";
        default:                    return "UNKNOWN";
    }
}

int run(int argc, char* argv[]) {
    // Controllo parametri minimi obbligatori (nome_programma + interfaccia_standard + interfaccia_radiotap)
    if (argc < 3) {
        ConsoleLine(std::cerr) << "Errore: Parametri mancanti!" << std::endl;
        ConsoleLine(std::cerr) << "Uso: " << argv[0] << " <interfaccia_rete> <interfaccia_radiotap|-> [--limeric] [--fake-cbr] [--dcc-net] [--dcc-net-eirp-offset-db <dB>] [--cam-static | --cam-gps <device>] [--cam-tx-ocb <interfaccia_ocb>] [--cam-ocb-airtime-rate dcc|6|9|12|18|24|36|48|54] [--cam-station-id <id>] [--cam-priority <0-7>] [--cam-edca vo|vi|be|bk|0-7] [--cam-edca-vdev <id>] [--cam-force-100ms] [--cbr-source survey|htt] [--htt-debugfs-path <dir>] [--cbr-verbose]" << std::endl;
        ConsoleLine(std::cerr) << "  <interfaccia_rete>: misura CBR; riceve potenza/bitrate salvo con --cam-tx-ocb (allora li riceve l'interfaccia OCB)." << std::endl;
        ConsoleLine(std::cerr) << "  <interfaccia_radiotap>: monitor per i CAM iniettati (trasporto predefinito) e per la ricezione --dcc-net;" << std::endl;
        ConsoleLine(std::cerr) << "                          '-' = nessun monitor, ammesso solo se non serve (es. --cam-tx-ocb senza --dcc-net)." << std::endl;
        ConsoleLine(std::cerr) << "  --cam-tx-ocb <if>: invia i CAM come frame Ethernet (EtherType 0x8947) sull'interfaccia OCB <if> invece che via radiotap." << std::endl;
        ConsoleLine(std::cerr) << "  --cam-edca <ac>: con --cam-tx-ocb su ath11k, imposta la coda BE (usata dai CAM) con AIFSN/CWmin/CWmax dell'AC scelta." << std::endl;
        ConsoleLine(std::cerr) << "Esempio Reattivo: sudo " << argv[0] << " wlan0 wlan1" << std::endl;
        ConsoleLine(std::cerr) << "Esempio LIMERIC:  sudo " << argv[0] << " wlan0 wlan1 --limeric" << std::endl;
        ConsoleLine(std::cerr) << "Esempio Test CBR: sudo " << argv[0] << " wlan0 wlan1 --fake-cbr" << std::endl;
        ConsoleLine(std::cerr) << "Esempio CAM monitor: sudo " << argv[0] << " wlan0 wlan2 --cam-static" << std::endl;
        ConsoleLine(std::cerr) << "Esempio CAM OCB:     sudo " << argv[0] << " wlan0 - --cam-static --cam-tx-ocb wlan0" << std::endl;
        return 1;
    }

    // Registriamo il signal handler per intercettare il Ctrl+C
    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    ConsoleLine() << "[MAIN] Avvio del sistema di controllo DCC..." << std::endl;

    // Assegnazione dei parametri passati da riga di comando
    std::string interface_name = argv[1]; 
    std::string interface_radiotap = argv[2]; 
    int initial_interval_ms = 100;
    
    // Controllo dei parametri opzionali
    bool use_limeric = false;
    bool use_fake_cbr = false;
    bool use_dcc_net = false;
    bool have_eirp_offset = false;
    double eirp_offset_db = 0;
    cam::Options cam_options;
    CbrSourceOptions cbr_source;
    bool have_cbr_source = false;
    bool have_ocb_airtime_rate = false;
    std::optional<edca::Ac> cam_edca_class;
    std::optional<std::uint32_t> cam_edca_vdev;
    auto numeric_option = [&](const std::string& option, int& index, std::uint64_t maximum) {
        if (++index >= argc) throw std::invalid_argument("Valore mancante per " + option);
        const std::string value = argv[index];
        if (value.empty() || value.find_first_not_of("0123456789") != std::string::npos)
            throw std::invalid_argument("Valore non valido per " + option);
        const auto number = std::stoull(value);
        if (number > maximum) throw std::invalid_argument("Valore fuori intervallo per " + option);
        return number;
    };
    for (int i = 3; i < argc; ++i) {
        const std::string option = argv[i];
        if (option == "--limeric") {
            use_limeric = true;
        } else if (option == "--dcc-net") {
            use_dcc_net = true;
        } else if (option == "--dcc-net-eirp-offset-db") {
            if (++i >= argc) throw std::invalid_argument("Valore mancante per " + option);
            const std::string value = argv[i];
            std::size_t used = 0;
            eirp_offset_db = std::stod(value, &used);
            if (used != value.size() || !std::isfinite(eirp_offset_db) || std::abs(eirp_offset_db) > 31)
                throw std::invalid_argument("Offset EIRP non valido (da -31 a 31 dB)");
            have_eirp_offset = true;
        } else if (option == "--cbr-source") {
            if (have_cbr_source) throw std::invalid_argument("--cbr-source specificato più volte");
            if (++i >= argc) throw std::invalid_argument("Valore mancante per " + option);
            const std::string value = argv[i];
            if (value == "survey") cbr_source.backend = CbrSourceOptions::Backend::survey;
            else if (value == "htt") cbr_source.backend = CbrSourceOptions::Backend::htt;
            else throw std::invalid_argument("Valore non valido per --cbr-source (survey|htt)");
            have_cbr_source = true;
        } else if (option == "--htt-debugfs-path") {
            if (++i >= argc || std::string(argv[i]).empty() || std::string(argv[i]).rfind("--", 0) == 0)
                throw std::invalid_argument("Percorso mancante per --htt-debugfs-path");
            cbr_source.htt_debugfs_path = argv[i];
        } else if (option == "--cbr-verbose") {
            cbr_source.verbose = true;
        } else if (option == "--fake-cbr") {
            use_fake_cbr = true;
        } else if (option == "--cam-force-100ms") {
            cam_options.force_100ms = true;
        } else if (option == "--cam-static" || option == "--cam-gps") {
            if (cam_options.enabled) throw std::invalid_argument("Scegli una sola modalità CAM");
            cam_options.enabled = true;
            if (option == "--cam-gps") {
                if (++i >= argc || std::string(argv[i]).rfind("--", 0) == 0)
                    throw std::invalid_argument("Dispositivo mancante per --cam-gps");
                cam_options.gps_device = argv[i];
            }
        } else if (option == "--cam-tx-ocb") {
            if (cam_options.transport == cam::Transport::ocb_ethernet)
                throw std::invalid_argument("--cam-tx-ocb specificato più volte");
            if (++i >= argc || std::string(argv[i]).empty() || std::string(argv[i]).rfind("--", 0) == 0)
                throw std::invalid_argument("Interfaccia mancante per --cam-tx-ocb");
            cam_options.transport = cam::Transport::ocb_ethernet;
            cam_options.ocb_interface = argv[i];
        } else if (option == "--cam-ocb-airtime-rate") {
            if (have_ocb_airtime_rate) throw std::invalid_argument("--cam-ocb-airtime-rate specificato più volte");
            if (++i >= argc) throw std::invalid_argument("Valore mancante per " + option);
            const std::string value = argv[i];
            if (value == "dcc") cam_options.ocb_airtime_uses_dcc_rate = true;
            else {
                const auto rate = value.find_first_not_of("0123456789") == std::string::npos && !value.empty() &&
                    value.size() <= 2 ? std::stoi(value) : 0;
                if (!cam::legacy_ofdm_rate(rate))
                    throw std::invalid_argument("Valore non valido per --cam-ocb-airtime-rate (dcc|6|9|12|18|24|36|48|54)");
                cam_options.ocb_airtime_rate_mbps = rate;
            }
            have_ocb_airtime_rate = true;
        } else if (option == "--cam-station-id") {
            cam_options.station_id = static_cast<std::uint32_t>(numeric_option(option, i, UINT32_MAX));
        } else if (option == "--cam-priority") {
            cam_options.priority = static_cast<std::uint8_t>(numeric_option(option, i, 7));
        } else if (option == "--cam-edca") {
            if (cam_edca_class) throw std::invalid_argument("--cam-edca specificato più volte");
            if (++i >= argc) throw std::invalid_argument("Valore mancante per " + option);
            cam_edca_class = edca::parse_ac_or_priority(argv[i]);
            if (!cam_edca_class) throw std::invalid_argument("Valore non valido per --cam-edca (vo|vi|be|bk oppure 0-7)");
        } else if (option == "--cam-edca-vdev") {
            if (cam_edca_vdev) throw std::invalid_argument("--cam-edca-vdev specificato più volte");
            cam_edca_vdev = static_cast<std::uint32_t>(numeric_option(option, i, 255));
        } else {
            ConsoleLine(std::cerr) << "Errore: opzione sconosciuta '" << option << "'." << std::endl;
            return 1;
        }
    }

    if (!cbr_source.htt_debugfs_path.empty() && cbr_source.backend != CbrSourceOptions::Backend::htt)
        throw std::invalid_argument("--htt-debugfs-path richiede --cbr-source htt");

    if (have_eirp_offset && !use_dcc_net)
        throw std::invalid_argument("--dcc-net-eirp-offset-db richiede --dcc-net");

    if (cam_options.force_100ms && !cam_options.enabled)
        throw std::invalid_argument("--cam-force-100ms richiede --cam-static o --cam-gps <device>");

    const bool cam_ocb = cam_options.transport == cam::Transport::ocb_ethernet;
    if (cam_ocb && !cam_options.enabled)
        throw std::invalid_argument("--cam-tx-ocb seleziona solo il trasporto: richiede --cam-static o --cam-gps <device>");
    if (have_ocb_airtime_rate && !cam_ocb)
        throw std::invalid_argument("--cam-ocb-airtime-rate richiede --cam-tx-ocb");
    if (cam_edca_class && !cam_ocb)
        throw std::invalid_argument("--cam-edca richiede --cam-tx-ocb (i parametri si applicano alla vdev OCB ath11k)");
    if (cam_edca_vdev && !cam_edca_class)
        throw std::invalid_argument("--cam-edca-vdev richiede --cam-edca");
    // The monitor is needed for radiotap CAM injection and for DCC_NET reception.
    const bool monitor_needed = use_dcc_net || (cam_options.enabled && !cam_ocb);
    if (interface_radiotap == "-" && monitor_needed)
        throw std::invalid_argument(use_dcc_net
            ? "--dcc-net richiede un'interfaccia monitor radiotap per la ricezione: '-' non è ammesso"
            : "I CAM via radiotap richiedono un'interfaccia monitor: '-' non è ammesso (oppure usa --cam-tx-ocb)");

    if (use_limeric && use_fake_cbr) {
        ConsoleLine(std::cerr) << "Errore: --fake-cbr è disponibile solo in modalità reattiva, "
                  << "non insieme a --limeric." << std::endl;
        return 1;
    }

    if (cam_ocb) {
        // Read-only checks: no interface type, channel or state is changed here.
        const auto ocb = radio::query_wireless_interface(cam_options.ocb_interface);
        const auto cbr = radio::query_wireless_interface(interface_name);
        std::optional<radio::WirelessInterface> monitor;
        std::vector<const radio::WirelessInterface*> others{&cbr};
        std::vector<std::string> roles{"CBR measurement"};
        if (use_dcc_net) {
            monitor = radio::query_wireless_interface(interface_radiotap);
            if (monitor->iftype != radio::nl80211_iftype_monitor)
                throw std::invalid_argument("--dcc-net: " + interface_radiotap + " non è un monitor (" +
                    radio::iftype_name(monitor->iftype) + ")");
            others.push_back(&*monitor);
            roles.push_back("DCC_NET monitor");
        }
        const auto topology = radio::validate_ocb_topology(ocb, others, roles);
        cam_options.ocb_channel_width_mhz = topology.width_mhz;
        ConsoleLine() << "[MAIN] OCB " << cam_options.ocb_interface << ": " << topology.frequency_mhz << " MHz, "
                      << topology.width_mhz << " MHz, stesso PHY di " << interface_name
                      << (use_dcc_net ? " e " + interface_radiotap : std::string()) << std::endl;
        for (const auto& note : topology.notes) ConsoleLine() << "[MAIN] ATTENZIONE: " << note << std::endl;
    }

    // Without --cam-edca the EDCA parameters are never touched (driver/mac80211 defaults).
    std::unique_ptr<CamEdca> cam_edca;
    if (cam_edca_class) {
        cam_edca = std::make_unique<CamEdca>(cam_options.ocb_interface, cam_edca_vdev.value_or(0), *cam_edca_class);
        cam_edca->start();
    }

    ConsoleLine() << "[MAIN] Interfaccia Rete (misura CBR): " << interface_name << std::endl;
    ConsoleLine() << "[MAIN] Interfaccia Radiotap: " << (interface_radiotap == "-" ? "nessuna" : interface_radiotap)
              << (cam_ocb && !use_dcc_net && interface_radiotap != "-" ? " (non usata con --cam-tx-ocb senza --dcc-net)" : "")
              << std::endl;
    ConsoleLine() << "[MAIN] Controllo radio (potenza/bitrate): " << (cam_ocb ? cam_options.ocb_interface : interface_name)
              << (cam_ocb ? " (OCB: bitrate come multicast rate NL80211_CMD_SET_MCAST_RATE, rate effettivo per pacchetto non garantito)" : "")
              << std::endl;
    if (cam_options.enabled)
        ConsoleLine() << "[MAIN] Trasmissione CAM: " << cam::to_string(cam_options.transport) << " su "
                      << (cam_ocb ? cam_options.ocb_interface : interface_radiotap) << std::endl;
    ConsoleLine() << "[MAIN] Modalità Algoritmo: " << (use_limeric ? "LIMERIC (Adattativo)" : "Stati ETSI (Reattivo)") << std::endl;
    ConsoleLine() << "[MAIN] Sorgente CBR: " << (use_fake_cbr ? "file fake_cbr_value (TEST), poi " : "")
              << "backend " << to_string(cbr_source.backend)
              << (cbr_source.backend == CbrSourceOptions::Backend::htt
                      ? " (ath11k HTT ext stats type 19, finestre 100 ms)" : " (NL80211_CMD_GET_SURVEY)")
              << std::endl;

    ConsoleLine() << "[MAIN] DCC_NET: " << (use_dcc_net ? "attivo (CBR globale)" : "disattivato (CBR locale)") << std::endl;

    // Istanziamo il manager
    DccManager dcc_manager(interface_name, interface_radiotap, initial_interval_ms, use_fake_cbr, use_dcc_net,
        eirp_offset_db, cbr_source, cam_ocb ? cam_options.ocb_interface : std::string());

    // Avviamo il thread corretto in base alla scelta dell'utente
    ConsoleLine() << "[MAIN] Avvio del thread DCC Worker..." << std::endl;
    if (use_limeric) {
        dcc_manager.start_limeric();
    } else {
        dcc_manager.start();
    }
    dcc_manager.start_cam(cam_options);

    ConsoleLine() << "[MAIN] Sistema in esecuzione. Premi Ctrl+C per terminare." << std::endl;
    ConsoleLine() << "--------------------------------------------------------" << std::endl;

    // Il ciclo principale continua finché keep_running è true
    while (keep_running.load()) {
        dcc_manager.check_cam();
        if (cam_edca) cam_edca->tick();
        // Legge i dati dal thread DCC ogni secondo
        float current_cbr = dcc_manager.get_current_cbr();
        DccState current_state = dcc_manager.get_current_state();
        int current_interval = dcc_manager.get_current_interval_ms();

        ConsoleLine() << "[MAIN MONITOR] CBR locale: " << current_cbr
                  << "% | Stato: " << to_string(current_state, use_limeric) 
                  << " | Intervallo ammissione suggerito: " << current_interval << " ms"
                  << std::endl;

        // Aspetta 1 secondo prima del prossimo log, ma si sveglia se interrompiamo
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }

    // --- FASE DI USCITA PULITA ---
    ConsoleLine() << "[MAIN] Arresto del thread worker DCC..." << std::endl;
    dcc_manager.stop(); 
    if (cam_edca) cam_edca->restore();

    ConsoleLine() << "[MAIN] Thread fermato. Programma terminato con successo." << std::endl;
    return 0;
}

int main(int argc, char* argv[]) {
    try { return run(argc, argv); }
    catch (const std::exception& error) {
        ConsoleLine(std::cerr) << "[DCC ERROR] " << error.what() << std::endl;
        return 1;
    }
}
