#pragma once

// Portable (no Netlink) support for the ath11k HTT extended stats type 19
// (ATH11K_DBG_HTT_EXT_STATS_PDEV_CCA_STATS) exposed through debugfs.
//
// Text format, from drivers/net/wireless/ath/ath11k/debugfs_htt_stats.c (v6.1,
// confirmed against the format strings of the installed ath11k.ko):
//
//   HTT_PDEV_CCA_STATS_HIST_TLV:
//   chan_num = %u
//   num_records = %u
//   valid_cca_counters_bitmap = 0x%x
//   collection_interval = %u
//
//   HTT_PDEV_STATS_CCA_COUNTERS_TLV:(in usec)
//   |  tx_frame|   rx_frame|   rx_clear| my_rx_frame|        cnt| med_rx_idle| med_tx_idle_global|   cca_obss|
//   |%10u| %10u| %10u| %11u| %10u| %11u| %18u| %10u|      (one row per record)
//
// debugfs_htt_stats.h documents that record [0] is the oldest and [N-1] the most
// recent. Records carry no timestamp; CcaHistoryTracker checks that ordering
// against successive snapshots instead of assuming it.

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace htt {

constexpr unsigned kCcaStatsType = 19; // ATH11K_DBG_HTT_EXT_STATS_PDEV_CCA_STATS

constexpr std::uint32_t kInterval100ms = 100;
constexpr std::uint32_t kInterval1s = 1000;
constexpr std::uint32_t kIntervalCumulative = 0xFFFFFFFFu;

// valid_cca_counters_bitmap, verbatim from debugfs_htt_stats.h (HTT_PDEV_CCA_STATS_*_INFO_PRESENT).
enum CounterBit : std::uint32_t {
    kTxFrame = 0x1,
    kRxFrame = 0x2,
    kRxClear = 0x4,
    kMyRxFrame = 0x8,
    kUsecCnt = 0x10,
    kMedRxIdle = 0x20,
    kMedTxIdleGlobal = 0x40,
    kCcaObss = 0x80,
};
constexpr std::uint32_t kKnownCounterBits = 0xFF;
constexpr std::uint32_t kRequiredForCbr = kRxClear | kUsecCnt;

// One htt_pdev_stats_cca_counters_tlv; all values in microseconds.
struct CcaRecord {
    std::uint32_t tx_frame = 0, rx_frame = 0, rx_clear = 0, my_rx_frame = 0;
    std::uint32_t cnt = 0, med_rx_idle = 0, med_tx_idle_global = 0, cca_obss = 0;
    bool operator==(const CcaRecord& other) const;
    bool operator!=(const CcaRecord& other) const { return !(*this == other); }
};

// One htt_pdev_cca_stats_hist_v1_tlv with its records, in printed order.
struct CcaBlock {
    std::uint32_t chan_num = 0, num_records = 0, valid_bitmap = 0, collection_interval = 0;
    std::vector<CcaRecord> records;
};

struct ParseResult {
    std::vector<CcaBlock> blocks;
    std::string error; // Empty on success.
    bool ok() const { return error.empty(); }
};

// Strict parser: any malformed or truncated CCA block fails the whole snapshot,
// so a partial output never becomes a measurement. Unrelated lines are ignored.
ParseResult parse_cca_stats(std::string_view text);

// Exactly one block with the requested collection_interval must be present.
// No fallback to another interval: a 1 s or cumulative window is never relabelled.
struct Selection {
    const CcaBlock* block = nullptr;
    std::string error;
};
Selection select_block(const std::vector<CcaBlock>& blocks, std::uint32_t interval = kInterval100ms);

// Validated measurement for one record. Times in milliseconds (survey units).
struct CcaWindow {
    bool valid = false;
    std::string error;
    double cbr = -1;       // rx_clear / cnt, fraction 0..1
    double active_ms = -1; // cnt
    double busy_ms = -1;   // rx_clear
    std::optional<double> tx_ms, rx_ms; // tx_frame, rx_frame when flagged valid and <= cnt
    std::uint32_t unknown_bitmap_bits = 0;
};

// Project acquisition policy, mirroring CbrSampler's 90..110 ms acceptance for a
// nominal 100 ms window: cnt must lie within +/-10 % of collection_interval.
constexpr double kWindowTolerance = 0.10;
CcaWindow evaluate_window(const CcaBlock& block, const CcaRecord& record);

// Continuity of the 100 ms history between successive snapshots. Without
// per-record timestamps, the only evidence is the overlap between snapshots:
// with oldest->newest order, the previous snapshot's tail reappears as the
// current snapshot's head, shifted by the number of newly completed windows.
class CcaHistoryTracker {
public:
    struct Update {
        enum class Kind {
            primed,     // No usable reference yet; snapshot stored, nothing delivered.
            duplicate,  // Identical history: no new window completed since the last snapshot.
            advanced,   // Overlap found; new_windows newly completed windows (>= 1).
            unverified, // No overlap (gap longer than the history, or reset); newest accepted.
            reversed,   // Overlap only consistent with newest-first order: rejected.
        } kind = Kind::primed;
        std::uint32_t new_windows = 0; // 0 means unknown (unverified) or none.
        bool accepted() const { return kind == Kind::advanced || kind == Kind::unverified; }
        std::uint32_t lost_windows() const { return kind == Kind::advanced ? new_windows - 1 : 0; }
    };
    Update update(const std::vector<CcaRecord>& current);
    void reset() { previous_.clear(); }
    bool order_confirmed() const { return order_confirmed_; }
private:
    std::vector<CcaRecord> previous_;
    bool order_confirmed_ = false;
};
const char* to_string(CcaHistoryTracker::Update::Kind kind);

// IEEE 802.11 channel number for a centre frequency (cfg80211 mapping), or none.
std::optional<unsigned> frequency_to_channel(unsigned frequency_mhz);
// chan_num semantics are not documented by the HTT headers: accept the IEEE
// channel number of the interface frequency or the frequency itself in MHz.
bool channel_matches(std::uint32_t chan_num, unsigned frequency_mhz);

// One acquisition: write the type to htt_stats_type, then open/read/close
// htt_stats (the driver sends the firmware request inside open()).
struct FetchResult {
    bool ok = false;
    std::string stage;  // Failing operation, e.g. "open htt_stats".
    int error_number = 0;
    std::string text;
    std::chrono::steady_clock::duration latency{}; // Write + firmware request + read.
};
FetchResult fetch_cca_stats(const std::string& directory, std::size_t max_bytes = 1u << 20);
std::string describe(const FetchResult& result);
std::optional<unsigned> read_stats_type(const std::string& directory);

// Debugfs directory for an interface: interface -> PHY -> PCI device -> ath11k
// soc directory -> macN. Roots are parameters so tests can use a fake tree.
struct DebugfsResolution {
    std::string path, error;
    std::string phy, pci_slot, driver;
    std::vector<std::string> notes;
    bool ok() const { return error.empty(); }
};
DebugfsResolution resolve_debugfs_path(const std::string& interface,
    const std::string& override_path = {}, const std::string& sysfs_root = "/sys",
    const std::string& debugfs_root = "/sys/kernel/debug");

} // namespace htt
