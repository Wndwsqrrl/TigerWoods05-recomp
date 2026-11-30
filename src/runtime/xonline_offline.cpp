// Offline XOnline / EA Nation stubs.
//
// XONLINES and XNET are statically linked into default.xbe, so there are no
// imports to stub: offline behaviour comes from replacing specific lifted
// functions with host functions (recomp_lookup_manual) once their VAs are
// confirmed by a boot trace. Each entry returns a fixed value with the
// function's own stdcall argument cleanup.
//
// TW05_FORCE_OFFLINE=0 disables every entry (diagnostics).

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <utility>

using recomp_func_t = void (*)(void);

#if defined(_MSC_VER)
extern "C" __declspec(thread) uint32_t g_esp;
extern "C" __declspec(thread) uint32_t g_eax;
#else
extern "C" thread_local uint32_t g_esp;
extern "C" thread_local uint32_t g_eax;
#endif

namespace {
struct OfflineStub {
    uint32_t va;        // guest function entry
    uint32_t ret;       // value left in eax
    uint32_t arg_bytes; // stdcall cleanup (ret N)
    const char *what;
};

// Confirmed entries are added here as the boot trace reaches them.
constexpr OfflineStub kStubs[] = {
    {0, 0, 0, nullptr},
};

bool g_enabled = true;

template <size_t I>
void stub_fn() {
    const OfflineStub &s = kStubs[I];
    static bool logged = false;
    if (!logged) {
        logged = true;
        std::fprintf(stderr, "[XONLINE] %s (0x%08X) -> 0x%X (offline)\n", s.what, s.va, s.ret);
    }
    g_eax = s.ret;
    g_esp += 4 + s.arg_bytes;   // return address + stdcall arguments
}

template <size_t... I>
recomp_func_t lookup_impl(uint32_t va, std::index_sequence<I...>) {
    recomp_func_t f = nullptr;
    ((kStubs[I].va && kStubs[I].va == va ? (f = stub_fn<I>, 0) : 0), ...);
    return f;
}
}  // namespace

extern "C" recomp_func_t tw_xonline_lookup(uint32_t xbox_va) {
    if (!g_enabled) return nullptr;
    return lookup_impl(xbox_va, std::make_index_sequence<sizeof(kStubs) / sizeof(kStubs[0])>{});
}

extern "C" void tw_xonline_init(void) {
    const char *e = std::getenv("TW05_FORCE_OFFLINE");
    g_enabled = !(e && *e == '0');
    int n = 0;
    for (const OfflineStub &s : kStubs) n += s.va != 0;
    std::printf("[BOOT] offline XOnline stubs: %d%s\n", n, g_enabled ? "" : " (disabled)");
}
