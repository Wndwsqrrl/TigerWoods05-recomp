// prompt_icons.cpp - button pictures that follow the controller mapping.
//
// The title draws its button prompts from ten 64x64 sheets, each with four
// 32x32 cells: the PlayStation picture, the Xbox one (the only cell drawn), and
// below them the GameCube's and spare ones, among which are L, R, L CLICK and
// R CLICK. So the title's own disc has a picture for every button. A sheet
// whose button is mapped to another gets that one's picture in its Xbox cell.
//
// The sheets are read from Data/FEnd/FEnd.xbx: chunks (SHOC) of resources,
// compressed (Rdat) or not (SDAT); the "ilib" one holds the textures, DXT3.

#include "tex_replace.h"
#include "settings.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

using Bytes = std::vector<uint8_t>;
constexpr uint32_t kSide = 64, kCell = 32;

enum { kCross, kCircle, kSquare, kTriangle, kL1, kL2, kR1, kR2, kStartSheet, kSelect, kSheets };
struct Sheet {
    const char *name;
    uint64_t hash;      // as gfx_nv2a.cpp hashes it
    int button[2];      // whose picture it shows: Xbox, PlayStation
};
constexpr Sheet kSheet[kSheets] = {
    {"x", 0x2259DA0203325B33ull, {kTwPadA, kTwPadA}},
    {"circle", 0x9D4678B1C8D4599Dull, {kTwPadY, kTwPadB}},
    {"square", 0xE1DBEA0DD2CD2ED6ull, {kTwPadX, kTwPadX}},
    {"triangle", 0x32043F249D8224F4ull, {kTwPadB, kTwPadY}},
    {"l1", 0x51255806717D738Dull, {kTwPadLb, kTwPadLb}},
    {"l2", 0x34F22DE9B9C64E16ull, {kTwPadLb, kTwPadLt}},
    {"r1", 0xF40C0D66F4E7C876ull, {kTwPadRb, kTwPadRb}},
    {"r2", 0x7EC1E7A8E7D3B99Full, {kTwPadRb, kTwPadRt}},
    {"start", 0xAA85EC8AE5BDB3ACull, {kTwPadStart, kTwPadStart}},
    {"select", 0x4B5C05F451D54975ull, {kTwPadBack, kTwPadBack}},
};

// Where each button's picture is, in kTwPad order.
enum { kPs, kXbox, kSpare = 3 };   // cells: top left, top right, bottom right
struct Cell { int sheet, cell; };
constexpr Cell kIcon[2][kTwPadButtons] = {
    {{kCross, kXbox}, {kTriangle, kXbox}, {kSquare, kXbox}, {kCircle, kXbox}, {kL1, kXbox}, {kR1, kXbox},
     {kSelect, kSpare}, {kStartSheet, kSpare}, {kSelect, kXbox}, {kStartSheet, kXbox}, {kCross, kSpare}, {kSquare, kSpare}},
    {{kCross, kPs}, {kCircle, kPs}, {kSquare, kPs}, {kTriangle, kPs}, {kL1, kPs}, {kR1, kPs},
     {kL2, kPs}, {kR2, kPs}, {kSelect, kPs}, {kStartSheet, kPs}, {kCross, kSpare}, {kSquare, kSpare}},
};

uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }
uint32_t le16(const uint8_t *p) { return static_cast<uint32_t>(p[0] | p[1] << 8); }
bool tag(const uint8_t *p, const char *t) {   // stored back to front
    return p[0] == t[3] && p[1] == t[2] && p[2] == t[1] && p[3] == t[0];
}

// The title's block compression. False if the block is not whole.
bool unpack(const uint8_t *src, size_t n, size_t want, Bytes &all) {
    const size_t start = all.size(), end = start + want;
    size_t i = 0;
    while (all.size() < end) {
        if (i + 2 > n) return false;
        const uint32_t b0 = src[i], b1 = src[i + 1], w = b0 << 8 | b1;
        i += 2;
        const size_t have = all.size() - start;
        if ((w & 0x8800) == 0x8800) {
            if (const uint32_t c = w >> 12 & 7) {   // one earlier byte, repeated
                const size_t dist = (w >> 5 & 0x38) | c;
                if (dist > have) return false;
                all.insert(all.end(), b1 + 3, uint8_t{all[all.size() - dist]});
            } else {                                // as they are
                const size_t len = w & 0x7FF;
                if (i + len > n) return false;
                all.insert(all.end(), src + i, src + i + len);
                i += len;
            }
            continue;
        }
        size_t len = w >> 12 & 7;
        if (len == 7) {
            if (i >= n) return false;
            len += src[i++];
        }
        len += 3;
        const size_t dist = w & 0xFFF;
        if (dist > have) return false;
        size_t from = all.size() - dist;
        const bool back = (b0 & 0x80) != 0;         // copied backwards
        if (back) from += 2;
        for (size_t k = 0; k < len; ++k) {
            const size_t at = back ? from - k : from + k;
            if (at < start || at >= all.size()) return false;
            all.push_back(uint8_t{all[at]});
        }
    }
    return all.size() == end;
}

