// Tiger Woods PGA TOUR 2005 wiring of toolkit hooks (default.xbe title
// 0x45410054, statically linked XDK 5849 D3D).
//
// D3D software methods (XDK 5849 D3DDevice_InsertCallback): the title writes
//     0x1D8C <- callback (cdecl void fn(DWORD ctx)),  0x1D90 <- ctx,
//     0x0100 NO_OPERATION <- 6 or 7
// On the console the non-zero NO_OPERATION traps to D3D's GPU interrupt
// handler, whose DPC calls fn(ctx). Here the pushbuffer executor reports it
// and the callback runs as a DPC through a host trampoline at a synthetic VA.
// Method 9 writes [0x1D90] to the NV2A register at offset [0x1D8C].
//
// Generated functions replaced here are renamed sub_X_gen in their own file
// by src/runtime/gen_wraps.h, so every caller reaches the wrapper.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "rte_calendar.h"

using recomp_func_t = void (*)(void);

extern "C" {
extern ptrdiff_t g_xbox_mem_offset;
int xbox_Nv2aMirrorFence(uint32_t device_ptr_va, uint32_t put_off, uint32_t get_ptr_off);
uint32_t xbox_ContiguousAlloc(uint32_t size, uint32_t alignment);
int xbox_DpcQueue(uint32_t dpc, uint32_t arg1, uint32_t arg2);
volatile uint32_t *xbox_Nv2aRegPtr(uint32_t offset);
void nv2a_pb_set_software_method_hook(void (*hook)(uint32_t param, const uint32_t *kelvin_regs));
recomp_func_t recomp_lookup(uint32_t xbox_va);
int xbox_GuestCpuRelease(int kind, uint32_t where);
void xbox_GuestCpuJoin(void);
void xbox_Nv2aKickWait(void);
void xbox_Nv2aKick(uint32_t put, uint32_t fence);
void xbox_Nv2aPassWait(void);
}
#if defined(_MSC_VER)
extern "C" __declspec(thread) uint32_t g_esp, g_eax, g_ecx, g_esi;
#else
extern "C" thread_local uint32_t g_esp, g_eax, g_ecx, g_esi;
#endif

