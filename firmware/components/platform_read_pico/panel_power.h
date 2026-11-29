#pragma once

#include <cstdint>

namespace pico_page::platform {

class PanelPower {
public:
    bool off() const { return state_ == State::Off; }
    bool shutdown_unconfirmed() const { return state_ == State::ShutdownUnconfirmed; }
    bool shutdown_due(std::int64_t now_us) const {
        return deadline_us_ && now_us >= deadline_us_;
    }

    void power_requested() { state_ = State::Active; }

    void frame_presented(std::int64_t now_us) { deadline_us_ = now_us + idle_us; }

    void shutdown_attempted(bool confirmed, std::int64_t now_us) {
        if (confirmed) {
            *this = {};
            return;
        }
        state_ = State::ShutdownUnconfirmed;
        deadline_us_ = 0;
        if (retries_left_ > 0) {
            --retries_left_;
            deadline_us_ = now_us + retry_interval_us;
        }
    }

private:
    enum class State { Off, Active, ShutdownUnconfirmed };
    static constexpr std::int64_t idle_us = 8'000'000;
    static constexpr std::int64_t retry_interval_us = 1'000'000;
    static constexpr unsigned max_retries = 2;

    State state_ = State::Off;
    std::int64_t deadline_us_ = 0;
    unsigned retries_left_ = max_retries;
};

}
