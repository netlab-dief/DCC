#pragma once
// Sends WMI_VDEV_SET_WMM_PARAMS to an ath11k vdev through the nl80211 testmode
// passthrough. Shared by DCC (--cam-edca) and tools/edca/edca-set.

#include "radio/edca_wmi.h"

#include <string>

namespace edca {

// mac80211 OCB defaults with the ath11k ocb_vo_aifsn/cwmin/cwmax module
// overrides applied to VO, i.e. what the driver sets at OCB join.
Table driver_defaults();

// Throws std::runtime_error unless <iface> is bound to an ath11k driver:
// raw WMI bytes must never reach another driver's testmode handler.
void require_ath11k(const std::string& iface);

// Returns 0 when the driver accepted the command, otherwise a negative errno.
// The firmware does not confirm the values (no readback).
int send_wmm_params(const std::string& iface, std::uint32_t vdev_id, const Table& table);

// Human-readable reason for a negative errno returned by send_wmm_params().
std::string explain_error(int err);

} // namespace edca
