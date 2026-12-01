#pragma once
// Pure helpers for edca-set: EDCA parameter model, validation and the byte
// layout of the ath11k WMI_VDEV_SET_WMM_PARAMS command sent through the
// nl80211 testmode passthrough. No I/O here, so everything is unit-testable.
//
// Layout verified against the installed ath11k.ko
// (ath11k_wmi_send_wmm_update_cmd_tlv, ath11k_tm_cmd), see docs/edca-set.md.

#include <array>
#include <cstdint>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace edca {

// WMI order inside the command: BE, BK, VI, VO (WME_AC_BE = 0 ... WME_AC_VO = 3).
enum class Ac : std::size_t { be = 0, bk = 1, vi = 2, vo = 3 };
inline constexpr std::size_t ac_count = 4;
inline constexpr std::array<const char*, ac_count> ac_names{"be", "bk", "vi", "vo"};

struct Params {
    unsigned aifsn = 0;
    unsigned cwmin = 0;
    unsigned cwmax = 0;
    unsigned txop = 0; // Units of 32 us, as in mac80211/WMI.
    bool operator==(const Params& o) const {
        return aifsn == o.aifsn && cwmin == o.cwmin && cwmax == o.cwmax && txop == o.txop;
    }
};
using Table = std::array<Params, ac_count>;

// WMI / testmode constants (from the installed ath11k.ko).
inline constexpr std::uint32_t wmi_vdev_set_wmm_params_cmdid = 0x500D;
inline constexpr std::uint32_t wmi_cmd_tlv_header = 0x00C70078;   // tag 0xC7, len 120
inline constexpr std::uint32_t wmi_param_tlv_header = 0x00C70018; // tag 0xC7, len 24
inline constexpr std::size_t wmi_cmd_bytes = 124;
inline constexpr std::uint16_t tm_attr_cmd = 1;
inline constexpr std::uint16_t tm_attr_data = 2;
inline constexpr std::uint16_t tm_attr_wmi_cmdid = 3;
inline constexpr std::uint32_t tm_cmd_wmi = 1;

inline std::optional<Ac> parse_ac(const std::string& s) {
    for (std::size_t i = 0; i < ac_count; ++i)
        if (s == ac_names[i]) return static_cast<Ac>(i);
    return std::nullopt;
}

// --cam-edca value: an AC name (vo|vi|be|bk) or an 802.1D user priority 0-7
// mapped as in IEEE 802.11 (1,2 -> BK; 0,3 -> BE; 4,5 -> VI; 6,7 -> VO).
inline std::optional<Ac> parse_ac_or_priority(const std::string& s) {
    if (auto ac = parse_ac(s)) return ac;
    if (s.size() != 1 || s[0] < '0' || s[0] > '7') return std::nullopt;
    constexpr std::array<Ac, 8> map{Ac::be, Ac::bk, Ac::bk, Ac::be, Ac::vi, Ac::vi, Ac::vo, Ac::vo};
    return map[static_cast<std::size_t>(s[0] - '0')];
}

// mac80211 ieee80211_set_wmm_default() for OCB on OFDM bands
// (aCWmin 15, aCWmax 1023, TXOP 0): the 802.11p / EN 302 663 EDCA set.
inline Table ocb_defaults() {
    Table t{};
    t[std::size_t(Ac::be)] = {6, 15, 1023, 0};
    t[std::size_t(Ac::bk)] = {9, 15, 1023, 0};
    t[std::size_t(Ac::vi)] = {3, 7, 15, 0};
    t[std::size_t(Ac::vo)] = {2, 3, 7, 0};
    return t;
}

inline bool is_cw(unsigned v) { return v <= 32767 && ((v + 1) & v) == 0; } // 2^n - 1, n = 0..15

// Returns an empty string when valid, otherwise the reason.
inline std::string validate(const Params& p) {
    if (p.aifsn < 1 || p.aifsn > 15) return "AIFSN must be in 1..15";
    if (!is_cw(p.cwmin)) return "CWmin must be 2^n-1 (0, 1, 3, 7, ... 32767)";
    if (!is_cw(p.cwmax)) return "CWmax must be 2^n-1 (0, 1, 3, 7, ... 32767)";
    if (p.cwmin > p.cwmax) return "CWmin must not exceed CWmax";
    if (p.txop > 65535) return "TXOP must be in 0..65535 (units of 32 us)";
    return {};
}

