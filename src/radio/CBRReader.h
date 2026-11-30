#ifndef CBRREADER_H
#define CBRREADER_H

#include <string>
#include <netlink/netlink.h>
#include <netlink/genl/genl.h>
#include <netlink/genl/ctrl.h>
#include <linux/nl80211.h>
#include <iostream>
#include <net/if.h>
#include <errno.h>
#include <netlink/genl/family.h>
#include <netlink/msg.h>
#include <netlink/attr.h>
#include <thread>
#include <mutex> // Incluso per std::mutex
#include <optional>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include "common/utils.h"
#include "radio/cbr_source.h"
#include "radio/htt_cca.h"

// Forward declaration della classe per il cbr_handler (se necessario)
class CBRReader;
int cbr_handler(struct nl_msg *msg, void *arg);

class CBRReader {
    private:
        typedef struct CBRData {
            bool firstTime = true;
            bool verbose = false;
            unsigned long long startActiveTime;
            unsigned long long startBusyTime;
            unsigned long long startReceiveTime;
            unsigned long long startTransmitTime;
            bool haveRxTime = false, haveTxTime = false;
            std::optional<unsigned> frequency;
            float currentCBR = -1.0f;
            float currentTxTime = -1.0f;
            float currentRxTime = -1.0f;
            float currentBusyTime = -1.0f;
        } CBRData;

        void start_reading_cbr(nl_sock_info_t m_nl_sock_info);
        void read_cbr_from_netlink(nl_sock_info_t nl_sock_info);

        std::string m_dissemination_interface;

        // Spostata in private per impedire accessi diretti non sincronizzati dall'esterno
        CBRData m_cbr_data;

        // Permette alla funzione callback globale di accedere al mutex e ai dati privati
        friend int cbr_handler(struct nl_msg *msg, void *arg);

        // --- HTT backend (ath11k debugfs, HTT ext stats type 19) ---------------
        // A dedicated worker performs the potentially blocking debugfs request
        // (ath11k waits up to 3 s for the firmware inside open()). The sampler
        // thread only exchanges results with it and never blocks on debugfs.
        struct HttResult {
            bool valid = false;
            std::string error;
            htt::CcaWindow window;
            unsigned frequency = 0;
            std::uint32_t chan_num = 0, collection_interval = 0, new_windows = 0, lost_windows = 0;
            std::chrono::steady_clock::time_point completed_at{};
        };
        struct HttWorker {
            std::mutex mutex;
            std::condition_variable changed;
            bool stopping = false, requested = false, busy = false;
            std::optional<HttResult> result; // Latest completed, not yet consumed.
            std::thread thread;
        };
        void read_cbr_from_htt();
        void htt_worker_loop(HttWorker& worker, std::string path, std::string interface, bool verbose,
            std::function<std::optional<unsigned>()> frequency_source);
        void stop_htt_worker();

        CbrSourceOptions::Backend m_backend = CbrSourceOptions::Backend::survey;
        std::string m_htt_path;
        std::unique_ptr<HttWorker> m_htt;
        std::function<std::optional<unsigned>()> m_frequency_source;

    public:
        CBRReader();
        ~CBRReader();

        void setupCBRReader(bool verbose, std::string dissemination_interface);
        float get_current_cbr();
        float get_current_busy_time();
        float get_current_tx_time();
        float get_current_rx_time();
        void wrapper_start_reading_cbr();

        // HTT backend: resolve (or verify the override of) the ath11k debugfs
        // directory of dissemination_interface and start the acquisition worker.
        // Throws on failure; there is never a silent fallback to the survey backend.
        // setupCBRReader() selects the survey backend again.
        void setupHttCBRReader(bool verbose, std::string dissemination_interface,
            std::string debugfs_path_override = "");
        CbrSourceOptions::Backend get_cbr_backend() const;
        std::string get_htt_debugfs_path() const;
        // Frequency (MHz) of the dissemination interface, used to validate chan_num.
        // Defaults to nl80211 GET_INTERFACE; replaceable before setupHttCBRReader (tests).
        void set_htt_frequency_source(std::function<std::optional<unsigned>()> source);
        // Maximum age of a completed HTT acquisition when consumed by a read.
        static constexpr std::chrono::milliseconds kHttResultMaxAge{150};
        // One retry when the firmware has not completed a new 100 ms window yet.
        static constexpr std::chrono::milliseconds kHttDuplicateRetryDelay{25};

        // mutable permette il lock_guard anche all'interno di eventuali metodi const (es. i getter)
        mutable std::mutex m_mutex; 
};

#endif // CBRREADER_H
