// Texture dumping and hash-keyed replacement (tex_replace.cpp).
//
// gfx_nv2a.cpp hashes each guest texture's level 0 (and palette) and asks
// here, on every (re)upload, whether something replaces it:
//   <mods>/textures/<hash>.png            any texture, any prompt style
//   assets/prompts_<style>/<hash>.png     button prompts for a style ("ps")
// <hash> is the 16-digit upper-case hex of that 64-bit hash, as
// TW05_DUMP_TEXTURES=1 names the files it writes to ./texdump/. With no
// replacement and dumping off the decoded guest texture uploads unchanged.
#pragma once

#include <cstdint>
#include <vector>

struct TexReplacement {
    uint32_t w = 0, h = 0;
    std::vector<uint8_t> rgba;   // R, G, B, A bytes, rows top to bottom
    bool overlay = false;        // drawn over the original
    bool mod = false;            // from <mods>/textures
};

// Active prompt style, RECOMP_BUTTON_PROMPTS=auto|xbox|ps: 0 Xbox (the
// title's own), 1 PlayStation. auto follows the gamepad on port 0.
int tw_tex_style(void);
const TexReplacement *tw_tex_replacement(uint64_t hash, int style);
const std::vector<uint8_t> &tw_tex_compose(const TexReplacement &r, const uint32_t *argb, uint32_t w, uint32_t h);
bool tw_tex_dump_enabled(void);
void tw_tex_dump(uint64_t hash, uint32_t offset, uint32_t w, uint32_t h, uint32_t format, const uint32_t *argb);
