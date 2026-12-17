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
    uint64_t upscale_key = 0;    // the title's own pixels: upscale like them, under this hash
};

// Active prompt style, RECOMP_BUTTON_PROMPTS=auto|xbox|ps: 0 Xbox (the
// title's own), 1 PlayStation. auto follows the gamepad on port 0.
int tw_tex_style(void);

// Whether the PlayStation prompt pack (scripts/extract_ps2_prompts.py) is there.
bool tw_tex_ps_pack(void);
// w, h: the guest texture's size (a loading screen is matched by it, below).
const TexReplacement *tw_tex_replacement(uint64_t hash, int style, uint32_t w, uint32_t h);

// The title opened a loading screen, Data/Load/<lang>/Load<index>.xbx
// (vfs_io.cpp). Its picture (EA MADk, decoded by the title into a 512-wide
// texture) has no stable hash to key a file on, so the next 512x448/512x512
// texture uploaded under a style with assets/prompts_<style>/load/<lang>_<index>.png
// is that picture and takes the PNG; the hash is remembered from then on.
extern "C" void tw_tex_note_load_screen(const char *lang, int index);
const std::vector<uint8_t> &tw_tex_compose(const TexReplacement &r, const uint32_t *argb, uint32_t w, uint32_t h);
bool tw_tex_dump_enabled(void);

// prompt_icons.cpp: a button sheet showing the button its own is mapped to;
// nullptr for any other texture, and where the mapping is the default.
extern "C" void tw_prompt_icons_init(const char *game_dir);
const TexReplacement *tw_prompt_icon(uint64_t hash, int style);

void tw_tex_dump(uint64_t hash, uint32_t offset, uint32_t w, uint32_t h, uint32_t format, const uint32_t *argb);
