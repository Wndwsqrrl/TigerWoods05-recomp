// Tiger Woods PGA TOUR 2005 (Original Xbox) static recompilation host entry.
//
// Usage: tw2005 [game_dir] [save_dir]
//   game_dir  extracted disc (default: game_data)
//   save_dir  emulated T:/U: root (default: saves)
//
// RECOMP_HEADLESS=1: no window (boot tests).
// tw2005.env in the working directory holds KEY=VALUE switches (settings.cpp).
//
// Android: no arguments. The data root (game_data/, saves/, mods/, assets/)
// is TW05_DATA_ROOT, else the app's external files directory
// (/sdcard/Android/data/org.tw2005/files) when it holds game_data/default.xbe,
// else /sdcard/tw2005 when that does; the process works from there, logs to
// tw2005.log and reads KEY=VALUE switches from tw2005.env in it. SDL's main
// thread keeps the window and the event pump (gfx_nv2a.cpp); the guest runs
// on a thread of its own.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "runtime/settings.h"

#include <SDL3/SDL.h>
#if defined(__ANDROID__)
#include <SDL3/SDL_main.h>
#include <pthread.h>
#endif

extern "C" {
// xboxrecomp public API (kernel.h / xbox_memory_layout.h)
int xbox_MemoryLayoutInit(const void *xbe_data, size_t xbe_size);
void xbox_MemoryLayoutShutdown(void);
ptrdiff_t xbox_GetMemoryOffset(void);
void xbox_kernel_init(void);
void xbox_kernel_shutdown(void);
void xbox_kernel_bridge_init(void);
void xbox_path_init(const char *game_dir, const char *save_dir);
void xbox_WatchdogStart(void);
void xbox_InputInit(void);
void *xbox_GetMemoryBase(void);
void xbox_OhciInit(void);

// Emulated MCPX APU (xboxrecomp src/apu, LGPL-2.1; linked, not copied).
typedef struct MCPXAPUState MCPXAPUState;
MCPXAPUState *mcpx_apu_init_standalone(uint8_t *ram_ptr);
extern MCPXAPUState *g_apu_state;

// src/runtime
void tw_title_glue_init(void);
void tw_vfs_init(const char *game_dir, const char *mods_dir);
void tw_prompt_icons_init(const char *game_dir);   // prompt_icons.cpp
int tw_saves_resign(const char *save_root);
void tw_xonline_init(void);
void tw_gfx_init(void);   // gfx_nv2a.cpp: OpenGL 3.3 / ES 3.0 NV2A back end
void tw_gfx_main_thread(void);   // Android: window + events on SDL's main thread
void xbox_GuestCpuJoin(void);
void xbox_GuestCpuPart(void);
void xbox_DpcMarkGuestThread(void);

// recomp_gen
int recomp_dispatch_init(void);
void xbe_entry_point(void);

extern ptrdiff_t g_xbox_mem_offset;
extern uint32_t g_xbox_stack_base;
extern uint32_t g_xbox_stack_size;
}
#if defined(_MSC_VER)
extern "C" __declspec(thread) uint32_t g_esp;
#else
extern "C" thread_local uint32_t g_esp;
#endif

// src/platform: MMIO fault routing and crash reports.
void tw_install_fault_handler();
void tw_async_log_start();   // stdout/stderr through a relay thread
void tw_async_log_drain();

namespace fs = std::filesystem;

