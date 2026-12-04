#include "cam/cam_message.h"
#include "cam/cam_sender.h"
#include "net/dcc_net.h"
#include "common/its_time.h"
#include "cam/tx_enqueue.h"
extern "C" {
#include "CAM.h"
#include "per_decoder.h"
}
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <future>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <unistd.h>

namespace {
void require(bool ok, const char* message) {
    if (!ok) { std::cerr << "FAILED: " << message << '\n'; std::exit(1); }
}
std::string nmea(const std::string& body) {
    unsigned checksum = 0;
    for (unsigned char c : body) checksum ^= c;
    const char* hex = "0123456789ABCDEF";
    return "$" + body + "*" + hex[checksum >> 4] + hex[checksum & 15];
}
void test_position() {
    cam::Position p;
    const auto sentence = nmea("GPRMC,161151.00,A,4437.75625,N,01056.87714,E,10.0,123.4,210325,,,A");
    require(cam::parse_rmc(sentence, p), "valid GPS fix");
    require(p.latitude == 446292708 && p.longitude == 109479523, "coordinates scaled by 1e7");
    require(p.speed == 514 && p.heading == 1234, "speed in cm/s and heading in tenths");
    require(cam::parse_rmc(nmea("GNRMC,161151.00,A,0130.000,S,00130.000,W,0,,210325,,,A"), p), "GN talker and negative coordinates");
    require(p.latitude == -15000000 && p.longitude == -15000000 && p.heading == 3601, "coordinates near zero and unavailable heading");
    require(!cam::parse_rmc(sentence.substr(0, sentence.size() - 2) + "00", p), "invalid checksum rejected");
    require(!cam::parse_rmc(nmea("GPRMC,161151.00,V,,,,,,,210325,,,A"), p), "invalid fix rejected");
    require(!cam::parse_rmc(nmea("GPRMC,161151.00,A,4460.0,N,01056.0,E,0,0,210325,,,A"), p), "invalid minutes rejected");
    require(!cam::parse_rmc(nmea("GPRMC,161151.00,A,4437.0,N,01056.0,E,nan,0,210325,,,A"), p), "nonfinite speed rejected");
    require(cam::parse_rmc(nmea("GPRMC,000000.123,A,0000.0,N,00000.0,E,0,0,010104,,,A"), p) &&
        p.sample_timestamp_ms == 123, "RMC measurement timestamp uses ITS epoch and fractional milliseconds");
    require(cam::parse_rmc(nmea("GPRMC,000000.000,A,0000.0,N,00000.0,E,0,0,010107,,,A"), p) &&
        p.sample_timestamp_ms == 94694401000ULL, "ETSI 2007 timestamp example includes one leap second");
    require(cam::parse_rmc(nmea("GPRMC,000000.123,A,0000.0,N,00000.0,E,0,0,010117,,,A"), p) &&
        p.sample_timestamp_ms == 410313605123ULL, "RMC after 2016 insertion includes all five leap seconds");
    require(!cam::parse_rmc(nmea("GPRMC,000000.00,A,0000.0,N,00000.0,E,0,0,290225,,,A"), p), "invalid calendar date rejected");
    require(cam::parse_rmc(nmea("GPRMC,235959.999,A,0000.0,N,00000.0,E,0,0,290224,,,A"), p), "valid leap day accepted");
    require(!cam::parse_rmc(nmea("GPRMC,250000.00,A,0000.0,N,00000.0,E,0,0,010124,,,A"), p), "invalid UTC hour rejected");
}

void test_its_clock() {
    require(its::from_unix_ms(1072915200000LL) == 0, "ITS epoch has zero offset");
    constexpr std::int64_t dates[]{1136073600000LL, 1230768000000LL, 1341100800000LL,
        1435708800000LL, 1483228800000LL};
    for (unsigned i = 0; i < 5; ++i) {
        const auto date = dates[i];
        require(its::from_unix_ms(date - 1) == static_cast<std::uint64_t>(date - 1 - its::unix_epoch_ms) + i * 1000,
            "before insertion uses preceding offset");
        require(its::from_unix_ms(date) == static_cast<std::uint64_t>(date - its::unix_epoch_ms) + (i + 1) * 1000,
            "effective UTC midnight adds the inserted second");
    }
    bool rejected = false;
    try { its::from_unix_ms(its::unix_epoch_ms - 1); } catch (const std::invalid_argument&) { rejected = true; }
    require(rejected, "pre-epoch timestamps cannot underflow");
    const auto before = its::now_ms();
    require(cam::timestamp_ms() >= before && cam::timestamp_ms() - before < 1000, "CAM clock uses common ITS conversion");
}

void test_encoding() {
    cam::Position p;
    p.speed = 514; p.heading = 1234;
    const auto payload = cam::encode(p, 123456, 0x12345678);
    CAM_t* decoded = nullptr;
    const auto result = uper_decode_complete(nullptr, &asn_DEF_CAM, reinterpret_cast<void**>(&decoded), payload.data(), payload.size());
    require(result.code == RC_OK && decoded, "UPER decode round trip");
    require(decoded->header.stationID == 123456 && decoded->header.messageID == 2, "CAM header");
    require(decoded->cam.generationDeltaTime == 0x5678, "generation time modulo 65536");
    const auto& hf = decoded->cam.camParameters.highFrequencyContainer.choice.basicVehicleContainerHighFrequency;
    require(hf.speed.speedValue == 514 && hf.heading.headingValue == 1234, "encoded units");
    ASN_STRUCT_FREE(asn_DEF_CAM, decoded);
    const std::array<std::uint8_t, 6> mac{1, 2, 3, 4, 5, 6};
    const auto frame = cam::make_frame(p, 123456, mac, 7, 0x12345678);
    require(frame.size() == payload.size() + 86, "no truncation or padding of CAM payload");
    require(std::all_of(frame.begin() + 78, frame.begin() + 82, [](auto byte) { return byte == 0; }),
        "DCC_NET disabled: generated frame keeps reserved bytes zero");
    auto net_frame = frame;
    cam::set_legacy_rate(net_frame, 12);
    const auto airtime = cam::estimate_airtime_us(net_frame, 12);
    dccnet::write_extension(net_frame, 0.5, 0.75, 23);
    const auto remote = dccnet::parse(net_frame);
    require(remote && remote->tx_eirp_dbm == 23 && std::abs(remote->local - 127 / 255.0) < 1e-8 &&
            remote->address[7] == mac[5], "DCC_NET round trip on generated CAM with inserted radiotap RATE");
    require(cam::estimate_airtime_us(net_frame, 12) == airtime && net_frame.size() == frame.size() + 1,
        "DCC-MCO patch preserves frame length and estimated airtime");
    require(frame[2] == 8 && frame[8] == 0x88, "radiotap and QoS data headers");
    require(frame[44] == 0x50, "CAM GN lifetime is at most 1000 ms");
    require(std::equal(mac.begin(), mac.end(), frame.begin() + 18), "radio source MAC");
    require(frame[30] == 0x70 && frame[31] == 0, "802.11 sequence");
    require(frame[50] * 256U + frame[51] == payload.size() + 4, "GN payload length includes BTP");
    require(frame[74] == (514 >> 8) && frame[75] == (514 & 255), "GN speed precedes heading");
    require(frame[76] * 256U + frame[77] == 1234, "valid moving GN heading preserved");
    require(frame[82] == 7 && frame[83] == 0xd1, "CAM BTP port 2001");
    require(std::equal(payload.begin(), payload.end(), frame.begin() + 86), "complete UPER bytes");
    require(cam::Options{}.priority == 3 && frame[32] == 3 && frame[33] == 0, "CAM defaults to UP3 / AC_BE");
    require(frame[48] == 2, "CAM GeoNetworking traffic class is TC2");
    require(cam::make_frame(p, 123456, mac, 7, 0x12345678, 3) == frame, "omitted flag equals explicit CAM priority 3");
    const char* expected[]{"AC_BE", "AC_BK", "AC_BK", "AC_BE", "AC_VI", "AC_VI", "AC_VO", "AC_VO"};
    for (std::uint8_t priority = 0; priority < 8; ++priority) {
        const auto prioritized = cam::make_frame(p, 123456, mac, 7, 0x12345678, priority);
        require(std::string(cam::edca_queue(priority)) == expected[priority], "priority maps to EDCA category");
        require(prioritized[32] == priority && prioritized[33] == 0, "QoS control carries selected TID only");
        auto restored = prioritized;
        restored[32] = 3;
        require(restored == frame, "priority preserves all other frame bytes");
    }
    for (const std::uint8_t invalid : {8, 255}) {
        bool rejected = false;
        try { cam::make_frame(p, 123456, mac, 7, 0x12345678, invalid); }
        catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "invalid priority rejected before encoding");
    }
    // Regression: CAM's unavailable sentinel must not appear as 360.1 degrees
    // in GN. Verify the actual decoded CAM payload remains independent.
    struct HeadingCase { int speed, cam_heading; unsigned gn_heading; };
    for (const auto& test : {HeadingCase{0, 3601, 0}, HeadingCase{5, 3601, 0},
                             HeadingCase{0, 1234, 0}, HeadingCase{5, 3600, 0},
                             HeadingCase{5, 3599, 3599}, HeadingCase{5, 0, 0}}) {
        auto position = p;
        position.speed = test.speed;
        position.heading = test.cam_heading;
        const auto packet = cam::make_frame(position, 123456, mac, 0, 0);
        require(packet[76] * 256U + packet[77] == test.gn_heading, "GN heading mapping");
        CAM_t* cam_payload = nullptr;
        const auto decoded_payload = uper_decode_complete(nullptr, &asn_DEF_CAM,
            reinterpret_cast<void**>(&cam_payload), packet.data() + 86, packet.size() - 86);
        require(decoded_payload.code == RC_OK && cam_payload, "decode heading regression payload");
        require(cam_payload->cam.camParameters.highFrequencyContainer.choice.basicVehicleContainerHighFrequency
                    .heading.headingValue == test.cam_heading, "CAM heading unchanged by GN mapping");
        ASN_STRUCT_FREE(asn_DEF_CAM, cam_payload);
    }
}