namespace {
constexpr uint32_t kSwMethodCallback = 7;
constexpr uint32_t kSwMethodCallbackAlt = 6;
constexpr uint32_t kSwMethodRdiWrite = 8;
constexpr uint32_t kSwMethodRegWrite = 9;
// D3D global holding the CDevice pointer (sub_00200EB0: `mov esi, [0x20B638]`).
// BlockOnTime (sub_00200EB0, from Present via sub_002011C0) spins while
// [dev+0x2C] (last submitted time) runs ahead of *[dev+0x30] (GPU fence word).
constexpr uint32_t kD3dDevicePtrVa = 0x0020B638;
constexpr uint32_t kDevFencePutOff = 0x2C;
constexpr uint32_t kDevFenceGetPtrOff = 0x30;
constexpr uint32_t kRegCallbackFn = 0x1D8C / 4;
constexpr uint32_t kRegCallbackCtx = 0x1D90 / 4;
constexpr uint32_t kTrampolineVa = 0x00000F10;  // below the image: never real code
constexpr uint32_t kDpcCount = 64;
constexpr uint32_t kDpcSize = 32;               // KDPC
constexpr uint32_t kFrameDoneVa = 0x003D3DE8;   // byte the frame-done callback (0x179B30) sets
uint32_t g_dpc_pool = 0;
std::mutex g_callback_mu;
std::condition_variable g_callback_cv;          // a D3D callback has run
std::atomic<uint32_t> g_dpc_next{0};

volatile uint32_t &guest_word(uint32_t va) {
    return *reinterpret_cast<volatile uint32_t *>(static_cast<uintptr_t>(g_xbox_mem_offset) + va);
}

volatile uint8_t &guest_byte(uint32_t va) {
    return *reinterpret_cast<volatile uint8_t *>(static_cast<uintptr_t>(g_xbox_mem_offset) + va);
}

// DeferredRoutine(Dpc, Context, Arg1 = fn, Arg2 = ctx), __stdcall: guest stack
// holds [ret][dpc][context][fn][ctx].
void d3d_callback_trampoline() {
    const uint32_t sp = g_esp;
    const uint32_t fn = guest_word(sp + 12);
    const uint32_t ctx = guest_word(sp + 16);
    if (recomp_func_t f = recomp_lookup(fn)) {
        g_esp -= 4; guest_word(g_esp) = ctx;   // cdecl argument
        g_esp -= 4; guest_word(g_esp) = 0;     // return address (popped by callee)
        f();
        g_esp += 4;                            // caller pops the argument
        { std::lock_guard<std::mutex> lk(g_callback_mu); }
        g_callback_cv.notify_all();
    } else {
        std::fprintf(stderr, "[TW05] D3D callback 0x%08X not in dispatch\n", fn);
    }
    g_esp += 20;                               // ret 16 + return address
}

void on_software_method(uint32_t param, const uint32_t *regs) {
    const uint32_t id = param & 0x1Fu;
    // 8: D3D's handler (0x00204066) writes the payload to PGRAPH RDI slots
    // 0xE00050 and 0xDF0008; no event, fence or callback depends on it.
    if (id == kSwMethodRdiWrite) return;
    if (id == kSwMethodRegWrite) {
        if (volatile uint32_t *r = xbox_Nv2aRegPtr(regs[kRegCallbackFn])) *r = regs[kRegCallbackCtx];
        return;
    }
    if (id != kSwMethodCallback && id != kSwMethodCallbackAlt) {
        static std::atomic<uint32_t> seen_mask{0};
        const uint32_t bit = 1u << id;
        if (id != 1 && !(seen_mask.fetch_or(bit) & bit))   // 1 = swap (toolkit flip hold)
            std::fprintf(stderr, "[TW05] D3D software method %u (payload 0x%X) not handled\n", id,
                         param >> 5);
        return;
    }
    const uint32_t fn = regs[kRegCallbackFn];
    const uint32_t ctx = regs[kRegCallbackCtx];
    if (!fn || !g_dpc_pool) return;
    // A free KDPC: its Inserted byte (+2) is clear once the drain has run it.
    for (uint32_t tries = 0; tries < kDpcCount; ++tries) {
        const uint32_t dpc = g_dpc_pool + (g_dpc_next.fetch_add(1) % kDpcCount) * kDpcSize;
        if (*reinterpret_cast<volatile uint8_t *>(static_cast<uintptr_t>(g_xbox_mem_offset) + dpc + 2) == 0) {
            xbox_DpcQueue(dpc, fn, ctx);
            return;
        }
    }
    std::fprintf(stderr, "[TW05] D3D callback DPC pool exhausted (fn 0x%08X)\n", fn);
}

void init_d3d_callbacks() {
    g_dpc_pool = xbox_ContiguousAlloc(kDpcCount * kDpcSize, 16);
    if (!g_dpc_pool) {
        std::fprintf(stderr, "[TW05] no guest memory for D3D callback DPCs\n");
        return;
    }
    for (uint32_t i = 0; i < kDpcCount; ++i) {
        const uint32_t dpc = g_dpc_pool + i * kDpcSize;
        for (uint32_t o = 0; o < kDpcSize; o += 4) guest_word(dpc + o) = 0;
        guest_word(dpc + 0) = 19;              // Type = DpcObject
        guest_word(dpc + 12) = kTrampolineVa;  // DeferredRoutine
    }
    nv2a_pb_set_software_method_hook(on_software_method);
}
}  // namespace

