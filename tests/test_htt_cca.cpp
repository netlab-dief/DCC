// Hardware-independent tests of the ath11k HTT type 19 (PDEV CCA) backend:
// parser, validation, history continuity, channel check, debugfs I/O against
// regular files and debugfs path resolution against a fake sysfs/debugfs tree.
#include "radio/htt_cca.h"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace {
namespace fs = std::filesystem;
using Kind = htt::CcaHistoryTracker::Update::Kind;

void require(bool condition, const std::string& message) {
    if (!condition) { std::cerr << "FAILED: " << message << '\n'; std::exit(1); }
}

std::string fixture(const std::string& name) {
    for (const auto& directory : {fs::path("tests/fixtures"), fs::path(__FILE__).parent_path() / "fixtures"}) {
        std::ifstream input(directory / name);
        if (input) { std::ostringstream text; text << input.rdbuf(); return text.str(); }
    }
    require(false, "fixture " + name + " not found");
    return {};
}

std::string replace(std::string text, const std::string& from, const std::string& to) {
    const auto position = text.find(from);
    require(position != std::string::npos, "fixture edit anchor '" + from + "'");
    return text.replace(position, from.size(), to);
}

const htt::CcaBlock& block100(const htt::ParseResult& parsed) {
    const auto selection = htt::select_block(parsed.blocks);
    require(selection.block != nullptr, "100 ms block selected: " + selection.error);
    return *selection.block;
}

struct TempDir {
    fs::path path = fs::temp_directory_path() / ("dcc-htt-test-" + std::to_string(getpid()));
    TempDir() { fs::remove_all(path); fs::create_directories(path); }
    ~TempDir() { std::error_code ec; fs::permissions(path, fs::perms::owner_all, ec); fs::remove_all(path, ec); }
};

void write(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path) << text;
}

void test_parse_real_format() {
    const auto parsed = htt::parse_cca_stats(fixture("htt_cca_type19_a.txt"));
    require(parsed.ok(), "fixture parses: " + parsed.error);
    require(parsed.blocks.size() == 3, "three CCA blocks (1 s, 100 ms, cumulative)");
    require(parsed.blocks[0].collection_interval == htt::kInterval1s, "first block is 1000 ms");
    require(parsed.blocks[1].collection_interval == htt::kInterval100ms, "second block is 100 ms");
    require(parsed.blocks[2].collection_interval == htt::kIntervalCumulative, "third block is cumulative 0xFFFFFFFF");
    for (const auto& block : parsed.blocks) {
        require(block.chan_num == 180 && block.valid_bitmap == 0xff, "header fields");
        require(block.records.size() == block.num_records, "row count matches num_records");
    }
    require(parsed.blocks[2].records.size() == 1 && parsed.blocks[2].records[0].cnt == 1150000,
        "cumulative counters parsed");
    const auto& newest = block100(parsed).records.back();
    require(newest.tx_frame == 2100 && newest.rx_frame == 18500 && newest.rx_clear == 25000 &&
        newest.my_rx_frame == 300 && newest.cnt == 100000 && newest.med_rx_idle == 75000 &&
        newest.med_tx_idle_global == 74100 && newest.cca_obss == 1200, "column order of the last 100 ms row");
}

void test_window_values() {
    const auto parsed = htt::parse_cca_stats(fixture("htt_cca_type19_a.txt"));
    const auto& block = block100(parsed);
    const auto window = htt::evaluate_window(block, block.records.back());
    require(window.valid, "newest 100 ms window valid: " + window.error);
    require(std::abs(window.cbr - 0.25) < 1e-12, "CBR = rx_clear / cnt (no other counter summed)");
    require(std::abs(window.active_ms - 100.0) < 1e-9 && std::abs(window.busy_ms - 25.0) < 1e-9,
        "active/busy converted from us to ms");
    require(window.tx_ms && std::abs(*window.tx_ms - 2.1) < 1e-9, "TX ms from tx_frame");
    require(window.rx_ms && std::abs(*window.rx_ms - 18.5) < 1e-9, "RX ms from rx_frame");

    // 1 s and cumulative blocks are parsed but never chosen for the 100 ms CBR.
    require(htt::select_block(parsed.blocks, htt::kInterval1s).block == &parsed.blocks[0], "1 s block selectable");
    const auto& one_second = parsed.blocks[0];
    require(htt::evaluate_window(one_second, one_second.records.back()).valid, "1 s window bounds use its interval");
    const auto& cumulative = parsed.blocks[2];
    require(htt::evaluate_window(cumulative, cumulative.records[0]).valid, "cumulative block has no nominal bound");
}