void test_gn_speed_mapping() {
    const std::array<std::uint8_t, 6> mac{2, 3, 4, 5, 6, 7};
    struct SpeedCase { int cam_speed; unsigned gn_speed; };
    for (const auto& test : {SpeedCase{0, 0}, SpeedCase{1, 1}, SpeedCase{514, 514},
                             SpeedCase{16382, 16382}, SpeedCase{16383, 0}}) {
        cam::Position position;
        position.speed = test.cam_speed;
        position.heading = 1234;
        for (bool with_rate : {false, true}) {
            auto frame = cam::make_frame(position, 4316, mac, 0, 12345);
            if (with_rate) cam::set_legacy_rate(frame, 12);
            const auto rt = cam::radiotap_length(frame);
            const auto speed_offset = rt + 66; // QoS MAC + SNAP + GN headers/LPV prefix.
            require(frame[speed_offset] * 256U + frame[speed_offset + 1] == test.gn_speed,
                "GN speed uses zero for unknown and preserves available values including upper boundary");
            CAM_t* payload = nullptr;
            const auto cam_offset = rt + 78;
            const auto result = uper_decode_complete(nullptr, &asn_DEF_CAM,
                reinterpret_cast<void**>(&payload), frame.data() + cam_offset, frame.size() - cam_offset);
            require(result.code == RC_OK && payload, "decode CAM from speed regression frame");
            require(payload->cam.camParameters.highFrequencyContainer.choice.basicVehicleContainerHighFrequency
                .speed.speedValue == test.cam_speed, "GN speed fallback does not change CAM speed/unavailable sentinel");
            ASN_STRUCT_FREE(asn_DEF_CAM, payload);
        }
    }
    cam::Position missing_speed;
    require(cam::parse_rmc(nmea("GPRMC,161151.00,A,4437.75625,N,01056.87714,E,,123.4,210325,,,A"), missing_speed) &&
        missing_speed.speed == 16383, "RMC without speed produces CAM unavailable");
    const auto frame = cam::make_frame(missing_speed, 4316, mac, 0, 12345);
    require(frame[74] == 0 && frame[75] == 0, "RMC missing speed never produces a negative GN velocity");
}

void test_admission() {
    using namespace std::chrono_literals;
    AirtimeGate gate;
    std::atomic<bool> stopping{false};
    cam::Telemetry telemetry;
    int calls = 0;
    gate.configure(0.03, 100ms, AirtimeGate::Clock::now());
    require(cam::Sender::transmit(gate, 500, [&] { ++calls; }, stopping, {}, {}, &telemetry), "admitted CAM enqueued");
    require(calls == 1 && telemetry.snapshot().accounted == 1 && telemetry.snapshot().estimated_airtime_us == 500,
        "successful enqueue accounts reserved estimate without hardware feedback");
    require(gate.suggested_interval_ms() == 100, "estimated airtime accounted");
    require(gate.handle("ADMIT 2 500", AirtimeGate::Clock::now()).rfind("WAIT 2 ", 0) == 0, "next packet must wait");
    stopping = true;
    require(!cam::Sender::transmit(gate, 500, [&] { ++calls; }, stopping, {}, {}, &telemetry), "shutdown cancels waiting transmission");
    require(calls == 1 && telemetry.snapshot().tx_errors == 0, "shutdown does not send or count an error");
    AirtimeGate failed;
    failed.configure(0.03, 100ms, AirtimeGate::Clock::now());
    stopping = false;
    bool threw = false;
    try {
        cam::Sender::transmit(failed, 500, [] { throw std::runtime_error("driver enqueue failed"); }, stopping, {}, {}, &telemetry);
    } catch (const std::runtime_error&) { threw = true; }
    require(threw && telemetry.snapshot().accounted == 1 && telemetry.snapshot().tx_errors == 1,
        "failed enqueue is not counted as successful estimated accounting");
    require(failed.handle("ADMIT 2 500", AirtimeGate::Clock::now()).rfind("WAIT 2 ", 0) == 0, "uncertain enqueue leaves gate closed");
    AirtimeGate invalid_estimate;
    invalid_estimate.configure(0.03, 100ms, AirtimeGate::Clock::now());
    try {
        cam::Sender::transmit(invalid_estimate, 0, [&] { ++calls; }, stopping, {}, {}, &telemetry);
        require(false, "invalid estimate must fail");
    } catch (const std::runtime_error&) {}
    require(calls == 1 && telemetry.snapshot().tx_errors == 2, "invalid estimate rejected before driver enqueue");
    AirtimeGate source_gate;
    source_gate.configure(0.03, 100ms, AirtimeGate::Clock::now());
    int fixes = 0;
    require(cam::Sender::transmit(source_gate, 500, [&] {
        require(fixes == 3, "no transmission until source is ready");
    }, stopping, [&] { return ++fixes == 3; }), "source refreshed while awaiting admission");
    AirtimeGate variable_size;
    variable_size.configure(0.03, 25ms, AirtimeGate::Clock::now());
    require(cam::Sender::transmit(variable_size, 1, [] {}, stopping,
        [] { return true; }, [] { return 2000; }), "reserve size of selected CAM including LF");
    require(variable_size.suggested_interval_ms() == 67, "reservation uses selected packet rather than stale size estimate");
}