namespace {
// Bring-up aid: TW05_PEEK=0xVA[,@0xVA+0xOFF...] prints those guest words once
// a second (@VA+OFF reads the word at [[VA] + OFF]).
void start_peek_thread() {
    const char *spec = std::getenv("TW05_PEEK");
    if (!spec || !*spec) return;
    struct Peek { uint32_t va, off; bool deref; };
    std::vector<Peek> peeks;
    for (const char *p = spec; *p;) {
        const bool deref = *p == '@';
        if (deref) ++p;
        char *end = nullptr;
        const unsigned long v = std::strtoul(p, &end, 0);
        if (end == p) break;
        unsigned long off = 0;
        if (deref && *end == '+') off = std::strtoul(end + 1, &end, 0);
        peeks.push_back({static_cast<uint32_t>(v), static_cast<uint32_t>(off), deref});
        p = *end == ',' ? end + 1 : end;
    }
    std::thread([peeks] {
        for (int tick = 1;; ++tick) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            std::string line = "[PEEK] t=" + std::to_string(tick) + "s";
            for (const Peek &pk : peeks) {
                const uint32_t base = pk.deref ? guest_word(pk.va) : 0;
                char buf[48];
                if (pk.deref && base < 0x10000u) {
                    std::snprintf(buf, sizeof buf, " [%08X]+%X=null", pk.va, pk.off);
                } else {
                    const uint32_t va = pk.deref ? base + pk.off : pk.va;
                    std::snprintf(buf, sizeof buf, " %08X=%08X", va, static_cast<uint32_t>(guest_word(va)));
                }
                line += buf;
            }
            std::fprintf(stderr, "%s\n", line.c_str());
        }
    }).detach();
}
}  // namespace

// sub_00179BE0: `while (!frame_done);`, half the title's main thread on the
// course. The flag is set by a D3D callback, so wait for one.
extern "C" void sub_00179BE0_gen(void);
extern "C" void sub_00179BE0(void) {
    if (!guest_byte(kFrameDoneVa)) {
        // Handed over and queued for, not just lent: a loading thread keeps
        // its whole turn, as it did against the spin.
        const int had = xbox_GuestCpuRelease(0, 238);   // as NtYieldExecution does
        {
            std::unique_lock<std::mutex> lk(g_callback_mu);
            while (!guest_byte(kFrameDoneVa)) g_callback_cv.wait_for(lk, std::chrono::milliseconds(2));
        }
        if (had) xbox_GuestCpuJoin();
    }
    sub_00179BE0_gen();
}

// sub_00200CD0 (thiscall, ecx = CDevice): KickOff. Sets the PFB flush bit,
// spins until the GPU clears it, then writes DMA_PUT. There is no cache to
// flush here, so only the wait that means something stays (a held flip). The
// deferred path (flag 0x2000) is the title's own.
extern "C" void sub_00200CD0_gen(void);
extern "C" void sub_001FD420(void);
extern "C" void sub_00200CD0(void) {
    const uint32_t dev = g_ecx, flags = guest_word(dev + 8);
    if (flags & 0x2000u) {
        sub_00200CD0_gen();
        return;
    }
    const uint32_t put = guest_word((flags & 4u) ? dev + 0x770 : dev) & 0x0FFFFFFFu;
    xbox_Nv2aKickWait();
    g_ecx = guest_word(dev + 0x1C20);                      // the USER registers; +0x40 is DMA_PUT
    // Times step by 2, and the next one to be used is at +2C: the last fence
    // in what is being submitted is the one before.
    xbox_Nv2aKick(put, guest_word(dev + kDevFencePutOff) - 2);
    g_eax = guest_word(0x0020B190);
    if (g_eax) {
        const uint32_t esi = g_esi;
        g_esi = dev;
        do {
            g_esp -= 4;
            guest_word(g_esp) = 0x00200D39u;
            sub_001FD420();
        } while (g_eax);
        g_esi = esi;
        guest_word(dev + 8) = guest_word(dev + 8) | 0x2000u;
    }
    g_esp += 4;
}

