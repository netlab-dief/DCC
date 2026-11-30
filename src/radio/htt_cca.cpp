#include "radio/htt_cca.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unistd.h>

namespace htt {
namespace {
namespace fs = std::filesystem;

constexpr std::string_view kHistTitle = "HTT_PDEV_CCA_STATS_HIST_TLV:";
constexpr std::string_view kCountersTitle = "HTT_PDEV_STATS_CCA_COUNTERS_TLV:(in usec)";
constexpr const char* kColumns[] = {"tx_frame", "rx_frame", "rx_clear", "my_rx_frame",
    "cnt", "med_rx_idle", "med_tx_idle_global", "cca_obss"};

std::string_view trim(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r");
    if (first == std::string_view::npos) return {};
    const auto last = text.find_last_not_of(" \t\r");
    return text.substr(first, last - first + 1);
}

std::optional<std::uint32_t> parse_u32(std::string_view text, int base = 10) {
    text = trim(text);
    if (base == 16) {
        if (text.size() < 3 || text[0] != '0' || (text[1] != 'x' && text[1] != 'X')) return {};
        text.remove_prefix(2);
    }
    if (text.empty() || text.size() > 10) return {};
    std::uint64_t value = 0;
    for (const char c : text) {
        int digit;
        if (c >= '0' && c <= '9') digit = c - '0';
        else if (base == 16 && c >= 'a' && c <= 'f') digit = c - 'a' + 10;
        else if (base == 16 && c >= 'A' && c <= 'F') digit = c - 'A' + 10;
        else return {};
        value = value * base + digit;
        if (value > 0xFFFFFFFFull) return {};
    }
    return static_cast<std::uint32_t>(value);
}

// "|a| b| ...|" -> trimmed cells; nullopt when the line is not a table row.
std::optional<std::vector<std::string_view>> split_row(std::string_view line) {
    if (line.size() < 2 || line.front() != '|' || line.back() != '|') return {};
    std::vector<std::string_view> cells;
    line = line.substr(1, line.size() - 2);
    std::size_t start = 0;
    while (true) {
        const auto bar = line.find('|', start);
        cells.push_back(trim(line.substr(start, bar == std::string_view::npos ? bar : bar - start)));
        if (bar == std::string_view::npos) break;
        start = bar + 1;
    }
    return cells;
}

std::string block_name(std::size_t index) { return "CCA block #" + std::to_string(index + 1); }

std::string interval_name(std::uint32_t interval) {
    return interval == kIntervalCumulative ? std::string("cumulative") : std::to_string(interval) + " ms";
}

std::string errno_text(int error_number) {
    return std::string(std::strerror(error_number)) + " (errno " + std::to_string(error_number) + ")";
}
} // namespace

bool CcaRecord::operator==(const CcaRecord& o) const {
    return tx_frame == o.tx_frame && rx_frame == o.rx_frame && rx_clear == o.rx_clear &&
        my_rx_frame == o.my_rx_frame && cnt == o.cnt && med_rx_idle == o.med_rx_idle &&
        med_tx_idle_global == o.med_tx_idle_global && cca_obss == o.cca_obss;
}

ParseResult parse_cca_stats(std::string_view text) {
    ParseResult result;
    enum class State { outside, fields, header, rows } state = State::outside;
    bool have_chan = false, have_records = false, have_bitmap = false, have_interval = false;
    auto fail = [&](std::string message) {
        result.blocks.clear();
        result.error = std::move(message);
        return result;
    };
    auto finish = [&]() -> bool {
        if (state == State::outside) return true;
        const auto index = result.blocks.size() - 1;
        const auto& block = result.blocks.back();
        if (state != State::rows) {
            result.error = block_name(index) + " truncated before its counter table";
            return false;
        }
        if (block.records.size() != block.num_records) {
            result.error = block_name(index) + " incomplete: " + std::to_string(block.records.size()) +
                " of " + std::to_string(block.num_records) + " records";
            return false;
        }
        state = State::outside;
        return true;
    };

    std::size_t position = 0;
    while (position <= text.size()) {
        const auto newline = text.find('\n', position);
        const auto raw = text.substr(position, newline == std::string_view::npos ? newline : newline - position);
        position = newline == std::string_view::npos ? text.size() + 1 : newline + 1;
        const auto line = trim(raw);

        if (line == kHistTitle) {
            if (!finish()) return fail(result.error);
            result.blocks.emplace_back();
            have_chan = have_records = have_bitmap = have_interval = false;
            state = State::fields;
            continue;
        }
        if (line == kCountersTitle && state != State::fields)
            return fail("CCA counter table without HTT_PDEV_CCA_STATS_HIST_TLV header");

        if (state == State::outside) continue; // Other TLVs (if any) are not part of this backend.
        auto& block = result.blocks.back(); // Non-outside states always own a block.
        const auto index = result.blocks.size() - 1;
        switch (state) {
        case State::outside:
            break;
        case State::fields: {
            if (line.empty()) break;
            if (line == kCountersTitle) {
                if (!have_chan || !have_records || !have_bitmap || !have_interval)
                    return fail(block_name(index) + " is missing chan_num/num_records/"
                        "valid_cca_counters_bitmap/collection_interval");
                state = State::header;
                break;
            }
            const auto equals = line.find('=');
            if (equals == std::string_view::npos)
                return fail(block_name(index) + ": unexpected line '" + std::string(line) + "'");
            const auto key = trim(line.substr(0, equals));
            const auto value = line.substr(equals + 1);
            std::optional<std::uint32_t> number;
            if (key == "valid_cca_counters_bitmap") number = parse_u32(value, 16);
            else number = parse_u32(value);
            if (!number) return fail(block_name(index) + ": invalid value for " + std::string(key));
            if (key == "chan_num") { block.chan_num = *number; have_chan = true; }
            else if (key == "num_records") { block.num_records = *number; have_records = true; }
            else if (key == "valid_cca_counters_bitmap") { block.valid_bitmap = *number; have_bitmap = true; }
            else if (key == "collection_interval") { block.collection_interval = *number; have_interval = true; }
            else return fail(block_name(index) + ": unknown field " + std::string(key));
            break;
        }
        case State::header: {
            const auto cells = split_row(line);
            if (!cells || cells->size() != std::size(kColumns))
                return fail(block_name(index) + ": missing or malformed counter column header");
            for (std::size_t i = 0; i < std::size(kColumns); ++i)
                if ((*cells)[i] != kColumns[i])
                    return fail(block_name(index) + ": unexpected counter column '" +
                        std::string((*cells)[i]) + "' (expected " + kColumns[i] + ")");
            state = State::rows;
            break;
        }
        case State::rows: {
            if (line.empty() || line.front() != '|') {
                if (!finish()) return fail(result.error);
                break;
            }
            const auto cells = split_row(line);
            if (!cells || cells->size() != std::size(kColumns))
                return fail(block_name(index) + ": malformed or truncated counter row");
            std::uint32_t values[std::size(kColumns)];
            for (std::size_t i = 0; i < std::size(kColumns); ++i) {
                const auto value = parse_u32((*cells)[i]);
                if (!value) return fail(block_name(index) + ": invalid " + kColumns[i] + " counter");
                values[i] = *value;
            }
            if (block.records.size() >= block.num_records)
                return fail(block_name(index) + ": more rows than num_records");
            block.records.push_back({values[0], values[1], values[2], values[3],
                values[4], values[5], values[6], values[7]});
            break;
        }
        }
    }
    if (!finish()) return fail(result.error);
    if (result.blocks.empty())
        return fail("no HTT_PDEV_CCA_STATS_HIST_TLV in output (htt_stats_type is not 19?)");
    return result;
}

Selection select_block(const std::vector<CcaBlock>& blocks, std::uint32_t interval) {
    Selection selection;
    std::string available;
    for (const auto& block : blocks) {
        if (!available.empty()) available += ", ";
        available += interval_name(block.collection_interval);
        if (block.collection_interval != interval) continue;
        if (selection.block) {
            selection.block = nullptr;
            selection.error = "more than one " + interval_name(interval) + " CCA block";
            return selection;
        }
        selection.block = &block;
    }
    if (!selection.block)
        selection.error = "no " + interval_name(interval) + " CCA block (available: " +
            (available.empty() ? std::string("none") : available) + ")";
    else if (selection.block->records.empty()) {
        selection.block = nullptr;
        selection.error = interval_name(interval) + " CCA block has no records";
    }
    return selection;
}

CcaWindow evaluate_window(const CcaBlock& block, const CcaRecord& record) {
    CcaWindow window;
    window.unknown_bitmap_bits = block.valid_bitmap & ~kKnownCounterBits;
    if ((block.valid_bitmap & kRequiredForCbr) != kRequiredForCbr) {
        std::ostringstream message;
        message << "valid_cca_counters_bitmap 0x" << std::hex << block.valid_bitmap
                << " lacks " << ((block.valid_bitmap & kRxClear) ? "" : "rx_clear ")
                << ((block.valid_bitmap & kUsecCnt) ? "" : "cnt ") << "(required for CBR)";
        window.error = message.str();
        return window;
    }
    if (record.cnt == 0) { window.error = "cnt = 0 (no observation time)"; return window; }
    if (record.rx_clear > record.cnt) {
        window.error = "rx_clear " + std::to_string(record.rx_clear) + " us > cnt " +
            std::to_string(record.cnt) + " us";
        return window;
    }
    if (block.collection_interval != kIntervalCumulative) {
        const double nominal = 1000.0 * block.collection_interval;
        if (record.cnt < nominal * (1 - kWindowTolerance) || record.cnt > nominal * (1 + kWindowTolerance)) {
            window.error = "cnt " + std::to_string(record.cnt) + " us outside +/-10% of the " +
                interval_name(block.collection_interval) + " window";
            return window;
        }
    }
    window.valid = true;
    window.cbr = static_cast<double>(record.rx_clear) / record.cnt;
    window.active_ms = record.cnt / 1000.0;
    window.busy_ms = record.rx_clear / 1000.0;
    if ((block.valid_bitmap & kTxFrame) && record.tx_frame <= record.cnt) window.tx_ms = record.tx_frame / 1000.0;
    if ((block.valid_bitmap & kRxFrame) && record.rx_frame <= record.cnt) window.rx_ms = record.rx_frame / 1000.0;
    return window;
}

CcaHistoryTracker::Update CcaHistoryTracker::update(const std::vector<CcaRecord>& current) {
    using Kind = Update::Kind;
    Update update;
    const auto n = current.size(), m = previous_.size();
    if (n == 0) { previous_.clear(); return update; }
    if (m == 0) { previous_ = current; return update; }

    // Oldest->newest: current[0, n-s) equals the last n-s records of previous.
    for (std::size_t s = 0; s < n; ++s) {
        const auto overlap = n - s;
        if (overlap > m) continue;
        if (std::equal(current.begin(), current.begin() + overlap, previous_.end() - overlap)) {
            if (s == 0) { update.kind = Kind::duplicate; return update; }
            update.kind = Kind::advanced;
            update.new_windows = static_cast<std::uint32_t>(s);
            if (n > 1) order_confirmed_ = true;
            previous_ = current;
            return update;
        }
    }
    // Newest->oldest would show the previous head as the current tail instead.
    for (std::size_t s = 1; s < n; ++s) {
        const auto overlap = n - s;
        if (overlap > m) continue;
        if (std::equal(current.begin() + s, current.end(), previous_.begin())) {
            order_confirmed_ = false;
            previous_ = current;
            update.kind = Kind::reversed;
            return update;
        }
    }
    // No overlap: the newest record differs from everything seen. With a single
    // record, order is irrelevant; otherwise require previously confirmed order.
    previous_ = current;
    update.kind = (n == 1 || order_confirmed_) ? Kind::unverified : Kind::primed;
    return update;
}

const char* to_string(CcaHistoryTracker::Update::Kind kind) {
    using Kind = CcaHistoryTracker::Update::Kind;
    switch (kind) {
    case Kind::primed: return "priming";
    case Kind::duplicate: return "duplicate";
    case Kind::advanced: return "advanced";
    case Kind::unverified: return "unverified-continuity";
    case Kind::reversed: return "reversed-order";
    }
    return "unknown";
}

std::optional<unsigned> frequency_to_channel(unsigned f) {
    // Mirrors ieee80211_freq_khz_to_channel() for the 2.4/4.9/5/5.9/6 GHz bands.
    if (f == 2484) return 14;
    if (f >= 2412 && f < 2484) return (f - 2407) % 5 ? std::nullopt : std::optional<unsigned>((f - 2407) / 5);
    if (f >= 4910 && f <= 4980) return (f - 4000) % 5 ? std::nullopt : std::optional<unsigned>((f - 4000) / 5);
    if (f > 5000 && f < 5925) return (f - 5000) % 5 ? std::nullopt : std::optional<unsigned>((f - 5000) / 5);
    if (f == 5935) return 2;
    if (f > 5950 && f <= 7115) return (f - 5950) % 5 ? std::nullopt : std::optional<unsigned>((f - 5950) / 5);
    return std::nullopt;
}

bool channel_matches(std::uint32_t chan_num, unsigned frequency_mhz) {
    if (chan_num == 0 || frequency_mhz == 0) return false;
    const auto channel = frequency_to_channel(frequency_mhz);
    return (channel && chan_num == *channel) || chan_num == frequency_mhz;
}

FetchResult fetch_cca_stats(const std::string& directory, std::size_t max_bytes) {
    FetchResult result;
    const auto started = std::chrono::steady_clock::now();
    auto fail = [&](const char* stage) {
        result.stage = stage;
        result.error_number = errno;
        result.text.clear();
        result.latency = std::chrono::steady_clock::now() - started;
        return result;
    };
    {
        // No O_TRUNC: debugfs attribute files are not truncatable.
        const int fd = ::open((directory + "/htt_stats_type").c_str(), O_WRONLY | O_CLOEXEC);
        if (fd < 0) return fail("open htt_stats_type");
        const std::string type = std::to_string(kCcaStatsType);
        const auto written = ::write(fd, type.data(), type.size());
        const int write_errno = errno;
        ::close(fd);
        errno = write_errno;
        if (written != static_cast<ssize_t>(type.size())) {
            if (written >= 0) errno = EIO;
            return fail("write htt_stats_type");
        }
    }
    // ath11k sends the firmware request and waits for it (<= 3 s) inside open().
    const int fd = ::open((directory + "/htt_stats").c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return fail("open htt_stats");
    char buffer[16384];
    while (true) {
        const auto count = ::read(fd, buffer, sizeof buffer);
        if (count < 0) {
            if (errno == EINTR) continue;
            const int read_errno = errno;
            ::close(fd);
            errno = read_errno;
            return fail("read htt_stats");
        }
        if (count == 0) break;
        if (result.text.size() + static_cast<std::size_t>(count) > max_bytes) {
            ::close(fd);
            errno = EFBIG;
            return fail("read htt_stats");
        }
        result.text.append(buffer, static_cast<std::size_t>(count));
    }
    // Release frees the driver's request slot; a failed close is still reported.
    if (::close(fd) != 0) return fail("close htt_stats");
    result.ok = true;
    result.latency = std::chrono::steady_clock::now() - started;
    return result;
}

std::string describe(const FetchResult& result) {
    if (result.ok) return "ok";
    std::string hint;
    switch (result.error_number) {
    case EACCES: case EPERM: hint = "; insufficient permissions (root and a mounted debugfs are required)"; break;
    case ENOENT: hint = "; debugfs entry missing (CONFIG_ATH11K_DEBUGFS, radio removed?)"; break;
    case EAGAIN: hint = "; another process holds htt_stats open"; break;
    case ENETDOWN: hint = "; radio not started (interface down)"; break;
    case ETIMEDOUT: hint = "; firmware did not answer within the driver timeout"; break;
    case EFBIG: hint = "; output larger than expected"; break;
    default: break;
    }
    return result.stage + ": " + errno_text(result.error_number) + hint;
}

std::optional<unsigned> read_stats_type(const std::string& directory) {
    std::ifstream input(directory + "/htt_stats_type");
    unsigned value = 0;
    if (input >> value) return value;
    return std::nullopt;
}

DebugfsResolution resolve_debugfs_path(const std::string& interface, const std::string& override_path,
    const std::string& sysfs_root, const std::string& debugfs_root) {
    DebugfsResolution r;
    std::error_code ec;
    const fs::path net = fs::path(sysfs_root) / "class/net" / interface;

    // Identify interface -> PHY -> PCI device; a failure is fatal for automatic
    // detection and only a note when the user supplied the path explicitly.
    std::string identity_error;
    [&] {
        if (!fs::exists(net, ec)) { identity_error = "interface " + interface + " not found in sysfs"; return; }
        std::ifstream phy_name(net / "phy80211/name");
        if (!(phy_name >> r.phy)) { identity_error = interface + " is not an 802.11 interface (no phy80211)"; return; }
        const auto device = fs::canonical(net / "device", ec);
        if (ec) { identity_error = interface + " has no backing device"; return; }
        r.pci_slot = device.filename().string();
        const auto phy_device = fs::canonical(fs::path(sysfs_root) / "class/ieee80211" / r.phy / "device", ec);
        if (ec || phy_device != device) {
            identity_error = r.phy + " and " + interface + " do not share the same device";
            return;
        }
        const auto driver = fs::canonical(device / "driver", ec);
        r.driver = ec ? std::string() : driver.filename().string();
        if (r.driver != "ath11k_pci") {
            identity_error = interface + " (" + r.pci_slot + ") is driven by '" +
                (r.driver.empty() ? std::string("none") : r.driver) + "', not ath11k_pci";
            return;
        }
        r.notes.push_back(interface + " -> " + r.phy + " -> PCI " + r.pci_slot + " (" + r.driver + ")");
    }();

    const fs::path soc = fs::path(debugfs_root) / "ath11k" / ("pci-" + r.pci_slot);
    auto require_files = [&](const fs::path& directory) {
        for (const char* name : {"htt_stats", "htt_stats_type"}) {
            if (!fs::exists(directory / name, ec)) {
                r.error = (ec == std::errc::permission_denied ? "permission denied on " : "missing ") +
                    (directory / name).string();
                return false;
            }
        }
        return true;
    };

    if (!override_path.empty()) {
        const auto path = fs::canonical(override_path, ec);
        if (ec) { r.error = "cannot access " + override_path + ": " + ec.message(); return r; }
        if (!require_files(path)) return r;
        const auto parent = path.parent_path().filename().string();
        if (identity_error.empty() && parent.rfind("pci-", 0) == 0 && parent != "pci-" + r.pci_slot) {
            r.error = override_path + " belongs to " + parent + ", but " + interface + " is on PCI " + r.pci_slot;
            return r;
        }
        if (!identity_error.empty())
            r.notes.push_back("override not verified against the interface: " + identity_error);
        else if (parent != "pci-" + r.pci_slot)
            r.notes.push_back("override outside " + soc.string() + "; PCI correspondence not verifiable");
        else
            r.notes.push_back("override matches PCI " + r.pci_slot);
        r.path = path.string();
        return r;
    }

    if (!identity_error.empty()) { r.error = identity_error; return r; }
    if (!fs::exists(debugfs_root, ec) || fs::is_empty(debugfs_root, ec)) {
        r.error = debugfs_root + " not accessible (" + (ec ? ec.message() : std::string("not mounted")) +
            "); run as root with debugfs mounted";
        return r;
    }
    const auto soc_canonical = fs::canonical(soc, ec);
    if (ec) {
        r.error = soc.string() + " not accessible: " + ec.message() + " (CONFIG_ATH11K_DEBUGFS, root?)";
        return r;
    }

    // ath11k links ieee80211/<phy>/ath11k to its macN directory: it identifies the pdev.
    const fs::path link = fs::path(debugfs_root) / "ieee80211" / r.phy / "ath11k";
    if (fs::exists(link, ec)) {
        const auto mac = fs::canonical(link, ec);
        if (ec) { r.error = "cannot resolve " + link.string() + ": " + ec.message(); return r; }
        if (mac.parent_path() != soc_canonical) {
            r.error = link.string() + " points to " + mac.string() + ", not to " + soc.string();
            return r;
        }
        if (!require_files(mac)) return r;
        r.notes.push_back(link.string() + " -> " + mac.string());
        r.path = mac.string();
        return r;
    }
    std::vector<fs::path> macs;
    for (const auto& entry : fs::directory_iterator(soc_canonical, ec)) {
        const auto name = entry.path().filename().string();
        if (name.rfind("mac", 0) == 0 && entry.is_directory()) macs.push_back(entry.path());
    }
    if (ec) { r.error = "cannot list " + soc.string() + ": " + ec.message(); return r; }
    if (macs.size() != 1) {
        r.error = std::to_string(macs.size()) + " macN directories under " + soc.string() +
            " and no " + link.string() + " link: use --htt-debugfs-path";
        return r;
    }
    if (!require_files(macs.front())) return r;
    r.notes.push_back("single pdev directory " + macs.front().string() + " (no PHY link)");
    r.path = macs.front().string();
    return r;
}

} // namespace htt