struct DatagramPair {
    int fd[2]{-1, -1};
    DatagramPair() {
        require(socketpair(AF_UNIX, SOCK_DGRAM, 0, fd) == 0, "create TX backpressure test sockets");
        const int buffer = 4096;
        require(setsockopt(fd[0], SOL_SOCKET, SO_SNDBUF, &buffer, sizeof(buffer)) == 0, "limit test send buffer");
    }
    ~DatagramPair() { close(fd[0]); close(fd[1]); }
    void fill() {
        const std::array<char, 1024> data{};
        for (int i = 0; i < 10000; ++i)
            if (!cam::try_send_datagram(fd[0], data.data(), data.size(), nullptr, 0)) return;
        require(false, "test socket must reach real backpressure");
    }
    void drain() {
        char data[2048];
        while (recv(fd[1], data, sizeof(data), MSG_DONTWAIT) >= 0) {}
        require(errno == EAGAIN || errno == EWOULDBLOCK, "drain socket until empty");
    }
    bool send() {
        const std::array<char, 1024> data{42};
        return cam::try_send_datagram(fd[0], data.data(), data.size(), nullptr, 0);
    }
};

void test_bounded_driver_enqueue() {
    using namespace std::chrono_literals;
    DatagramPair sockets;
    sockets.fill();
    std::atomic<bool> stopping{false};
    AirtimeGate gate;
    cam::Telemetry telemetry;
    gate.configure(0.03, 25ms, AirtimeGate::Clock::now());
    const auto started = cam::EnqueueClock::now();
    bool timed_out = false;
    try {
        cam::Sender::transmit(gate, 500, [&] {
            cam::enqueue_with_retry(stopping, [&](auto deadline) {
                cam::check_enqueue_deadline(stopping, deadline);
                return sockets.send();
            });
        }, stopping, {}, {}, &telemetry);
    } catch (const std::runtime_error& error) {
        timed_out = std::string(error.what()) == "CAM driver enqueue timed out";
    }
    const auto elapsed = cam::EnqueueClock::now() - started;
    require(timed_out && elapsed >= cam::tx_enqueue_timeout && elapsed < 1s,
        "a full socket times out instead of blocking TX indefinitely");
    require(telemetry.snapshot().accounted == 0 && telemetry.snapshot().tx_errors == 1 &&
        !gate.feedback().forwarded_at, "timeout never fabricates successful enqueue accounting");
    gate.configure(0.03, 25ms, AirtimeGate::Clock::now());
    require(!gate.reserve(500, AirtimeGate::Clock::now()).packet_id, "timeout preserves the closed reservation");

    AirtimeGate cancelled;
    cam::Telemetry cancelled_telemetry;
    cancelled.configure(0.03, 25ms, AirtimeGate::Clock::now());
    std::promise<void> waiting;
    auto waiting_signal = waiting.get_future();
    auto tx = std::async(std::launch::async, [&] {
        bool first = true;
        return cam::Sender::transmit(cancelled, 500, [&] {
            cam::enqueue_with_retry(stopping, [&](auto) {
                if (first) { first = false; waiting.set_value(); }
                return sockets.send();
            }, 2s);
        }, stopping, {}, {}, &cancelled_telemetry);
    });
    require(waiting_signal.wait_for(1s) == std::future_status::ready, "TX reached a full socket before stop");
    stopping = true;
    require(tx.wait_for(500ms) == std::future_status::ready && !tx.get(),
        "stop interrupts queue retry well before its timeout");
    require(cancelled_telemetry.snapshot().accounted == 0 && cancelled_telemetry.snapshot().tx_errors == 0,
        "cancellation before enqueue is neither a TX success nor an error");
    require(!cancelled.reserve(500, AirtimeGate::Clock::now()).packet_id, "cancelled reservation stays closed");

    stopping = false;
    sockets.drain();
    AirtimeGate completed;
    cam::Telemetry completed_telemetry;
    completed.configure(0.03, 25ms, AirtimeGate::Clock::now());
    require(cam::Sender::transmit(completed, 500, [&] {
        cam::enqueue_with_retry(stopping, [&](auto) {
            const bool sent = sockets.send();
            if (sent) stopping = true; // Stop racing with an already successful send.
            return sent;
        });
        completed_telemetry.submitted(0, 0);
    }, stopping, {}, {}, &completed_telemetry), "successful enqueue still finishes accounting during shutdown");
    require(completed_telemetry.snapshot().submitted == 1 && completed_telemetry.snapshot().accounted == 1 &&
        completed_telemetry.snapshot().tx_errors == 0, "successful send is accounted exactly once despite stop");
}

void test_driver_enqueue_recovery_and_expiry() {
    using namespace std::chrono_literals;
    DatagramPair sockets;
    sockets.fill();
    std::atomic<bool> stopping{false};
    AirtimeGate gate;
    cam::Telemetry telemetry;
    gate.configure(0.03, 25ms, AirtimeGate::Clock::now());
    std::promise<void> waiting;
    auto waiting_signal = waiting.get_future();
    auto tx = std::async(std::launch::async, [&] {
        bool first = true;
        return cam::Sender::transmit(gate, 500, [&] {
            cam::enqueue_with_retry(stopping, [&](auto) {
                const bool sent = sockets.send();
                if (!sent && first) { first = false; waiting.set_value(); }
                return sent;
            }, 2s);
            telemetry.submitted(0, 0);
        }, stopping, {}, {}, &telemetry);
    });
    require(waiting_signal.wait_for(1s) == std::future_status::ready, "recovery test reached backpressure");
    sockets.drain();
    require(tx.wait_for(1s) == std::future_status::ready && tx.get(), "TX resumes once queue space becomes available");
    require(telemetry.snapshot().submitted == 1 && telemetry.snapshot().accounted == 1 &&
        telemetry.snapshot().tx_errors == 0, "retry enqueues and accounts only one CAM");

    sockets.fill();
    const auto now = cam::EnqueueClock::now();
    cam::GenerationBuffer buffer(4316, {1, 2, 3, 4, 5, 6});
    require(buffer.generate({}, now, 100000, 100, now + 90ms), "construct CAM with a short source lifetime");
    auto packet = *buffer.latest(now);
    AirtimeGate expired;
    cam::Telemetry expired_telemetry;
    expired.configure(0.03, 25ms, cam::EnqueueClock::now());
    bool rejected = false;
    try {
        cam::Sender::transmit(expired, 500, [&] {
            cam::enqueue_with_retry(stopping, [&](auto deadline) {
                cam::check_enqueue_deadline(stopping, deadline);
                if (!packet.prepare_for_tx(cam::EnqueueClock::now(), 0))
                    throw std::runtime_error("CAM expired during queue retry");
                return sockets.send();
            }, 2s);
        }, stopping, {}, {}, &expired_telemetry);
    } catch (const std::runtime_error& error) {
        rejected = std::string(error.what()) == "CAM expired during queue retry";
    }
    require(rejected && expired_telemetry.snapshot().accounted == 0,
        "every retry rechecks CAM lifetime instead of sending expired data");

    int attempts = 0;
    try {
        cam::enqueue_with_retry(stopping, [&](auto) {
            ++attempts;
            const char byte = 0;
            return cam::try_send_datagram(-1, &byte, 1, nullptr, 0);
        });
        require(false, "invalid socket must fail");
    } catch (const std::runtime_error&) {}
    require(attempts == 1, "permanent socket errors are not retried as queue congestion");
}

