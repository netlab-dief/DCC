#include "../console_log.h"
#include "cam_sender.h"
#include "airtime_estimator.h"
#include "tx_enqueue.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#ifdef __linux__
#include <arpa/inet.h>
#include <fcntl.h>
#include <linux/if_ether.h>
#include <net/if.h>
#include <net/if_arp.h>
#include <netpacket/packet.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace cam {
Sender::Sender(AirtimeGate& gate, std::string interface, Options options,
               std::function<int()> dcc_interval, std::function<int()> bitrate,
               std::function<void(tx::Frame&, const std::function<void()>&)> dispatch, std::function<bool()> network_ready)
    : gate_(gate), interface_(std::move(interface)), options_(std::move(options)),
      dcc_interval_(std::move(dcc_interval)), bitrate_(std::move(bitrate)), dispatch_(std::move(dispatch)), network_ready_(std::move(network_ready)),
      thread_([this] {
          try { run(); }
          catch (...) { std::lock_guard<std::mutex> lock(mutex_); failure_ = std::current_exception(); }
      }) {}
Sender::~Sender() { stop(); }
void Sender::stop() {
    stopping_ = true;
    if (thread_.joinable()) thread_.join();
}
void Sender::check() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (failure_) std::rethrow_exception(failure_);
}

bool Sender::transmit(AirtimeGate& gate, std::uint64_t estimate,
    const std::function<void()>& send_once, const std::atomic<bool>& stopping,
    const std::function<bool()>& ready, const std::function<std::uint64_t()>& current_estimate,
    Telemetry* telemetry) {
    try {
        while (!stopping) {
            if (ready && !ready()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }
            const auto reservation = current_estimate ? current_estimate() : estimate;
            const auto admission = gate.reserve(reservation, AirtimeGate::Clock::now());
            if (admission.packet_id) {
                // Account every successful enqueue, including a concurrent stop.
                // Cancellation before enqueue leaves the reservation closed.
                const auto started = AirtimeGate::Clock::now();
                send_once();
                const auto completed = AirtimeGate::Clock::now();
                if (!gate.account(admission.packet_id, reservation, AirtimeGate::Clock::now()))
                    throw std::runtime_error("CAM estimated airtime accounting rejected");
                if (telemetry) telemetry->accounted(
                    std::chrono::duration<double, std::milli>(completed - started).count(), reservation);
                return true;
            }
            std::this_thread::sleep_for(std::min(admission.retry_after, std::chrono::microseconds(10000)));
        }
        return false;
    } catch (const EnqueueCancelled&) {
        return false;
    } catch (...) {
        if (telemetry) telemetry->count(Telemetry::Event::tx_error);
        throw;
    }
}

