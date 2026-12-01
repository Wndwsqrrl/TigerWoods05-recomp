// On-screen touch gamepad: inert until Phase 4 (Android). The window thread
// still hands it finger events and asks for shapes; it ignores the one and
// draws none.
#pragma once

#include <SDL3/SDL.h>

#include <cstdint>

struct TouchPadState {
    uint16_t buttons;    // Xbox digital bits (dpad, start, back, thumbs)
    uint8_t analog[8];   // A, B, X, Y, Black, White, LT, RT (0 or 255)
    int16_t lx, ly;      // left stick, Xbox convention (+Y up)
};

// One shape to draw, in window pixels (origin top-left).
struct TouchShape {
    float cx, cy;        // centre
    float hw, hh;        // half extents
    float radius;        // corner radius
    float rgba[4];
};

inline void tw_touch_event(const SDL_Event &, int, int) {}
inline bool tw_touch_active(bool) { return false; }
inline bool tw_touch_state(TouchPadState *) { return false; }
inline int tw_touch_shapes(TouchShape *, int, int, int) { return 0; }