void test_validation_rules() {
    htt::CcaBlock block;
    block.collection_interval = 100;
    block.valid_bitmap = 0xff;
    htt::CcaRecord record{1000, 2000, 30000, 0, 100000, 70000, 69000, 0};
    require(htt::evaluate_window(block, record).valid, "baseline record valid");

    auto r = record; r.cnt = 0; r.rx_clear = 0;
    require(!htt::evaluate_window(block, r).valid, "cnt = 0 rejected, never CBR 0");
    r = record; r.rx_clear = 100001;
    require(!htt::evaluate_window(block, r).valid, "rx_clear > cnt rejected, not clamped");
    r = record; r.rx_clear = r.cnt;
    require(htt::evaluate_window(block, r).valid && htt::evaluate_window(block, r).cbr == 1.0, "rx_clear == cnt is CBR 1");
    r = record; r.cnt = 89999; r.rx_clear = 0;
    require(!htt::evaluate_window(block, r).valid, "short window (< 90 ms) rejected");
    r.cnt = 110001;
    require(!htt::evaluate_window(block, r).valid, "long window (> 110 ms) rejected");
    r = record; r.rx_clear = 0;
    const auto idle = htt::evaluate_window(block, r);
    require(idle.valid && idle.cbr == 0.0, "a measured idle channel is a genuine CBR 0");

    auto b = block; b.valid_bitmap = 0xff & ~htt::kRxClear;
    require(!htt::evaluate_window(b, record).valid, "bitmap without rx_clear rejected");
    b.valid_bitmap = 0xff & ~htt::kUsecCnt;
    require(!htt::evaluate_window(b, record).valid, "bitmap without cnt rejected");
    b.valid_bitmap = htt::kRxClear | htt::kUsecCnt;
    const auto partial = htt::evaluate_window(b, record);
    require(partial.valid && !partial.tx_ms && !partial.rx_ms, "TX/RX unavailable when not flagged valid");
    b.valid_bitmap = 0x1ff;
    require(htt::evaluate_window(b, record).unknown_bitmap_bits == 0x100, "unknown bitmap bits reported");
    r = record; r.tx_frame = 100001;
    const auto bad_tx = htt::evaluate_window(block, r);
    require(bad_tx.valid && !bad_tx.tx_ms, "TX time exceeding cnt reported unavailable");
}

void test_parse_failures() {
    const auto text = fixture("htt_cca_type19_a.txt");
    // Truncated output (driver buffer limit / partial read): last rows missing.
    const auto cut = text.find("|      2141|");
    require(!htt::parse_cca_stats(text.substr(0, cut)).ok(), "missing rows detected as incomplete");
    require(!htt::parse_cca_stats(text.substr(0, cut + 20)).ok(), "row cut mid-line rejected");
    require(!htt::parse_cca_stats(replace(text, "|     100000|", "|     1000x0|")).ok(), "non-numeric counter");
    require(!htt::parse_cca_stats(replace(text, "|     100000|", "| 4294967296|")).ok(), "u32 overflow rejected");
    require(!htt::parse_cca_stats(replace(text, "|       1200|\n\nHTT", "|\n\nHTT")).ok(), "7-column row rejected");
    require(!htt::parse_cca_stats(replace(text, "num_records = 10\nvalid_cca_counters_bitmap = 0xff\ncollection_interval = 100\n",
        "num_records = 10\ncollection_interval = 100\n")).ok(), "missing bitmap rejected");
    require(!htt::parse_cca_stats(replace(text, "num_records = 10\nvalid_cca_counters_bitmap = 0xff\ncollection_interval = 100\n",
        "num_records = 11\nvalid_cca_counters_bitmap = 0xff\ncollection_interval = 100\n")).ok(), "fewer rows than num_records");
    require(!htt::parse_cca_stats(replace(text, "valid_cca_counters_bitmap = 0xff", "valid_cca_counters_bitmap = ff")).ok(),
        "bitmap must be hexadecimal 0x");
    require(!htt::parse_cca_stats(replace(text, "|  tx_frame|   rx_frame|", "|  rx_frame|   tx_frame|")).ok(),
        "unexpected column order rejected");
    require(!htt::parse_cca_stats("").ok(), "empty output rejected");
    require(!htt::parse_cca_stats("\nHTT_STATS_TX_PDEV_CMN_TLV:\nmac_id__word = 0\n").ok(),
        "output of another stats type (type changed by another process) rejected");
    require(!htt::parse_cca_stats(text.substr(text.find("HTT_PDEV_STATS_CCA_COUNTERS_TLV"))).ok(),
        "counter table without header rejected");
}

