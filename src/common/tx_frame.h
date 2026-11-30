#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

// Link-layer container handed from CAM generation to DCC dispatch and driver
// enqueue. The encapsulation is explicit: no code infers it from the bytes.
namespace tx {
enum class Encapsulation {
    // radiotap + IEEE 802.11 QoS data + LLC/SNAP + GeoNetworking, injected on a monitor.
    radiotap_ieee80211,
    // Ethernet II (DA, SA, EtherType 0x8947) + GeoNetworking, sent on an OCB netdev.
    // mac80211/driver build the 802.11 header and LLC/SNAP.
    ethernet,
};

inline constexpr std::uint16_t ethertype_geonetworking = 0x8947;
inline constexpr std::size_t ethernet_header_bytes = 14;

struct Frame {
    Encapsulation encapsulation = Encapsulation::radiotap_ieee80211;
    std::vector<std::uint8_t> bytes;
    std::size_t gn_offset = 0; // First byte of the GN Basic Header inside bytes.
};

inline const char* to_string(Encapsulation encapsulation) {
    return encapsulation == Encapsulation::ethernet ? "ethernet" : "radiotap_ieee80211";
}
} // namespace tx