void test_generation_timing() {
    using namespace std::chrono_literals;
    using Timing = cam::GenerationTiming;
    require(Timing::dcc_interval() == 100ms, "missing DCC interval defaults to 100 ms");
    require(Timing::dcc_interval(-1) == 100ms && Timing::dcc_interval(50) == 100ms, "DCC lower bound is 100 ms");
    require(Timing::dcc_interval(200) == 200ms && Timing::dcc_interval(400) == 400ms, "valid DCC intervals preserved");
    require(Timing::dcc_interval(1000) == 1000ms && Timing::dcc_interval(5000) == 1000ms, "DCC generation input capped at 1000 ms");
    Timing timing;
    const Timing::Clock::time_point start{};
    require(timing.ready(start, 1000), "first CAM immediately eligible");
    timing.generated(start);
    require(!timing.ready(start + 99ms, 50), "no second CAM before 100 ms");
    require(timing.ready(start + 100ms, 50), "100 ms measured from generation, independent of delayed driver enqueue");
    require(!timing.ready(start + 199ms, 200) && timing.ready(start + 200ms, 200), "reactive DCC lower bound applied");
    require(!timing.ready(start + 399ms, 400) && timing.ready(start + 400ms, 400), "new slower DCC interval applies while waiting");
    require(!timing.ready(start + 999ms, 2000) && timing.ready(start + 1000ms, 2000), "adaptive input limited at generation layer");
    timing.generated(start + 1500ms);
    require(!timing.ready(start + 1500ms, 100) && !timing.ready(start + 1599ms, 100), "late generation does not trigger catch-up burst");
    require(timing.ready(start + 1600ms, 100), "interval resets at actual generation");
    AirtimeGate closed_gate;
    require(closed_gate.handle("ADMIT 1 500", start + 5000ms).rfind("WAIT 1 ", 0) == 0,
        "generation upper clamp never overrides radio admission");
}

void test_generation_policy() {
    using namespace std::chrono_literals;
    using Policy = cam::GenerationPolicy;
    const Policy::Clock::time_point start{};
    cam::Position p;
    p.latitude = 0; p.longitude = 0; p.heading = 0; p.speed = 100;
    Policy stationary;
    auto first = stationary.evaluate(p, start);
    require(first && first->trigger == cam::Trigger::initial && first->low_frequency, "first CAM and LF immediately due");
    stationary.generated(*first, start);
    stationary.transmitted(p);
    require(!stationary.evaluate(p, start + 100ms) && !stationary.evaluate(p, start + 999ms), "stationary CAMs are not sent at 10 Hz");
    auto timed = stationary.evaluate(p, start + 1000ms);
    require(timed && timed->trigger == cam::Trigger::periodic && timed->low_frequency, "stationary CAM at 1 Hz");

    cam::Position changed = p;
    changed.heading = 40;
    require(!stationary.evaluate(changed, start + 100ms), "exactly 4 degrees does not trigger");
    changed.heading = 41;
    require(!stationary.evaluate(changed, start + 99ms), "motion cannot bypass 100 ms minimum");
    require(!stationary.evaluate(changed, start + 399ms, 400), "motion cannot bypass live DCC interval");
    require(stationary.evaluate(changed, start + 400ms, 400)->trigger == cam::Trigger::dynamics, "motion triggers at DCC boundary");
    auto dynamics = stationary.evaluate(changed, start + 100ms);
    require(dynamics && dynamics->trigger == cam::Trigger::dynamics && !dynamics->low_frequency, "heading trigger and LF rate");
    stationary.generated(*dynamics, start + 100ms);
    stationary.transmitted(changed);
    require(stationary.generation_interval() == 100ms, "motion captures actual generation interval");
    for (int i = 1; i <= 3; ++i) {
        const auto time = start + 100ms * (i + 1);
        require(!stationary.evaluate(changed, time - 1ms), "periodic follow-up cannot fire early");
        auto repeat = stationary.evaluate(changed, time);
        require(repeat && repeat->trigger == cam::Trigger::periodic, "three periodic follow-up CAMs");
        stationary.generated(*repeat, time);
        require(stationary.consecutive_periodic() == static_cast<unsigned>(i), "N_GenCam counts timed CAMs");
    }
    require(stationary.generation_interval() == 1000ms, "after N_GenCam reset T_GenCam to 1 second");
    require(!stationary.evaluate(changed, start + 500ms) && stationary.evaluate(changed, start + 1400ms), "return to 1 Hz after motion stops");
    changed.speed += 51;
    auto renewed = stationary.evaluate(changed, start + 500ms);
    require(renewed && renewed->trigger == cam::Trigger::dynamics && renewed->low_frequency, "new motion resets sequence and LF due at 500 ms");
    stationary.generated(*renewed, start + 500ms);
    require(stationary.consecutive_periodic() == 0 && stationary.generation_interval() == 100ms, "new motion restarts fast period");

    changed = p; changed.speed += 50;
    require(!Policy::dynamics_changed(changed, p), "exactly 0.5 m/s does not trigger");
    ++changed.speed;
    require(Policy::dynamics_changed(changed, p), "speed change over 0.5 m/s triggers");
    changed = p; changed.latitude = 359;
    require(!Policy::dynamics_changed(changed, p), "displacement below 4 m does not trigger");
    changed.latitude = 360;
    require(Policy::dynamics_changed(changed, p), "displacement over 4 m triggers");
    changed = p; changed.heading = 3590;
    require(!Policy::dynamics_changed(changed, p), "heading wraps around north");
    changed.heading = 3559;
    require(Policy::dynamics_changed(changed, p), "wrapped heading difference over 4 degrees triggers");
    changed = p; changed.speed = 16383; changed.heading = 3601;
    require(!Policy::dynamics_changed(changed, p) && !Policy::dynamics_changed(p, changed), "unavailable speed/heading never cause false triggers");
    changed = p; changed.longitude = 1799999990;
    auto across = changed; across.longitude = -1799999990;
    require(!Policy::dynamics_changed(changed, across), "dateline crossing uses short geographic distance");

    Policy delayed;
    delayed.generated(*delayed.evaluate(p, start), start);
    delayed.transmitted(p);
    changed = p; changed.speed += 51;
    auto late = delayed.evaluate(changed, start + 750ms, 400);
    delayed.generated(*late, start + 750ms);
    delayed.transmitted(changed);
    require(delayed.generation_interval() == 750ms, "actual elapsed period retained when DCC delays motion trigger");
    require(!delayed.evaluate(changed, start + 1499ms) && delayed.evaluate(changed, start + 1500ms), "follow-up uses retained elapsed period");
    require(!delayed.evaluate(changed, start + 1749ms, 2000) && delayed.evaluate(changed, start + 1750ms, 2000), "DCC clamp still enforced for timed triggers");
}

