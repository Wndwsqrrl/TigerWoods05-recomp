// ui_upscale.cpp - edge-smoothing 2x/4x upscale for 2D UI textures.
//
// Scale2x (EPX) applied once or twice. Each source pixel P becomes a 2x2
// block; a corner takes the colour of its two neighbours where they agree
// with each other and not with the opposite pair, which rounds staircase
// diagonals into lines while flat areas and straight edges stay exact.
// "Agree" is a perceptual distance under a threshold rather than equality,
// so anti-aliased lettering and painted panels (few exactly equal pixels)
// are smoothed too. Corners only ever copy an existing neighbour, never a
// blend, so alpha edges stay as crisp as the source's and colours outside
// the original palette never appear.
#include "ui_upscale.h"
#include "settings.h"

#include <atomic>

#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace {

// Weighted RGBA distance (green counts most, alpha strongly: a glyph's
// outline must not leak into the transparent field around it). Bytes in
// memory are R,G,B,A: the little-endian word has R at bit 0.
inline int dist(uint32_t a, uint32_t b) {
    if (a == b) return 0;
    auto d = [&](int sh) {
        const int x = static_cast<int>((a >> sh) & 0xFF) - static_cast<int>((b >> sh) & 0xFF);
        return x < 0 ? -x : x;
    };
    return 2 * d(0) + 4 * d(8) + d(16) + 3 * d(24);
}
inline bool same(uint32_t a, uint32_t b) { return dist(a, b) <= 40; }
// Only a hard edge is reshaped: across a gradient (the menus' painted
// swirls and skies) the opposite neighbours differ a little, and copying
// one over the corner turned the ramp into visible steps.
constexpr int kEdge = 240;

// (9 p + 3 s + 3 t + q) / 16 in premultiplied alpha: the bilinear sample a
// quarter texel from p towards its neighbours s and t (and q between them).
// Premultiplied, so a transparent texel's colour (often black or garbage)
// does not bleed into a glyph's edge.
inline uint32_t mix(uint32_t p, uint32_t s, uint32_t t, uint32_t q) {
    if (p == s && p == t && p == q) return p;
    const uint32_t px[4] = {p, s, t, q};
    const uint32_t wt[4] = {9, 3, 3, 1};
    uint32_t r = 0, g = 0, b = 0, al = 0;
    for (int i = 0; i < 4; ++i) {
        const uint32_t a8 = px[i] >> 24, k = wt[i] * a8;
        r += k * (px[i] & 0xFF);
        g += k * ((px[i] >> 8) & 0xFF);
        b += k * ((px[i] >> 16) & 0xFF);
        al += k;
    }
    const uint32_t oa = (al + 8) / 16;
    if (!al) return 0;
    const uint32_t rr = (r + al / 2) / al, gg = (g + al / 2) / al, bb = (b + al / 2) / al;
    return rr | gg << 8 | bb << 16 | oa << 24;
}

void scale2x(const uint32_t *src, uint32_t w, uint32_t h, uint32_t *dst) {
    const uint32_t ow = w * 2;
    for (uint32_t y = 0; y < h; ++y) {
        const uint32_t *row = src + static_cast<size_t>(y) * w;
        const uint32_t *up = y ? row - w : row;
        const uint32_t *dn = y + 1 < h ? row + w : row;
        uint32_t *o0 = dst + static_cast<size_t>(y) * 2 * ow;
        uint32_t *o1 = o0 + ow;
        for (uint32_t x = 0; x < w; ++x) {
            const uint32_t p = row[x];
            const uint32_t a = up[x], d = dn[x];
            const uint32_t c = x ? row[x - 1] : p;
            const uint32_t b = x + 1 < w ? row[x + 1] : p;
            // Diagonal neighbours, for the smooth corners.
            const uint32_t ul = x ? up[x - 1] : a, ur = x + 1 < w ? up[x + 1] : a;
            const uint32_t dl = x ? dn[x - 1] : d, dr = x + 1 < w ? dn[x + 1] : d;
            // Smooth by default: each corner is the bilinear sample a quarter
            // texel towards it. Copying P into all four (plain EPX) left
            // every texel a visible block on art the screen magnifies.
            uint32_t e0 = mix(p, a, c, ul), e1 = mix(p, a, b, ur);
            uint32_t e2 = mix(p, d, c, dl), e3 = mix(p, d, b, dr);
            if (dist(a, d) > kEdge && dist(c, b) > kEdge) {
                if (same(c, a)) e0 = a;
                if (same(a, b)) e1 = b;
                if (same(d, c)) e2 = c;
                if (same(b, d)) e3 = d;
            }
            o0[2 * x] = e0;
            o0[2 * x + 1] = e1;
            o1[2 * x] = e2;
            o1[2 * x + 1] = e3;
        }
    }
}

struct Cache {
    std::mutex m;
    std::unordered_map<uint64_t, std::vector<uint8_t>> map;
    size_t bytes = 0;
};
Cache &cache() { static Cache c; return c; }
std::atomic<int> g_factor{-1};   // -1: RECOMP_UI_UPSCALE not read yet
constexpr size_t kCacheCap = 384u << 20;   // dropped whole when exceeded

}  // namespace

int tw_ui_upscale_factor() {
    int f = g_factor.load(std::memory_order_relaxed);
    if (f < 0) {
        const char *v = std::getenv("RECOMP_UI_UPSCALE");
        const int n = v && *v ? std::atoi(v) : 4;
        f = n >= 4 ? 4 : n >= 2 ? 2 : 0;
        g_factor = f;
    }
    return f;
}

void tw_ui_upscale_set(int factor) { g_factor = factor >= 4 ? 4 : factor >= 2 ? 2 : 0; }

const std::vector<uint8_t> &tw_ui_upscale(uint64_t hash, const uint8_t *rgba, uint32_t w, uint32_t h,
                                          int factor) {
    Cache &c = cache();
    std::lock_guard<std::mutex> lock(c.m);
    const uint64_t key = hash ^ (static_cast<uint64_t>(factor) << 56) ^
                         (static_cast<uint64_t>(w) << 40) ^ (static_cast<uint64_t>(h) << 24);
    if (auto it = c.map.find(key); it != c.map.end()) return it->second;
    if (c.bytes > kCacheCap) {
        c.map.clear();
        c.bytes = 0;
    }
    std::vector<uint32_t> a(static_cast<size_t>(w) * h);
    std::memcpy(a.data(), rgba, a.size() * 4);
    std::vector<uint32_t> b(a.size() * 4);
    scale2x(a.data(), w, h, b.data());
    if (factor == 4) {
        a.resize(b.size() * 4);
        scale2x(b.data(), w * 2, h * 2, a.data());
        a.swap(b);
    }
    std::vector<uint8_t> &out = c.map[key];
    out.resize(b.size() * 4);
    std::memcpy(out.data(), b.data(), out.size());
    c.bytes += out.size();
    return out;
}