namespace {
bool env_on(const char *name) {
    const char *v = std::getenv(name);
    return v && *v && *v != '0';
}

void set_default_env(const char *name, const char *value) {
    if (std::getenv(name)) return;
#if defined(_WIN32)
    _putenv_s(name, value);
#else
    setenv(name, value, 0);
#endif
}

void apply_title_defaults() {
    // XDK 5849 pool allocator probe/free/realloc (same as MLB 2K5).
    set_default_env("RECOMP_HEAP_RECLAIM", "1");
#if TW05_DEFAULT_EXT_VMA
    set_default_env("RECOMP_EXT_VMA", "1");
#endif
    // Statically linked DirectSound drives the APU directly.
    set_default_env("RECOMP_AC97_READY", "1");
    // Walk the title's pushbuffer; D3D software methods are answered in
    // title_glue.cpp (InsertCallback DPCs).
    set_default_env("RECOMP_PB_EXEC", "1");
    set_default_env("RECOMP_PB_WALK", "dma");
#if TW05_DEFAULT_GUEST_LOCK
    set_default_env("RECOMP_GUEST_LOCK", "1");
#endif
    // The console's one-CPU DISPATCH_LEVEL guarantee: a thread's raise and the
    // DPCs and ISRs serialize. XAPI's USB driver pops its transfer-descriptor
    // free list ([0x3DA52C], sub_0026BD58) at DISPATCH from both the title
    // thread submitting a control request (rumble) and the done-queue DPC
    // re-arming the pad's interrupt endpoint. Running side by side, both took
    // the same descriptor: one transfer's SETUP descriptor sat on the pad's
    // endpoint, was retired and freed twice, and the free list then handed
    // out the endpoint descriptor itself as a transfer descriptor. The pad
    // went silent during the intro movie on nearly every boot.
    set_default_env("RECOMP_DISPATCH_GATE", "1");
    set_default_env("RECOMP_VBLANK", "paced");
    // Frame pacing is the console's: each Swap asks for interval ONE, and
    // the flip hold completes it no sooner than the vblank after the last
    // (60 Hz), so menus no longer run at 110-200 flips/s. The host window's
    // swap does not wait for the display on top of that: blocked in a vsynced
    // SwapWindow, the window thread held up every submitting GL call on the
    // executor (each readback start waited up to a refresh), and a frame with
    // two or three render-target readbacks cost two or three refreshes -- the
    // main menu ran at 30 flips/s and play at 20-25. The desktop compositor
    // still shows whole frames. RECOMP_VSYNC=1 restores the waiting swap.
    set_default_env("RECOMP_FLIP_PACING", "1");
    set_default_env("RECOMP_VSYNC", "0");
    // Reads on handles opened for asynchronous I/O return STATUS_PENDING and
    // complete through the event, as on the console. Completed synchronously,
    // the title's stream threads raced: Load10.xbx streamed out of order and
    // the front end crashed (RECOMP_ASYNC_IO=0: synchronous).
    // The toolkit treats any value as on, so an explicit 0 is removed.
    if (const char *a = std::getenv("RECOMP_ASYNC_IO"); a && a[0] == '0') {
#if defined(_WIN32)
        _putenv_s("RECOMP_ASYNC_IO", "");
#else
        unsetenv("RECOMP_ASYNC_IO");
#endif
    } else {
        set_default_env("RECOMP_ASYNC_IO", "1");
    }
    // XAPI reads pads through the MCPX USB host controllers. As above, the
    // toolkit treats any value as on: an explicit 0 is removed (no USB).
    if (const char *u = std::getenv("RECOMP_USB"); u && u[0] == '0') {
#if defined(_WIN32)
        _putenv_s("RECOMP_USB", "");
#else
        unsetenv("RECOMP_USB");
#endif
    } else {
        set_default_env("RECOMP_USB", "1");
    }
    set_default_env("RECOMP_KEYBOARD", "1");
    // The GPU back end culls the way the title asks, so every second strip
    // triangle is emitted swapped (strips alternate winding).
    set_default_env("RECOMP_STRIP_ALT_WINDING", "1");
    // Native 640x480 internally. 16:9: the window is 16:9, each frame is
    // cropped to the title's 576x448 safe area, and the GPU back end narrows
    // the title's 4:3 perspective to fill it (gfx_nv2a.cpp, present_crop and
    // ws_scale_for). 2D HUD/menu quads keep 4:3 proportions, anchored to the
    // left edge, centre or right edge by where they sit, full-screen backdrops
    // stay full width, and FMV is pillarboxed (ws_scale_cpu).
    // RECOMP_WIDESCREEN=0: a 4:3 window, the safe area still cropped and
    // filling it (RECOMP_FULL_FRAME=0 as well: the original picture, black
    // TV-safe border and all).
    // RECOMP_RES_SCALE: internal resolution (native, 720p, 1080p, 1440p, 4k,
    // or a factor of 480 lines). Every colour/depth target is drawn at its
    // guest size times the factor; guest memory still gets guest-sized pixels.
    set_default_env("RECOMP_RES_SCALE", "1080p");
    set_default_env("RECOMP_WIDESCREEN", "1");
    // Interactive unless RECOMP_HEADLESS. The OpenGL back end (gfx_nv2a.cpp)
    // owns an SDL3 window and presents each flipped surface into it.
    // TW05_GFX=soft or an explicit RECOMP_FB_WINDOW: the toolkit's window
    // shows guest memory instead (CPU rasteriser).
    if (!env_on("RECOMP_HEADLESS")) {
        const char *gfx = std::getenv("TW05_GFX");
        const bool soft = gfx && std::strcmp(gfx, "soft") == 0;
        if (!soft && !std::getenv("RECOMP_FB_WINDOW")) set_default_env("RECOMP_HOST_PRESENT", "1");
        if (soft || !env_on("RECOMP_HOST_PRESENT")) {
            set_default_env("RECOMP_FB_WINDOW", "1");
            set_default_env("RECOMP_D3D_PRESENT", "1");
        }
    }
}

#if !defined(__ANDROID__)
// Started from elsewhere (a shortcut, a launcher, another shell directory)
// with no game folder here: work from the executable's own.
void enter_game_root(int argc) {
    std::error_code ec;
    if (argc > 1 || fs::exists("game_data/default.xbe", ec)) return;
    const char *base = SDL_GetBasePath();
    if (base && fs::exists(fs::path(base) / "game_data" / "default.xbe", ec)) fs::current_path(base, ec);
}
#endif

void say_no_game(const fs::path &xbe) {
    std::fprintf(stderr, "[BOOT] cannot read %s\n", xbe.string().c_str());
    if (env_on("RECOMP_HEADLESS")) return;
    const std::string msg = "The game's files were not found:\n\n" + xbe.string() +
                            "\n\nExtract your own Original Xbox disc of Tiger Woods PGA TOUR 2005 into the "
                            "game_data folder, so that default.xbe is directly inside it. README.md has the steps.";
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Tiger Woods PGA TOUR 2005", msg.c_str(), nullptr);
}

// The code in this executable was made from one default.xbe (North American
// disc). Another release's addresses differ, and it crashes: say so first.
void check_xbe(const std::vector<char> &xbe) {
    uint64_t h = 0xCBF29CE484222325ull;   // FNV-1a
    for (const char c : xbe) h = (h ^ static_cast<uint8_t>(c)) * 0x100000001B3ull;
    if (h == 0xEDECA0B085890309ull) return;
    std::fprintf(stderr, "[BOOT] default.xbe is not the North American release's (%016llX, %zu bytes)\n",
                 static_cast<unsigned long long>(h), xbe.size());
    if (env_on("RECOMP_HEADLESS")) return;
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "Tiger Woods PGA TOUR 2005",
                             "This default.xbe is not from the North American (NTSC-U) disc this was made for, or it "
                             "was modified. The game will probably crash.", nullptr);
}