void test_generation_buffer() {
    using namespace std::chrono_literals;
    const cam::GenerationBuffer::Clock::time_point start{};
    const std::array<std::uint8_t, 6> mac{1, 2, 3, 4, 5, 6};
    cam::Position p;
    p.heading = 0;
    cam::GenerationBuffer buffer(4316, mac);
    require(buffer.generate(p, start, 100000, 50), "construct initial CAM before radio admission");
    auto first = *buffer.latest(start);
    require(first.low_frequency && first.frame.bytes[32] == 3, "first pending CAM includes LF and CAM priority");
    require(first.prepare_for_tx(start + 250ms, 4097) && first.frame.bytes[44] == (15 << 2) && first.frame.bytes[30] == 16,
        "TX preparation subtracts queue age and wraps sequence counter");
    require(first.prepare_for_tx(start + 950ms, 1) && first.frame.bytes[44] == 4, "last representable 50 ms lifetime");
    require(!first.prepare_for_tx(start + 951ms, 1), "near-expired packet cannot reach driver with overstated lifetime");
    require(!buffer.generate(p, start + 100ms, 100100, 50), "stationary producer waits 1 second");
    require(buffer.generate(p, start + 1000ms, 101000, 50), "generation continues even without driver submissions");
    auto latest = *buffer.latest(start + 1000ms);
    require(latest.version > first.version && latest.low_frequency, "new CAM replaces old pending CAM and preserves LF");
    buffer.submitted(first.version);
    require(buffer.latest(start + 1000ms)->version == latest.version, "submitting old snapshot cannot discard newer CAM");
    buffer.submitted(latest.version);
    buffer.transmitted(latest);
    require(!buffer.latest(start + 1000ms), "no backlog after submitting latest CAM");
    require(!buffer.generate(p, start + 1999ms, 101999, 50), "radio completion does not reset generation timer");
    require(buffer.generate(p, start + 2000ms, 102000, 50), "stationary deadline preserved after delayed driver enqueue");
    require(!buffer.latest(start + 3000ms), "stale queued CAM expires");
    buffer.invalidate_source();
    require(!buffer.latest(start + 2100ms), "invalid GPS clears pending CAM");
    p.sample_timestamp_ms = 100;
    require(!buffer.generate(p, start + 3000ms, 103000, 50), "old GPS UTC timestamp rejected");
    p.sample_timestamp_ms = 200000;
    require(!buffer.generate(p, start + 3000ms, 103000, 50), "future GPS UTC timestamp rejected");
    p.sample_timestamp_ms.reset();
    require(!buffer.generate(p, start + 3000ms, 103000, 50, start + 2999ms), "expired source cannot create CAM");
    require(buffer.generate(p, start + 3000ms, 103000, 50), "valid source recovers without burst");

    cam::GenerationBuffer fast(4316, mac);
    fast.generate(p, start, 100000, 100);
    auto initial = *fast.latest(start);
    fast.submitted(initial.version); fast.transmitted(initial);
    p.speed += 51;
    require(fast.generate(p, start + 100ms, 100100, 100), "motion creates a fast CAM");
    auto moving = *fast.latest(start + 100ms);
    require(!moving.low_frequency, "LF omitted before 500 ms once previous LF transmitted");
    fast.submitted(moving.version); fast.transmitted(moving);
    require(fast.generate(p, start + 200ms, 100200, 100), "first timed fast follow-up generated");
    auto two = *fast.latest(start + 200ms);
    fast.submitted(two.version); fast.transmitted(two);
    fast.generate(p, start + 300ms, 100300, 100);
    auto three = *fast.latest(start + 300ms);
    fast.submitted(three.version); fast.transmitted(three);
    fast.generate(p, start + 400ms, 100400, 100);
    auto four = *fast.latest(start + 400ms);
    fast.submitted(four.version); fast.transmitted(four);
    require(!fast.generate(p, start + 500ms, 100500, 100), "LF deadline alone does not trigger a CAM");
    require(fast.generate(p, start + 1400ms, 101400, 100) && fast.latest(start + 1400ms)->low_frequency,
        "LF included in first CAM after its 500 ms deadline");
}

void test_low_frequency_encoding() {
    cam::Position p;
    p.sample_timestamp_ms = 100000;
    cam::LowFrequencyData lf;
    lf.exterior_lights = 0x80;
    for (int i = 1; i <= 30; ++i) {
        auto past = p;
        past.latitude -= i * 10;
        past.longitude -= i * 20;
        lf.history.push_back({past, 100000U - static_cast<unsigned>(i) * 100});
    }
    const auto payload = cam::encode(p, 42, 200000, &lf);
    CAM_t* decoded = nullptr;
    const auto result = uper_decode_complete(nullptr, &asn_DEF_CAM, reinterpret_cast<void**>(&decoded), payload.data(), payload.size());
    require(result.code == RC_OK && decoded, "LF CAM UPER round trip");
    require(decoded->cam.generationDeltaTime == (100000 & 65535), "CAM timestamp describes measured position rather than encoding time");
    require(decoded->cam.camParameters.lowFrequencyContainer != nullptr, "LF container encoded");
    const auto& low = decoded->cam.camParameters.lowFrequencyContainer->choice.basicVehicleContainerLowFrequency;
    require(low.vehicleRole == VehicleRole_default && low.exteriorLights.buf[0] == 0x80, "LF vehicle role and exterior lights");
    require(low.pathHistory.list.count == 23, "CAM path history limited to 23 points");
    for (int i = 0; i < 23; ++i) {
        const auto* point = low.pathHistory.list.array[i];
        require(point->pathPosition.deltaLatitude == -10 && point->pathPosition.deltaLongitude == -20,
            "path points are offsets from preceding path point");
        require(point->pathPosition.deltaAltitude == 12800 && *point->pathDeltaTime == 10,
            "unavailable altitude and path time in 10 ms units");
    }
    const auto& hf = decoded->cam.camParameters.highFrequencyContainer.choice.basicVehicleContainerHighFrequency;
    require(hf.longitudinalAcceleration.longitudinalAccelerationValue == 161 && hf.curvature.curvatureValue == 1023 &&
        hf.yawRate.yawRateValue == 32767 && !hf.accelerationControl && !hf.steeringWheelAngle && !hf.lateralAcceleration,
        "unmeasured vehicle sensor values are not fabricated");
    ASN_STRUCT_FREE(asn_DEF_CAM, decoded);
    cam::LowFrequencyData empty;
    const auto basic_lf = cam::encode(p, 42, 200000, &empty);
    decoded = nullptr;
    require(uper_decode_complete(nullptr, &asn_DEF_CAM, reinterpret_cast<void**>(&decoded), basic_lf.data(), basic_lf.size()).code == RC_OK,
        "first CAM supports empty history");
    require(decoded->cam.camParameters.lowFrequencyContainer->choice.basicVehicleContainerLowFrequency.pathHistory.list.count == 0,
        "no invented path history at startup");
    ASN_STRUCT_FREE(asn_DEF_CAM, decoded);
}

void test_concise_history_in_cam() {
    using namespace std::chrono_literals;
    const cam::GenerationBuffer::Clock::time_point start{};
    const std::array<std::uint8_t, 6> mac{1, 2, 3, 4, 5, 6};
    cam::GenerationBuffer buffer(4316, mac, 3, true);
    cam::Position p;
    const int initial_latitude = p.latitude;
    auto decode_history = [&](const cam::GeneratedCam& packet, int count) {
        const auto offset = cam::radiotap_length(packet.frame.bytes) + 78;
        CAM_t* decoded = nullptr;
        require(uper_decode_complete(nullptr, &asn_DEF_CAM, reinterpret_cast<void**>(&decoded),
                    packet.frame.bytes.data() + offset, packet.frame.bytes.size() - offset).code == RC_OK,
                "selected path history decodes from full CAM frame");
        const auto* lf = decoded->cam.camParameters.lowFrequencyContainer;
        require(lf && lf->choice.basicVehicleContainerLowFrequency.pathHistory.list.count == count,
                "CAM contains selected path points rather than every GPS fix");
        if (count == 1) {
            const auto* point = lf->choice.basicVehicleContainerLowFrequency.pathHistory.list.array[0];
            require(point->pathPosition.deltaLatitude == -1000 && *point->pathDeltaTime == 100,
                    "compressed CAM offsets and timestamps refer to original selected sample");
        }
        ASN_STRUCT_FREE(asn_DEF_CAM, decoded);
    };
    for (int i = 0; i <= 10; ++i) {
        p.latitude = initial_latitude + i * 100;
        p.sample_timestamp_ms = 100000 + i * 100;
        require(buffer.generate(p, start + i * 100ms, 100000 + i * 100, 100), "construct CAM from successive GPS samples");
        auto packet = *buffer.latest(start + i * 100ms);
        if (i == 10) decode_history(packet, 1);
        buffer.submitted(packet.version); buffer.transmitted(packet);
    }
    buffer.invalidate_source();
    p.sample_timestamp_ms = 101500;
    require(buffer.generate(p, start + 1500ms, 101500, 100), "generation resumes after source recovery");
    decode_history(*buffer.latest(start + 1500ms), 0);
    cam::GenerationBuffer stationary(4316, mac);
    for (int i = 0; i <= 10; ++i) {
        p.latitude = initial_latitude + i % 3;
        p.sample_timestamp_ms = 100000 + i * 100;
        stationary.generate(p, start + i * 100ms, 100000 + i * 100, 100);
    }
    decode_history(*stationary.latest(start + 1000ms), 0);
}

