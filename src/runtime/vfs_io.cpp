// Drive mapping report and loose-file override hook point.
//
// Drives (xboxrecomp kernel_path.c, set up by xbox_path_init in main.cpp):
//   D:\  -> game_data/   (read-only disc tree)
//   T:\  -> saves/       (title persistent data, TDATA\<title id>)
//   U:\  -> saves/       (user saves, UDATA\<title id>)
//   Z:\  -> utility/cache partition (toolkit managed)
//
// TW05_PATH_LOG=1 logs each guest path the title opens (bring-up aid).
//
// Loose-file override: a file at ./mods/<path> replaces the disc's
// game_data/<path> for every open of D:\<path> (any .viv/.big archive, a
// course or golfer file, EA Sports Trax audio). Paths match case-insensitively;
// the folder is indexed once at boot, so files added while the game runs are
// picked up on the next launch. ./mods/textures/ holds texture replacements
// (tex_replace.cpp) and is not part of the disc overlay. Files and folders
// the disc does not have are added: a directory listing of D:\<dir> shows the
// disc's entries, then the mod folder's that the disc lacks.

#include "settings.h"

#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>

namespace fs = std::filesystem;

#if defined(_WIN32)
using host_char = wchar_t;          // kernel.h: xbox_host_char is WCHAR
using host_dword = unsigned long;   // DWORD
#else
using host_char = char;
using host_dword = uint32_t;
#endif

extern "C" {
// xboxrecomp public API (kernel.h)
extern void (*g_xbox_path_hook)(const char *xbox_path);
extern void (*g_xbox_read_hook)(const char *host_path, unsigned long long offset,
                                unsigned long length);
extern int (*g_xbox_path_redirect)(const char *xbox_path, const char *rel, host_char *host_path_buf,
                                   host_dword buf_size);
extern int (*g_xbox_dir_overlay)(const host_char *host_dir, host_char *overlay_buf, host_dword buf_size);
void tw_tex_note_load_screen(const char *lang, int index);   // tex_replace.cpp
}

namespace {
void (*g_prev_path_hook)(const char *) = nullptr;
std::mutex g_mu;
std::unordered_set<std::string> g_seen;

// Lower-cased '/'-separated path below ./mods/ -> host file / directory.
std::unordered_map<std::string, fs::path> g_mods;
std::unordered_map<std::string, fs::path> g_mod_dirs;
std::string g_game_root;   // lower-cased generic path of game_data
fs::path g_mods_root;

std::string lower_generic(const fs::path &p) {
    std::string s = p.lexically_normal().generic_string();
    for (char &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return s;
}

template <class S> int copy_out(const S &s, host_char *buf, host_dword size) {
    if (s.size() + 1 > size) return 0;
    for (size_t i = 0; i <= s.size(); ++i) buf[i] = s.c_str()[i];
    return 1;
}

int copy_path(const fs::path &p, host_char *buf, host_dword size) {
#if defined(_WIN32)
    return copy_out(p.wstring(), buf, size);
#else
    return copy_out(p.string(), buf, size);
#endif
}

std::string mod_key(const char *rel) {
    std::string k;
    for (const char *p = rel; *p; ++p) {
        const char c = *p == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(*p)));
        if (c == '/' && (k.empty() || k.back() == '/')) continue;
        k += c;
    }
    return k;
}

int mods_redirect(const char *xbox_path, const char *rel, host_char *buf, host_dword size) {
    if (!rel || !buf || !size || !tw_mods_on()) return 0;
    const std::string key = mod_key(rel);
    auto it = g_mods.find(key);
    if (it == g_mods.end()) {
        // A directory only the mod folder has (a new course or golfer set).
        it = g_mod_dirs.find(key);
        std::error_code ec;
        if (it == g_mod_dirs.end() || fs::exists(fs::path(buf), ec)) return 0;
    }
    if (!copy_path(it->second, buf, size)) return 0;
    std::lock_guard lk(g_mu);
    if (g_seen.insert("mod:" + it->first).second)
        std::fprintf(stderr, "[MODS] %s -> %s\n", xbox_path ? xbox_path : rel, it->second.string().c_str());
    return 1;
}

// A game_data directory being listed: list the matching mod directory after
// it, so files only the mod folder has show up in the title's searches.
int mods_dir_overlay(const host_char *host_dir, host_char *buf, host_dword size) {
    if (!host_dir || !buf || !size || !tw_mods_on()) return 0;
    const std::string dir = lower_generic(fs::path(host_dir));
    if (dir.compare(0, g_game_root.size(), g_game_root) != 0) return 0;
    if (dir.size() > g_game_root.size() && dir[g_game_root.size()] != '/') return 0;
    const std::string key = mod_key(dir.c_str() + g_game_root.size());
    const fs::path *overlay = &g_mods_root;
    if (!key.empty()) {
        const auto it = g_mod_dirs.find(key);
        if (it == g_mod_dirs.end()) return 0;
        overlay = &it->second;
    }
    if (!copy_path(*overlay, buf, size)) return 0;
    std::lock_guard lk(g_mu);
    if (g_seen.insert("dir:" + key).second)
        std::fprintf(stderr, "[MODS] listing D:\\%s also lists %s\n", key.c_str(), overlay->string().c_str());
    return 1;
}