std::vector<char> read_file(const fs::path &p) {
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    if (!f) return {};
    const auto size = static_cast<std::streamsize>(f.tellg());
    if (size <= 0) return {};
    std::vector<char> buf(static_cast<size_t>(size));
    f.seekg(0);
    if (!f.read(buf.data(), size)) return {};
    return buf;
}

#if defined(__ANDROID__)
// The data root: see the header comment.
fs::path android_data_root() {
    std::error_code ec;
    auto has_game = [&ec](const fs::path &r) { return fs::exists(r / "game_data" / "default.xbe", ec); };
    if (const char *e = std::getenv("TW05_DATA_ROOT"); e && *e) return e;
    fs::path app;
    if (const char *p = SDL_GetAndroidExternalStoragePath()) app = p;
    if (!app.empty() && has_game(app)) return app;
    if (has_game("/sdcard/tw2005")) return "/sdcard/tw2005";
    return app.empty() ? fs::path("/sdcard/tw2005") : app;
}

void android_enter_data_root() {
    const fs::path root = android_data_root();
    std::error_code ec;
    fs::create_directories(root, ec);
    for (const char *d : {"game_data", "saves", "mods", "assets"}) fs::create_directories(root / d, ec);
    fs::current_path(root, ec);
    const std::string log = (root / "tw2005.log").string();
    std::freopen(log.c_str(), "w", stdout);
    std::freopen(log.c_str(), "a", stderr);
    std::printf("[BOOT] data root %s%s\n", root.string().c_str(), ec ? " (not usable)" : "");
}