void test_generation_during_driver_enqueue() {
    using namespace std::chrono_literals;
    const cam::GenerationBuffer::Clock::time_point start{};
    cam::GenerationBuffer buffer(4316, {1, 2, 3, 4, 5, 6});
    cam::Position p;
    buffer.generate(p, start, 100000, 100);
    const auto initial = *buffer.latest(start);
    AirtimeGate gate;
    gate.configure(0.03, 100ms, AirtimeGate::Clock::now());
    std::atomic<bool> stopping{false};
    std::promise<void> waiting, completed;
    auto waiting_signal = waiting.get_future();
    auto completion_signal = completed.get_future();
    auto tx = std::async(std::launch::async, [&] {
        cam::Sender::transmit(gate, 500, [&] {
            buffer.submitted(initial.version);
            waiting.set_value();
            completion_signal.wait();
            return 900;
        }, stopping);
        buffer.transmitted(initial);
    });
    require(waiting_signal.wait_for(2s) == std::future_status::ready, "mock transmitter reached driver enqueue wait");
    require(buffer.generate(p, start + 1000ms, 101000, 100), "generate while previous packet is blocked in driver enqueue");
    require(buffer.generate(p, start + 2000ms, 102000, 100), "continue generating while TX remains pending");
    auto pending = *buffer.latest(start + 2000ms);
    require(pending.version == initial.version + 2, "pending slot contains newest generation only");
    require(gate.handle("ADMIT 2 500", AirtimeGate::Clock::now()).rfind("WAIT 2 ", 0) == 0,
        "independent generation cannot transmit while another reservation is open");
    completed.set_value();
    tx.get();
    require(buffer.latest(start + 2000ms)->version == pending.version, "late driver return preserves newer pending CAM");
}

void test_forced_generation() {
    using namespace std::chrono_literals;
    using Policy = cam::GenerationPolicy;
    const Policy::Clock::time_point start{};
    cam::Position p;
    require(!cam::Options{}.force_100ms, "forced mode disabled by default");
    Policy forced(true);
    forced.generated(*forced.evaluate(p, start, 1000), start);
    forced.transmitted(p);
    for (int i = 1; i <= 15; ++i) {
        const auto now = start + 100ms * i;
        require(!forced.evaluate(p, now - 1ms, 1000), "forced generation cannot run faster than 100 ms");
        auto decision = forced.evaluate(p, now, 1000);
        require(decision && decision->trigger == cam::Trigger::forced, "forced generation ignores motion and DCC interval");
        require(decision->low_frequency == (i % 5 == 0), "forced generation preserves LF 500 ms schedule");
        forced.generated(*decision, now);
        require(forced.generation_interval() == 100ms && forced.consecutive_periodic() == 0,
            "forced cadence does not return to 1 Hz after N_GenCam");
    }
    auto late = forced.evaluate(p, start + 1900ms, 1000);
    forced.generated(*late, start + 1900ms);
    require(!forced.evaluate(p, start + 1900ms, 1000) && !forced.evaluate(p, start + 1999ms, 1000),
        "forced mode does not catch up with a burst after a delay");
    require(forced.evaluate(p, start + 2000ms, 1000).has_value(), "forced cadence restarts after delayed generation");

    cam::GenerationBuffer buffer(4316, {1, 2, 3, 4, 5, 6}, cam::default_priority, true);
    require(buffer.generate(p, start, 100000, 1000), "buffer receives forced generation setting");
    require(buffer.generate(p, start + 100ms, 100100, 1000), "forced CAM generated despite restrictive DCC");
    const auto packet = *buffer.latest(start + 100ms);
    require(packet.version == 2 && packet.trigger == cam::Trigger::forced, "forced mode retains only newest pending CAM");
    AirtimeGate gate;
    require(gate.handle("ADMIT 1 500", AirtimeGate::Clock::now()).rfind("WAIT 1 ", 0) == 0,
        "forced generation does not bypass radio admission");
    require(!buffer.generate(p, start + 200ms, 100200, 1000, start + 199ms), "forced mode still requires valid source");
    require(!buffer.latest(start + 200ms), "invalid source clears forced pending CAM");
}
void test_cam_telemetry() {
    using namespace std::chrono_literals;
    cam::Telemetry telemetry;
    cam::GenerationBuffer buffer(4316, {1, 2, 3, 4, 5, 6}, cam::default_priority, true, &telemetry);
    const cam::GenerationBuffer::Clock::time_point start{};
    cam::Position p;
    require(buffer.generate(p, start, 100000, 100), "telemetry first CAM");
    const auto old = *buffer.latest(start);
    require(buffer.generate(p, start + 100ms, 100100, 100), "telemetry replacement CAM");
    buffer.submitted(old.version);
    require(buffer.latest(start + 100ms).has_value(), "older submission retains replacement");
    require(!buffer.latest(start + 1051ms), "unrepresentable lifetime expires pending CAM");
    require(!buffer.latest(start + 1100ms), "repeated expiry check stays empty");
    require(buffer.generate(p, start + 1200ms, 101200, 100), "new CAM after expiry");
    buffer.invalidate_source();
    buffer.invalidate_source();
    require(buffer.generate(p, start + 1300ms, 101300, 100), "CAM before successful submission");
    const auto packet = *buffer.latest(start + 1300ms);
    buffer.submitted(packet.version);
    telemetry.submitted(100, 40);
    auto data = telemetry.snapshot();
    require(data.generated == 4 && data.replaced == 1 && data.expired == 1 && data.invalidated == 1,
        "lifecycle counts distinguish replacement, expiry and invalidation without double counting");
    require(data.submitted == 1 && data.accounted == 0, "submission and estimated accounting remain separate counters");
    telemetry.accounted(25, 700);
    buffer.transmitted(packet);
    telemetry.count(cam::Telemetry::Event::tx_error);
    telemetry.submitted(300, 60); // Another driver submission, without successful gate accounting.
    data = telemetry.snapshot();
    require(data.accounted == 1 && data.tx_errors == 1 && data.estimated_airtime_us == 700 &&
            data.queue_ms == 400 && data.gate_ms == 100 && data.send_ms == 25,
        "estimated airtime and send timing aggregate only completed accounting");

    const auto path = "/tmp/dcc-cam-telemetry-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()) + ".csv";
    {
        cam::TelemetryLog log(path);
        const auto now = cam::TelemetryLog::Clock::now() + 1s;
        log.sample(data, now);
        data.submitted += 2;
        require(std::abs(log.sample(data, now + 1s) - 2.0) < 1e-9,
            "driver enqueue Hz uses submitted delta and actual sampling duration");
    }
    {
        cam::TelemetryLog log(path);
        log.sample({}); // A fresh run appends its own zeroed counters.
    }
    std::ifstream input(path);
    std::string line;
    int headers = 0, rows = 0;
    while (std::getline(input, line)) {
        if (line.rfind("Session_Unix_ms,", 0) == 0) { ++headers; continue; }
        ++rows;
        std::istringstream fields(line);
        std::vector<std::string> values;
        while (std::getline(fields, line, ',')) values.push_back(line);
        require(values.size() == 16, "CAM CSV has complete rows");
        if (rows == 1) {
            require(values[3] == "4" && values[8] == "2" && values[9] == "1" && values[10] == "1",
                "CSV preserves lifecycle counters");
            require(std::stod(values[12]) == 200 && std::stod(values[13]) == 50 &&
                    std::stod(values[14]) == 25 && values[15] == "700",
                "CSV uses submission and estimated-accounting denominators correctly");
        }
    }
    require(headers == 1 && rows == 3, "CSV append writes header once and preserves runs");
    input.close();
    std::remove(path.c_str());

    cam::Telemetry concurrent;
    auto writer = std::async(std::launch::async, [&] {
        for (int i = 0; i < 2000; ++i) concurrent.count(cam::Telemetry::Event::generated);
    });
    for (int i = 0; i < 2000; ++i) concurrent.snapshot();
    writer.get();
    require(concurrent.snapshot().generated == 2000, "concurrent snapshots retain every event");
}

