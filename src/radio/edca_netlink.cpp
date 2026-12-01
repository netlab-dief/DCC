#include "radio/edca_netlink.h"

#include <netlink/genl/ctrl.h>
#include <netlink/genl/genl.h>
#include <netlink/netlink.h>
#include <linux/nl80211.h>
#include <net/if.h>
#include <sys/socket.h>
#include <sys/time.h>

#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>

namespace edca {
namespace {

unsigned read_module_param(const char* name) {
    std::ifstream in(std::string("/sys/module/ath11k/parameters/") + name);
    unsigned long value = 0;
    if (!(in >> value) || value > 0xFFFF) return 0;
    return static_cast<unsigned>(value);
}

int ack_error(sockaddr_nl*, nlmsgerr* err, void* arg) {
    *static_cast<int*>(arg) = err->error;
    return NL_STOP;
}

int ack_done(nl_msg*, void* arg) {
    *static_cast<int*>(arg) = 0;
    return NL_STOP;
}

} // namespace

Table driver_defaults() {
    auto t = ocb_defaults();
    auto& vo = t[std::size_t(Ac::vo)];
    if (auto v = read_module_param("ocb_vo_aifsn")) vo.aifsn = v;
    if (auto v = read_module_param("ocb_vo_cwmin")) vo.cwmin = v;
    if (auto v = read_module_param("ocb_vo_cwmax")) vo.cwmax = v;
    return t;
}

void require_ath11k(const std::string& iface) {
    std::error_code ec;
    const auto driver = std::filesystem::read_symlink("/sys/class/net/" + iface + "/device/driver", ec);
    if (ec) throw std::runtime_error("cannot read the driver of " + iface + " (does it exist?)");
    const auto name = driver.filename().string();
    if (name.rfind("ath11k", 0) != 0)
        throw std::runtime_error(iface + " uses driver '" + name + "', not ath11k: EDCA via WMI testmode refused");
}

int send_wmm_params(const std::string& iface, std::uint32_t vdev_id, const Table& table) {
    const auto testdata = build_testdata(build_wmm_cmd(vdev_id, table));
    const unsigned ifindex = if_nametoindex(iface.c_str());
    if (!ifindex) return -ENODEV;

    std::unique_ptr<nl_sock, decltype(&nl_socket_free)> sock(nl_socket_alloc(), nl_socket_free);
    if (!sock) return -ENOMEM;
    if (genl_connect(sock.get()) < 0) return -ECONNREFUSED;
    // Never block the caller (the DCC main loop) on a stuck driver.
    timeval timeout{2, 0};
    setsockopt(nl_socket_get_fd(sock.get()), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    const int family = genl_ctrl_resolve(sock.get(), "nl80211");
    if (family < 0) return -ENOENT;

    std::unique_ptr<nl_msg, decltype(&nlmsg_free)> msg(nlmsg_alloc(), nlmsg_free);
    if (!msg) return -ENOMEM;
    if (!genlmsg_put(msg.get(), NL_AUTO_PORT, NL_AUTO_SEQ, family, 0, 0, NL80211_CMD_TESTMODE, 0) ||
        nla_put_u32(msg.get(), NL80211_ATTR_IFINDEX, ifindex) < 0 ||
        nla_put(msg.get(), NL80211_ATTR_TESTDATA, static_cast<int>(testdata.size()), testdata.data()) < 0)
        return -EMSGSIZE;

    int result = 1;
    std::unique_ptr<nl_cb, decltype(&nl_cb_put)> cb(nl_cb_alloc(NL_CB_DEFAULT), nl_cb_put);
    if (!cb) return -ENOMEM;
    nl_cb_err(cb.get(), NL_CB_CUSTOM, ack_error, &result);
    nl_cb_set(cb.get(), NL_CB_ACK, NL_CB_CUSTOM, ack_done, &result);
    if (nl_send_auto(sock.get(), msg.get()) < 0) return -EIO;
    while (result > 0) {
        if (nl_recvmsgs(sock.get(), cb.get()) < 0 && result > 0) return -ETIMEDOUT;
    }
    return result;
}

std::string explain_error(int err) {
    switch (-err) {
    case EPERM: return "permission denied (root required)";
    case EOPNOTSUPP: return "testmode or WMI passthrough not supported by this driver";
    case ENETDOWN: return "radio not running (OCB interface down or firmware restarting)";
    case ENODEV: return "interface not found";
    case EINVAL: return "rejected by the driver";
    case ETIMEDOUT: return "no answer from nl80211";
    default: return std::strerror(-err);
    }
}

} // namespace edca
