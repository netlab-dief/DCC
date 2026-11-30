#pragma once
#include "dcc/dcc_access.h"
#include "radio/cbr_source.h"
#include <string>

// survey: CBR measurement interface. control: interface receiving TX power and
// bitrate (multicast rate on OCB); empty = survey, the historical behaviour.
// With --cam-tx-ocb the control interface is the OCB TX netdev, because both
// settings are per virtual interface in mac80211.
std::unique_ptr<DccRadio> make_linux_dcc_radio(std::string survey, std::string monitor, bool fake_cbr,
    CbrSourceOptions cbr_source = {}, std::string control = {});
