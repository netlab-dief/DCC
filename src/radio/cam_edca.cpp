#include "radio/cam_edca.h"

#include "common/console_log.h"
#include "radio/edca_netlink.h"

#include <iostream>
#include <stdexcept>
#include <utility>

namespace {
std::string describe(const edca::Params& p) {
    return "AIFSN " + std::to_string(p.aifsn) + ", CW " + std::to_string(p.cwmin) + "-" + std::to_string(p.cwmax);
}
} // namespace

CamEdca::CamEdca(std::string interface, std::uint32_t vdev_id, edca::Ac cam_class)
    : interface_(std::move(interface)), vdev_id_(vdev_id), cam_class_(cam_class) {}

CamEdca::~CamEdca() { restore(); }

void CamEdca::start() {
    edca::require_ath11k(interface_);
    defaults_ = edca::driver_defaults();
    table_ = table_for(cam_class_, defaults_);
    const int err = edca::send_wmm_params(interface_, vdev_id_, table_);
    if (err) throw std::runtime_error("--cam-edca: parametri EDCA non applicati su " + interface_ + " (vdev " +
                                      std::to_string(vdev_id_) + "): " + edca::explain_error(err));
    active_ = true;
    last_sent_ = Clock::now();
    const auto& be = table_[std::size_t(edca::Ac::be)];
    ConsoleLine() << "[CAM EDCA] Coda BE di " << interface_ << " (vdev " << vdev_id_ << ") impostata con i parametri "
                  << edca::ac_names[std::size_t(cam_class_)] << ": " << describe(be)
                  << " (i CAM broadcast su ath11k usano sempre BE); riapplicati ogni "
                  << reassert_period.count() << " s" << std::endl;
}

void CamEdca::tick(Clock::time_point now) {
    if (!active_ || now - last_sent_ < reassert_period) return;
    last_sent_ = now;
    const int err = edca::send_wmm_params(interface_, vdev_id_, table_);
    if (err && !failing_) {
        ConsoleLine(std::cerr) << "[CAM EDCA] ATTENZIONE: riapplicazione fallita (" << edca::explain_error(err)
                               << "); nuovo tentativo ogni " << reassert_period.count() << " s" << std::endl;
    } else if (!err && failing_) {
        ConsoleLine() << "[CAM EDCA] Parametri EDCA riapplicati" << std::endl;
    }
    failing_ = err != 0;
}

void CamEdca::restore() noexcept {
    if (!active_) return;
    active_ = false;
    try {
        const int err = edca::send_wmm_params(interface_, vdev_id_, defaults_);
        if (err)
            ConsoleLine(std::cerr) << "[CAM EDCA] ATTENZIONE: default EDCA non ripristinati ("
                                   << edca::explain_error(err) << ")" << std::endl;
        else
            ConsoleLine() << "[CAM EDCA] Parametri EDCA predefiniti ripristinati su " << interface_ << std::endl;
    } catch (...) {
    }
}
