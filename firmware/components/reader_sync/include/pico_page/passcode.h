#pragma once
#include <chrono>
#include <cstddef>
#include <string>
#include <string_view>

namespace pico_page::passcode {

inline constexpr std::size_t digit_count = 4;

/** One passcode shared by the lock screen and the private shelf. Holds a salted digest, never the digits. */
struct Record {
    std::string salt, digest;
    bool lock_screen = false;
};

enum class State { Missing, Ready, Unreadable };

/**
 * Finishes an interrupted replacement, then reads PicoPage/lock.toml. Missing means that no passcode
 * is set or that no card is mounted. Unreadable covers I/O errors and invalid contents; the caller must not treat it as Missing.
 */
State load(const std::string& card_root, Record& record);

/** Derives a record with a fresh random salt. False for anything but digit_count digits or a failed backend. */
bool create(std::string_view digits, bool lock_screen, Record& record);
bool matches(const Record& record, std::string_view digits);

/** Replaces PicoPage/lock.toml. False leaves the caller's previous record in effect; error is for logs. */
bool save(const std::string& card_root, const Record& record, std::string& error);

/** Consecutive failures across every passcode prompt. Kept in memory, so a restart clears it. */
class Attempts {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr int limit = 5;
    static constexpr std::chrono::seconds wait{30};

    bool blocked(Clock::time_point now) const { return failures_ >= limit && now < retry_at_; }
    void fail(Clock::time_point now) {
        if (failures_ >= limit) failures_ = 0;
        if (++failures_ == limit) retry_at_ = now + wait;
    }
    void succeed() { failures_ = 0; }

private:
    int failures_ = 0;
    Clock::time_point retry_at_{};
};

}