void test_airtime_estimation() {
    std::vector<std::uint8_t> frame(108, 0);
    frame[2] = 8; // 100 MAC bytes, radiotap excluded, FCS added by driver.
    const int rates[]{6, 12, 18, 24};
    const std::uint64_t expected[]{328, 184, 136, 112};
    for (int i = 0; i < 4; ++i) {
        require(cam::estimate_airtime_us(frame, rates[i]) == expected[i], "OFDM estimate uses current bitrate, FCS, SERVICE, TAIL and padding");
        require(cam::estimate_airtime_us(frame, rates[i], 20) * 2 == expected[i], "10 MHz estimate is conservative on 20 MHz radio");
    }
    auto rated = frame;
    cam::set_legacy_rate(rated, 6);
    require(rated[2] == 9 && rated[4] == 4 && rated[8] == 12, "radiotap RATE freezes selected DCC legacy bitrate");
    require(cam::estimate_airtime_us(rated, 6) == 328, "extra radiotap RATE byte does not consume PHY airtime");
    cam::set_legacy_rate(rated, 24);
    require(rated.size() == 109 && rated[8] == 48 && cam::estimate_airtime_us(rated, 24) == 112, "rate changes do not grow radiotap repeatedly");
    const std::array<std::uint8_t, 6> mac{1, 2, 3, 4, 5, 6};
    cam::Position p;
    cam::LowFrequencyData lf;
    auto with_lf = cam::make_frame(p, 1, mac, 0, 0, cam::default_priority, &lf);
    auto without_lf = cam::make_frame(p, 1, mac, 0, 0);
    require(cam::estimate_airtime_us(with_lf, 6) >= cam::estimate_airtime_us(without_lf, 6), "estimate includes low-frequency container size");

    cam::GenerationBuffer::Clock::time_point start{};
    cam::GenerationBuffer buffer(1, mac);
    buffer.generate(p, start, 100000, 100);
    auto packet = *buffer.latest(start);
    cam::set_legacy_rate(packet.frame, 12);
    require(packet.prepare_for_tx(start, 7) && packet.frame.bytes[31] == 0x70 && packet.frame.bytes[45] == 0x50 && packet.frame.bytes[33] == 3,
        "sequence, lifetime and priority offsets account for inserted RATE field");

    for (int rate : {0, -1, 3, 7, 1000}) {
        bool rejected = false;
        try { cam::estimate_airtime_us(frame, rate); } catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "unsupported legacy rate rejected");
    }
    auto malformed = frame; malformed[2] = 0xff;
    bool rejected = false;
    try { cam::estimate_airtime_us(malformed, 6); } catch (const std::invalid_argument&) { rejected = true; }
    require(rejected, "invalid radiotap length rejected");

    AirtimeGate gate;
    cam::Telemetry telemetry;
    std::atomic<bool> stopping{false};
    int sends = 0;
    for (int i = 0; i < 4; ++i) {
        gate.configure(0.03, std::chrono::milliseconds(25), AirtimeGate::Clock::now());
        auto selected = frame;
        cam::set_legacy_rate(selected, rates[i]);
        require(cam::Sender::transmit(gate, 1, [&] { ++sends; telemetry.submitted(0, 0); }, stopping,
            [] { return true; }, [&] { return cam::estimate_airtime_us(selected, selected[8] / 2); }, &telemetry),
            "multiple CAMs enqueue with changing bitrates and no feedback service");
    }
    require(sends == 4 && telemetry.snapshot().submitted == 4 && telemetry.snapshot().accounted == 4 &&
        telemetry.snapshot().estimated_airtime_us == 760 && telemetry.snapshot().tx_errors == 0,
        "all packets accounted from their own bitrate estimates without fabricated confirmations");
}