// sub_00200EB0(time, flags), stdcall: BlockOnTime. Waits until the GPU's
// fence word reaches `time`; a time not submitted yet is fenced and kicked
// off first (sub_00200DF0), as the original does. Its own loop then finds
// nothing left to wait for.
extern "C" void sub_00200EB0_gen(void);
extern "C" void sub_00200DF0(void);
extern "C" void sub_00200EB0(void) {
    const uint32_t time = guest_word(g_esp + 4), dev = guest_word(kD3dDevicePtrVa);
    const auto pending = [&] {
        const uint32_t put = guest_word(dev + kDevFencePutOff);
        const uint32_t done = guest_word(guest_word(dev + kDevFenceGetPtrOff));
        return put - time < put - done;
    };
    if (pending()) {
        if (time == guest_word(dev + kDevFencePutOff)) {
            const uint32_t esi = g_esi;
            g_esi = dev;
            g_esp -= 4; guest_word(g_esp) = 0;
            g_esp -= 4; guest_word(g_esp) = 0x00200EDFu;
            sub_00200DF0();   // ret 4
            g_esi = esi;
        }
        while (pending()) xbox_Nv2aPassWait();
    }
    sub_00200EB0_gen();
}

// sub_001FC4A0(index, count *, time *), stdcall: GetVisibilityTestResult. The
// sun's code (sub_000D28B0) reads a test two frames old and does not look at
// the return value: on the console it is always done by then. Here the GPU can
// be further behind, and the count was left as it lay on the stack, a pointer:
// the glare flashed at full strength. The slot still has the count of its last
// test (EndVisibilityTest resets only the stamp and the status), so a test not
// done yet gives that.
extern "C" void sub_001FC4A0_gen(void);
extern "C" void sub_001FC4A0(void) {
    constexpr uint32_t kTestIncomplete = 0x88760828, kDevReportPages = 0x7D4;
    const uint32_t index = guest_word(g_esp + 4), out = guest_word(g_esp + 8);
    const uint32_t page = guest_word(guest_word(kD3dDevicePtrVa) + kDevReportPages + (index >> 8) * 4);
    sub_001FC4A0_gen();
    if (g_eax == kTestIncomplete && page && out) guest_word(out) = guest_word(page + (index & 0xFF) * 16 + 8);
}

// sub_00094800 (cdecl; scene node render callback, reached through the
// descriptor table at 0x2988BC from sub_000921A0) sorts terrain vertices into
// buckets in the static render context at [0x29A4E4] (0x002E1E40) and packs
// them with the title's memcpy into the vertex block named by its second
// argument. While the context pointer is still null (boot) there is nothing
// to draw: return as its ret would.
constexpr uint32_t kRenderCtxVa = 0x0029A4E4;
extern "C" void sub_00094800_gen(void);
static bool guest_ram(uint32_t p) {
    return (p >= 0x00010000u && p < 0x08000000u) || (p >= 0x80000000u && p < 0x88000000u);
}
extern "C" void sub_00094800(void) {
    if (guest_word(kRenderCtxVa) == 0) {
        static std::atomic<int> logged{0};
        if (logged.fetch_add(1) == 0)
            std::fprintf(stderr, "[TW05] sub_00094800 skipped: render context [0x%08X] is null\n", kRenderCtxVa);
        g_esp += 4;   // pop the return address
        return;
    }
    sub_00094800_gen();
}

// View slots: four at 0x2DB1F0, 0x298 bytes apart (+0 the view object,
// +0x284 its active flag); the current view is [[0x298834]] (0x2DBC5C),
// pointed at a slot's object every frame by sub_00098C10. sub_0008DD60
// destroys a slot -- frees [obj+4], [obj+8] and obj (sub_0008E010) and
// clears the active flag -- and on the way from the front end into a round
// it runs while that object is still the current view (from 0x99310, inside
// the frame's view bracket). The game goes on reading [[view]+8] until the
// view moves on, from memory the next scene's allocations fill with vertex
// floats: a pointer of 0x7F800000, copies from wild addresses, a corrupted
// TIB. On the console the freed blocks evidently stay intact that long.
//
// So before the frees, the current view is pointed at a copy of the object
// and its two blocks in memory of our own; the game frees the originals as
// it always did (deferring the frees instead corrupted its heap, which the
// scene switch re-initialises) and reads intact data until it selects the
// next view.
extern "C" void sub_0008DD60_gen(void);
namespace {
constexpr uint32_t kViewSlots = 0x002DB1F0, kViewSlotSize = 0x298, kViewPtr = 0x00298834;
constexpr uint32_t kShadowBlock = 0x400;   // past each block's size (the 0x34-byte one included)
uint32_t g_view_shadow = 0;                // obj, [obj+4] and [obj+8] copies, kShadowBlock apart

void copy_guest(uint32_t dst, uint32_t src, uint32_t n) {
    for (uint32_t o = 0; o < n; o += 4) guest_word(dst + o) = guest_word(src + o);
}
}  // namespace

