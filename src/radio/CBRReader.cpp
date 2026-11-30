#include "common/console_log.h"
#include "radio/CBRReader.h"
#include <stdexcept>
#include <mutex> // Incluso per std::mutex e std::lock_guard
#include <iomanip>
#include <sstream>
#include <unistd.h>

CBRReader::CBRReader () = default;

CBRReader::~CBRReader () { stop_htt_worker(); }

void CBRReader::setupCBRReader(bool verbose, std::string dissemination_interface)
{
    stop_htt_worker();
    std::lock_guard<std::mutex> lock(m_mutex);
    m_cbr_data = CBRData{};
    m_cbr_data.verbose = verbose;
    m_dissemination_interface = dissemination_interface;
    m_backend = CbrSourceOptions::Backend::survey;
    m_htt_path.clear();
    if (verbose)
        ConsoleLine() << "[CBR] Backend: survey (NL80211_CMD_GET_SURVEY) on "
                      << dissemination_interface << std::endl;
}

float CBRReader::get_current_cbr()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_cbr_data.currentCBR;
}

float CBRReader::get_current_busy_time()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_cbr_data.currentBusyTime;
}

float CBRReader::get_current_tx_time()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_cbr_data.currentTxTime;
}

float CBRReader::get_current_rx_time()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_cbr_data.currentRxTime;
}

void CBRReader::start_reading_cbr(nl_sock_info_t m_nl_sock_info)
{
    pthread_setname_np(pthread_self(), "CBR_reader_thr");

    if (m_nl_sock_info.sock_valid==true)
    {
        read_cbr_from_netlink(m_nl_sock_info);
    }
    else
    {
        throw std::runtime_error("Socket is invalid. Cannot read from netlink.");
    }
}

void CBRReader::read_cbr_from_netlink(nl_sock_info_t nl_sock_info)
{
    struct nl_msg *nl_msg = nlmsg_alloc();
    if (!nl_msg) {
        free_nl_socket(nl_sock_info);
        return;
    }

    if (!genlmsg_put(nl_msg,NL_AUTO_PORT,NL_AUTO_SEQ,nl_sock_info.nl80211_id,0,NLM_F_DUMP | NLM_F_REQUEST,NL80211_CMD_GET_SURVEY,0) ||
        nla_put_u32(nl_msg,NL80211_ATTR_IFINDEX,nl_sock_info.ifindex) < 0) {
        nlmsg_free(nl_msg);
        free_nl_socket(nl_sock_info);
        return;
    }

    nl_socket_modify_cb(nl_sock_info.nl_sock,NL_CB_VALID,NL_CB_CUSTOM,cbr_handler,this);

    int err = nl_send_auto_complete(nl_sock_info.nl_sock,nl_msg);
    if (err >= 0) err = nl_recvmsgs_default(nl_sock_info.nl_sock);
    if (err < 0) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_cbr_data.currentCBR = -1.0f;
    }

    nlmsg_free(nl_msg);
    free_nl_socket(nl_sock_info);
}

void CBRReader::wrapper_start_reading_cbr()
{
    if (get_cbr_backend() == CbrSourceOptions::Backend::htt) {
        read_cbr_from_htt();
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_cbr_data.currentCBR = -1.0f;
    }
    nl_sock_info_t nl_sock_info = open_nl_socket(m_dissemination_interface, 80);
    if (!nl_sock_info.sock_valid) return;
    // Synchronous acquisition: errors no longer escape an uncaught child thread.
    start_reading_cbr(nl_sock_info);
    return;
}

