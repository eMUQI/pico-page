#pragma once

#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>

namespace pico_page::clock_time {
inline constexpr std::int64_t floor = 1704067200;
inline constexpr std::int64_t ceiling = 4102444799;
inline constexpr std::int64_t unix_seconds_per_day = 86400;
inline constexpr int default_offset_minutes = 8 * 60;

struct FixedTimezone {
    int offset_minutes;
    std::string_view label;
    std::string_view city_key;
};

inline constexpr std::array timezones{
    FixedTimezone{-720, "UTC-12", "贝克岛"},
    FixedTimezone{-660, "UTC-11", "帕果帕果"},
    FixedTimezone{-600, "UTC-10", "檀香山"},
    FixedTimezone{-570, "UTC-9:30", "马克萨斯群岛"},
    FixedTimezone{-540, "UTC-9", "安克雷奇"},
    FixedTimezone{-480, "UTC-8", "洛杉矶"},
    FixedTimezone{-420, "UTC-7", "丹佛"},
    FixedTimezone{-360, "UTC-6", "墨西哥城"},
    FixedTimezone{-300, "UTC-5", "纽约"},
    FixedTimezone{-240, "UTC-4", "加拉加斯"},
    FixedTimezone{-210, "UTC-3:30", "圣约翰斯"},
    FixedTimezone{-180, "UTC-3", "圣保罗"},
    FixedTimezone{-120, "UTC-2", "南乔治亚岛"},
    FixedTimezone{-60, "UTC-1", "普拉亚"},
    FixedTimezone{0, "UTC+0", "伦敦"},
    FixedTimezone{60, "UTC+1", "巴黎"},
    FixedTimezone{120, "UTC+2", "开罗"},
    FixedTimezone{180, "UTC+3", "伊斯坦布尔"},
    FixedTimezone{210, "UTC+3:30", "德黑兰"},
    FixedTimezone{240, "UTC+4", "迪拜"},
    FixedTimezone{270, "UTC+4:30", "喀布尔"},
    FixedTimezone{300, "UTC+5", "卡拉奇"},
    FixedTimezone{330, "UTC+5:30", "新德里"},
    FixedTimezone{345, "UTC+5:45", "加德满都"},
    FixedTimezone{360, "UTC+6", "达卡"},
    FixedTimezone{390, "UTC+6:30", "仰光"},
    FixedTimezone{420, "UTC+7", "曼谷 · 河内"},
    FixedTimezone{480, "UTC+8", "北京 · 新加坡"},
    FixedTimezone{525, "UTC+8:45", "尤克拉"},
    FixedTimezone{540, "UTC+9", "东京 · 首尔"},
    FixedTimezone{570, "UTC+9:30", "达尔文"},
    FixedTimezone{600, "UTC+10", "布里斯班"},
    FixedTimezone{630, "UTC+10:30", "豪勋爵岛"},
    FixedTimezone{660, "UTC+11", "努美阿"},
    FixedTimezone{720, "UTC+12", "奥克兰"},
    FixedTimezone{765, "UTC+12:45", "查塔姆群岛"},
    FixedTimezone{780, "UTC+13", "阿皮亚"},
    FixedTimezone{840, "UTC+14", "基里蒂马蒂岛"},
};

inline constexpr const FixedTimezone* timezone(int offset_minutes) {
    for (const auto& zone : timezones)
        if (zone.offset_minutes == offset_minutes) return &zone;
    return nullptr;
}

inline constexpr const FixedTimezone* timezone(std::string_view label) {
    for (const auto& zone : timezones)
        if (zone.label == label) return &zone;
    return nullptr;
}

inline constexpr bool valid(std::int64_t utc_seconds) {
    return utc_seconds >= floor && utc_seconds <= ceiling;
}

inline constexpr std::optional<std::int64_t> local_seconds(std::int64_t utc_seconds, int offset_minutes) {
    const auto offset_seconds = static_cast<std::int64_t>(offset_minutes) * 60;
    if ((offset_seconds > 0 && utc_seconds > std::numeric_limits<std::int64_t>::max() - offset_seconds) ||
        (offset_seconds < 0 && utc_seconds < std::numeric_limits<std::int64_t>::min() - offset_seconds)) return {};
    return utc_seconds + offset_seconds;
}

inline constexpr std::optional<std::int64_t> local_day(std::int64_t utc_seconds, int offset_minutes) {
    const auto seconds = local_seconds(utc_seconds, offset_minutes);
    if (!seconds) return {};
    return *seconds / unix_seconds_per_day - (*seconds % unix_seconds_per_day < 0);
}
}
