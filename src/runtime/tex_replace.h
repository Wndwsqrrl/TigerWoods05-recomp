// Texture dumping and hash-keyed replacement: inert until Phase 3 (./mods/).
// gfx_nv2a.cpp calls these on every texture upload; with no replacement and
// dumping off it uploads the decoded guest texture unchanged.
#pragma once

#include <cstdint>
#include <vector>

struct TexReplacement {
    uint32_t w = 0, h = 0;
    std::vector<uint8_t> rgba;   // R, G, B, A bytes, rows top to bottom
    bool overlay = false;        // drawn over the original
    bool mod = false;            // from <mods>/textures
};

// Active replacement style: 0 none (Xbox prompts).
inline int tw_tex_style(void) { return 0; }
inline const TexReplacement *tw_tex_replacement(uint64_t, int) { return nullptr; }
inline const std::vector<uint8_t> &tw_tex_compose(const TexReplacement &r, const uint32_t *, uint32_t,
                                                  uint32_t) {
    return r.rgba;
}
inline bool tw_tex_dump_enabled(void) { return false; }
inline void tw_tex_dump(uint64_t, uint32_t, uint32_t, uint32_t, uint32_t, const uint32_t *) {}
