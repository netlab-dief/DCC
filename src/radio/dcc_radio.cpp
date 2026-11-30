#include "radio/dcc_radio.h"
#include "radio/CBRReader.h"
#include "radio/TxPowerManager.h"
#include "radio/rate_manager.h"
#include <fstream>
#include <stdexcept>

namespace {
class LinuxDccRadio final : public DccRadio {
public:
    LinuxDccRadio(std::string survey, std::string monitor, bool fake, CbrSourceOptions cbr_source, std::string control)
        : survey_(std::move(survey)), monitor_(std::move(monitor)),
          control_(control.empty() ? survey_ : std::move(control)), fake_(fake),
          cbr_source_(std::move(cbr_source)) {}
    void start() override {
        from_file_ = false;
        setup_reader();
        // Configure the controlled TX interface, not the radiotap injection interface.
        // A monitor interface may reject SET_TX_BITRATE_MASK entirely.
        rate_.setup_rate_manager(control_);
    }
    float read_cbr() override {
        float value = -1;
        bool file_read = false;
        if (fake_) {
            std::ifstream input("fake_cbr_value");
            file_read = static_cast<bool>(input >> value);
        }
        if (!file_read) {
            if (from_file_) setup_reader();
            reader_.wrapper_start_reading_cbr();
            value = reader_.get_current_cbr();
        }
        const bool changed = file_read != from_file_;
        from_file_ = file_read;
        return changed ? -1 : value;
    }
    void configure(int power, int bitrate) override {
        if (!power_.set_tx_power(control_, power, true))
            throw std::runtime_error("DCC_ACC TX power configuration failed");
        if (!rate_.set_fixed_rate_netlink(bitrate))
            throw std::runtime_error("DCC_ACC bitrate configuration failed");
    }
    std::optional<double> configured_power_dbm() override { return power_.get_tx_power(control_); }
private:
    // The selected backend is the only radio CBR source: no fallback between backends.
    void setup_reader() {
        if (cbr_source_.backend == CbrSourceOptions::Backend::htt)
            reader_.setupHttCBRReader(cbr_source_.verbose, survey_, cbr_source_.htt_debugfs_path);
        else
            reader_.setupCBRReader(cbr_source_.verbose, survey_);
    }
    std::string survey_, monitor_, control_;
    bool fake_, from_file_ = false;
    CbrSourceOptions cbr_source_;
    CBRReader reader_;
    TxPowerManager power_;
    RateManager rate_;
};
}

std::unique_ptr<DccRadio> make_linux_dcc_radio(std::string survey, std::string monitor, bool fake_cbr,
    CbrSourceOptions cbr_source, std::string control) {
    return std::make_unique<LinuxDccRadio>(std::move(survey), std::move(monitor), fake_cbr, std::move(cbr_source),
        std::move(control));
}
