#pragma once

#include <cstdint>

namespace pico_page {
inline constexpr std::uint64_t kMaxEpubBytes = 256ULL * 1024 * 1024;
inline constexpr std::uint64_t kMaxTxtBytes = 64ULL * 1024 * 1024;
}