extern "C" void sub_0008DD60(void) {
    const uint32_t slot = guest_word(g_esp + 4);
    const uint32_t view_ptr = guest_word(kViewPtr);
    const uint32_t obj = slot < 4 ? static_cast<uint32_t>(guest_word(kViewSlots + slot * kViewSlotSize)) : 0;
    if (obj && view_ptr && guest_word(view_ptr) == obj && guest_ram(obj)) {
        if (!g_view_shadow) g_view_shadow = xbox_ContiguousAlloc(3 * kShadowBlock, 16);
        if (g_view_shadow) {
            const uint32_t a = guest_word(obj + 4), b = guest_word(obj + 8);
            copy_guest(g_view_shadow, obj, kShadowBlock);
            if (guest_ram(a)) {
                copy_guest(g_view_shadow + kShadowBlock, a, kShadowBlock);
                guest_word(g_view_shadow + 4) = g_view_shadow + kShadowBlock;
            }
            if (guest_ram(b)) {
                copy_guest(g_view_shadow + 2 * kShadowBlock, b, kShadowBlock);
                guest_word(g_view_shadow + 8) = g_view_shadow + 2 * kShadowBlock;
            }
            guest_word(view_ptr) = g_view_shadow;
            static std::atomic<int> logged{0};
            if (logged.fetch_add(1) < 4)
                std::fprintf(stderr, "[TW05] view slot %u (0x%08X) destroyed while current: view kept on a copy\n",
                             slot, obj);
        }
    }
    sub_0008DD60_gen();
}

// sub_0008E170 (cdecl, the view object at [esp+4]) builds the view's frustum
// from the camera's field of view: +0x330 the horizontal half-width as a
// tangent, and from it the side planes' normal, +0x338 = t / sqrt(1 + t^2)
// and +0x340 = 1 / sqrt(1 + t^2), which the object culler (sub_0017AA00)
// tests each bounding sphere against. That is a 4:3 view; the GPU back end
// shows a wider one (the 3D narrowed by ws_x in 16:9), so objects past the
// 4:3 edge were culled while on screen and popped in as the camera turned.
// The half-width is widened by the window's 1 / ws_x (plus a margin) and
// the planes rebuilt from it; the projection comes from other fields and is
// unchanged. Objects past the view's far distance (+0x32C) are a separate
// matter, untouched here.
// TW05_CULL_WIDEN: 0 off, or a factor to use instead.
extern "C" float tw_gfx_view_widen(void);   // gfx_nv2a.cpp
extern "C" void sub_0008E170_gen(void);
extern "C" void sub_0008E170(void) {
    const uint32_t view = guest_word(g_esp + 4);
    sub_0008E170_gen();
    static const float forced = [] {
        const char *v = std::getenv("TW05_CULL_WIDEN");
        return v && *v ? static_cast<float>(std::atof(v)) : -1.0f;
    }();
    // TW05_CULL_WIDEN_OFF=<file>: off while that file exists (A/B in one run).
    static const char *off_flag = std::getenv("TW05_CULL_WIDEN_OFF");
    static uint32_t calls = 0;
    static bool off = false;
    if (off_flag && calls++ % 16 == 0) {
        std::FILE *f = std::fopen(off_flag, "rb");
        off = f != nullptr;
        if (f) std::fclose(f);
    }
    if (off) return;
    // Half again past the window's edge: many objects' bounding spheres
    // (trees above all) are smaller than what they draw, so a canopy still
    // popped in at the edge while aiming. On the Xbox the TV's overscan hid
    // most of that; the cost here is a few dozen more draws (fps unchanged).
    constexpr float kMargin = 1.5f;
    const float widen = forced >= 0.0f ? forced : tw_gfx_view_widen() * kMargin;
    if (!(widen > 1.0f) || !guest_ram(view)) return;
    auto get = [](uint32_t va) { const uint32_t u = guest_word(va); float f; std::memcpy(&f, &u, 4); return f; };
    auto put = [](uint32_t va, float f) { uint32_t u; std::memcpy(&u, &f, 4); guest_word(va) = u; };
    const float t = get(view + 0x330) * widen;
    if (!(t > 0.0f && t < 1e6f)) return;
    const float inv = 1.0f / std::sqrt(1.0f + t * t);
    put(view + 0x330, t);
    put(view + 0x338, t * inv);
    put(view + 0x340, inv);
}

