#pragma once

#include "pico_page/platform_input.h"

#include <algorithm>
#include <cstdint>
#include <optional>

namespace pico_page::input {

using platform::Event;
using platform::EventKind;

class AutoSleepTimer {
public:
    bool due(int minutes, std::int64_t now_us, std::int64_t last_activity_us) {
        if (minutes <= 0) {
            enabled_since_us_.reset();
            return false;
        }
        if (!enabled_since_us_) enabled_since_us_ = now_us;
        return now_us - std::max(*enabled_since_us_, last_activity_us) >= minutes * 60'000'000LL;
    }
private:
    std::optional<std::int64_t> enabled_since_us_ = 0;
};

class SleepInput {
public:
    void begin() { *this = {}; active_ = true; }
    bool active() const { return active_; }
    /** Restoration and radio teardown must both finish before a retained power intent runs. */
    bool ready(bool page_ready, bool network_idle) const { return active_ && page_ready && network_idle; }
    void clear() { *this = {}; }
    static bool ignores(EventKind kind) {
        return kind == EventKind::Touch || kind == EventKind::K1 ||
               kind == EventKind::K2 || kind == EventKind::K3 || kind == EventKind::InputReset;
    }
    void accept(const Event& event) {
        if (!active_) return;
        if (event.kind == EventKind::PowerLong) { menu_ = true; power_ = false; return; }
        if (event.kind == EventKind::Power && !menu_) power_ = !power_;
    }
    bool menu() const { return menu_; }
    bool power() const { return power_; }
private:
    bool active_ = false, menu_ = false, power_ = false;
};
static_assert(sizeof(SleepInput) <= 3, "Sleep cancellation retains only power flags");

}
