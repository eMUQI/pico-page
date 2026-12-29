#include "pico_page/battery_guard.h"
#include <cassert>

int main() {
    using namespace pico_page::platform;
    constexpr std::int64_t sample_us = 30'000'000;
    const Battery low{true, 5, 3300};
    const auto confirmed = [&](BatteryGuard& guard, std::int64_t start_us) {
        return !guard.update(low, start_us) && !guard.update(low, start_us + BatteryGuard::confirm_us - 1) &&
               guard.update(low, start_us + BatteryGuard::confirm_us);
    };
    static_assert(BatteryGuard::confirm_us > 2 * sample_us);
    BatteryGuard guard;
    assert(confirmed(guard, 0));
    assert(guard.update({true, 0, 3050}, 4 * sample_us));

    // Each reading interrupts the confirmation, which then starts over.
    const Battery interruptions[] = {
        {true, 5, 3300, true},   // charging
        {false, 0, 0},           // unreadable
        {true, 6, 3340},         // above the level
        {true, 5, 3401},         // one sample sagged under load, and the PMU keeps its percentage
    };
    std::int64_t now_us = 1'000'000'000;
    for (const auto& interruption : interruptions) {
        guard = {};
        assert(!guard.update(low, now_us) && !guard.update(low, now_us + 2 * sample_us));
        assert(!guard.update(interruption, now_us + 2 * sample_us + 1));
        assert(confirmed(guard, now_us + BatteryGuard::confirm_us));
        assert(!guard.update(interruption, now_us + 5 * BatteryGuard::confirm_us));
        now_us += 10 * BatteryGuard::confirm_us;
    }
}