void test_block_selection() {
    const auto text = fixture("htt_cca_type19_a.txt");
    const auto second = text.find("\nHTT_PDEV_CCA_STATS_HIST_TLV:", 1);
    const auto third = text.find("\nHTT_PDEV_CCA_STATS_HIST_TLV:", second + 1);
    // Only 1 s + cumulative: no fallback to another interval.
    const auto no100 = htt::parse_cca_stats(text.substr(0, second) + text.substr(third));
    require(no100.ok() && !htt::select_block(no100.blocks).block, "no 100 ms block -> no measurement");
    const auto twice = htt::parse_cca_stats(text + text.substr(second, third - second));
    require(twice.ok() && !htt::select_block(twice.blocks).block, "ambiguous duplicate 100 ms blocks rejected");
    const auto empty = htt::parse_cca_stats("HTT_PDEV_CCA_STATS_HIST_TLV:\nchan_num = 180\nnum_records = 0\n"
        "valid_cca_counters_bitmap = 0xff\ncollection_interval = 100\n\nHTT_PDEV_STATS_CCA_COUNTERS_TLV:(in usec)\n"
        "|  tx_frame|   rx_frame|   rx_clear| my_rx_frame|        cnt| med_rx_idle| med_tx_idle_global|   cca_obss|\n");
    require(empty.ok() && !htt::select_block(empty.blocks).block, "zero-record 100 ms block rejected");
}

void test_history_continuity() {
    const auto a = htt::parse_cca_stats(fixture("htt_cca_type19_a.txt"));
    const auto b = htt::parse_cca_stats(fixture("htt_cca_type19_b.txt"));
    const auto c = htt::parse_cca_stats(fixture("htt_cca_type19_c.txt"));
    const auto& ra = block100(a).records; const auto& rb = block100(b).records; const auto& rc = block100(c).records;

    htt::CcaHistoryTracker tracker;
    require(tracker.update(ra).kind == Kind::primed, "first snapshot only primes (possibly stale data)");
    require(tracker.update(ra).kind == Kind::duplicate, "identical snapshot is a duplicate");
    auto u = tracker.update(rb);
    require(u.kind == Kind::advanced && u.new_windows == 1 && u.lost_windows() == 0, "one new window");
    require(tracker.order_confirmed(), "oldest->newest order confirmed by the shift direction");
    u = tracker.update(rc);
    require(u.kind == Kind::advanced && u.new_windows == 2 && u.lost_windows() == 1, "lost window detected");

    tracker = {};
    tracker.update(ra);
    u = tracker.update(rc);
    require(u.kind == Kind::advanced && u.new_windows == 3 && u.lost_windows() == 2, "two lost windows detected");

    // History still filling up after start: current = previous + new records.
    tracker = {};
    tracker.update({ra.begin(), ra.begin() + 4});
    u = tracker.update({ra.begin(), ra.begin() + 6});
    require(u.kind == Kind::advanced && u.new_windows == 2, "growing history");

    // Newest-first presentation would shift the other way: rejected.
    tracker = {};
    tracker.update({ra.rbegin(), ra.rend()});
    require(tracker.update({rb.rbegin(), rb.rend()}).kind == Kind::reversed, "reversed order detected");

    // No overlap: accepted only once the order has been confirmed.
    std::vector<htt::CcaRecord> unrelated(ra.size());
    for (std::size_t i = 0; i < unrelated.size(); ++i) unrelated[i].cnt = 100000 + static_cast<std::uint32_t>(i);
    tracker = {};
    tracker.update(ra);
    require(tracker.update(unrelated).kind == Kind::primed, "unconfirmed order + no overlap re-primes");
    tracker = {};
    tracker.update(ra); tracker.update(rb);
    require(tracker.update(unrelated).kind == Kind::unverified, "confirmed order + gap: newest accepted, continuity unknown");

    // Single-record history: duplicates are still detected; order is irrelevant.
    tracker = {};
    tracker.update({ra.back()});
    require(tracker.update({ra.back()}).kind == Kind::duplicate, "single-record duplicate");
    require(tracker.update({rb.back()}).kind == Kind::unverified, "single-record new value accepted");
}

