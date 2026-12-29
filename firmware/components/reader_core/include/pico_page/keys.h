#pragma once

#include <array>
#include <cstdint>

namespace pico_page {

enum class KeyAction : std::uint8_t { Previous, Next, Refresh, Toolbar, Back, Home, None, Sleep };
enum class KeyBinding : std::uint8_t { K1, K2, K3, K1Hold, K3Hold };
inline constexpr std::array key_bindings{
    KeyBinding::K1, KeyBinding::K2, KeyBinding::K3, KeyBinding::K1Hold, KeyBinding::K3Hold
};

constexpr bool is_hold(KeyBinding binding) {
    return binding == KeyBinding::K1Hold || binding == KeyBinding::K3Hold;
}

constexpr bool valid_key_action(KeyBinding binding, KeyAction action) {
    switch (action) {
    case KeyAction::Previous:
    case KeyAction::Next:
    case KeyAction::Refresh: return !is_hold(binding);
    case KeyAction::Sleep: return is_hold(binding);
    case KeyAction::Toolbar:
    case KeyAction::Back:
    case KeyAction::Home:
    case KeyAction::None: return true;
    }
    return false;
}

class KeySettings {
public:
    KeyAction operator[](KeyBinding binding) const { return actions_[static_cast<unsigned>(binding)]; }
    KeyAction& operator[](KeyBinding binding) { return actions_[static_cast<unsigned>(binding)]; }
    bool invalid(KeyBinding binding) const { return invalid_mask_ & (1u << static_cast<unsigned>(binding)); }
    void set_invalid(KeyBinding binding, bool invalid) {
        const auto bit = 1u << static_cast<unsigned>(binding);
        if (invalid) invalid_mask_ |= bit;
        else invalid_mask_ &= ~bit;
    }
    bool operator==(const KeySettings& other) const {
        return actions_ == other.actions_ && invalid_mask_ == other.invalid_mask_;
    }
    bool operator!=(const KeySettings& other) const { return !(*this == other); }

private:
    std::array<KeyAction, key_bindings.size()> actions_{
        KeyAction::Previous, KeyAction::Refresh, KeyAction::Next, KeyAction::None, KeyAction::None
    };
    std::uint8_t invalid_mask_ = 0;
};

}
