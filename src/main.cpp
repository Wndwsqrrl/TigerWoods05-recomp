// Tiger Woods PGA TOUR 2005 (Original Xbox) static recompilation host entry.
//
// Usage: tw2005 [game_dir] [save_dir]
//   game_dir  extracted disc (default: game_data)
//   save_dir  emulated T:/U: root (default: saves)
//
// RECOMP_HEADLESS=1: no window (boot tests).

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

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
int tw_saves_resign(const char *save_root);
void tw_xonline_init(void);
void tw_gfx_init(void);   // gfx_nv2a.cpp: OpenGL 3.3 / ES 3.0 NV2A back end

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
    // RECOMP_WIDESCREEN=0: the original 4:3 picture.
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
}  // namespace

int main(int argc, char **argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    tw_async_log_start();   // TW05_SYNC_LOG=1: write directly
    apply_title_defaults();

    const fs::path game_dir = fs::absolute(argc > 1 ? argv[1] : "game_data");
    const fs::path save_dir = fs::absolute(argc > 2 ? argv[2] : "saves");
    const fs::path xbe_path = game_dir / "default.xbe";

    std::printf("[BOOT] Tiger Woods PGA TOUR 2005 recomp\n[BOOT] game: %s\n[BOOT] saves: %s\n",
                game_dir.string().c_str(), save_dir.string().c_str());

    std::vector<char> xbe = read_file(xbe_path);
    if (xbe.empty()) {
        std::fprintf(stderr, "[BOOT] cannot read %s\n", xbe_path.string().c_str());
        return 1;
    }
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

    g_esp = g_xbox_stack_base + g_xbox_stack_size - 16;
    std::printf("[BOOT] entering xbe_entry_point (esp=0x%08X)\n", g_esp);
    xbe_entry_point();

    std::printf("[BOOT] guest returned\n");
    xbox_kernel_shutdown();
    xbox_MemoryLayoutShutdown();
    return 0;
}