inline void put_le32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
}

// WMI_VDEV_SET_WMM_PARAMS payload (124 bytes, little endian):
//   tlv_header, vdev_id,
//   4 x { tlv_header, cwmin, cwmax, aifs, txoplimit, acm, no_ack } (BE, BK, VI, VO),
//   wmm_param_type (0).
inline std::vector<std::uint8_t> build_wmm_cmd(std::uint32_t vdev_id, const Table& t) {
    std::vector<std::uint8_t> out;
    out.reserve(wmi_cmd_bytes);
    put_le32(out, wmi_cmd_tlv_header);
    put_le32(out, vdev_id);
    for (const auto& p : t) {
        const auto err = validate(p);
        if (!err.empty()) throw std::invalid_argument(err);
        put_le32(out, wmi_param_tlv_header);
        put_le32(out, p.cwmin);
        put_le32(out, p.cwmax);
        put_le32(out, p.aifsn);
        put_le32(out, p.txop);
        put_le32(out, 0); // acm
        put_le32(out, 0); // no_ack
    }
    put_le32(out, 0); // wmm_param_type
    return out;
}

// One netlink attribute (header + payload + padding to 4 bytes).
inline void put_nla(std::vector<std::uint8_t>& out, std::uint16_t type, const std::uint8_t* data, std::size_t len) {
    const std::size_t total = 4 + len;
    if (total > 0xFFFF) throw std::invalid_argument("netlink attribute too large");
    out.push_back(total & 0xFF); out.push_back(total >> 8);
    out.push_back(type & 0xFF); out.push_back(type >> 8);
    out.insert(out.end(), data, data + len);
    while (out.size() % 4) out.push_back(0);
}

// Content of NL80211_ATTR_TESTDATA: the ath11k testmode attributes, built by
// hand so that the outer attribute stays a plain binary blob (no NLA_F_NESTED).
inline std::vector<std::uint8_t> build_testdata(const std::vector<std::uint8_t>& wmi_cmd) {
    std::vector<std::uint8_t> out;
    std::vector<std::uint8_t> u32;
    put_le32(u32, tm_cmd_wmi);
    put_nla(out, tm_attr_cmd, u32.data(), u32.size());
    u32.clear();
    put_le32(u32, wmi_vdev_set_wmm_params_cmdid);
    put_nla(out, tm_attr_wmi_cmdid, u32.data(), u32.size());
    put_nla(out, tm_attr_data, wmi_cmd.data(), wmi_cmd.size());
    return out;
}

// State file: what edca-set last sent (there is no firmware readback).
//   vdev <id>
//   <ac> <aifsn> <cwmin> <cwmax> <txop>
inline std::string serialize_state(std::uint32_t vdev_id, const Table& t) {
    std::ostringstream s;
    s << "vdev " << vdev_id << "\n";
    for (std::size_t i = 0; i < ac_count; ++i)
        s << ac_names[i] << ' ' << t[i].aifsn << ' ' << t[i].cwmin << ' ' << t[i].cwmax << ' ' << t[i].txop << "\n";
    return s.str();
}

struct State {
    std::uint32_t vdev_id = 0;
    Table table{};
};

inline std::optional<State> parse_state(const std::string& text) {
    State st;
    std::array<bool, ac_count> seen{};
    bool have_vdev = false;
    std::istringstream in(text);
    std::string key;
    while (in >> key) {
        if (key == "vdev") {
            if (!(in >> st.vdev_id)) return std::nullopt;
            have_vdev = true;
            continue;
        }
        const auto ac = parse_ac(key);
        if (!ac) return std::nullopt;
        Params p;
        if (!(in >> p.aifsn >> p.cwmin >> p.cwmax >> p.txop)) return std::nullopt;
        if (!validate(p).empty()) return std::nullopt;
        st.table[std::size_t(*ac)] = p;
        seen[std::size_t(*ac)] = true;
    }
    for (bool s : seen) if (!s) return std::nullopt;
    if (!have_vdev) return std::nullopt;
    return st;
}

} // namespace edca