void test_channel_mapping() {
    require(htt::frequency_to_channel(5900) == 180u && htt::frequency_to_channel(5860) == 172u, "5.9 GHz ITS channels");
    require(htt::frequency_to_channel(2412) == 1u && htt::frequency_to_channel(2484) == 14u, "2.4 GHz");
    require(htt::frequency_to_channel(5180) == 36u && htt::frequency_to_channel(5955) == 1u &&
        htt::frequency_to_channel(5935) == 2u, "5 and 6 GHz");
    require(!htt::frequency_to_channel(5902) && !htt::frequency_to_channel(0), "off-grid frequency");
    require(htt::channel_matches(180, 5900), "chan_num as IEEE channel");
    require(htt::channel_matches(5900, 5900), "chan_num as MHz");
    require(!htt::channel_matches(180, 5910) && !htt::channel_matches(182, 5900), "different channel rejected");
    require(!htt::channel_matches(1, 5955 + 5 * 36) && !htt::channel_matches(0, 5900), "no cross-band/zero match");
}

void test_fetch() {
    TempDir dir;
    write(dir.path / "htt_stats_type", "0\n");
    write(dir.path / "htt_stats", fixture("htt_cca_type19_b.txt"));
    const auto fetched = htt::fetch_cca_stats(dir.path.string());
    require(fetched.ok && fetched.text == fixture("htt_cca_type19_b.txt"), "fetch reads the whole output");
    std::ifstream type(dir.path / "htt_stats_type");
    std::string value; type >> value;
    require(value == "19", "type 19 written before every request");
    require(htt::read_stats_type(dir.path.string()) == 19u, "type readback");

    write(dir.path / "htt_stats", std::string(4096, 'x'));
    const auto big = htt::fetch_cca_stats(dir.path.string(), 1024);
    require(!big.ok && big.error_number == EFBIG, "oversized output bounded");

    fs::remove(dir.path / "htt_stats");
    const auto missing = htt::fetch_cca_stats(dir.path.string());
    require(!missing.ok && missing.error_number == ENOENT && missing.stage == "open htt_stats" &&
        htt::describe(missing).find("debugfs entry missing") != std::string::npos, "missing file diagnosed");
    if (geteuid() != 0) {
        write(dir.path / "htt_stats", "x");
        chmod((dir.path / "htt_stats").c_str(), 0);
        const auto denied = htt::fetch_cca_stats(dir.path.string());
        require(!denied.ok && denied.error_number == EACCES &&
            htt::describe(denied).find("insufficient permissions") != std::string::npos, "permission error diagnosed");
    }
}

