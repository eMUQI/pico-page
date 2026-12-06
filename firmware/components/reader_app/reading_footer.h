#pragma once

#include "pico_page/clock_time.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <string_view>

namespace pico_page::reading_footer {
enum class Position { Pages, Chapters, ChapterName, Percent, Hidden };
enum class Device { Battery, Clock, Hidden };
inline constexpr int device_left = 540;

inline std::string percent(double fraction, bool pages_counted = true) {
    if (!std::isfinite(fraction)) return "—";
    if (!pages_counted)
        return std::to_string(static_cast<int>(std::round(std::clamp(fraction, 0.0, 1.0) * 100))) + "%";
    const auto hundredths = static_cast<int>(std::round(std::clamp(fraction, 0.0, 1.0) * 10000));
    char value[16];
    std::snprintf(value, sizeof(value), "%d.%02d%%", hundredths / 100, hundredths % 100);
    return value;
}

inline std::string display_label(std::string_view label) {
    constexpr std::size_t limit = 128;
    if (label.size() <= limit) return std::string(label);
    auto end = limit;
    while (end && (static_cast<unsigned char>(label[end]) & 0xc0) == 0x80) --end;
    return std::string(label.substr(0, end)) + "…";
}

inline std::string chapter_label(std::string_view label, std::size_t index) {
    return label.empty() ? "第 " + std::to_string(index + 1) + " 章" : display_label(label);
}

inline std::string clock(std::int64_t utc, int offset_minutes) {
    if (utc < clock_time::floor) return "—";
    const auto local = clock_time::local_seconds(utc, offset_minutes);
    if (!local) return "—";
    const auto seconds_in_day = *local % clock_time::unix_seconds_per_day;
    const auto minute = (seconds_in_day + clock_time::unix_seconds_per_day) % clock_time::unix_seconds_per_day / 60;
    char value[8];
    std::snprintf(value, sizeof(value), "%02d:%02d", static_cast<int>(minute / 60), static_cast<int>(minute % 60));
    return value;
}
}