int cbr_handler(struct nl_msg *msg, void *arg)
{
    auto* reader = reinterpret_cast<CBRReader*>(arg);
    
    // Acquisiamo il lock sull'istanza di CBRReader poiché modificheremo/leggeremo m_cbr_data
    // Il lock verrà rilasciato automaticamente a fine funzione (RAII)
    std::lock_guard<std::mutex> lock(reader->m_mutex);

    struct nlattr *tb[NL80211_ATTR_MAX + 1]{};
    struct genlmsghdr *gnlh = (struct genlmsghdr *) nlmsg_data(nlmsg_hdr(msg));
    struct nlattr *sinfo[NL80211_SURVEY_INFO_MAX + 1]{};

    struct nla_policy survey_policy[NL80211_SURVEY_INFO_MAX + 1] = {};
    survey_policy[NL80211_SURVEY_INFO_FREQUENCY].type = NLA_U32;
    survey_policy[NL80211_SURVEY_INFO_NOISE].type = NLA_U8;
    for (int attribute : {NL80211_SURVEY_INFO_CHANNEL_TIME, NL80211_SURVEY_INFO_CHANNEL_TIME_BUSY,
            NL80211_SURVEY_INFO_CHANNEL_TIME_RX, NL80211_SURVEY_INFO_CHANNEL_TIME_TX})
        survey_policy[attribute].type = NLA_U64;

    auto invalidate = [&] {
        reader->m_cbr_data.firstTime = true;
        reader->m_cbr_data.currentCBR = -1.0f;
        reader->m_cbr_data.currentRxTime = -1.0f;
        reader->m_cbr_data.currentTxTime = -1.0f;
        reader->m_cbr_data.currentBusyTime = -1.0f;
        return NL_SKIP;
    };
    if (nla_parse(tb, NL80211_ATTR_MAX, genlmsg_attrdata(gnlh, 0), genlmsg_attrlen(gnlh, 0), NULL) < 0)
        return invalidate();

    if (!tb[NL80211_ATTR_SURVEY_INFO]) {
        fprintf(stderr, "Survey data missing!\n");
        return invalidate();
    }

    if (nla_parse_nested(sinfo, NL80211_SURVEY_INFO_MAX, tb[NL80211_ATTR_SURVEY_INFO], survey_policy)) {
        fprintf(stderr, "Failed to parse nested survey attributes!\n");
        return invalidate();
    }

    unsigned long long activeTime = 0, busyTime = 0, rxTime = 0, txTime = 0;

    if (!sinfo[NL80211_SURVEY_INFO_IN_USE])
    {
        return NL_SKIP;  // Not the active channel
    }
    if (!sinfo[NL80211_SURVEY_INFO_CHANNEL_TIME] || !sinfo[NL80211_SURVEY_INFO_CHANNEL_TIME_BUSY])
        return invalidate();
    if (sinfo[NL80211_SURVEY_INFO_FREQUENCY]) {
        const auto frequency = nla_get_u32(sinfo[NL80211_SURVEY_INFO_FREQUENCY]);
        if (reader->m_cbr_data.frequency && reader->m_cbr_data.frequency != frequency)
            invalidate();
        reader->m_cbr_data.frequency = frequency;
    }

    if (sinfo[NL80211_SURVEY_INFO_FREQUENCY] && reader->m_cbr_data.verbose && reader->m_cbr_data.firstTime)
    {
        printf("Frequency:\t\t\t%u MHz%s\n", nla_get_u32(sinfo[NL80211_SURVEY_INFO_FREQUENCY]),
               sinfo[NL80211_SURVEY_INFO_IN_USE] ? " [in use]" : "");
    }

    if (sinfo[NL80211_SURVEY_INFO_CHANNEL_TIME])
        activeTime = nla_get_u64(sinfo[NL80211_SURVEY_INFO_CHANNEL_TIME]);

    if (sinfo[NL80211_SURVEY_INFO_CHANNEL_TIME_BUSY])
        busyTime = nla_get_u64(sinfo[NL80211_SURVEY_INFO_CHANNEL_TIME_BUSY]);

    if (sinfo[NL80211_SURVEY_INFO_CHANNEL_TIME_RX])
        rxTime = nla_get_u64(sinfo[NL80211_SURVEY_INFO_CHANNEL_TIME_RX]);

    if (sinfo[NL80211_SURVEY_INFO_CHANNEL_TIME_TX])
        txTime = nla_get_u64(sinfo[NL80211_SURVEY_INFO_CHANNEL_TIME_TX]);
    if (busyTime > activeTime) return invalidate();

    bool firstTime = reader->m_cbr_data.firstTime;

    if (firstTime) {
        if (reader->m_cbr_data.verbose)
        {
            ConsoleLine() << "First Time for CBR Computing" << std::endl;
        }
        reader->m_cbr_data.firstTime = false;
        reader->m_cbr_data.startActiveTime = activeTime;
        reader->m_cbr_data.startBusyTime = busyTime;
        reader->m_cbr_data.startReceiveTime = rxTime;
        reader->m_cbr_data.startTransmitTime = txTime;
        reader->m_cbr_data.haveRxTime = sinfo[NL80211_SURVEY_INFO_CHANNEL_TIME_RX] != nullptr;
        reader->m_cbr_data.haveTxTime = sinfo[NL80211_SURVEY_INFO_CHANNEL_TIME_TX] != nullptr;
        reader->m_cbr_data.currentCBR = -1.0f;
        return NL_SKIP;
    }

    // Check for counter reset or wraparound
    if (activeTime < reader->m_cbr_data.startActiveTime || busyTime < reader->m_cbr_data.startBusyTime) {
        if (reader->m_cbr_data.verbose)
        {
            ConsoleLine(std::cerr) << "Warning: time counters reset or wrapped. Skipping...\n";
        }
        reader->m_cbr_data.startActiveTime = activeTime;
        reader->m_cbr_data.startBusyTime = busyTime;
        reader->m_cbr_data.startReceiveTime = rxTime;
        reader->m_cbr_data.startTransmitTime = txTime;
        return invalidate();
    }

    unsigned long long deltaActiveTime = activeTime - reader->m_cbr_data.startActiveTime;
    unsigned long long deltaBusyTime = busyTime - reader->m_cbr_data.startBusyTime;
    const bool rx_valid = sinfo[NL80211_SURVEY_INFO_CHANNEL_TIME_RX] && reader->m_cbr_data.haveRxTime &&
        rxTime >= reader->m_cbr_data.startReceiveTime;
    const bool tx_valid = sinfo[NL80211_SURVEY_INFO_CHANNEL_TIME_TX] && reader->m_cbr_data.haveTxTime &&
        txTime >= reader->m_cbr_data.startTransmitTime;
    unsigned long long deltaReceiveTime = rx_valid ? rxTime - reader->m_cbr_data.startReceiveTime : 0;
    unsigned long long deltaTransmitTime = tx_valid ? txTime - reader->m_cbr_data.startTransmitTime : 0;
    if (!deltaActiveTime || deltaBusyTime > deltaActiveTime) return invalidate();

    if (reader->m_cbr_data.verbose)
    {
        ConsoleLine() << "Active-time: " << deltaActiveTime
                  << " Busy-time: " << deltaBusyTime
                  << " RX-time: " << deltaReceiveTime
                  << " TX-time: " << deltaTransmitTime << std::endl;
    }

    float cbr = -1.0f;

    if (deltaActiveTime > 0) {
        cbr = static_cast<float>(deltaBusyTime) / deltaActiveTime;
    }

    if (reader->m_cbr_data.verbose && cbr >= 0.0f)
        ConsoleLine() << "Current Channel Busy Ratio: " << cbr << std::endl;

    // Save new base values for next delta
    reader->m_cbr_data.currentCBR = cbr;
    reader->m_cbr_data.startActiveTime = activeTime;
    reader->m_cbr_data.startBusyTime = busyTime;
    reader->m_cbr_data.startReceiveTime = rxTime;
    reader->m_cbr_data.startTransmitTime = txTime;
    reader->m_cbr_data.currentBusyTime = deltaBusyTime;
    reader->m_cbr_data.currentRxTime = rx_valid ? static_cast<float>(deltaReceiveTime) : -1.0f;
    reader->m_cbr_data.currentTxTime = tx_valid ? static_cast<float>(deltaTransmitTime) : -1.0f;
    reader->m_cbr_data.haveRxTime = sinfo[NL80211_SURVEY_INFO_CHANNEL_TIME_RX] != nullptr;
    reader->m_cbr_data.haveTxTime = sinfo[NL80211_SURVEY_INFO_CHANNEL_TIME_TX] != nullptr;

    return NL_SKIP;
}

