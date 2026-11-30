#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

// Read-only description of a network interface, filled by
// query_wireless_interface() (ioctl + NL80211_CMD_GET_INTERFACE). The
// validation below is pure so that it can be tested without hardware.
namespace radio {
inline constexpr std::uint32_t nl80211_iftype_monitor = 6; // NL80211_IFTYPE_MONITOR
inline constexpr std::uint32_t nl80211_iftype_ocb = 11;    // NL80211_IFTYPE_OCB
inline constexpr unsigned short arphrd_ether = 1;          // ARPHRD_ETHER

struct WirelessInterface {
    std::string name;
    bool up = false;
    unsigned short link_type = 0; // ARPHRD_*
    std::array<std::uint8_t, 6> mac{};
    std::optional<std::uint32_t> wiphy;
    std::optional<std::uint32_t> iftype;
    std::optional<std::uint32_t> frequency_mhz;
    std::optional<int> width_mhz;          // Converted from NL80211_CHAN_WIDTH_*; -1 = unknown enum.
    std::optional<std::uint32_t> center_freq1_mhz;
};

struct OcbTopology {
    std::uint32_t frequency_mhz = 0;
    int width_mhz = 0;
    std::vector<std::string> notes; // Facts that could not be verified; logged, never silent.
};

inline std::string iftype_name(std::optional<std::uint32_t> type) {
    if (!type) return "unknown";
    switch (*type) {
    case 1: return "IBSS"; case 2: return "managed"; case 3: return "AP";
    case nl80211_iftype_monitor: return "monitor"; case 7: return "mesh";
    case nl80211_iftype_ocb: return "OCB";
    default: return "type " + std::to_string(*type);
    }
}

// Validate the --cam-tx-ocb topology. Never changes the interfaces: any
// incompatibility is an error with the configuration to fix.
inline OcbTopology validate_ocb_topology(const WirelessInterface& ocb,
    const std::vector<const WirelessInterface*>& same_phy, const std::vector<std::string>& roles) {
    auto fail = [](const std::string& message) { throw std::runtime_error("--cam-tx-ocb: " + message); };
    if (!ocb.up) fail("OCB interface " + ocb.name + " is down (bring it up, e.g. 'ip link set " + ocb.name + " up')");
    if (ocb.link_type != arphrd_ether)
        fail(ocb.name + " does not expose Ethernet frames (ARPHRD " + std::to_string(ocb.link_type) + ")");
    if (!ocb.wiphy) fail(ocb.name + " is not an nl80211 wireless interface");
    if (ocb.iftype != nl80211_iftype_ocb)
        fail(ocb.name + " is in " + iftype_name(ocb.iftype) + " mode, not OCB ('iw dev " + ocb.name + " set type ocb')");
    if (!ocb.frequency_mhz || !ocb.width_mhz)
        fail(ocb.name + " has not joined an OCB channel ('iw dev " + ocb.name + " ocb join <MHz> 10MHz')");
    // OFDM-only airtime model: 5 GHz band. 10 MHz model is exact at 10 MHz and
    // conservative (2x) at 20 MHz; at 5 MHz it would underestimate airtime.
    if (*ocb.frequency_mhz < 4900 || *ocb.frequency_mhz > 5935)
        fail(ocb.name + " at " + std::to_string(*ocb.frequency_mhz) +
             " MHz: the CAM airtime model assumes 5 GHz OFDM (ITS-G5)");
    if (*ocb.width_mhz != 10 && *ocb.width_mhz != 20)
        fail(ocb.name + " channel width " + (*ocb.width_mhz > 0 ? std::to_string(*ocb.width_mhz) + " MHz" : std::string("unknown")) +
             " is unsupported by the CAM airtime model (10 or 20 MHz)");
    OcbTopology result{*ocb.frequency_mhz, *ocb.width_mhz, {}};
    if (same_phy.size() != roles.size()) throw std::invalid_argument("OCB topology roles mismatch");
    for (std::size_t i = 0; i < same_phy.size(); ++i) {
        const auto& other = *same_phy[i];
        const auto& role = roles[i];
        if (!other.wiphy) fail(role + " interface " + other.name + " is not an nl80211 wireless interface");
        if (*other.wiphy != *ocb.wiphy)
            fail(role + " interface " + other.name + " is on phy" + std::to_string(*other.wiphy) +
                 ", OCB interface " + ocb.name + " on phy" + std::to_string(*ocb.wiphy) + ": they must share the PHY");
        if (other.name == ocb.name) continue;
        if (!other.frequency_mhz) {
            result.notes.push_back(role + " interface " + other.name + " (" + iftype_name(other.iftype) +
                ") reports no channel via nl80211: channel assumed equal to " + ocb.name + " (same PHY), not verified");
            continue;
        }
        if (*other.frequency_mhz != *ocb.frequency_mhz ||
            (other.width_mhz && *other.width_mhz != *ocb.width_mhz) ||
            (other.center_freq1_mhz && ocb.center_freq1_mhz && *other.center_freq1_mhz != *ocb.center_freq1_mhz))
            fail(role + " interface " + other.name + " is on " + std::to_string(*other.frequency_mhz) + " MHz/" +
                 (other.width_mhz ? std::to_string(*other.width_mhz) : std::string("?")) + " MHz, OCB " + ocb.name +
                 " on " + std::to_string(*ocb.frequency_mhz) + " MHz/" + std::to_string(*ocb.width_mhz) + " MHz");
    }
    return result;
}

#ifdef __linux__
// Throws std::runtime_error if the interface does not exist. Read-only.
WirelessInterface query_wireless_interface(const std::string& name);
#endif
} // namespace radio
