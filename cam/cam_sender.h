#pragma once

#include "cam_message.h"
#include "cam_timing.h"
#include "cam_generation.h"
#include "../airtime_gate.h"
#include <atomic>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>

namespace cam {
// Link-layer transport for CAM TX. The default keeps the historical monitor
// injection; --cam-tx-ocb selects Ethernet frames on an OCB netdev.
enum class Transport { monitor_radiotap, ocb_ethernet };
inline const char* to_string(Transport transport) {
    return transport == Transport::ocb_ethernet ? "OCB Ethernet (AF_PACKET, EtherType 0x8947)"
                                                : "monitor radiotap injection";
}
inline tx::Encapsulation encapsulation(Transport transport) {
    return transport == Transport::ocb_ethernet ? tx::Encapsulation::ethernet
                                                : tx::Encapsulation::radiotap_ieee80211;
}
// 802.1D priority passed to the kernel through SO_PRIORITY. cfg80211 treats
// skb->priority 256..263 as an explicit user priority (cfg80211_classify8021d);
// values 0..7 would be ignored for a non-IP EtherType and fall back to UP0.
inline int socket_priority(std::uint8_t user_priority) {
    if (user_priority > 7) throw std::invalid_argument("CAM priority must be in [0, 7]");
    return 256 + user_priority;
}

struct Options {
    bool enabled = false;
    bool force_100ms = false; // Force generation only; radio admission still applies.
    std::string gps_device; // Empty: use static position.
    std::uint32_t station_id = 4316;
    std::uint8_t priority = default_priority; // CAM TC2 -> UP3 -> AC_BE.
    Transport transport = Transport::monitor_radiotap;
    std::string ocb_interface; // Required with Transport::ocb_ethernet.
    // OCB only: per-packet rate cannot be frozen, and broadcast data uses the
    // driver multicast/broadcast rate. Default: estimate at 6 Mb/s, the lowest
    // 5 GHz OFDM rate (largest airtime). With `dcc`, use the rate DCC requested
    // via NL80211_CMD_SET_MCAST_RATE (an explicit, unverified assumption).
    bool ocb_airtime_uses_dcc_rate = false;
    int ocb_airtime_rate_mbps = 6;
    int ocb_channel_width_mhz = 0; // Verified at startup; 0 = not verified.
};

// Airtime model rate for the OCB path, from options and the current DCC rate.
inline int ocb_airtime_rate(const Options& options, int dcc_rate_mbps) {
    return options.ocb_airtime_uses_dcc_rate ? dcc_rate_mbps : options.ocb_airtime_rate_mbps;
}

class Sender {
public:
    Sender(AirtimeGate& gate, std::string interface, Options options,
           std::function<int()> dcc_interval = {}, std::function<int()> bitrate = {},
           std::function<void(tx::Frame&, const std::function<void()>&)> dispatch = {},
           std::function<bool()> network_ready = {});
    ~Sender();
    void stop();
    TelemetrySnapshot telemetry() const { return telemetry_.snapshot(); }
    void check(); // Propagate worker errors to the application.

    // Callback enqueues once. ACCOUNT charges the reserved bitrate-based estimate.
    // Exceptions deliberately leave any outstanding reservation closed.
    // Cancellation before enqueue returns false without ACCOUNT or a TX error.
    static bool transmit(AirtimeGate& gate, std::uint64_t estimate,
        const std::function<void()>& send_once, const std::atomic<bool>& stopping,
        const std::function<bool()>& ready = {},
        const std::function<std::uint64_t()>& current_estimate = {},
        Telemetry* telemetry = nullptr);

private:
    void run();
    AirtimeGate& gate_;
    std::string interface_;
    Options options_;
    std::function<int()> dcc_interval_;
    std::function<int()> bitrate_;
    std::function<void(tx::Frame&, const std::function<void()>&)> dispatch_;
    std::function<bool()> network_ready_;
    std::atomic<bool> stopping_{false};
    std::mutex mutex_;
    std::exception_ptr failure_;
    Telemetry telemetry_;
    std::thread thread_;
};
} // namespace cam
