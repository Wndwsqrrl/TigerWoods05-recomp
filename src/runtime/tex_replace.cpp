// Texture dumping and hash-keyed replacement; see tex_replace.h.
//
// Both folders are indexed once (the first texture upload), so a lookup that
// finds nothing never touches the disk. A PNG is decoded the first time its
// texture is uploaded and kept. gfx_nv2a.cpp builds the replacement's mip
// chain and gives it anisotropic filtering.

#include "tex_replace.h"
#include "settings.h"

#include <atomic>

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
std::atomic<int> g_mode{-1};    // -1 auto, else a fixed style
std::atomic<bool> g_ps_pack{false};   // assets/prompts_ps holds prompts
fs::path g_load_dir[kStyles];   // assets/prompts_<style>/load; [0] unused
std::string g_load_pending;     // "<lang>_<index>" opened, picture not yet seen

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
    g_ps_pack = !g_prompts[1].files.empty();
    g_load_dir[1] = fs::path(a && *a ? a : "assets") / "prompts_ps" / "load";
    const char *p = std::getenv("RECOMP_BUTTON_PROMPTS");
    g_mode = !p || !*p || !std::strcmp(p, "auto") ? -1 : !std::strcmp(p, "ps") ? 1 : 0;
    std::fprintf(stderr, "[TEX] %zu mod texture(s), %zu PlayStation prompt(s), prompts %s\n",
                 g_mods.files.size(), g_prompts[1].files.size(),
                 g_mode < 0 ? "auto (port 0)" : g_mode > 0 ? "ps" : "xbox");
}

// Decodes a PNG to RGBA bytes; nullptr if it does not load.
std::unique_ptr<TexReplacement> load_png(const fs::path &file, bool mod) {
    // Absolute: on Android SDL looks a relative path up in the APK, not in the
    // working directory.
    std::error_code ec;
    const fs::path full = fs::absolute(file, ec);
    SDL_Surface *s = SDL_LoadPNG((ec ? file : full).string().c_str());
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

// Without the PlayStation pack the screen can only show Xbox buttons, so the
// style (and with it input_sdl.cpp's button layout) stays Xbox as well: a
// DualSense's Circle then is the B the screen shows.
int tw_tex_style(void) {
    std::call_once(g_once, init);
    if (!g_ps_pack) return 0;
    if (const int m = g_mode; m >= 0) return m;
    return tw_input_port0_playstation() ? 1 : 0;
}

bool tw_tex_ps_pack(void) {
    std::call_once(g_once, init);
    return g_ps_pack;
}

void tw_tex_set_prompts(int mode) {
    std::call_once(g_once, init);
    g_mode = mode < 0 ? -1 : mode ? 1 : 0;
}

void tw_tex_note_load_screen(const char *lang, int index) {
    std::call_once(g_once, init);
    std::lock_guard lk(g_mu);
    g_load_pending.clear();
    if (!lang) return;
    for (const char *p = lang; *p; ++p) g_load_pending += static_cast<char>(std::tolower(static_cast<unsigned char>(*p)));
    g_load_pending += "_" + std::to_string(index);
}

const TexReplacement *tw_tex_replacement(uint64_t hash, int style, uint32_t w, uint32_t h) {
    std::call_once(g_once, init);
    if (style < 0 || style >= kStyles) style = 0;
    std::lock_guard lk(g_mu);   // only on a (re)decode, never per draw
    const fs::path *file = nullptr;
    bool mod = false;
    if (auto it = g_mods.files.find(hash); it != g_mods.files.end() && tw_mods_on()) {
        file = &it->second;
        mod = true;
    } else if (const TexReplacement *icon = tw_prompt_icon(hash, style)) {
        return icon;
    } else if (auto jt = g_prompts[style].files.find(hash); jt != g_prompts[style].files.end()) {
        file = &jt->second;
    } else if (!g_load_pending.empty() && w == 512 && (h == 448 || h == 512)) {
        // The loading screen's picture (see tex_replace.h).
        // Bound for every style that has one, so a later style switch
        // (auto: another pad) re-uploads it either way.
        const std::string key = std::move(g_load_pending);
        g_load_pending.clear();
        for (int st = 1; st < kStyles; ++st) {
            std::error_code ec;
            if (g_load_dir[st].empty()) continue;
            const fs::path png = g_load_dir[st] / (key + ".png");
            if (!fs::is_regular_file(png, ec)) continue;
            g_prompts[st].files[hash] = png;
            std::fprintf(stderr, "[TEX] loading screen %s: %016llX -> %s\n", key.c_str(),
                         static_cast<unsigned long long>(hash), png.string().c_str());
        }
        if (auto lt = g_prompts[style].files.find(hash); lt != g_prompts[style].files.end()) file = &lt->second;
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