bool env_on(const char *name) {
    const char *v = std::getenv(name);
    return v && *v && *v != '0';
}

std::atomic<int> g_mods_on{-1};   // -1: TW05_MODS not read yet

// Logs each distinct path once.
void path_log_hook(const char *xbox_path) {
    if (g_prev_path_hook) g_prev_path_hook(xbox_path);
    if (!xbox_path) return;
    std::string up(xbox_path);
    for (char &c : up) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    std::lock_guard lk(g_mu);
    if (!g_seen.insert(up).second) return;
    std::fprintf(stderr, "[VFS] %s\n", xbox_path);
}
// A loading screen, ...\Data\Load\<lang>\Load<n>.xbx: tex_replace.cpp swaps
// its picture for the active prompt style's.
void (*g_prev_load_hook)(const char *) = nullptr;
void load_screen_hook(const char *xbox_path) {
    if (g_prev_load_hook) g_prev_load_hook(xbox_path);
    if (!xbox_path) return;
    std::string p(xbox_path);
    for (char &c : p) c = c == '/' ? '\\' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const size_t at = p.find("data\\load\\");
    if (at == std::string::npos) return;
    const size_t lang = at + 10, sep = p.find('\\', lang);
    if (sep == std::string::npos || sep == lang || p.compare(sep + 1, 4, "load") != 0) return;
    const size_t num = sep + 5, dot = p.find(".xbx", num);
    if (dot == std::string::npos || dot == num || dot + 4 != p.size()) return;
    int n = 0;
    for (size_t i = num; i < dot; ++i) {
        if (!std::isdigit(static_cast<unsigned char>(p[i]))) return;
        n = n * 10 + (p[i] - '0');
    }
    tw_tex_note_load_screen(p.substr(lang, sep - lang).c_str(), n);
}
// TW05_READ_LOG=1: every successful read with its host file, offset, length.
void read_log_hook(const char *host_path, unsigned long long offset, unsigned long length) {
    const char *name = host_path;
    for (const char *p = host_path; *p; ++p)
        if (*p == '\\' || *p == '/') name = p + 1;
    std::fprintf(stderr, "[RD] %s @%llu +%lu\n", name, offset, length);
}
}  // namespace

void tw_mods_set(bool on) { g_mods_on = on ? 1 : 0; }
bool tw_mods_on() {
    int v = g_mods_on.load(std::memory_order_relaxed);
    if (v < 0) {   // TW05_MODS=0: the disc as it is
        const char *e = std::getenv("TW05_MODS");
        v = e && *e == '0' ? 0 : 1;
        g_mods_on = v;
    }
    return v != 0;
}

extern "C" void tw_vfs_init(const char *game_dir, const char *mods_dir) {
    if (env_on("TW05_READ_LOG")) g_xbox_read_hook = read_log_hook;
    g_prev_load_hook = g_xbox_path_hook;
    g_xbox_path_hook = load_screen_hook;
    if (env_on("TW05_PATH_LOG")) {
        g_prev_path_hook = g_xbox_path_hook;
        g_xbox_path_hook = path_log_hook;
    }
    std::error_code ec;
    const fs::path mods = fs::absolute(mods_dir, ec);
    if (!fs::is_directory(mods, ec)) return;
    fs::path game = fs::weakly_canonical(fs::absolute(game_dir, ec), ec);
    size_t added = 0;
    for (fs::recursive_directory_iterator it(mods, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        const fs::path rel = it->path().lexically_relative(mods);
        const std::string key = mod_key(rel.generic_string().c_str());
        if (it.depth() == 0 && it->is_directory(ec) && key == "textures") {
            it.disable_recursion_pending();
            continue;
        }
        std::error_code e2;
        if (it->is_directory(ec)) {
            g_mod_dirs[key] = it->path();
        } else if (it->is_regular_file(ec)) {
            g_mods[key] = it->path();
            added += !fs::exists(game / rel, e2);
        }
    }
    std::printf("[BOOT] mods: %zu loose file(s) (%zu new) layered over game_data from %s\n", g_mods.size(), added,
                mods.string().c_str());
    if (g_mods.empty()) return;
    g_game_root = lower_generic(game);
    g_mods_root = mods;
    g_xbox_path_redirect = mods_redirect;
    g_xbox_dir_overlay = mods_dir_overlay;
}
