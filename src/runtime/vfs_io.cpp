// Drive mapping report and loose-file override hook point.
//
// Drives (xboxrecomp kernel_path.c, set up by xbox_path_init in main.cpp):
//   D:\  -> game_data/   (read-only disc tree)
//   T:\  -> saves/       (title persistent data, TDATA\<title id>)
//   U:\  -> saves/       (user saves, UDATA\<title id>)
//   Z:\  -> utility/cache partition (toolkit managed)
//
// TW05_PATH_LOG=1 logs each guest path the title opens (bring-up aid).
// Phase 3 adds the ./mods/ redirect through g_xbox_path_redirect.

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <string>
#include <system_error>
#include <unordered_set>

namespace fs = std::filesystem;

extern "C" {
// xboxrecomp public API (kernel.h)
extern void (*g_xbox_path_hook)(const char *xbox_path);
extern void (*g_xbox_read_hook)(const char *host_path, unsigned long long offset,
                                unsigned long length);
}

namespace {
void (*g_prev_path_hook)(const char *) = nullptr;
std::mutex g_mu;
std::unordered_set<std::string> g_seen;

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
    if (fs::is_directory(mods, ec))
        std::printf("[BOOT] mod folder %s present (override lands in Phase 3)\n", mods.string().c_str());
}
