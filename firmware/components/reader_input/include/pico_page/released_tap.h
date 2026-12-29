#pragma once

#include "pico_page/platform_input.h"
#include <cstdlib>
#include <optional>

namespace pico_page::input {

using platform::Event;
using platform::EventKind;
using platform::EventPhase;

inline constexpr std::int64_t kLongPressUs = 600 * 1000;

inline constexpr int kSwipeMinPx = 60;
inline constexpr std::int64_t kSwipeMaxUs = 700 * 1000;
inline constexpr int kLongPressSlopPx = 28;
inline constexpr int kSwipeAngleRatio = 173;
inline constexpr int kSwipeAngleScale = 100;

enum class ReleasedGesture { Tap, Previous, Next, Ignore };

inline ReleasedGesture released_gesture(const Event& begin, const Event& end) {
    if (begin.kind != EventKind::Touch || end.kind != EventKind::Touch ||
        begin.phase != EventPhase::Begin || end.phase != EventPhase::End ||
        begin.sequence != end.sequence || end.time_us < begin.time_us) return ReleasedGesture::Ignore;
    const auto dx = static_cast<std::int64_t>(end.x) - begin.x;
    const auto dy = static_cast<std::int64_t>(end.y) - begin.y;
    const auto ax = std::abs(dx), ay = std::abs(dy);
    if (ax < kSwipeMinPx && ay < kSwipeMinPx) return ReleasedGesture::Tap;
    if (ax >= kSwipeMinPx && end.time_us - begin.time_us <= kSwipeMaxUs &&
        ax * kSwipeAngleScale >= ay * kSwipeAngleRatio)
        return dx < 0 ? ReleasedGesture::Next : ReleasedGesture::Previous;
    return ReleasedGesture::Ignore;
}

inline bool short_tap_started_during_frame(const Event& begin, const Event& end,
                                           std::int64_t frame_start_us, std::int64_t frame_settled_us) {
    return begin.time_us >= frame_start_us && begin.time_us < frame_settled_us &&
        released_gesture(begin, end) == ReleasedGesture::Tap && end.time_us - begin.time_us < kLongPressUs;
}

/** Touch contacts must stay within the sampled slop. Key holds require an assigned action. */
inline bool long_press(const Event& begin, const Event& end, bool key_hold_enabled = false) {
    if (begin.kind != end.kind || begin.sequence != end.sequence ||
        end.time_us - begin.time_us < kLongPressUs) return false;
    if (begin.kind != EventKind::Touch)
        return key_hold_enabled && (begin.kind == EventKind::K1 || begin.kind == EventKind::K2 ||
                                    begin.kind == EventKind::K3);
    return std::abs(static_cast<std::int64_t>(end.x) - begin.x) <= kLongPressSlopPx &&
        std::abs(static_cast<std::int64_t>(end.y) - begin.y) <= kLongPressSlopPx &&
        std::abs(static_cast<std::int64_t>(end.min_x) - begin.x) <= kLongPressSlopPx &&
        std::abs(static_cast<std::int64_t>(end.max_x) - begin.x) <= kLongPressSlopPx &&
        std::abs(static_cast<std::int64_t>(end.min_y) - begin.y) <= kLongPressSlopPx &&
        std::abs(static_cast<std::int64_t>(end.max_y) - begin.y) <= kLongPressSlopPx;
}

/** Retains the initial target until release or an explicit long press, unless the frame changes. */
class ReleasedTap {
public:
    bool pending() const { return held_.has_value(); }
    /** Returns a candidate at the threshold. The owner consumes it only if the target supports a hold. */
    std::optional<Event> due(std::int64_t now_us, std::uint64_t frame) const {
        if (held_ && frame == frame_) {
            auto current = latest_;
            current.time_us = now_us;
            if (long_press(*held_, current, true)) return held_;
        }
        return std::nullopt;
    }
    std::optional<Event> accept(const Event& event, std::uint64_t frame) {
        if (event.kind == EventKind::InputReset) {
            held_.reset();
            return std::nullopt;
        }
        if (event.phase == EventPhase::Begin) {
            if (!held_) { held_ = latest_ = event; frame_ = frame; }
            return std::nullopt;
        }
        if (!held_ || held_->sequence != event.sequence) return std::nullopt;
        if (event.phase == EventPhase::Move) { latest_ = event; return std::nullopt; }
        const auto tap = held_;
        held_.reset();
        return event.phase == EventPhase::End && frame == frame_ ? tap : std::nullopt;
    }
private:
    std::optional<Event> held_;
    Event latest_;
    std::uint64_t frame_ = 0;
};

}
