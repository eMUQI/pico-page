#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>

namespace pico_page::platform {

/** Estimates the level of a discharging battery from successive PMU voltage samples. */
class BatteryLevel {
public:
    static constexpr std::size_t window = 9;
    static constexpr int rise_percent = 5;

    void add_sample(int millivolts) {
        samples_[next_] = millivolts;
        next_ = (next_ + 1) % window;
        count_ = std::min(count_ + 1, window);
        auto sorted = samples_;
        const auto middle = sorted.begin() + count_ / 2;
        std::nth_element(sorted.begin(), middle, sorted.begin() + count_);
        const int measured = percent_at(*middle);
        if (!percent_ || measured < *percent_ || measured >= *percent_ + rise_percent) percent_ = measured;
    }

    void reset() { *this = {}; }

    std::optional<int> percent() const { return percent_; }

private:
    struct CurvePoint {
        int millivolts;
        int permille;
    };

    /** Voltage table published for the PMU firmware. */
    static constexpr std::array curve{
        CurvePoint{3050, 0},   CurvePoint{3150, 20},  CurvePoint{3300, 50},  CurvePoint{3450, 70},
        CurvePoint{3550, 110}, CurvePoint{3600, 200}, CurvePoint{3650, 330}, CurvePoint{3700, 450},
        CurvePoint{3800, 620}, CurvePoint{3900, 780}, CurvePoint{4000, 900}, CurvePoint{4100, 960},
        CurvePoint{4200, 1000},
    };

    static int percent_at(int millivolts) {
        if (millivolts <= curve.front().millivolts) return 0;
        for (std::size_t i = 1; i < curve.size(); ++i) {
            const auto& low = curve[i - 1];
            const auto& high = curve[i];
            if (millivolts > high.millivolts) continue;
            return (low.permille + (millivolts - low.millivolts) * (high.permille - low.permille) /
                                       (high.millivolts - low.millivolts)) / 10;
        }
        return 100;
    }

    std::array<int, window> samples_{};
    std::size_t count_ = 0;
    std::size_t next_ = 0;
    std::optional<int> percent_;
};

}