#ifdef __linux__
namespace {
struct Fd {
    int value;
    explicit Fd(int fd) : value(fd) {
        if (fd < 0) throw std::runtime_error(std::strerror(errno));
    }
    ~Fd() { close(value); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
};

void checked(bool success, const char* operation) {
    if (!success) {
        const int error = errno;
        throw std::runtime_error(std::string(operation) + ": " + std::strerror(error));
    }
}
} // namespace
#endif

namespace {
#ifdef __linux__
struct TxSocket {
    std::unique_ptr<Fd> fd;
    sockaddr_ll destination{};
    std::array<std::uint8_t, 6> mac{};
};

ifreq interface_request(const std::string& name) {
    ifreq request{};
    if (name.empty() || name.size() >= IFNAMSIZ) throw std::runtime_error("CAM interface name invalid: '" + name + "'");
    std::memcpy(request.ifr_name, name.c_str(), name.size() + 1);
    return request;
}

// Historical path: radiotap injection on a monitor of the controlled PHY.
TxSocket open_monitor(const std::string& name) {
    TxSocket out;
    out.fd = std::make_unique<Fd>(socket(AF_PACKET, SOCK_RAW | SOCK_NONBLOCK, htons(ETH_P_ALL)));
    auto request = interface_request(name);
    checked(ioctl(out.fd->value, SIOCGIFINDEX, &request) == 0, "CAM interface index");
    out.destination.sll_family = AF_PACKET;
    out.destination.sll_ifindex = request.ifr_ifindex;
    out.destination.sll_protocol = htons(ETH_P_ALL);
    out.destination.sll_halen = 6;
    std::memset(out.destination.sll_addr, 255, 6);
    checked(ioctl(out.fd->value, SIOCGIFHWADDR, &request) == 0, "CAM interface MAC");
    if (request.ifr_hwaddr.sa_family != ARPHRD_IEEE80211_RADIOTAP)
        throw std::runtime_error("CAM interface " + name +
            " is not a radiotap monitor; configure a monitor on the controlled ITS PHY");
    std::memcpy(out.mac.data(), request.ifr_hwaddr.sa_data, out.mac.size());
    checked(ioctl(out.fd->value, SIOCGIFFLAGS, &request) == 0, "CAM interface flags");
    if (!(request.ifr_flags & IFF_UP))
        throw std::runtime_error("CAM monitor interface " + name + " is down");
    return out;
}

// OCB path: the buffer is a complete Ethernet II frame; mac80211/driver add
// the 802.11 header and LLC/SNAP. Protocol 0: TX-only, no receive queue.
TxSocket open_ocb(const std::string& name, std::uint8_t priority) {
    TxSocket out;
    out.fd = std::make_unique<Fd>(socket(AF_PACKET, SOCK_RAW | SOCK_NONBLOCK, 0));
    auto request = interface_request(name);
    checked(ioctl(out.fd->value, SIOCGIFINDEX, &request) == 0, ("CAM OCB interface " + name + " index").c_str());
    out.destination.sll_family = AF_PACKET;
    out.destination.sll_ifindex = request.ifr_ifindex;
    out.destination.sll_protocol = htons(tx::ethertype_geonetworking);
    out.destination.sll_halen = 6;
    std::memset(out.destination.sll_addr, 255, 6);
    checked(ioctl(out.fd->value, SIOCGIFHWADDR, &request) == 0, "CAM OCB interface MAC");
    if (request.ifr_hwaddr.sa_family != ARPHRD_ETHER)
        throw std::runtime_error("CAM OCB interface " + name +
            " does not expose Ethernet frames (ARPHRD_ETHER); a monitor cannot be used with --cam-tx-ocb");
    std::memcpy(out.mac.data(), request.ifr_hwaddr.sa_data, out.mac.size());
    checked(ioctl(out.fd->value, SIOCGIFFLAGS, &request) == 0, "CAM OCB interface flags");
    if (!(request.ifr_flags & IFF_UP))
        throw std::runtime_error("CAM OCB interface " + name + " is down");
    const int wanted = socket_priority(priority);
    checked(setsockopt(out.fd->value, SOL_SOCKET, SO_PRIORITY, &wanted, sizeof(wanted)) == 0,
        "CAM SO_PRIORITY (values above 6 need CAP_NET_ADMIN)");
    int applied = -1;
    socklen_t length = sizeof(applied);
    checked(getsockopt(out.fd->value, SOL_SOCKET, SO_PRIORITY, &applied, &length) == 0, "CAM SO_PRIORITY readback");
    if (applied != wanted) throw std::runtime_error("CAM SO_PRIORITY readback mismatch");
    return out;
}
#endif
} // namespace

void Sender::run() {
#ifndef __linux__
    (void)gate_;
    throw std::runtime_error("CAM radio transmission requires Linux AF_PACKET");
#else
    const bool ocb = options_.transport == Transport::ocb_ethernet;
    if (ocb && !legacy_ofdm_rate(options_.ocb_airtime_rate_mbps) && !options_.ocb_airtime_uses_dcc_rate)
        throw std::invalid_argument("Unsupported OCB airtime model rate");
    auto radio_socket = ocb ? open_ocb(interface_, options_.priority) : open_monitor(interface_);
    auto& radio = *radio_socket.fd;
    auto& destination = radio_socket.destination;
    const auto mac = radio_socket.mac;

    std::unique_ptr<Fd> serial;
    if (!options_.gps_device.empty()) {
        serial = std::make_unique<Fd>(open(options_.gps_device.c_str(), O_RDONLY | O_NOCTTY | O_NONBLOCK));
        termios config{};
        checked(tcgetattr(serial->value, &config) == 0, "GPS configuration");
        cfmakeraw(&config);
        cfsetispeed(&config, B9600); cfsetospeed(&config, B9600);
        config.c_cflag |= CLOCAL | CREAD;
        config.c_cc[VMIN] = 0; config.c_cc[VTIME] = 0;
        checked(tcsetattr(serial->value, TCSANOW, &config) == 0, "GPS configuration");
    }
    GenerationBuffer generation(options_.station_id, mac, options_.priority, options_.force_100ms, &telemetry_,
        encapsulation(options_.transport));
    std::exception_ptr tx_failure;
    std::ostringstream mac_text;
    for (std::size_t i = 0; i < mac.size(); ++i)
        mac_text << (i ? ":" : "") << std::hex << std::setw(2) << std::setfill('0') << unsigned(mac[i]);
    ConsoleLine() << "[CAM] " << (serial ? "GPS" : "Static") << " sender; TX mode: " << to_string(options_.transport)
              << "; TX interface " << interface_ << " (" << mac_text.str() << ")"
              << "; priority " << static_cast<unsigned>(options_.priority) << " (" << edca_queue(options_.priority) << ")"
              << (ocb ? " via SO_PRIORITY " + std::to_string(socket_priority(options_.priority)) : " via QoS TID")
              << (options_.force_100ms ? "; generation forced every 100 ms" : "; EN 302 637-2 generation")
              << "; checks every " << GenerationPolicy::check_ms << " ms; no external bridge" << std::endl;
    if (ocb) {
        ConsoleLine() << "[CAM] OCB bitrate: DCC requests the multicast rate with NL80211_CMD_SET_MCAST_RATE;"
                  << " the per-packet on-air rate is chosen by mac80211/driver/firmware and is NOT guaranteed or read back."
                  << " No radiotap RATE is applied." << std::endl;
        ConsoleLine() << "[CAM] OCB airtime is ESTIMATED: 10 MHz OFDM model, PSDU = "
                  << ocb_assumed_mac_header_bytes << " B 802.11 QoS header (assumed) + 8 B LLC/SNAP + GN/BTP/CAM + 4 B FCS, rate "
                  << (options_.ocb_airtime_uses_dcc_rate ? std::string("= DCC-requested multicast rate (assumed honoured by the driver)")
                                                         : std::to_string(options_.ocb_airtime_rate_mbps) + " Mb/s (worst-case bound for 5 GHz OFDM, independent of the driver rate)")
                  << "; verified channel width " << (options_.ocb_channel_width_mhz ? std::to_string(options_.ocb_channel_width_mhz) + " MHz" : std::string("not verified"))
                  << std::endl;
    } else {
        ConsoleLine() << "[CAM] Monitor bitrate: DCC legacy rate frozen per packet in radiotap RATE;"
                  << " airtime estimated from that rate (10 MHz model)" << std::endl;
    }

    std::thread transmitter([&] {
        try {
            std::uint16_t sequence = 0; // 802.11 sequence: monitor path only.
            int estimate_rate = 6;
            auto prepare = [&](GeneratedCam& packet) {
                return ocb ? packet.prepare_for_tx(AirtimeGate::Clock::now())
                           : packet.prepare_for_tx(AirtimeGate::Clock::now(), sequence);
            };
            while (!stopping_) {
                std::optional<GeneratedCam> selected;
                auto selected_since = AirtimeGate::Clock::now();
                auto injected_at = selected_since;
                const bool sent = transmit(gate_, 1, [&] {
                    if (!selected) throw std::runtime_error("CAM missing after admission");
                    enqueue_with_retry(stopping_, [&](auto deadline) {
                        bool submitted = false;
                        auto enqueue = [&] {
                            // Dispatch reacquires the radio lock and revalidates DCC
                            // on EVERY attempt. Never wait for queue space under it.
                            check_enqueue_deadline(stopping_, deadline);
                            if (!prepare(*selected))
                                throw std::runtime_error("CAM expired after admission; reservation remains closed");
                            injected_at = AirtimeGate::Clock::now();
                            const auto& bytes = selected->frame.bytes;
                            submitted = try_send_datagram(radio.value, bytes.data(), bytes.size(),
                                reinterpret_cast<sockaddr*>(&destination), sizeof(destination));
                        };
                        if (dispatch_) dispatch_(selected->frame, enqueue);
                        else enqueue();
                        return submitted;
                    });
                    // sendto() success: handed to the kernel, not a PHY TX confirmation.
                    telemetry_.submitted(
                        std::chrono::duration<double, std::milli>(injected_at - selected->generated_at).count(),
                        std::chrono::duration<double, std::milli>(injected_at - selected_since).count());
                    generation.submitted(selected->version);
                    if (!ocb) ++sequence;
                }, stopping_, [&] {
                    if (network_ready_ && !network_ready_()) return false;
                    const auto previous_version = selected ? selected->version : 0;
                    selected = generation.latest(AirtimeGate::Clock::now());
                    if (selected && selected->version != previous_version) selected_since = AirtimeGate::Clock::now();
                    if (!selected) return false;
                    const int dcc_rate = bitrate_ ? bitrate_() : 6;
                    if (ocb) {
                        estimate_rate = ocb_airtime_rate(options_, dcc_rate);
                    } else {
                        set_legacy_rate(selected->frame, dcc_rate);
                        estimate_rate = radiotap_legacy_rate(selected->frame);
                    }
                    return prepare(*selected);
                }, [&] {
                    // Monitor: RATE is frozen in the selected frame for this ADMIT.
                    // OCB: modelled rate, frozen for this ADMIT (see startup log).
                    return estimate_airtime_us(selected->frame, estimate_rate);
                }, &telemetry_);
                if (!sent) break;
                generation.transmitted(*selected);
            }
        } catch (...) {
            tx_failure = std::current_exception();
            stopping_ = true;
        }
    });

    std::exception_ptr generation_failure;
    try {
        std::string pending;
        Position position;
        std::optional<AirtimeGate::Clock::time_point> last_fix;
        while (!stopping_) {
            const auto tick = AirtimeGate::Clock::now();
            if (serial) {
                pollfd descriptor{serial->value, POLLIN, 0};
                const int ready = poll(&descriptor, 1, 0);
                if (ready < 0 && errno != EINTR) throw std::runtime_error("GPS poll failed");
                if (descriptor.revents & (POLLERR | POLLHUP | POLLNVAL)) throw std::runtime_error("GPS disconnected");
                if (descriptor.revents & POLLIN) {
                    char buffer[512];
                    const auto count = read(serial->value, buffer, sizeof(buffer));
                    if (count < 0 && errno != EAGAIN && errno != EINTR) throw std::runtime_error("GPS read failed");
                    if (count > 0) pending.append(buffer, count);
                    std::size_t end;
                    while ((end = pending.find('\n')) != std::string::npos) {
                        const auto line = pending.substr(0, end);
                        pending.erase(0, end + 1);
                        Position next;
                        if (parse_rmc(line, next)) {
                            // Duplicate/out-of-order NMEA fixes must not refresh
                            // the source lifetime or reverse vehicle dynamics.
                            if (!last_fix || !position.sample_timestamp_ms ||
                                next.sample_timestamp_ms > position.sample_timestamp_ms) {
                                position = next;
                                last_fix = AirtimeGate::Clock::now();
                            }
                        }
                        else if (line.rfind("$GPRMC,", 0) == 0 || line.rfind("$GNRMC,", 0) == 0) {
                            last_fix.reset();
                            generation.invalidate_source();
                        }
                    }
                    if (pending.size() > 4096) pending.clear();
                }
            }
            const auto now = AirtimeGate::Clock::now();
            if (!serial || (last_fix && now - *last_fix < std::chrono::seconds(2))) {
                const auto valid_until = serial ? *last_fix + std::chrono::seconds(2) : AirtimeGate::Clock::time_point::max();
                generation.generate(position, now, timestamp_ms(), dcc_interval_ ? dcc_interval_() : 0, valid_until);
            } else generation.invalidate_source();
            // No catch-up iterations after a scheduler delay.
            std::this_thread::sleep_until(std::max(tick + std::chrono::milliseconds(GenerationPolicy::check_ms), AirtimeGate::Clock::now()));
        }
    } catch (...) { generation_failure = std::current_exception(); }
    stopping_ = true;
    transmitter.join();
    if (generation_failure) std::rethrow_exception(generation_failure);
    if (tx_failure) std::rethrow_exception(tx_failure);
#endif
}
} // namespace cam