// --cam-tx-ocb: Ethernet framing, shared GN/BTP/CAM payload, lifetime and the
// absence of any radiotap/802.11 manipulation on the OCB path.
void test_ocb_ethernet_frame() {
    using namespace std::chrono_literals;
    const std::array<std::uint8_t, 6> mac{0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
    cam::Position p;
    p.speed = 514; p.heading = 1234;
    const auto gn = cam::make_gn_packet(p, 123456, mac, 0x12345678);
    const auto eth = cam::make_ethernet_frame(p, 123456, mac, 0x12345678);
    const auto mon = cam::make_monitor_frame(p, 123456, mac, 7, 0x12345678);
    require(mon.bytes == cam::make_frame(p, 123456, mac, 7, 0x12345678), "monitor frame byte-identical to historical make_frame");
    require(mon.encapsulation == tx::Encapsulation::radiotap_ieee80211 && mon.gn_offset == 8 + 26 + 8,
        "monitor frame declares radiotap encapsulation and GN offset");
    require(eth.encapsulation == tx::Encapsulation::ethernet && eth.gn_offset == 14, "Ethernet frame declares its encapsulation");
    require(std::all_of(eth.bytes.begin(), eth.bytes.begin() + 6, [](auto b) { return b == 0xff; }), "broadcast destination MAC");
    require(std::equal(mac.begin(), mac.end(), eth.bytes.begin() + 6), "source MAC is the OCB interface MAC");
    require(eth.bytes[12] == 0x89 && eth.bytes[13] == 0x47, "EtherType 0x8947 in network byte order");
    require(eth.bytes.size() == 14 + gn.size() && std::equal(gn.begin(), gn.end(), eth.bytes.begin() + 14),
        "Ethernet payload is exactly the shared GN SHB + BTP-B + CAM packet: no radiotap, 802.11 or LLC/SNAP");
    require(std::equal(gn.begin(), gn.end(), mon.bytes.begin() + mon.gn_offset) && mon.bytes.size() == mon.gn_offset + gn.size(),
        "monitor frame carries the same GN/BTP/CAM bytes");
    require(eth.bytes[14] == 0x11 && eth.bytes[14 + 2] == 0x50 && eth.bytes[14 + 5] == 0x50 &&
            eth.bytes[14 + 6] == cam::traffic_class, "GN Basic/Common SHB header with 1000 ms lifetime and TC2");
    require(std::equal(mac.begin(), mac.end(), eth.bytes.begin() + 14 + 14), "GN address MID is the OCB MAC");
    require(eth.bytes[14 + 40] == 0x07 && eth.bytes[14 + 41] == 0xd1, "BTP-B destination port 2001");
    CAM_t* decoded = nullptr;
    const auto cam_at = 14 + cam::gn_btp_header_bytes;
    require(uper_decode_complete(nullptr, &asn_DEF_CAM, reinterpret_cast<void**>(&decoded),
        eth.bytes.data() + cam_at, eth.bytes.size() - cam_at).code == RC_OK && decoded &&
        decoded->header.stationID == 123456, "UPER CAM decodes from the Ethernet frame");
    ASN_STRUCT_FREE(asn_DEF_CAM, decoded);

    // OCB path: radiotap/802.11 operations are refused, bytes untouched.
    auto untouched = eth;
    bool rate = false, sequence = false, rt = false;
    try { cam::set_legacy_rate(untouched, 12); } catch (const std::logic_error&) { rate = true; }
    try { cam::set_ieee80211_sequence(untouched, 1); } catch (const std::logic_error&) { sequence = true; }
    try { cam::radiotap_legacy_rate(untouched); } catch (const std::logic_error&) { rt = true; }
    require(rate && sequence && rt && untouched.bytes == eth.bytes, "OCB frame never receives radiotap RATE or 802.11 sequence");
    // Encapsulation is declared, not detected: mismatched bytes are rejected.
    tx::Frame lying{tx::Encapsulation::ethernet, mon.bytes, mon.gn_offset};
    require(!cam::valid_layout(lying), "radiotap bytes declared as Ethernet are rejected");
    tx::Frame lying_monitor{tx::Encapsulation::radiotap_ieee80211, eth.bytes, eth.gn_offset};
    require(!cam::valid_layout(lying_monitor), "Ethernet bytes declared as radiotap are rejected");

    // Airtime: same PSDU as the monitor frame, never the Ethernet length.
    require(cam::estimated_psdu_bytes(eth) == 26 + 8 + gn.size() + 4, "OCB PSDU = QoS header + LLC/SNAP + GN + FCS");
    require(cam::estimated_psdu_bytes(eth) != eth.bytes.size() + 4, "Ethernet length is not used as radio length");
    for (int r : {6, 12, 24})
        require(cam::estimate_airtime_us(eth, r) == cam::estimate_airtime_us(mon.bytes, r) &&
                cam::estimate_airtime_us(eth, r) == cam::estimate_airtime_us(mon, r),
            "OCB and monitor estimates agree for the same CAM");
    require(cam::estimate_airtime_us(eth, 6) >= cam::ofdm_airtime_us(eth.bytes.size() + 4, 6),
        "OCB estimate includes 802.11 + LLC/SNAP overhead beyond the Ethernet header");
    cam::Options options;
    require(options.transport == cam::Transport::monitor_radiotap && !options.ocb_airtime_uses_dcc_rate &&
            cam::ocb_airtime_rate(options, 24) == 6, "default OCB airtime model uses the 6 Mb/s worst-case rate");
    options.ocb_airtime_uses_dcc_rate = true;
    require(cam::ocb_airtime_rate(options, 24) == 24, "explicit dcc option models the requested multicast rate");
    require(cam::socket_priority(0) == 256 && cam::socket_priority(3) == 259 && cam::socket_priority(7) == 263,
        "SO_PRIORITY uses cfg80211's explicit 802.1D range 256..263");
    bool bad_priority = false;
    try { cam::socket_priority(8); } catch (const std::invalid_argument&) { bad_priority = true; }
    require(bad_priority, "invalid SO_PRIORITY user priority rejected");

    // DCC-NET decoration honours the declared encapsulation.
    auto net_eth = eth;
    dccnet::write_extension(net_eth, 0.5, 0.75, 23);
    for (std::size_t i = 0; i < eth.bytes.size(); ++i)
        if (i < 14 + 36 || i > 14 + 39) require(net_eth.bytes[i] == eth.bytes[i], "DCC-MCO patch preserves Ethernet frame");
    require(net_eth.bytes[14 + 36] == 127 && net_eth.bytes[14 + 37] == 191 && net_eth.bytes[14 + 38] == (23 << 3),
        "DCC-MCO written at the Ethernet GN offset");
    auto net_mon = mon;
    cam::set_legacy_rate(net_mon, 12);
    auto legacy = net_mon.bytes;
    dccnet::write_extension(net_mon, 0.5, 0.75, 23);
    dccnet::write_extension(legacy, 0.5, 0.75, 23);
    require(net_mon.bytes == legacy && net_mon.gn_offset == 9 + 34, "monitor Frame decoration equals historical path after RATE insertion");
    auto broken = eth;
    broken.bytes[13] = 0x00;
    bool rejected = false;
    try { dccnet::write_extension(broken, 0.5, 0.75, 23); } catch (const std::invalid_argument&) { rejected = true; }
    require(rejected, "DCC-NET refuses an Ethernet frame without EtherType 0x8947");

    // Generation buffer: GN lifetime updated in both transports; sequence only on monitor.
    const cam::GenerationBuffer::Clock::time_point start{};
    cam::GenerationBuffer ocb(4316, mac, 6, false, nullptr, tx::Encapsulation::ethernet);
    require(ocb.encapsulation() == tx::Encapsulation::ethernet && ocb.generate(p, start, 100000, 100), "OCB generation");
    auto packet = *ocb.latest(start);
    require(packet.frame.encapsulation == tx::Encapsulation::ethernet && packet.frame.bytes[12] == 0x89, "OCB buffer builds Ethernet");
    const auto before = packet.frame.bytes;
    require(packet.prepare_for_tx(start + 250ms) && packet.frame.bytes[14 + 2] == (15 << 2), "OCB GN lifetime reflects queue age");
    for (std::size_t i = 0; i < before.size(); ++i)
        if (i != 14 + 2) require(packet.frame.bytes[i] == before[i], "OCB TX preparation only changes the GN lifetime");
    require(packet.prepare_for_tx(start + 950ms) && packet.frame.bytes[16] == 4, "OCB last representable lifetime");
    require(!packet.prepare_for_tx(start + 951ms), "OCB near-expired CAM not sent");
    bool misuse = false;
    try { packet.prepare_for_tx(start, 3); } catch (const std::logic_error&) { misuse = true; }
    require(misuse, "OCB path refuses an application 802.11 sequence number");
    cam::GenerationBuffer monitor(4316, mac);
    require(monitor.generate(p, start, 100000, 100), "monitor generation");
    auto monitor_packet = *monitor.latest(start);
    misuse = false;
    try { monitor_packet.prepare_for_tx(start); } catch (const std::logic_error&) { misuse = true; }
    require(misuse, "monitor path requires an 802.11 sequence number");
    require(monitor_packet.prepare_for_tx(start + 250ms, 9) &&
            monitor_packet.frame.bytes[monitor_packet.frame.gn_offset + 2] == (15 << 2) &&
            monitor_packet.frame.bytes[30] == 0x90, "monitor lifetime and sequence via declared offsets");
}
} // namespace
int main() {
    test_its_clock();
    test_gn_speed_mapping();
    test_position(); test_encoding(); test_admission(); test_generation_timing();
    test_bounded_driver_enqueue(); test_driver_enqueue_recovery_and_expiry();
    test_generation_policy(); test_generation_buffer(); test_low_frequency_encoding();
    test_generation_during_driver_enqueue();
    test_concise_history_in_cam();
    test_forced_generation();
    test_cam_telemetry();
    test_airtime_estimation();
    test_ocb_ethernet_frame();
    std::cout << "CAM tests passed\n";
}
