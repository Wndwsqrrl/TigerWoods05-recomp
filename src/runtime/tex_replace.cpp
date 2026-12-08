// Texture dumping and hash-keyed replacement; see tex_replace.h.
//
// Both folders are indexed once (the first texture upload), so a lookup that
// finds nothing never touches the disk. A PNG is decoded the first time its
// texture is uploaded and kept. gfx_nv2a.cpp builds the replacement's mip
// chain and gives it anisotropic filtering.

#include "tex_replace.h"

#include <SDL3/SDL.h>

#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace fs = std::filesystem;

extern "C" int tw_input_port0_playstation(void);   // input_sdl.cpp

namespace {

constexpr int kStyles = 2;   // 0 xbox, 1 ps

struct Folder {
    fs::path dir;
    std::unordered_map<uint64_t, fs::path> files;
};

std::once_flag g_once;
Folder g_mods;                  // <mods>/textures
Folder g_prompts[kStyles];      // assets/prompts_<style>; [0] unused
std::mutex g_mu;
std::unordered_map<uint64_t, std::unique_ptr<TexReplacement>> g_loaded[kStyles];
int g_mode = -1;                // -1 auto, else a fixed style

bool parse_hash(const std::string &stem, uint64_t &h) {
    if (stem.size() != 16) return false;
    h = 0;
    for (char c : stem) {
        const int d = std::isdigit(static_cast<unsigned char>(c)) ? c - '0'
                    : (c >= 'a' && c <= 'f') ? c - 'a' + 10
                    : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
        if (d < 0) return false;
        h = (h << 4) | static_cast<uint64_t>(d);
    }
    return true;
}

void index_folder(Folder &f, const fs::path &dir) {
    f.dir = dir;
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return;
    for (const auto &e : fs::directory_iterator(dir, ec)) {
        uint64_t h;
        std::string ext = e.path().extension().string();
        for (char &c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (ext == ".png" && e.is_regular_file(ec) && parse_hash(e.path().stem().string(), h))
            f.files[h] = e.path();
    }
}

void init() {
    const char *m = std::getenv("TW05_MODS_DIR");
    index_folder(g_mods, fs::path(m && *m ? m : "mods") / "textures");
    const char *a = std::getenv("TW05_ASSETS_DIR");
    index_folder(g_prompts[1], fs::path(a && *a ? a : "assets") / "prompts_ps");
    const char *p = std::getenv("RECOMP_BUTTON_PROMPTS");
    g_mode = !p || !*p || !std::strcmp(p, "auto") ? -1 : !std::strcmp(p, "ps") ? 1 : 0;
    std::fprintf(stderr, "[TEX] %zu mod texture(s), %zu PlayStation prompt(s), prompts %s\n",
                 g_mods.files.size(), g_prompts[1].files.size(),
                 g_mode < 0 ? "auto (port 0)" : g_mode ? "ps" : "xbox");
}

// Decodes a PNG to RGBA bytes; nullptr if it does not load.
std::unique_ptr<TexReplacement> load_png(const fs::path &file, bool mod) {
    SDL_Surface *s = SDL_LoadPNG(file.string().c_str());
    if (!s) {
        std::fprintf(stderr, "[TEX] %s: %s\n", file.string().c_str(), SDL_GetError());
        return nullptr;
    }
    SDL_Surface *c = SDL_ConvertSurface(s, SDL_PIXELFORMAT_ABGR8888);   // R,G,B,A bytes in memory
    SDL_DestroySurface(s);
    if (!c) return nullptr;
    auto r = std::make_unique<TexReplacement>();
    r->w = static_cast<uint32_t>(c->w);
    r->h = static_cast<uint32_t>(c->h);
    r->mod = mod;
    r->rgba.resize(static_cast<size_t>(r->w) * r->h * 4);
    for (uint32_t y = 0; y < r->h; ++y)
        std::memcpy(&r->rgba[static_cast<size_t>(y) * r->w * 4], static_cast<const uint8_t *>(c->pixels) + y * c->pitch,
                    static_cast<size_t>(r->w) * 4);
    SDL_DestroySurface(c);
    return r;
}

}  // namespace

int tw_tex_style(void) {
    std::call_once(g_once, init);
    if (g_mode >= 0) return g_mode;
    return tw_input_port0_playstation() ? 1 : 0;
}

const TexReplacement *tw_tex_replacement(uint64_t hash, int style) {
    std::call_once(g_once, init);
    if (style < 0 || style >= kStyles) style = 0;
    std::lock_guard lk(g_mu);   // only on a (re)decode, never per draw
    const fs::path *file = nullptr;
    bool mod = false;
    if (auto it = g_mods.files.find(hash); it != g_mods.files.end()) {
        file = &it->second;
        mod = true;
    } else if (auto jt = g_prompts[style].files.find(hash); jt != g_prompts[style].files.end()) {
        file = &jt->second;
    }
    if (!file) return nullptr;
    auto &slot = g_loaded[style][hash];
    if (!slot) {
        slot = load_png(*file, mod);
        if (!slot) {   // keep a failed file from being retried every upload
            g_mods.files.erase(hash);
            g_prompts[style].files.erase(hash);
            g_loaded[style].erase(hash);
            return nullptr;
        }
    }
    return slot.get();
}

const std::vector<uint8_t> &tw_tex_compose(const TexReplacement &r, const uint32_t *, uint32_t, uint32_t) {
    return r.rgba;
}

bool tw_tex_dump_enabled(void) {
    static const bool on = [] {
        const char *v = std::getenv("TW05_DUMP_TEXTURES");
        return v && *v && *v != '0';
    }();
    return on;
}

// TW05_DUMP_TEXTURES=1: each distinct texture once, as ./texdump/<hash>.png,
// with a line in ./texdump/index.csv (hash, guest address, size, NV2A format).
// An address that has held four different images is a stream (a movie's
// frames, a render target) and is not dumped further.
void tw_tex_dump(uint64_t hash, uint32_t offset, uint32_t w, uint32_t h, uint32_t format, const uint32_t *argb) {
    static std::mutex mu;
    static std::unordered_set<uint64_t> done;
    static std::unordered_map<uint32_t, int> per_addr;
    static std::unordered_map<uint64_t, int> per_size;
    if (!argb || !w || !h) return;
    std::lock_guard lk(mu);
    const uint64_t size_key = (static_cast<uint64_t>(w) << 32) | h;
    if (done.count(hash) || per_addr[offset] >= 4 || per_size[size_key] >= 16) return;
    done.insert(hash);
    ++per_addr[offset];
    if (w * h >= 320u * 200u) ++per_size[size_key];   // full-screen frames: a few samples only
    std::error_code ec;
    fs::create_directories("texdump", ec);
    char name[32];
    std::snprintf(name, sizeof name, "%016llX", static_cast<unsigned long long>(hash));
    const fs::path file = fs::path("texdump") / (std::string(name) + ".png");
    if (!fs::exists(file, ec)) {
        SDL_Surface *s = SDL_CreateSurfaceFrom(static_cast<int>(w), static_cast<int>(h), SDL_PIXELFORMAT_ARGB8888,
                                               const_cast<uint32_t *>(argb), static_cast<int>(w * 4));
        if (s) {
            SDL_SavePNG(s, file.string().c_str());
            SDL_DestroySurface(s);
        }
    }
    if (FILE *f = std::fopen("texdump/index.csv", "a")) {
        std::fprintf(f, "%s,%08X,%u,%u,%02X\n", name, offset, w, h, format);
        std::fclose(f);
    }
}
