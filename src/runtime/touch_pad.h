// On-screen touch gamepad (touch_pad.cpp). The window thread hands it finger
// events and draws the shapes it returns; input_sdl.cpp reads its state as
// port 0's pad while it is shown.
//
// RECOMP_TOUCH_CONTROLS=auto (default): shown on Android while no physical
// gamepad is open (elsewhere, once a touch has been seen). 1: always, merged
// with any pad. 0: never.
#pragma once

#include <SDL3/SDL.h>

#include <cstdint>

struct TouchPadState {
    uint16_t buttons;    // Xbox digital bits (dpad, start, back, thumbs)
    uint8_t analog[8];   // A, B, X, Y, Black, White, LT, RT (0 or 255)
    int16_t lx, ly;      // left stick, Xbox convention (+Y up)
    int16_t rx, ry;      // right stick
};

// One shape to draw, in window pixels (origin top-left).
struct TouchShape {
    float cx, cy;        // centre
    float hw, hh;        // half extents
    float radius;        // corner radius
    float rgba[4];
};

void tw_touch_event(const SDL_Event &ev, int win_w, int win_h);
// Whether the overlay is shown, given whether a physical pad is open.
bool tw_touch_active(bool pad_open);
bool tw_touch_state(TouchPadState *out);
int tw_touch_shapes(TouchShape *out, int max, int win_w, int win_h);
bool tw_touch_shown();   // last tw_touch_active result
