// Link-time hooks the generated code and toolkit expect from the title.

#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

using recomp_func_t = void (*)(void);

extern "C" {
extern volatile uint32_t g_icall_trace[16];
extern volatile uint32_t g_icall_trace_idx;
extern volatile uint64_t g_icall_count;
extern ptrdiff_t g_xbox_mem_offset;
extern uint32_t g_xbox_code_lo;
extern uint32_t g_xbox_code_hi;
recomp_func_t tw_title_lookup(uint32_t xbox_va);    // title_glue.cpp
recomp_func_t tw_xonline_lookup(uint32_t xbox_va);  // xonline_offline.cpp
}
#if defined(_MSC_VER)
extern "C" __declspec(thread) uint32_t g_esp;
#else
extern "C" thread_local uint32_t g_esp;
#endif

namespace {
bool env_on(const char *name) {
    const char *v = std::getenv(name);
    return v && *v && *v != '0';
}

// Heuristic guest backtrace: code-range values on the guest stack.
void dump_guest_returns() {
    if (!g_xbox_mem_offset || !g_esp) return;
    const auto *sp = reinterpret_cast<const uint32_t *>(static_cast<uintptr_t>(g_xbox_mem_offset) + g_esp);
    std::fprintf(stderr, "  guest stack code refs (esp=0x%08" PRIX32 "):", g_esp);
    for (int i = 0, shown = 0; i < 512 && shown < 16; ++i) {
        if (sp[i] >= g_xbox_code_lo && sp[i] < g_xbox_code_hi) {
            std::fprintf(stderr, " +%d:%08" PRIX32, i * 4, sp[i]);
            ++shown;
        }
    }
    std::fprintf(stderr, "\n");
}
}  // namespace

// Hand-written replacements for lifted functions, and host functions at
// synthetic VAs, keyed by guest VA.
extern "C" recomp_func_t recomp_lookup_manual(uint32_t xbox_va) {
    if (recomp_func_t f = tw_title_lookup(xbox_va)) return f;
    return tw_xonline_lookup(xbox_va);
}

extern "C" void recomp_icall_fail_log(uint32_t va) {
    // Wording matches tools.seed_from_log's pattern.
    std::fprintf(stderr, "[ICALL] Failed to resolve VA 0x%08" PRIX32 " (call #%" PRIu64 ")\n", va,
                 static_cast<uint64_t>(g_icall_count));
    for (uint32_t i = 0; i < 16; ++i) {
        const uint32_t t = g_icall_trace[(g_icall_trace_idx - 16 + i) & 15];
        if (t) std::fprintf(stderr, "    [%2u] 0x%08" PRIX32 "\n", i, t);
    }
    std::fflush(stderr);
}

// Logs a non-code ICALL target on its 1st, 10th, 100th... hit (16 distinct VAs max).
extern "C" void recomp_icall_not_code_log(uint32_t va) {
    static uint32_t seen[16];
    static uint64_t hits[16];
    static int count;
    int i = 0;
    while (i < count && seen[i] != va) ++i;
    if (i == count) {
        if (count == 16) return;
        seen[count] = va;
        hits[count++] = 0;
    }
    uint64_t n = ++hits[i];
    while (n >= 10 && n % 10 == 0) n /= 10;
    if (n != 1) return;
    std::fprintf(stderr, "[ICALL] target 0x%08" PRIX32 " is not code, skipped %" PRIu64 "x\n", va, hits[i]);
    if (hits[i] == 1) dump_guest_returns();
    std::fflush(stderr);
}

extern "C" void recomp_unimpl(const char *text, uint32_t va) {
    static int printed;
    static const bool trap = env_on("RECOMP_UNIMPL_TRAP");
    if (printed < 50 || trap) {
        ++printed;
        std::fprintf(stderr, "[UNIMPL] `%s` at 0x%08" PRIX32 " executed as no-op\n", text, va);
        std::fflush(stderr);
    }
    if (trap) std::abort();
}