// ---------------------------------------------------------------------------
// HTT backend
// ---------------------------------------------------------------------------
namespace {
int interface_frequency_handler(struct nl_msg *msg, void *arg)
{
    auto* frequency = static_cast<std::optional<unsigned>*>(arg);
    struct nlattr *tb[NL80211_ATTR_MAX + 1]{};
    struct genlmsghdr *gnlh = (struct genlmsghdr *) nlmsg_data(nlmsg_hdr(msg));
    struct nla_policy policy[NL80211_ATTR_MAX + 1] = {};
    policy[NL80211_ATTR_WIPHY_FREQ].type = NLA_U32;
    if (nla_parse(tb, NL80211_ATTR_MAX, genlmsg_attrdata(gnlh, 0), genlmsg_attrlen(gnlh, 0), policy) < 0)
        return NL_SKIP;
    if (tb[NL80211_ATTR_WIPHY_FREQ]) *frequency = nla_get_u32(tb[NL80211_ATTR_WIPHY_FREQ]);
    return NL_SKIP;
}

// Operating frequency of the interface (NL80211_CMD_GET_INTERFACE, 80 ms I/O bound).
std::optional<unsigned> query_interface_frequency(const std::string& interface)
{
    std::optional<unsigned> frequency;
    nl_sock_info_t info = open_nl_socket(interface, 80);
    if (!info.sock_valid) return std::nullopt;
    struct nl_msg *msg = nlmsg_alloc();
    if (msg && genlmsg_put(msg, NL_AUTO_PORT, NL_AUTO_SEQ, info.nl80211_id, 0, NLM_F_REQUEST,
            NL80211_CMD_GET_INTERFACE, 0) && nla_put_u32(msg, NL80211_ATTR_IFINDEX, info.ifindex) == 0) {
        nl_socket_modify_cb(info.nl_sock, NL_CB_VALID, NL_CB_CUSTOM, interface_frequency_handler, &frequency);
        int err = nl_send_auto_complete(info.nl_sock, msg);
        if (err >= 0) err = nl_recvmsgs_default(info.nl_sock);
        if (err < 0) frequency.reset();
    }
    if (msg) nlmsg_free(msg);
    free_nl_socket(info);
    return frequency;
}

double ms(std::chrono::steady_clock::duration duration)
{
    return std::chrono::duration<double, std::milli>(duration).count();
}
} // namespace

