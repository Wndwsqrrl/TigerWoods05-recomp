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

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

using recomp_func_t = void (*)(void);

extern "C" {
extern ptrdiff_t g_xbox_mem_offset;
int xbox_Nv2aMirrorFence(uint32_t device_ptr_va, uint32_t put_off, uint32_t get_ptr_off);
uint32_t xbox_ContiguousAlloc(uint32_t size, uint32_t alignment);
int xbox_DpcQueue(uint32_t dpc, uint32_t arg1, uint32_t arg2);
volatile uint32_t *xbox_Nv2aRegPtr(uint32_t offset);
void nv2a_pb_set_software_method_hook(void (*hook)(uint32_t param, const uint32_t *kelvin_regs));
recomp_func_t recomp_lookup(uint32_t xbox_va);
}
#if defined(_MSC_VER)
extern "C" __declspec(thread) uint32_t g_esp;
#else
extern "C" thread_local uint32_t g_esp;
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
uint32_t g_dpc_pool = 0;
std::atomic<uint32_t> g_dpc_next{0};

volatile uint32_t &guest_word(uint32_t va) {
    return *reinterpret_cast<volatile uint32_t *>(static_cast<uintptr_t>(g_xbox_mem_offset) + va);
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
