#include "radio/ocb_topology.h"
#include "common/bounded_io.h"

#include <cerrno>
#include <cstring>
#include <memory>
#include <linux/nl80211.h>
#include <net/if.h>
#include <net/if_arp.h>
#include <netlink/genl/ctrl.h>
#include <netlink/genl/genl.h>
#include <netlink/netlink.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

static_assert(radio::nl80211_iftype_ocb == NL80211_IFTYPE_OCB, "nl80211 OCB iftype");
static_assert(radio::nl80211_iftype_monitor == NL80211_IFTYPE_MONITOR, "nl80211 monitor iftype");
static_assert(radio::arphrd_ether == ARPHRD_ETHER, "ARPHRD_ETHER");

namespace radio {
namespace {
int width_mhz(std::uint32_t width) {
    switch (width) {
    case NL80211_CHAN_WIDTH_5: return 5;
    case NL80211_CHAN_WIDTH_10: return 10;
    case NL80211_CHAN_WIDTH_20_NOHT: case NL80211_CHAN_WIDTH_20: return 20;
    case NL80211_CHAN_WIDTH_40: return 40;
    case NL80211_CHAN_WIDTH_80: return 80;
    case NL80211_CHAN_WIDTH_80P80: case NL80211_CHAN_WIDTH_160: return 160;
    default: return -1;
    }
}

int parse_interface(nl_msg* reply, void* context) {
    auto& out = *static_cast<WirelessInterface*>(context);
    auto* header = static_cast<genlmsghdr*>(nlmsg_data(nlmsg_hdr(reply)));
    nlattr* attrs[NL80211_ATTR_MAX + 1] = {};
    if (nla_parse(attrs, NL80211_ATTR_MAX, genlmsg_attrdata(header, 0), genlmsg_attrlen(header, 0), nullptr) < 0)
        return NL_SKIP;
    auto u32 = [&](int id) -> std::optional<std::uint32_t> {
        if (!attrs[id] || nla_len(attrs[id]) < static_cast<int>(sizeof(std::uint32_t))) return {};
        return nla_get_u32(attrs[id]);
    };
    out.wiphy = u32(NL80211_ATTR_WIPHY);
    out.iftype = u32(NL80211_ATTR_IFTYPE);
    out.frequency_mhz = u32(NL80211_ATTR_WIPHY_FREQ);
    if (const auto width = u32(NL80211_ATTR_CHANNEL_WIDTH)) out.width_mhz = width_mhz(*width);
    out.center_freq1_mhz = u32(NL80211_ATTR_CENTER_FREQ1);
    return NL_OK;
}
} // namespace

WirelessInterface query_wireless_interface(const std::string& name) {
    WirelessInterface out;
    out.name = name;
    if (name.empty() || name.size() >= IFNAMSIZ || name.find('/') != std::string::npos)
        throw std::runtime_error("Invalid interface name '" + name + "'");
    const int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) throw std::runtime_error(std::string("ioctl socket: ") + std::strerror(errno));
    ifreq request{};
    std::memcpy(request.ifr_name, name.c_str(), name.size() + 1);
    const bool flags = ioctl(fd, SIOCGIFFLAGS, &request) == 0;
    const int flags_error = errno;
    if (flags) out.up = request.ifr_flags & IFF_UP;
    const bool hw = flags && ioctl(fd, SIOCGIFHWADDR, &request) == 0;
    if (hw) {
        out.link_type = request.ifr_hwaddr.sa_family;
        std::memcpy(out.mac.data(), request.ifr_hwaddr.sa_data, out.mac.size());
    }
    close(fd);
    if (!flags) throw std::runtime_error("Interface " + name + " not found: " + std::strerror(flags_error));
    if (!hw) throw std::runtime_error("Interface " + name + ": cannot read link type");

    const unsigned index = if_nametoindex(name.c_str());
    if (!index) throw std::runtime_error("Interface " + name + " disappeared");
    std::unique_ptr<nl_sock, decltype(&nl_socket_free)> socket(nl_socket_alloc(), nl_socket_free);
    if (!socket || genl_connect(socket.get()) < 0 || !set_io_timeout(nl_socket_get_fd(socket.get())))
        throw std::runtime_error("nl80211 connection failed");
    const int family = genl_ctrl_resolve(socket.get(), "nl80211");
    if (family < 0) throw std::runtime_error("nl80211 not available");
    if (nl_socket_modify_cb(socket.get(), NL_CB_VALID, NL_CB_CUSTOM, parse_interface, &out) < 0)
        throw std::runtime_error("nl80211 callback setup failed");
    std::unique_ptr<nl_msg, decltype(&nlmsg_free)> query(nlmsg_alloc(), nlmsg_free);
    if (!query || !genlmsg_put(query.get(), NL_AUTO_PORT, NL_AUTO_SEQ, family, 0, NLM_F_REQUEST,
            NL80211_CMD_GET_INTERFACE, 0) || nla_put_u32(query.get(), NL80211_ATTR_IFINDEX, index) < 0)
        throw std::runtime_error("nl80211 GET_INTERFACE message failed");
    // A non-wireless netdev returns an error: leave wiphy empty, validation reports it.
    nl_send_sync(socket.get(), query.release());
    return out;
}
} // namespace radio
