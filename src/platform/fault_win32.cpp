// Windows host fault handler: routes NV2A/APU MMIO access violations to the
// toolkit's decoder, and prints guest register state for real crashes.
// Platform code lives here, outside src/runtime (project rules, section 2).

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>

extern "C" {
int xbox_VehMmioFault(void *exception_pointers);
extern ptrdiff_t g_xbox_mem_offset;
extern uint32_t g_xbox_code_lo, g_xbox_code_hi;
extern __declspec(thread) uint32_t g_eax, g_ecx, g_edx, g_esp, g_ebx, g_esi, g_edi;
}

namespace {

void dump_guest_stack() {
    if (g_xbox_mem_offset && g_esp) {
        const auto *sp = reinterpret_cast<const uint32_t *>(
            static_cast<uintptr_t>(g_xbox_mem_offset) + g_esp);
        std::fprintf(stderr, "  guest return addresses:\n");
        for (int i = 0, shown = 0; i < 256 && shown < 16; ++i) {
            if (sp[i] > g_xbox_code_lo && sp[i] < g_xbox_code_hi) {
                std::fprintf(stderr, "    [esp+%d] 0x%08X\n", i * 4, sp[i]);
                ++shown;
            }
        }
    }
}

// Last chance for exceptions nothing handled: stack overflow, illegal
// instruction, divide by zero, fail-fast -- anything that would otherwise end
// the process without a word.
LONG WINAPI unhandled_filter(PEXCEPTION_POINTERS ep) {
    std::fprintf(stderr,
                 "[CRASH] unhandled exception 0x%08lX at host RIP=0x%llX (exe+0x%llX)\n"
                 "  eax=%08X ecx=%08X edx=%08X ebx=%08X esp=%08X esi=%08X edi=%08X\n",
                 ep->ExceptionRecord->ExceptionCode,
                 static_cast<unsigned long long>(ep->ContextRecord->Rip),
                 static_cast<unsigned long long>(ep->ContextRecord->Rip -
                                                 reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr))),
                 g_eax, g_ecx, g_edx, g_ebx, g_esp, g_esi, g_edi);
    dump_guest_stack();
    std::fflush(stderr);
    return EXCEPTION_CONTINUE_SEARCH;
}

LONG CALLBACK veh_handler(PEXCEPTION_POINTERS ep) {
    const DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code == EXCEPTION_STACK_OVERFLOW || code == EXCEPTION_ILLEGAL_INSTRUCTION ||
        code == EXCEPTION_INT_DIVIDE_BY_ZERO || code == EXCEPTION_PRIV_INSTRUCTION ||
        code == 0xC0000409 /* STATUS_STACK_BUFFER_OVERRUN (fail-fast) */) {
        std::fprintf(stderr, "[CRASH] exception 0x%08lX at host RIP=0x%llX guest esp=%08X\n", code,
                     static_cast<unsigned long long>(ep->ContextRecord->Rip), g_esp);
        dump_guest_stack();
        std::fflush(stderr);
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if (code != EXCEPTION_ACCESS_VIOLATION)
        return EXCEPTION_CONTINUE_SEARCH;

    const uintptr_t fault = ep->ExceptionRecord->ExceptionInformation[1];
    // The toolkit's own probes in this window handle themselves.
    if (fault >= 0xFD000000u && fault < 0xFE000000u) return EXCEPTION_CONTINUE_SEARCH;
    if (xbox_VehMmioFault(ep)) return EXCEPTION_CONTINUE_EXECUTION;

    std::fprintf(stderr,
                 "[CRASH] access violation (%s) host RIP=0x%llX addr=0x%llX guest VA=0x%08X\n"
                 "  eax=%08X ecx=%08X edx=%08X ebx=%08X\n"
                 "  esp=%08X esi=%08X edi=%08X\n",
                 ep->ExceptionRecord->ExceptionInformation[0] ? "write" : "read",
                 static_cast<unsigned long long>(ep->ContextRecord->Rip),
                 static_cast<unsigned long long>(fault),
                 static_cast<uint32_t>(fault - static_cast<uintptr_t>(g_xbox_mem_offset)), g_eax,
                 g_ecx, g_edx, g_ebx, g_esp, g_esi, g_edi);

    if (g_xbox_mem_offset && g_esp) {
        const auto *sp = reinterpret_cast<const uint32_t *>(
            static_cast<uintptr_t>(g_xbox_mem_offset) + g_esp);
        std::fprintf(stderr, "  guest return addresses:\n");
        for (int i = 0, shown = 0; i < 256 && shown < 16; ++i) {
            if (sp[i] > g_xbox_code_lo && sp[i] < g_xbox_code_hi) {
                std::fprintf(stderr, "    [esp+%d] 0x%08X\n", i * 4, sp[i]);
                ++shown;
            }
        }
    }
    std::fflush(stderr);
    return EXCEPTION_CONTINUE_SEARCH;
}

}  // namespace

void exit_report() {
    std::fprintf(stderr, "[EXIT] process exiting (guest esp=%08X)\n", g_esp);
    dump_guest_stack();
    std::fflush(stderr);
}

void tw_install_fault_handler() {
    AddVectoredExceptionHandler(1, veh_handler);
    SetUnhandledExceptionFilter(unhandled_filter);
    std::atexit(exit_report);
}