CbrSourceOptions::Backend CBRReader::get_cbr_backend() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_backend;
}

std::string CBRReader::get_htt_debugfs_path() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_htt_path;
}

void CBRReader::set_htt_frequency_source(std::function<std::optional<unsigned>()> source)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_frequency_source = std::move(source);
}

void CBRReader::setupHttCBRReader(bool verbose, std::string dissemination_interface,
    std::string debugfs_path_override)
{
    stop_htt_worker();
    const auto resolution = htt::resolve_debugfs_path(dissemination_interface, debugfs_path_override);
    if (!resolution.ok())
        throw std::runtime_error("HTT CBR backend: " + resolution.error);
    const std::pair<const char*, int> required[] = {{"htt_stats_type", W_OK}, {"htt_stats", R_OK}};
    for (const auto& [name, mode] : required) {
        const auto file = resolution.path + "/" + name;
        if (access(file.c_str(), mode) != 0)
            throw std::runtime_error("HTT CBR backend: no " + std::string(mode == W_OK ? "write" : "read") +
                " permission on " + file + " (run as root)");
    }

    std::function<std::optional<unsigned>()> frequency_source;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_cbr_data = CBRData{};
        m_cbr_data.verbose = verbose;
        m_dissemination_interface = dissemination_interface;
        m_backend = CbrSourceOptions::Backend::htt;
        m_htt_path = resolution.path;
        frequency_source = m_frequency_source;
    }
    if (!frequency_source)
        frequency_source = [dissemination_interface] { return query_interface_frequency(dissemination_interface); };

    ConsoleLine() << "[CBR] Backend: htt (HTT ext stats type " << htt::kCcaStatsType
                  << ", 100 ms CCA windows) path " << resolution.path << std::endl;
    if (verbose)
        for (const auto& note : resolution.notes) ConsoleLine() << "[CBR HTT] " << note << std::endl;

    m_htt = std::make_unique<HttWorker>();
    HttWorker& worker = *m_htt;
    m_htt->thread = std::thread(&CBRReader::htt_worker_loop, this, std::ref(worker), resolution.path,
        dissemination_interface, verbose, std::move(frequency_source));
}

void CBRReader::stop_htt_worker()
{
    if (!m_htt) return;
    {
        std::lock_guard<std::mutex> lock(m_htt->mutex);
        m_htt->stopping = true;
    }
    m_htt->changed.notify_all();
    // A request already inside open() cannot be interrupted (driver bound: 3 s).
    if (m_htt->thread.joinable()) m_htt->thread.join();
    m_htt.reset();
}

