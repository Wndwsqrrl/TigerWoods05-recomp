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
// (tex_replace.cpp) and is not part of the disc overlay. A directory listing
// of D:\ still shows the disc's files only: an override replaces a file the
// title opens by name.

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
}

namespace {
void (*g_prev_path_hook)(const char *) = nullptr;
std::mutex g_mu;
std::unordered_set<std::string> g_seen;

// Lower-cased '/'-separated path below ./mods/ -> host file.
std::unordered_map<std::string, fs::path> g_mods;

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
    if (!rel || !buf || !size) return 0;
    const auto it = g_mods.find(mod_key(rel));
    if (it == g_mods.end()) return 0;
#if defined(_WIN32)
    const std::wstring s = it->second.wstring();
#else
    const std::string s = it->second.string();
#endif
    if (s.size() + 1 > size) return 0;
    for (size_t i = 0; i <= s.size(); ++i) buf[i] = s.c_str()[i];
    std::lock_guard lk(g_mu);
    if (g_seen.insert("mod:" + it->first).second)
        std::fprintf(stderr, "[MODS] %s -> %s\n", xbox_path ? xbox_path : rel, it->second.string().c_str());
    return 1;
}

bool env_on(const char *name) {
    const char *v = std::getenv(name);
    return v && *v && *v != '0';
}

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
// TW05_READ_LOG=1: every successful read with its host file, offset, length.
void read_log_hook(const char *host_path, unsigned long long offset, unsigned long length) {
    const char *name = host_path;
    for (const char *p = host_path; *p; ++p)
        if (*p == '\\' || *p == '/') name = p + 1;
    std::fprintf(stderr, "[RD] %s @%llu +%lu\n", name, offset, length);
}
}  // namespace

extern "C" void tw_vfs_init(const char *mods_dir) {
    if (env_on("TW05_READ_LOG")) g_xbox_read_hook = read_log_hook;
    if (env_on("TW05_PATH_LOG")) {
        g_prev_path_hook = g_xbox_path_hook;
        g_xbox_path_hook = path_log_hook;
    }
    std::error_code ec;
    const fs::path mods = fs::absolute(mods_dir, ec);
    if (!fs::is_directory(mods, ec)) return;
    for (fs::recursive_directory_iterator it(mods, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        const fs::path rel = it->path().lexically_relative(mods);
        if (it.depth() == 0 && it->is_directory(ec) && mod_key(rel.string().c_str()) == "textures") {
            it.disable_recursion_pending();
            continue;
        }
        if (it->is_regular_file(ec)) g_mods[mod_key(rel.generic_string().c_str())] = it->path();
    }
    std::printf("[BOOT] mods: %zu loose file(s) override game_data from %s\n", g_mods.size(), mods.string().c_str());
    if (!g_mods.empty()) g_xbox_path_redirect = mods_redirect;
}