// A 64x64 DXT3 texture as RGBA.
Bytes decode(const uint8_t *p) {
    Bytes out(kSide * kSide * 4);
    for (uint32_t by = 0; by < kSide; by += 4)
        for (uint32_t bx = 0; bx < kSide; bx += 4, p += 16) {
            uint32_t c[4][3];
            for (int k = 0; k < 2; ++k) {
                const uint32_t v = le16(p + 8 + 2 * k);
                c[k][0] = (v >> 11) * 255 / 31;
                c[k][1] = (v >> 5 & 63) * 255 / 63;
                c[k][2] = (v & 31) * 255 / 31;
            }
            for (int k = 0; k < 3; ++k) {
                c[2][k] = (2 * c[0][k] + c[1][k]) / 3;
                c[3][k] = (c[0][k] + 2 * c[1][k]) / 3;
            }
            const uint32_t pick = le32(p + 12);
            for (uint32_t i = 0; i < 16; ++i) {
                uint8_t *o = &out[((by + i / 4) * kSide + bx + i % 4) * 4];
                for (int k = 0; k < 3; ++k) o[k] = static_cast<uint8_t>(c[pick >> (2 * i) & 3][k]);
                o[3] = static_cast<uint8_t>((p[i / 2] >> (4 * (i & 1)) & 15) * 17);
            }
        }
    return out;
}

std::string g_game_dir = "game_data";
std::array<Bytes, kSheets> g_sheets;

// The sheets in an ilib resource; false if it is another one.
bool read_sheets(const Bytes &d) {
    if (d.size() < 16) return false;
    const uint32_t n = le32(&d[8]);
    if (n > 1024 || d.size() < 16 + 4ull * n) return false;
    int found = 0;
    for (uint32_t k = 0; k < n; ++k) {
        size_t p = size_t{le32(&d[16 + 4 * k])} + 0x20;
        if (p + 8 > d.size() || std::memcmp(&d[p], "TXX ", 4) != 0) return false;
        const uint8_t *head = nullptr, *data = nullptr;
        for (p += 8; p + 8 <= d.size();) {
            const size_t size = le32(&d[p + 4]);
            if (size > d.size() - p - 8) break;
            if (!std::memcmp(&d[p], "TXHE", 4) && size >= 73) head = &d[p + 8];
            else if (!std::memcmp(&d[p], "TXDA", 4) && size >= kSide * kSide) data = &d[p + 8];
            else if (std::memcmp(&d[p], "HEAD", 4) && std::memcmp(&d[p], "CL", 2) && std::memcmp(&d[p], "TXDA", 4)) break;
            p += 8 + size;   // CLHE, CLDA: a palette, empty here
        }
        if (!head || !data || le16(head + 64) != kSide || le16(head + 66) != kSide || head[72] != 0x0E) continue;
        for (int i = 0; i < kSheets; ++i)
            if (std::strncmp(reinterpret_cast<const char *>(head), kSheet[i].name, 32) == 0) {
                g_sheets[static_cast<size_t>(i)] = decode(data);
                ++found;
            }
    }
    return found == kSheets;
}

bool load_sheets() {
    std::ifstream f(fs::path(g_game_dir) / "Data" / "FEnd" / "FEnd.xbx", std::ios::binary);
    const Bytes d{std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
    Bytes cur;
    bool ilib = false;
    for (size_t off = 0; off + 8 <= d.size();) {
        if (tag(&d[off], "FILL")) {   // to the next 8 KB
            off = (off / 0x2000 + 1) * 0x2000;
            continue;
        }
        const size_t size = le32(&d[off + 4]);
        if (size < 8 || size > d.size() - off) break;
        if (tag(&d[off], "SHOC") && size >= 0x1C) {
            const uint8_t *sub = &d[off + 16];
            if (tag(sub, "SHDR")) {
                if (ilib && read_sheets(cur)) return true;
                ilib = tag(&d[off + 24], "ilib");
                cur.clear();
            } else if (ilib && tag(sub, "Rdat") && size > 0x44) {
                const size_t want = le32(&d[off + 0x40]);
                if (want > 1u << 24 || !unpack(&d[off + 0x44], size - 0x44, want, cur)) ilib = false;
            } else if (ilib && tag(sub, "SDAT")) {
                cur.insert(cur.end(), d.begin() + static_cast<ptrdiff_t>(off + 0x14), d.begin() + static_cast<ptrdiff_t>(off + size));
            }
        }
        off += size;
    }
    return ilib && read_sheets(cur);
}

}  // namespace

extern "C" void tw_prompt_icons_init(const char *game_dir) { g_game_dir = game_dir; }

// Caller holds tex_replace.cpp's lock.
const TexReplacement *tw_prompt_icon(uint64_t hash, int style) {
    int sheet = 0;
    while (sheet < kSheets && kSheet[sheet].hash != hash) ++sheet;
    if (sheet == kSheets) return nullptr;
    const int ps = style == 1 ? 1 : 0, shown = kSheet[sheet].button[ps], button = tw_input_pad_map(shown);
    if (button == shown) return nullptr;
    static const bool ok = [] {
        const bool got = load_sheets();
        if (!got) std::fprintf(stderr, "[TEX] no button pictures in FEnd.xbx: prompts keep the default buttons\n");
        return got;
    }();
    if (!ok) return nullptr;
    static std::map<std::array<int, 3>, std::unique_ptr<TexReplacement>> made;
    auto &r = made[{sheet, ps, button}];
    if (!r) {
        r = std::make_unique<TexReplacement>();
        r->w = r->h = kSide;
        r->rgba = g_sheets[static_cast<size_t>(sheet)];
        // No texture has this hash: it only tells the upscaler's results apart.
        r->upscale_key = hash ^ 0x9E3779B97F4A7C15ull * static_cast<uint64_t>(1 + button + ps * kTwPadButtons);
        const Cell c = kIcon[ps][button];
        const Bytes &from = g_sheets[static_cast<size_t>(c.sheet)];
        const uint32_t x = (c.cell & 1) * kCell, y = (c.cell >> 1) * kCell;
        for (uint32_t row = 0; row < kCell; ++row)
            std::memcpy(&r->rgba[(row * kSide + kCell) * 4], &from[((y + row) * kSide + x) * 4], kCell * 4);
    }
    return r.get();
}