// Real Time Events. The table at 0x2C7FB8 (141 records, 0x78 bytes each) holds
// a date per record for 2004..2012 at +0x66, but the disc fills only
// 2004..2007. Its three readers are replaced: inside those years they run as
// lifted, after them the dates come from rte_calendar.cpp.
extern "C" void sub_0005FEA0_gen(void);
extern "C" void sub_0005FF00_gen(void);
extern "C" void sub_00060360_gen(void);
namespace {
constexpr uint32_t kRteTableVa = 0x002C7FB8, kRteRecord = 0x78;

int rte_today() {
    const std::time_t now = std::time(nullptr);
    const std::tm *t = std::localtime(&now);
    return tw05::rte::day_number(t->tm_year + 1900, t->tm_mon + 1, t->tm_mday);
}

bool rte_computed(int year) {
    return year >= tw05::rte::kFirstDataYear + tw05::rte::kDataYears;
}

tw05::rte::YearDays rte_days(int year) {
    tw05::rte::Table table;
    for (int i = 0; i < tw05::rte::kEvents; ++i) {
        const uint32_t rec = kRteTableVa + i * kRteRecord;
        table[i].id = guest_word(rec + 0x54);
        for (int y = 0; y < tw05::rte::kDataYears; ++y) {
            const uint32_t va = rec + 0x66 + 2 * y;
            table[i].day[y] = static_cast<uint16_t>(guest_byte(va) | guest_byte(va + 1) << 8);
        }
    }
    static std::mutex m;
    static tw05::rte::Table seen;
    static tw05::rte::YearDays days;
    static int seen_year = 0;
    std::lock_guard<std::mutex> lock(m);
    const bool same = year == seen_year && std::equal(table.begin(), table.end(), seen.begin(),
        [](const tw05::rte::Event &a, const tw05::rte::Event &b) { return a.id == b.id && a.day == b.day; });
    if (!same) {
        days = tw05::rte::compute_year(table, year);
        seen = table;
        seen_year = year;
    }
    return days;
}
}  // namespace

// (u16 day, int *record, int *days) -> al: the first event on that day.
extern "C" void sub_00060360(void) {
    const uint32_t sp = g_esp;
    const int day = static_cast<int>(guest_word(sp + 4) & 0xFFFF);
    const int year = tw05::rte::year_of(day);
    if (!rte_computed(year)) {
        sub_00060360_gen();
        return;
    }
    const tw05::rte::YearDays days = rte_days(year);
    int found = -1;
    for (int i = 0; i < tw05::rte::kEvents && found < 0; ++i)
        if (days[i] && days[i] == day) found = i;
    guest_word(guest_word(sp + 8)) = static_cast<uint32_t>(found);
    guest_word(guest_word(sp + 12)) = found < 0 ? 0u : 1u;
    g_eax = found < 0 ? 0u : 1u;
    g_esp += 4;   // cdecl
}

// (int record) -> ax: that record's date this year.
extern "C" void sub_0005FEA0(void) {
    const uint32_t index = guest_word(g_esp + 4);
    const int year = tw05::rte::year_of(rte_today());
    if (!rte_computed(year) || index >= static_cast<uint32_t>(tw05::rte::kEvents)) {
        sub_0005FEA0_gen();
        return;
    }
    g_eax = rte_days(year)[index];
    g_esp += 4;
}