// The guest thread: lifted code recurses on the native stack, so it gets far
// more than a default pthread.
void *guest_thread(void *) {
    // This thread runs the entry point, so it holds the guest CPU (main()
    // gave back the hold xbox_kernel_bridge_init took).
    xbox_DpcMarkGuestThread();
    xbox_GuestCpuJoin();
    g_esp = g_xbox_stack_base + g_xbox_stack_size - 16;
    std::printf("[BOOT] entering xbe_entry_point (esp=0x%08X)\n", g_esp);
    xbe_entry_point();
    std::printf("[BOOT] guest returned\n");
    std::fflush(stdout);
    std::_Exit(0);
}
#endif
}  // namespace

int main(int argc, char **argv) {
#if defined(__ANDROID__)
    android_enter_data_root();
#endif
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    // RECOMP_* / TW05_* switches without a shell, and what the in-game PC
    // SETTINGS screen chose. They win over the title defaults; on a desktop
    // the process environment wins over them.
#if defined(__ANDROID__)
    tw_settings_load_env(true);
#else
    enter_game_root(argc);
    tw_settings_load_env(false);
#endif
    tw_async_log_start();   // TW05_SYNC_LOG=1: write directly
    apply_title_defaults();
    tw_settings_start_original();

    const fs::path game_dir = fs::absolute(argc > 1 ? argv[1] : "game_data");
    const fs::path save_dir = fs::absolute(argc > 2 ? argv[2] : "saves");
    const fs::path xbe_path = game_dir / "default.xbe";

    std::printf("[BOOT] Tiger Woods PGA TOUR 2005 recomp\n[BOOT] game: %s\n[BOOT] saves: %s\n",
                game_dir.string().c_str(), save_dir.string().c_str());

    std::vector<char> xbe = read_file(xbe_path);
    if (xbe.empty()) {
        say_no_game(xbe_path);
        tw_async_log_drain();
        return 1;
    }
    check_xbe(xbe);
    std::error_code ec;
    fs::create_directories(save_dir, ec);

    tw_install_fault_handler();

    if (!xbox_MemoryLayoutInit(xbe.data(), xbe.size())) {
        std::fprintf(stderr, "[BOOT] Xbox memory layout init failed\n");
        return 1;
    }
    g_xbox_mem_offset = xbox_GetMemoryOffset();
    std::printf("[BOOT] memory offset 0x%llX\n", static_cast<unsigned long long>(g_xbox_mem_offset));

    xbox_OhciInit();

    if (env_on("RECOMP_AC97_READY")) {
        g_apu_state = mcpx_apu_init_standalone(static_cast<uint8_t *>(xbox_GetMemoryBase()));
        std::printf("[BOOT] emulated APU %s\n", g_apu_state ? "up" : "FAILED");
    }

    // All 145 imported ordinals resolve in the bridge's canonical table.
    xbox_kernel_init();
    const std::string game_s = game_dir.string(), save_s = save_dir.string();
    xbox_path_init(game_s.c_str(), save_s.c_str());
    {
        const char *mods = std::getenv("TW05_MODS_DIR");
        tw_prompt_icons_init(game_s.c_str());
    tw_vfs_init(game_s.c_str(), mods && *mods ? mods : "mods");
    }
    tw_saves_resign(save_s.c_str());
    xbox_kernel_bridge_init();
    tw_title_glue_init();
    tw_xonline_init();
    tw_gfx_init();
    xbox_InputInit();

    if (!recomp_dispatch_init())
        std::fprintf(stderr, "[BOOT] flat dispatch unavailable; using binary search\n");
    xbox_WatchdogStart();

#if defined(__ANDROID__)
    // xbox_kernel_bridge_init joined this thread to the guest CPU; from here it
    // only keeps the window, so it lets go before the guest thread takes over.
    xbox_GuestCpuPart();
    {
        pthread_attr_t attr;
        pthread_t th;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 64u << 20);
        const int rc = pthread_create(&th, &attr, guest_thread, nullptr);
        pthread_attr_destroy(&attr);
        if (rc != 0) {
            std::fprintf(stderr, "[BOOT] cannot start the guest thread\n");
            return 1;
        }
        pthread_detach(th);
    }
    tw_gfx_main_thread();   // window + events until the process exits
    return 0;
#else
    g_esp = g_xbox_stack_base + g_xbox_stack_size - 16;
    std::printf("[BOOT] entering xbe_entry_point (esp=0x%08X)\n", g_esp);
    xbe_entry_point();

    std::printf("[BOOT] guest returned\n");
    xbox_kernel_shutdown();
    xbox_MemoryLayoutShutdown();
    return 0;
#endif
}
