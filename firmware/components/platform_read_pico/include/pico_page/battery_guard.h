#pragma once

#include "pico_page/platform_power.h"

#include <optional>

namespace pico_page::platform {

/** Confirms that an uncharged battery stays at the protection level across several PMU samples. */
class BatteryGuard {
public:
    static constexpr int protect_percent = 5;
    /**
     * The PMU maps 3300 mV to 5% and never raises the percentage while discharging, so one sample
     * taken under load can pin it low. Its critical flag clears at 3400 mV; use the same margin.
     */
    static constexpr int recovered_millivolts = 3400;
    /** Spans at least three of the PMU's 30-second samples. */
    static constexpr std::int64_t confirm_us = 75'000'000;

    bool update(const Battery& reading, std::int64_t now_us) {
        if (!reading.valid || reading.charging || reading.percent > protect_percent ||
            reading.millivolts > recovered_millivolts) {
            low_since_us_.reset();
            return false;
        }
        if (!low_since_us_) low_since_us_ = now_us;
        return now_us - *low_since_us_ >= confirm_us;
    }

    bool low() const { return low_since_us_.has_value(); }

private:
    std::optional<std::int64_t> low_since_us_;
};

}
