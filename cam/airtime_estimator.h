#pragma once

#include "frame_ops.h"

#include <cstdint>
#include <stdexcept>
#include <vector>

namespace cam {
inline constexpr std::size_t fcs_bytes = 4;
// OCB path: the kernel turns the Ethernet frame into an 802.11 data frame.
// mac80211 builds a 3-address header (24 bytes) for OCB; a QoS Control field
// adds 2 bytes when QoS data is used, and the driver/firmware may own the final
// encapsulation. The estimate assumes the larger QoS header (26 bytes), plus
// LLC/SNAP (8) replacing the 14-byte Ethernet header, and FCS (4). No 802.11
// security or A-MSDU is assumed (unsecured GN SHB broadcast). This is an
// assumption, not a readback of the on-air frame.
inline constexpr std::size_t ocb_assumed_mac_header_bytes = ieee80211_qos_header_bytes;

// OFDM legacy PPDU duration for a PSDU that already includes FCS.
// DCC/netlink legacy values use the nominal 20 MHz rate table. At 10 MHz the
// same modulation/coding has half that physical rate. Use 10 MHz timings as a
// conservative default; if the radio actually uses 20 MHz, the estimate is 2x.
inline std::uint64_t ofdm_airtime_us(std::size_t psdu_bytes, int legacy_mbps, int channel_mhz = 10) {
    if (!legacy_ofdm_rate(legacy_mbps) || (channel_mhz != 10 && channel_mhz != 20))
        throw std::invalid_argument("Unsupported OFDM rate/channel width");
    if (psdu_bytes > 65535) throw std::invalid_argument("Frame too large for airtime estimation");
    const std::uint64_t bits = 16 + 8 * psdu_bytes + 6; // SERVICE + PSDU + TAIL.
    const std::uint64_t bits_per_symbol = 4 * legacy_mbps;
    const auto symbols = (bits + bits_per_symbol - 1) / bits_per_symbol;
    const std::uint64_t scale = channel_mhz == 10 ? 2 : 1;
    return scale * (20 + 4 * symbols); // Preamble + SIGNAL + padded OFDM symbols.
}

// Monitor path: the radiotap header is not transmitted; the PSDU is the
// injected 802.11 frame plus the driver-added FCS.
inline std::uint64_t estimate_airtime_us(const std::vector<std::uint8_t>& frame,
                                       int legacy_mbps, int channel_mhz = 10) {
    const auto radio_header = radiotap_length(frame);
    const auto mac_bytes = frame.size() - radio_header;
    if (mac_bytes > 65531) throw std::invalid_argument("Frame too large for airtime estimation");
    return ofdm_airtime_us(mac_bytes + fcs_bytes, legacy_mbps, channel_mhz);
}

// 802.11 PSDU length (with FCS) that the transport is expected to put on air.
inline std::size_t estimated_psdu_bytes(const tx::Frame& frame) {
    check_layout(frame);
    switch (frame.encapsulation) {
    case tx::Encapsulation::radiotap_ieee80211:
        return frame.bytes.size() - radiotap_length(frame.bytes) + fcs_bytes;
    case tx::Encapsulation::ethernet:
        // Never the Ethernet length: replace DA/SA/EtherType with 802.11 + LLC/SNAP.
        return ocb_assumed_mac_header_bytes + llc_snap_bytes +
            (frame.bytes.size() - tx::ethernet_header_bytes) + fcs_bytes;
    }
    throw std::invalid_argument("Unknown CAM encapsulation");
}

inline std::uint64_t estimate_airtime_us(const tx::Frame& frame, int legacy_mbps, int channel_mhz = 10) {
    return ofdm_airtime_us(estimated_psdu_bytes(frame), legacy_mbps, channel_mhz);
}
} // namespace cam
