#include "radio/ocb_topology.h"
#include <iostream>
#include <string>

namespace {
void require(bool ok, const char* message) {
    if (!ok) { std::cerr << "FAILED: " << message << '\n'; std::exit(1); }
}
radio::WirelessInterface ocb() {
    radio::WirelessInterface i;
    i.name = "wlan0"; i.up = true; i.link_type = radio::arphrd_ether;
    i.wiphy = 0; i.iftype = radio::nl80211_iftype_ocb; i.frequency_mhz = 5900; i.width_mhz = 10; i.center_freq1_mhz = 5900;
    return i;
}
std::string error(const radio::WirelessInterface& tx, std::vector<const radio::WirelessInterface*> others = {},
                  std::vector<std::string> roles = {}) {
    try { radio::validate_ocb_topology(tx, others, roles); } catch (const std::runtime_error& e) { return e.what(); }
    return {};
}
bool contains(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }
}

int main() {
    const auto good = ocb();
    auto result = radio::validate_ocb_topology(good, {&good}, {"CBR measurement"});
    require(result.frequency_mhz == 5900 && result.width_mhz == 10 && result.notes.empty(),
        "same interface for OCB TX and CBR is valid");

    auto down = good; down.up = false;
    require(contains(error(down), "is down"), "down OCB interface rejected");
    auto monitor_link = good; monitor_link.link_type = 803;
    require(contains(error(monitor_link), "Ethernet"), "radiotap link type rejected for OCB TX");
    auto wired = good; wired.wiphy.reset(); wired.iftype.reset();
    require(contains(error(wired), "not an nl80211"), "non-wireless interface rejected");
    auto managed = good; managed.iftype = 2;
    require(contains(error(managed), "managed mode, not OCB"), "non-OCB iftype rejected, never changed");
    auto unjoined = good; unjoined.frequency_mhz.reset(); unjoined.width_mhz.reset();
    require(contains(error(unjoined), "has not joined"), "OCB without channel rejected");
    auto narrow = good; narrow.width_mhz = 5;
    require(contains(error(narrow), "5 MHz"), "5 MHz width rejected: 10 MHz airtime model would underestimate");
    auto band = good; band.frequency_mhz = 2412;
    require(contains(error(band), "5 GHz"), "non-5 GHz channel rejected for OFDM-only airtime model");
    auto wide = good; wide.width_mhz = 20; wide.center_freq1_mhz = 5900;
    require(radio::validate_ocb_topology(wide, {}, {}).width_mhz == 20, "20 MHz accepted (10 MHz model is conservative)");

    // Different virtual interface names on the same PHY are intentional.
    auto cbr = good; cbr.name = "survey0"; cbr.iftype = radio::nl80211_iftype_monitor; cbr.link_type = 803;
    auto mon = cbr; mon.name = "mon0";
    require(radio::validate_ocb_topology(good, {&cbr, &mon}, {"CBR measurement", "DCC_NET monitor"}).notes.empty(),
        "differently named interfaces on the same PHY and channel accepted");
    auto other_phy = cbr; other_phy.wiphy = 1;
    require(contains(error(good, {&other_phy}, {"CBR measurement"}), "must share the PHY"), "different PHY rejected");
    auto other_channel = cbr; other_channel.frequency_mhz = 5910; other_channel.center_freq1_mhz = 5910;
    require(contains(error(good, {&other_channel}, {"CBR measurement"}), "5910"), "different channel rejected");
    auto other_width = cbr; other_width.width_mhz = 20;
    require(!error(good, {&other_width}, {"CBR measurement"}).empty(), "different width rejected");
    auto unknown_channel = cbr; unknown_channel.frequency_mhz.reset(); unknown_channel.width_mhz.reset();
    result = radio::validate_ocb_topology(good, {&unknown_channel}, {"CBR measurement"});
    require(result.notes.size() == 1 && contains(result.notes[0], "not verified"),
        "unverifiable auxiliary channel is reported explicitly, not silently accepted");
    std::cout << "OCB topology validation tests passed\n";
}