// Called by the CBR acquisition thread: never performs debugfs I/O. It consumes
// the result of the request triggered by the previous call and triggers the next.
void CBRReader::read_cbr_from_htt()
{
    std::optional<HttResult> result;
    bool in_progress = true;
    if (m_htt) {
        std::lock_guard<std::mutex> lock(m_htt->mutex);
        result.swap(m_htt->result);
        in_progress = m_htt->busy || m_htt->requested;
        if (!in_progress && !m_htt->stopping) {
            m_htt->requested = true;
            m_htt->changed.notify_one();
        }
    }
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(m_mutex);
    auto& data = m_cbr_data;
    // Unavailable is -1, never 0: a failed or missing measurement is not an idle channel.
    data.currentCBR = data.currentBusyTime = data.currentTxTime = data.currentRxTime = -1.0f;
    if (!result) {
        if (data.verbose && in_progress && m_htt)
            ConsoleLine(std::cerr) << "[CBR HTT] previous request still in progress: no measurement" << std::endl;
        return;
    }
    data.frequency = result->frequency ? std::optional<unsigned>(result->frequency) : std::nullopt;
    if (!result->valid) return; // Reported by the worker.
    if (now - result->completed_at > kHttResultMaxAge) {
        if (data.verbose)
            ConsoleLine(std::cerr) << "[CBR HTT] discarded stale result (" << std::fixed << std::setprecision(1)
                                   << ms(now - result->completed_at) << " ms old)" << std::endl;
        return;
    }
    data.currentCBR = static_cast<float>(result->window.cbr);
    data.currentBusyTime = static_cast<float>(result->window.busy_ms);
    data.currentTxTime = result->window.tx_ms ? static_cast<float>(*result->window.tx_ms) : -1.0f;
    data.currentRxTime = result->window.rx_ms ? static_cast<float>(*result->window.rx_ms) : -1.0f;
}

