#include "radio/CBRReader.h"
#include "radio/rate_manager.h"
#include "common/its_time.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <thread>
#include <unistd.h>

namespace {
void require(bool condition, const char* message) {
    if (!condition) { std::cerr << "FAILED: " << message << '\n'; std::exit(1); }
}

void survey(CBRReader& reader, std::optional<std::uint64_t> active, std::optional<std::uint64_t> busy,
    bool truncated_busy = false, unsigned frequency = 5900) {
    std::unique_ptr<nl_msg, decltype(&nlmsg_free)> message(nlmsg_alloc(), nlmsg_free);
    require(bool(message), "allocate synthetic survey");
    require(genlmsg_put(message.get(), 0, 0, 1, 0, 0, NL80211_CMD_NEW_SURVEY_RESULTS, 0), "survey generic header");
    auto* nested = nla_nest_start(message.get(), NL80211_ATTR_SURVEY_INFO);
    require(nested && nla_put_flag(message.get(), NL80211_SURVEY_INFO_IN_USE) == 0 &&
        nla_put_u32(message.get(), NL80211_SURVEY_INFO_FREQUENCY, frequency) == 0, "survey metadata");
    if (active) require(nla_put_u64(message.get(), NL80211_SURVEY_INFO_CHANNEL_TIME, *active) == 0, "active counter");
    if (truncated_busy) {
        require(nla_put_u8(message.get(), NL80211_SURVEY_INFO_CHANNEL_TIME_BUSY, 0) == 0, "malformed short counter");
    } else if (busy) require(nla_put_u64(message.get(), NL80211_SURVEY_INFO_CHANNEL_TIME_BUSY, *busy) == 0, "busy counter");
    nla_nest_end(message.get(), nested);
    cbr_handler(message.get(), &reader);
}

void test_survey_validation() {
    CBRReader reader;
    reader.setupCBRReader(false, "unused");
    survey(reader, 100, 50);
    require(reader.get_current_cbr() < 0, "first counters only prime baseline");
    survey(reader, 200, 100);
    require(std::abs(reader.get_current_cbr() - 0.5f) < 1e-6, "CBR independent of optional RX/TX counters");
    survey(reader, 300, {});
    require(reader.get_current_cbr() < 0, "missing busy time never becomes CBR zero");
    survey(reader, 400, 200);
    require(reader.get_current_cbr() < 0, "first complete survey after missing field reprimes");
    survey(reader, 500, 250);
    require(reader.get_current_cbr() == 0.5f, "complete consecutive surveys recover");
    survey(reader, {}, 300);
    require(reader.get_current_cbr() < 0, "missing active time invalidates");
    survey(reader, 600, 300);
    survey(reader, 700, {}, true);
    require(reader.get_current_cbr() < 0, "truncated busy attribute rejected without out-of-bounds read");
    survey(reader, 800, 400);
    survey(reader, 900, 550);
    require(reader.get_current_cbr() < 0, "busy delta exceeding active delta rejected instead of clamped");
    survey(reader, 1000, 600);
    survey(reader, 1100, 650);
    require(reader.get_current_cbr() == 0.5f, "valid data recovers after impossible delta");
    survey(reader, 100, 50);
    require(reader.get_current_cbr() < 0, "counter reset invalidates");
    survey(reader, 200, 100);
    survey(reader, 300, 150);
    require(reader.get_current_cbr() == 0.5f, "counter reset recovery");
    survey(reader, 400, 200, false, 5890);
    require(reader.get_current_cbr() < 0, "channel change starts a new measurement baseline");
}

std::string fixture(const std::string& name) {
    std::ifstream input("tests/fixtures/" + name);
    require(bool(input), "HTT fixture available (run from the repository root)");
    std::ostringstream text; text << input.rdbuf();
    return text.str();
}

// End to end through the HTT worker: debugfs files are emulated by regular files
// and the interface frequency is injected. The read path must never block.
void test_htt_backend() {
    namespace fs = std::filesystem;
    using namespace std::chrono_literals;
    const fs::path dir = fs::temp_directory_path() / ("dcc-htt-reader-" + std::to_string(getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    auto stats = [&](const std::string& text) { std::ofstream(dir / "htt_stats") << text; };
    std::ofstream(dir / "htt_stats_type") << "0";
    stats("");

    std::atomic<unsigned> frequency{5900};
    CBRReader reader;
    reader.set_htt_frequency_source([&]() -> std::optional<unsigned> { return frequency.load(); });
    // Interface absent: the override cannot be verified against PCI/PHY, only accepted with a note.
    reader.setupHttCBRReader(false, "dcc-test-absent", dir.string());
    require(reader.get_cbr_backend() == CbrSourceOptions::Backend::htt, "HTT backend selected");
    require(fs::path(reader.get_htt_debugfs_path()) == fs::canonical(dir), "override path used");

    auto read = [&] {
        const auto started = std::chrono::steady_clock::now();
        reader.wrapper_start_reading_cbr();
        require(std::chrono::steady_clock::now() - started < 5ms, "HTT read never waits for debugfs");
        return reader.get_current_cbr();
    };
    auto unavailable = [&] {
        return reader.get_current_cbr() < 0 && reader.get_current_busy_time() < 0 &&
            reader.get_current_tx_time() < 0 && reader.get_current_rx_time() < 0;
    };
    // Each read consumes the previous request's result and triggers the next.
    // Inputs change only while no request is pending (worker settled).
    const auto settle = 80ms; // > request + 25 ms duplicate retry; < 150 ms result age.
    auto step = [&](const std::string& name, unsigned mhz) {
        frequency = mhz;
        stats(name.size() > 4 && name.compare(name.size() - 4, 4, ".txt") == 0 ? fixture(name) : name);
        read();                                 // Trigger a request on these inputs.
        std::this_thread::sleep_for(settle);
        const float value = read();             // Its result (and a follow-up request).
        std::this_thread::sleep_for(settle);
        return value;
    };
    const std::string a = "htt_cca_type19_a.txt", b = "htt_cca_type19_b.txt",
        c = "htt_cca_type19_c.txt", d = "htt_cca_type19_d.txt";

    require(read() < 0 && unavailable(), "first read has no result yet");
    std::this_thread::sleep_for(settle);
    require(step(a, 5900) < 0 && unavailable(), "priming snapshot never yields a CBR");
    require(std::abs(step(b, 5900) - 40000.0f / 100020.0f) < 1e-6f, "newest native 100 ms window, no delta");
    require(std::abs(reader.get_current_busy_time() - 40.0f) < 1e-4f &&
        std::abs(reader.get_current_tx_time() - 1.5f) < 1e-4f &&
        std::abs(reader.get_current_rx_time() - 37.0f) < 1e-4f, "busy/TX/RX in milliseconds");
    require(step(b, 5900) < 0 && unavailable(), "duplicate window not reused as a new measurement");
    require(std::abs(step(c, 5900) - 10500.0f / 99950.0f) < 1e-6f, "newest window after a lost window");

    // A request seeing the same output retries after 25 ms: a window completed
    // in between is delivered instead of a duplicate.
    read();
    stats(fixture(d));
    std::this_thread::sleep_for(settle);
    require(std::abs(read() - 0.22f) < 1e-6f, "duplicate retry picks up the next window");
    std::this_thread::sleep_for(settle);

    require(step(b, 5910) < 0 && unavailable(), "chan_num not matching the interface frequency rejected");
    require(step(a, 5900) < 0, "channel change restarts priming");
    require(step(b, 5900) >= 0, "valid again after the channel is restored");

    stats(fixture(c));
    read();                                     // Triggers B->C: a valid result...
    std::this_thread::sleep_for(200ms);         // ...that ages beyond 150 ms.
    require(read() < 0 && unavailable(), "valid result older than 150 ms discarded as stale");
    std::this_thread::sleep_for(settle);

    require(step("garbage", 5900) < 0 && unavailable(), "unparsable output is unavailable, never CBR 0");

    reader.setupCBRReader(false, "unused");
    require(reader.get_cbr_backend() == CbrSourceOptions::Backend::survey, "survey backend selectable again");
    fs::remove_all(dir);
    bool threw = false;
    try { reader.setupHttCBRReader(false, "dcc-test-absent", dir.string()); } catch (const std::exception&) { threw = true; }
    require(threw, "missing debugfs path fails setup (no silent fallback)");
    threw = false;
    try { reader.setupHttCBRReader(false, "dcc-test-absent"); } catch (const std::exception&) { threw = true; }
    require(threw, "automatic detection failure fails setup");
}

void test_rate_failure() {
    RateManager rate;
    require(!rate.set_fixed_rate_netlink(12), "uninitialized rate manager reports failure");
    rate.setup_rate_manager("dcc-test-absent");
    require(!rate.set_fixed_rate_netlink(12), "nonexistent interface cannot appear successfully configured");
    require(!rate.set_fixed_rate_netlink(999), "invalid rate rejected");
}

void test_common_clocks() {
    const auto before = its::now_ms();
    const auto gn = get_timestamp_ms_gn();
    const auto cam = get_timestamp_ms_cam();
    const auto cpm = get_timestamp_ms_cpm();
    const auto after = its::now_ms();
    const auto near = [&](std::uint64_t value, std::uint64_t mask) {
        return ((value - (before & mask)) & mask) <= after - before;
    };
    require(near(gn, 0xffffffffULL) && near(cam, 0xffffULL) && near(cpm, (1ULL << 42) - 1),
        "legacy GN/CAM/CPM clocks use the same ITS epoch and leap second conversion");
}
} // namespace

int main() {
    test_survey_validation(); test_htt_backend(); test_rate_failure(); test_common_clocks();
    std::cout << "Linux Netlink validation tests passed\n";
}
