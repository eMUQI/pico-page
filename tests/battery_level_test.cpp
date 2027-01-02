#include "pico_page/battery_level.h"
#include <cassert>

int main() {
    using pico_page::platform::BatteryLevel;
    const auto level_at = [](int millivolts) {
        BatteryLevel level;
        level.add_sample(millivolts);
        return *level.percent();
    };
    const auto repeat = [](BatteryLevel& level, int millivolts, std::size_t times) {
        for (std::size_t i = 0; i < times; ++i) level.add_sample(millivolts);
    };
    assert(!BatteryLevel{}.percent());
    assert(level_at(2700) == 0 && level_at(3050) == 0 && level_at(3300) == 5 && level_at(3600) == 20);
    assert(level_at(3675) == 39 && level_at(3700) == 45 && level_at(4200) == 100 && level_at(4400) == 100);

    BatteryLevel level;
    repeat(level, 3700, BatteryLevel::window);
    repeat(level, 3650, BatteryLevel::window / 2);
    assert(level.percent() == 45);
    level.add_sample(3650);
    assert(level.percent() == 33);

    repeat(level, 3669, BatteryLevel::window);
    assert(level.percent() == 33);
    repeat(level, 3671, BatteryLevel::window);
    assert(level.percent() == 38);

    BatteryLevel started_under_load;
    started_under_load.add_sample(3660);
    assert(started_under_load.percent() == 35);
    started_under_load.add_sample(3700);
    assert(started_under_load.percent() == 45);

    level.reset();
    assert(!level.percent());
    level.add_sample(4000);
    assert(level.percent() == 90);
}
