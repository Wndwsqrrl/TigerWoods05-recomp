// ui_upscale.h - edge-smoothing upscale of the title's 2D art (menus, fonts,
// HUD icons) before upload. RECOMP_UI_UPSCALE: 4 (default), 2, or 0 (off).
#pragma once
#include <cstdint>
#include <vector>

// The factor in effect (0, 2 or 4).
int tw_ui_upscale_factor();

// Upscales w x h RGBA8 pixels by `factor` (2 or 4) into `out`
// ((w*factor) x (h*factor) RGBA8). Results are cached by `hash` (the guest
// bytes' hash), so a texture decoded again (a palette fade cycling back, a
// menu reopened) costs a lookup. Returns the pixels to upload.
const std::vector<uint8_t> &tw_ui_upscale(uint64_t hash, const uint8_t *rgba, uint32_t w, uint32_t h,
                                          int factor);