// Fake /sys + /sys/kernel/debug tree mirroring ath11k_pci on 0000:01:00.0.
struct FakeTree {
    TempDir dir;
    fs::path sys = dir.path / "sys", debug = dir.path / "debug";
    FakeTree(const std::string& driver = "ath11k_pci") {
        const auto device = sys / "devices/pci0000:00/0000:00:00.0/0000:01:00.0";
        fs::create_directories(device / "ieee80211/phy0");
        fs::create_directories(sys / "bus/pci/drivers" / driver);
        fs::create_directory_symlink(sys / "bus/pci/drivers" / driver, device / "driver");
        fs::create_directories(sys / "class/net/wlp1s0");
        fs::create_directory_symlink(device, sys / "class/net/wlp1s0/device");
        fs::create_directories(sys / "class/net/wlp1s0/phy80211");
        write(sys / "class/net/wlp1s0/phy80211/name", "phy0\n");
        fs::create_directories(sys / "class/ieee80211/phy0");
        fs::create_directory_symlink(device, sys / "class/ieee80211/phy0/device");
        add_mac("pci-0000:01:00.0", "mac0");
    }
    fs::path add_mac(const std::string& soc, const std::string& mac) {
        const auto path = debug / "ath11k" / soc / mac;
        write(path / "htt_stats", "");
        write(path / "htt_stats_type", "0\n");
        return path;
    }
    void link_phy(const std::string& target) {
        fs::create_directories(debug / "ieee80211/phy0");
        fs::create_directory_symlink("../../ath11k/" + target, debug / "ieee80211/phy0/ath11k");
    }
    htt::DebugfsResolution resolve(const std::string& override_path = {}, const std::string& interface = "wlp1s0") {
        return htt::resolve_debugfs_path(interface, override_path, sys.string(), debug.string());
    }
};

void test_debugfs_resolution() {
    {
        FakeTree tree;
        const auto r = tree.resolve();
        require(r.ok() && fs::path(r.path) == fs::canonical(tree.debug / "ath11k/pci-0000:01:00.0/mac0") &&
            r.phy == "phy0" && r.pci_slot == "0000:01:00.0", "single pdev resolved: " + r.error);
    }
    {
        FakeTree tree;
        tree.add_mac("pci-0000:01:00.0", "mac1");
        require(!tree.resolve().ok(), "two pdevs and no PHY link: ambiguous");
        tree.link_phy("pci-0000:01:00.0/mac1");
        const auto r = tree.resolve();
        require(r.ok() && fs::path(r.path).filename() == "mac1", "PHY link selects the pdev: " + r.error);
    }
    {
        FakeTree tree;
        tree.add_mac("pci-0000:02:00.0", "mac0");
        tree.link_phy("pci-0000:02:00.0/mac0");
        require(!tree.resolve().ok(), "PHY link to another PCI device rejected");
    }
    {
        FakeTree tree("iwlwifi");
        require(!tree.resolve().ok(), "non-ath11k driver rejected");
    }
    {
        FakeTree tree;
        require(!tree.resolve({}, "absent0").ok(), "unknown interface rejected");
        fs::remove(tree.debug / "ath11k/pci-0000:01:00.0/mac0/htt_stats");
        require(!tree.resolve().ok(), "missing htt_stats rejected");
    }
    {
        FakeTree tree;
        const auto other = tree.add_mac("pci-0000:02:00.0", "mac0");
        require(!tree.resolve(other.string()).ok(), "override on another PCI device rejected");
        const auto own = tree.resolve((tree.debug / "ath11k/pci-0000:01:00.0/mac0").string());
        require(own.ok(), "matching override accepted: " + own.error);
        const auto unverifiable = tree.resolve(other.string(), "absent0");
        require(unverifiable.ok() && !unverifiable.notes.empty(), "unverifiable override accepted with a note");
        require(!tree.resolve((tree.dir.path / "nowhere").string()).ok(), "nonexistent override rejected");
    }
}
} // namespace

int main() {
    test_parse_real_format();
    test_window_values();
    test_validation_rules();
    test_parse_failures();
    test_block_selection();
    test_history_continuity();
    test_channel_mapping();
    test_fetch();
    test_debugfs_resolution();
    std::cout << "HTT CCA backend tests passed\n";
}