// () -> eax: the record of the next event from today on, -1 if the year has none.
extern "C" void sub_0005FF00(void) {
    const int today = rte_today(), year = tw05::rte::year_of(today);
    if (!rte_computed(year)) {
        sub_0005FF00_gen();
        return;
    }
    const tw05::rte::YearDays days = rte_days(year);
    int best = -1;
    for (int i = 0; i < tw05::rte::kEvents; ++i)
        if (days[i] >= today && (best < 0 || days[i] < days[best])) best = i;
    g_eax = static_cast<uint32_t>(best);
    g_esp += 4;
}

// XAPI XInputGetCapabilities (sub_00265801, stdcall: hDevice [esp+4],
// pCaps [esp+8], returns a Win32 error). XAPI builds two XID
// GET_CAPABILITIES control requests (output, then input report) with the
// URB and its KEVENT on its own stack, waits 50 ms for each (sub_002664A0),
// and on a timeout cancels and returns. A transfer the controller had
// already retired then completed after the frame was gone: the done-queue
// DPC added its byte count to the dead URB, which was the stream loader's
// saved ebx (0x00F7F2F0) -- the main loop parked in state 0x0C and the boot
// stopped after the intro movie. The answers are fixed for the pad this
// runtime emulates, so they are filled in here without a USB round trip.
//
// XINPUT_CAPABILITIES as XAPI fills it (25 bytes): SubType at 0 (copied from
// the device record, [device+0x0B]), a reserved WORD at 1 (zero), the input
// mask XINPUT_GAMEPAD at 3 (18 bytes), the output mask XINPUT_RUMBLE at
// 0x15. The masks are the capability reports less their 2-byte header, as
// the toolkit's usb_gamepad.c serves them: every field, wButtons 0x00FF.
// Devices XAPI refuses (none, being removed, access denied) still take the
// generated path, which returns its error without a transfer.
extern "C" void sub_00265801_gen(void);
extern "C" void sub_00265801(void) {
    const uint32_t sp = g_esp;
    const uint32_t handle = guest_word(sp + 4);
    const uint32_t caps = guest_word(sp + 8);
    const uint32_t dev = handle ? guest_word(handle) : 0;
    if (!dev || !caps || (guest_byte(dev + 4) & 2u) || (guest_byte(guest_word(dev + 0xE) + 0x28) & 1u)) {
        sub_00265801_gen();
        return;
    }
    static const uint8_t kInMask[18] = {0xFF, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    static const uint8_t kOutMask[4] = {0xFF, 0xFF, 0xFF, 0xFF};
    const uint8_t subtype = guest_byte(dev + 0xB);
    for (uint32_t i = 0; i < 25; ++i) guest_byte(caps + i) = 0;
    guest_byte(caps) = subtype ? subtype : 1;   // XINPUT_DEVSUBTYPE_GC_GAMEPAD
    for (uint32_t i = 0; i < 18; ++i) guest_byte(caps + 3 + i) = kInMask[i];
    for (uint32_t i = 0; i < 4; ++i) guest_byte(caps + 0x15 + i) = kOutMask[i];
    g_eax = 0;      // ERROR_SUCCESS
    g_esp += 12;    // ret 8
}

extern "C" recomp_func_t tw_title_lookup(uint32_t xbox_va) {
    return xbox_va == kTrampolineVa ? d3d_callback_trampoline : nullptr;
}

extern "C" void tw_title_glue_init(void) {
    // The toolkit's NV2A tick copies [dev+0x2C] into *[dev+0x30]; resolved
    // through the device pointer each tick, so registering before D3D creates
    // the device is fine.
    if (xbox_Nv2aMirrorFence(kD3dDevicePtrVa, kDevFencePutOff, kDevFenceGetPtrOff) != 0)
        std::fprintf(stderr, "[TW05] fence mirror registration failed\n");
    init_d3d_callbacks();
    start_peek_thread();
}
