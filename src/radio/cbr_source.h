#pragma once

#include <string>

// Selection of the local CBR acquisition backend. Kept free of Netlink headers
// so the composition root (DccManager) can carry it on every platform.
struct CbrSourceOptions {
    enum class Backend {
        survey, // NL80211_CMD_GET_SURVEY delta of busy/active counters (default)
        htt,    // ath11k debugfs HTT extended stats type 19 (PDEV CCA), native 100 ms windows
    };
    Backend backend = Backend::survey;
    std::string htt_debugfs_path; // Optional manual override of .../ath11k/<bus>-<dev>/macN
    bool verbose = false;
};

inline const char* to_string(CbrSourceOptions::Backend backend) {
    return backend == CbrSourceOptions::Backend::htt ? "htt" : "survey";
}
