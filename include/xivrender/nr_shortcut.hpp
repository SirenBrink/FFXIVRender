#pragma once

namespace xivrender {
// ReShade supplies Windows virtual key codes. Trigger once for the primary
// key's press, with exactly the modifiers selected in the overlay.
struct NrShortcut {
    unsigned held = 0;

    template<class Input>
    bool poll(Input &input, unsigned key, unsigned modifiers, bool focused) {
        const bool down = key && input.is_key_down(key);
        const bool pressed = focused && key && held != key && input.is_key_pressed(key);
        held = down ? key : 0;
        if (!pressed) return false;
        const unsigned actual = (input.is_key_down(0x11) ? 1u : 0u) |
            (input.is_key_down(0x10) ? 2u : 0u) | (input.is_key_down(0x12) ? 4u : 0u);
        return actual == modifiers;
    }
};
}