void CBRReader::htt_worker_loop(HttWorker& worker, std::string path, std::string interface, bool verbose,
    std::function<std::optional<unsigned>()> frequency_source)
{
    pthread_setname_np(pthread_self(), "CBR_htt_thr");
    htt::CcaHistoryTracker tracker;
    std::optional<unsigned> last_frequency;
    std::optional<std::chrono::steady_clock::time_point> last_request;
    std::string last_error;
    std::uint64_t lost_total = 0;

    auto stopping_after = [&](std::chrono::milliseconds delay) {
        std::unique_lock<std::mutex> lock(worker.mutex);
        return worker.changed.wait_for(lock, delay, [&] { return worker.stopping; });
    };

    while (true) {
        {
            std::unique_lock<std::mutex> lock(worker.mutex);
            worker.changed.wait(lock, [&] { return worker.stopping || worker.requested; });
            if (worker.stopping) break;
            worker.requested = false;
            worker.busy = true;
        }
        HttResult result;
        const auto requested_at = std::chrono::steady_clock::now();
        const auto period = last_request ? requested_at - *last_request : std::chrono::steady_clock::duration{};
        last_request = requested_at;
        std::chrono::steady_clock::duration latency{};
        const htt::CcaBlock* block = nullptr;
        htt::ParseResult parsed;
        htt::CcaHistoryTracker::Update update;
        int attempts = 0;

        const auto frequency = frequency_source ? frequency_source() : std::nullopt;
        if (!frequency || *frequency == 0) {
            result.error = "operating frequency of " + interface + " unavailable (nl80211 GET_INTERFACE)";
            tracker.reset();
        } else {
            result.frequency = *frequency;
            if (last_frequency && *last_frequency != *frequency) {
                tracker.reset(); // New channel: earlier history is not comparable.
                ConsoleLine() << "[CBR HTT] channel changed " << *last_frequency << " -> " << *frequency
                              << " MHz: history reset" << std::endl;
            }
            last_frequency = frequency;
            for (attempts = 1; attempts <= 2; ++attempts) {
                const auto fetched = htt::fetch_cca_stats(path);
                latency = fetched.latency;
                if (!fetched.ok) { result.error = htt::describe(fetched); break; }
                parsed = htt::parse_cca_stats(fetched.text);
                if (!parsed.ok()) {
                    result.error = "parse: " + parsed.error;
                    const auto type = htt::read_stats_type(path);
                    if (type && *type != htt::kCcaStatsType)
                        result.error += "; htt_stats_type changed to " + std::to_string(*type) +
                            " by another process";
                    break;
                }
                const auto selection = htt::select_block(parsed.blocks, htt::kInterval100ms);
                if (!selection.block) { result.error = selection.error; break; }
                block = selection.block;
                result.chan_num = block->chan_num;
                result.collection_interval = block->collection_interval;
                if (!htt::channel_matches(block->chan_num, *frequency)) {
                    result.error = "chan_num " + std::to_string(block->chan_num) + " does not match " +
                        interface + " at " + std::to_string(*frequency) + " MHz";
                    tracker.reset();
                    block = nullptr;
                    break;
                }
                update = tracker.update(block->records);
                using Kind = htt::CcaHistoryTracker::Update::Kind;
                if (update.kind == Kind::duplicate && attempts == 1) {
                    // Firmware window boundary not reached yet: retry once, well inside the 100 ms period.
                    if (stopping_after(kHttDuplicateRetryDelay)) break;
                    continue;
                }
                break;
            }
            if (block && result.error.empty()) {
                using Kind = htt::CcaHistoryTracker::Update::Kind;
                switch (update.kind) {
                case Kind::primed: result.error = "priming 100 ms history (no reference snapshot yet)"; break;
                case Kind::duplicate: result.error = "no new 100 ms window since the previous request"; break;
                case Kind::reversed: result.error = "records not in oldest->newest order: rejected"; break;
                case Kind::advanced: case Kind::unverified: {
                    result.window = htt::evaluate_window(*block, block->records.back());
                    if (!result.window.valid) result.error = "validation: " + result.window.error;
                    break;
                }
                }
                result.new_windows = update.new_windows;
                result.lost_windows = update.lost_windows();
                lost_total += result.lost_windows;
            }
        }
        result.valid = result.error.empty() && result.window.valid;
        result.completed_at = std::chrono::steady_clock::now();

        std::ostringstream line;
        line << std::fixed << std::setprecision(3);
        if (result.valid) {
            if (verbose) {
                line << "[CBR HTT] " << path << " | freq " << result.frequency << " MHz (chan_num "
                     << result.chan_num << ") | window " << result.collection_interval << " ms";
                if (period.count()) line << " | request period " << ms(period) << " ms";
                line << " | latency " << ms(latency) << " ms";
                if (attempts > 1) line << " (" << attempts << " requests)";
                line << " | Active " << result.window.active_ms << " ms Busy " << result.window.busy_ms
                     << " ms RX ";
                if (result.window.rx_ms) line << *result.window.rx_ms << " ms"; else line << "n/a";
                line << " TX ";
                if (result.window.tx_ms) line << *result.window.tx_ms << " ms"; else line << "n/a";
                line << " | CBR " << result.window.cbr << " | " << htt::to_string(update.kind);
                if (update.kind == htt::CcaHistoryTracker::Update::Kind::advanced)
                    line << " +" << result.new_windows << " window(s), lost " << result.lost_windows
                         << " (total " << lost_total << ")";
                if (result.window.unknown_bitmap_bits)
                    line << " | unknown bitmap bits 0x" << std::hex << result.window.unknown_bitmap_bits;
                ConsoleLine() << line.str() << std::endl;
            } else if (!last_error.empty()) {
                ConsoleLine() << "[CBR HTT] acquisition recovered" << std::endl;
            }
            last_error.clear();
        } else {
            // Errors are always shown once per distinct cause; every occurrence in verbose mode.
            if (verbose || result.error != last_error) {
                line << "[CBR HTT] measurement unavailable: " << result.error << " | latency "
                     << ms(latency) << " ms";
                ConsoleLine(std::cerr) << line.str() << std::endl;
            }
            last_error = result.error;
        }

        {
            std::lock_guard<std::mutex> lock(worker.mutex);
            worker.busy = false;
            worker.result = std::move(result); // Replaces any unconsumed (older) result.
            if (worker.stopping) break;
        }
    }
}
