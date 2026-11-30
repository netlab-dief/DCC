#pragma once

#include "cam_message.h"
#include "common/tx_frame.h"

#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <vector>

// Per-transport operations on a generated CAM frame. Shared operations (GN
// lifetime) address the GN packet through Frame::gn_offset; radiotap/802.11
// fields are touched only by monitor-only helpers that check the declared
// encapsulation first.
namespace cam {
inline constexpr std::size_t ieee80211_qos_header_bytes = 26;
inline constexpr std::size_t llc_snap_bytes = 8;
inline constexpr std::size_t ieee80211_sequence_offset = 22; // From 802.11 header start.

inline bool legacy_ofdm_rate(int mbps) {
    switch (mbps) {
    case 6: case 9: case 12: case 18: case 24: case 36: case 48: case 54: return true;
    default: return false;
    }
}

inline std::size_t radiotap_length(const std::vector<std::uint8_t>& frame) {
    if (frame.size() < 8 || frame[0] != 0) throw std::invalid_argument("Invalid radiotap header");
    const auto size = std::size_t(frame[2]) | (std::size_t(frame[3]) << 8);
    if (size < 8 || size >= frame.size()) throw std::invalid_argument("Invalid radiotap length");
    return size;
}

// Validate that the bytes match the declared encapsulation. Throws on mismatch.
inline void check_layout(const tx::Frame& frame) {
    const auto& b = frame.bytes;
    switch (frame.encapsulation) {
    case tx::Encapsulation::radiotap_ieee80211: {
        const auto rt = radiotap_length(b);
        if (frame.gn_offset != rt + ieee80211_qos_header_bytes + llc_snap_bytes ||
            b.size() < frame.gn_offset + gn_btp_header_bytes || b[rt] != 0x88 ||
            b[rt + 26] != 0xaa || b[rt + 27] != 0xaa || b[rt + 32] != 0x89 || b[rt + 33] != 0x47)
            throw std::invalid_argument("Monitor CAM frame does not match radiotap/802.11 QoS/SNAP layout");
        return;
    }
    case tx::Encapsulation::ethernet:
        if (frame.gn_offset != tx::ethernet_header_bytes ||
            b.size() < frame.gn_offset + gn_btp_header_bytes ||
            b[12] != (tx::ethertype_geonetworking >> 8) || b[13] != (tx::ethertype_geonetworking & 255))
            throw std::invalid_argument("OCB CAM frame does not match Ethernet/EtherType 0x8947 layout");
        return;
    }
    throw std::invalid_argument("Unknown CAM encapsulation");
}

inline bool valid_layout(const tx::Frame& frame) noexcept {
    try { check_layout(frame); return true; } catch (...) { return false; }
}

// GN Basic Header lifetime: multiplier in bits 7..2, base 50 ms (code 0).
inline void set_gn_lifetime(tx::Frame& frame, std::int64_t remaining_ms) {
    check_layout(frame);
    if (remaining_ms < 50) throw std::invalid_argument("GN lifetime below 50 ms is not representable");
    frame.bytes[frame.gn_offset + gn_lifetime_offset] =
        static_cast<std::uint8_t>(std::min<std::int64_t>(20, remaining_ms / 50) << 2);
}

// Monitor path only: with OCB, mac80211 assigns the 802.11 sequence number.
inline void set_ieee80211_sequence(tx::Frame& frame, std::uint16_t sequence) {
    if (frame.encapsulation != tx::Encapsulation::radiotap_ieee80211)
        throw std::logic_error("802.11 sequence exists only in the monitor/radiotap frame");
    check_layout(frame);
    const auto at = radiotap_length(frame.bytes) + ieee80211_sequence_offset;
    const auto seq = (sequence & 4095U) << 4;
    frame.bytes[at] = seq & 255;
    frame.bytes[at + 1] = seq >> 8;
}

// This sender builds minimal radiotap headers. Inject RATE explicitly to keep
// each packet's estimated rate stable across concurrent DCC rate changes.
inline void set_legacy_rate(std::vector<std::uint8_t>& frame, int legacy_mbps) {
    if (!legacy_ofdm_rate(legacy_mbps)) throw std::invalid_argument("Unsupported CAM legacy rate");
    const auto size = radiotap_length(frame);
    if (size == 8 && frame[4] == 0 && frame[5] == 0 && frame[6] == 0 && frame[7] == 0) {
        frame.insert(frame.begin() + 8, static_cast<std::uint8_t>(legacy_mbps * 2));
        frame[2] = 9;
        frame[4] = 4; // IEEE80211_RADIOTAP_RATE, units of 500 kb/s.
    } else if (size == 9 && frame[4] == 4 && frame[5] == 0 && frame[6] == 0 && frame[7] == 0) {
        frame[8] = static_cast<std::uint8_t>(legacy_mbps * 2);
    } else throw std::invalid_argument("Unsupported CAM radiotap layout");
}

inline void set_legacy_rate(tx::Frame& frame, int legacy_mbps) {
    if (frame.encapsulation != tx::Encapsulation::radiotap_ieee80211)
        throw std::logic_error("Per-packet radiotap RATE is not available on the OCB Ethernet path");
    check_layout(frame);
    const auto before = radiotap_length(frame.bytes);
    set_legacy_rate(frame.bytes, legacy_mbps);
    frame.gn_offset = frame.gn_offset - before + radiotap_length(frame.bytes);
}

// Radiotap RATE frozen in a monitor frame (500 kb/s units).
inline int radiotap_legacy_rate(const tx::Frame& frame) {
    if (frame.encapsulation != tx::Encapsulation::radiotap_ieee80211)
        throw std::logic_error("No radiotap RATE on the OCB Ethernet path");
    if (radiotap_length(frame.bytes) != 9 || frame.bytes[4] != 4)
        throw std::invalid_argument("Monitor CAM frame has no radiotap RATE");
    return frame.bytes[8] / 2;
}
} // namespace cam
