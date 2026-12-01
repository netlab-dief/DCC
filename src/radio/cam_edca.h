#pragma once
// --cam-edca: applies the EDCA parameters of a chosen access category to the
// BE queue of the ath11k OCB vdev. On ath11k, group-addressed CAMs always use
// BE (measured, see docs/edca-set.md), so BE is the queue that matters.

#include "radio/edca_wmi.h"

#include <chrono>
#include <cstdint>
#include <string>

class CamEdca {
public:
    using Clock = std::chrono::steady_clock;
    // mac80211 silently restores its defaults on reconfiguration (OCB
    // leave/join, interface down/up, firmware recovery) and the firmware has
    // no readback, so the values are sent again periodically.
    static constexpr std::chrono::seconds reassert_period{5};

    CamEdca(std::string interface, std::uint32_t vdev_id, edca::Ac cam_class);
    ~CamEdca();
    CamEdca(const CamEdca&) = delete;
    CamEdca& operator=(const CamEdca&) = delete;

    // Checks the driver and sends the parameters; throws on any failure.
    void start();
    // Call regularly (e.g. once per second); resends every reassert_period.
    void tick(Clock::time_point now = Clock::now());
    // Sends the driver defaults back; never throws. Called by the destructor.
    void restore() noexcept;

    const edca::Table& table() const { return table_; }
    // Table sent for a CAM class: driver defaults with BE replaced by the
    // standard (mac80211 OCB / EN 302 663) row of cam_class.
    static edca::Table table_for(edca::Ac cam_class, const edca::Table& defaults) {
        auto table = defaults;
        table[std::size_t(edca::Ac::be)] = edca::ocb_defaults()[std::size_t(cam_class)];
        return table;
    }

private:
    std::string interface_;
    std::uint32_t vdev_id_;
    edca::Ac cam_class_;
    edca::Table defaults_{};
    edca::Table table_{};
    bool active_ = false;
    bool failing_ = false;
    Clock::time_point last_sent_{};
};
