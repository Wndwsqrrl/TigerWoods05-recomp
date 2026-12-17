// Windows host fault handler: routes NV2A/APU MMIO access violations to the
// toolkit's decoder, and prints guest register state for real crashes.
// Platform code lives here, outside src/runtime (project rules, section 2).

#include <windows.h>
#include <fcntl.h>
#include <io.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>

extern "C" {
int xbox_VehMmioFault(void *exception_pointers);
extern ptrdiff_t g_xbox_mem_offset;
extern uint32_t g_xbox_code_lo, g_xbox_code_hi;
extern __declspec(thread) uint32_t g_eax, g_ecx, g_edx, g_esp, g_ebx, g_esi, g_edi;
}
void tw_async_log_drain();

// Laptops with two GPUs run an OpenGL program on the integrated one unless it
// exports these (NVIDIA Optimus, AMD PowerXpress). Windows' own per-app
// graphics setting still decides over them.
extern "C" {
__declspec(dllexport) DWORD NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}

namespace {

// Asynchronous stdout/stderr (tw_async_log_start).
//
// Both streams are unbuffered, so every fprintf is a WriteFile under the
// stream's lock. A write to a log file on a busy disk can take 150-800 ms,
// and every thread that logs meanwhile waits on that lock -- the timer thread
// among them, which runs all DPCs: the USB done-queue DPC (sub_0026B5E6) held
// the processor for that long behind one "[UNIMPL] cli" notice, the D3D
// callbacks queued behind it, and boot and scene loads stretched from 30 s to
// minutes. The descriptors now write into a pipe (memory), and a relay thread
// does the real writes.
struct LogRelay {
    HANDLE rd = nullptr, out = nullptr;
};
LogRelay g_relay[2];
// Last time either relay moved data (GetTickCount64), for the drain: the
// read end cannot be peeked while the relay blocks in ReadFile on it
// (synchronous I/O on one handle is serialised; PeekNamedPipe waits).
volatile LONG64 g_relay_busy_ms = 0;

DWORD WINAPI log_relay_thread(LPVOID p) {
    auto *r = static_cast<LogRelay *>(p);
    static char buf[2][1 << 16];
    char *b = buf[r == &g_relay[1]];
    DWORD n = 0, w = 0;
    while (ReadFile(r->rd, b, sizeof buf[0], &n, nullptr) && n) {
        InterlockedExchange64(&g_relay_busy_ms, static_cast<LONG64>(GetTickCount64()));
        const char *q = b;
        while (n && WriteFile(r->out, q, n, &w, nullptr) && w) {
            q += w;
            n -= w;
        }
        InterlockedExchange64(&g_relay_busy_ms, static_cast<LONG64>(GetTickCount64()));
    }
    return 0;
}

void log_relay_fd(int fd, LogRelay &r) {
    const auto cur = reinterpret_cast<HANDLE>(_get_osfhandle(fd));
    if (cur == INVALID_HANDLE_VALUE || cur == nullptr) return;   // no stream to keep
    HANDLE out = nullptr, rd = nullptr, wr = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), cur, GetCurrentProcess(), &out, 0, FALSE,
                         DUPLICATE_SAME_ACCESS))
        return;
    if (!CreatePipe(&rd, &wr, nullptr, 4u << 20)) {
        CloseHandle(out);
        return;
    }
    const int wfd = _open_osfhandle(reinterpret_cast<intptr_t>(wr), _O_WRONLY | _O_TEXT);
    if (wfd < 0) {
        CloseHandle(rd);
        CloseHandle(wr);
        CloseHandle(out);
        return;
    }
    r.rd = rd;
    r.out = out;
    if (HANDLE t = CreateThread(nullptr, 0, log_relay_thread, &r, 0, nullptr)) {
        CloseHandle(t);
        _dup2(wfd, fd);
    } else {
        r.rd = r.out = nullptr;
        CloseHandle(rd);
        CloseHandle(out);
    }
    _close(wfd);
}

// An unhandled exception ends the process once its report is out. Passed
// on, it reached Windows Error Reporting, which kept the process alive with
// its window up and the last frame frozen in it. TW05_CRASH_WER=1 passes it
// on (crash dumps).
void end_after_crash(DWORD code) {
    tw_async_log_drain();
    if (const char *w = std::getenv("TW05_CRASH_WER"); w && *w && *w != '0') return;
    TerminateProcess(GetCurrentProcess(), code);
}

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
    end_after_crash(ep->ExceptionRecord->ExceptionCode);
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

void tw_async_log_start() {
    const char *e = std::getenv("TW05_SYNC_LOG");
    if (e && *e && *e != '0') return;
    // Started from Explorer there is no stream (-2: no console): a log file,
    // for problem reports.
    if (_fileno(stderr) < 0 && std::freopen("tw2005.log", "w", stderr)) std::setvbuf(stderr, nullptr, _IONBF, 0);
    std::fflush(stdout);
    std::fflush(stderr);
    if (_fileno(stdout) >= 0) log_relay_fd(_fileno(stdout), g_relay[0]);
    if (_fileno(stderr) >= 0) log_relay_fd(_fileno(stderr), g_relay[1]);
}

// Waits (up to a second) until the relays have been idle for 60 ms, i.e.
// have written out what was printed so far, for the reports printed just
// before the process ends.
void tw_async_log_drain() {
    std::fflush(stdout);
    std::fflush(stderr);
    if (!g_relay[0].rd && !g_relay[1].rd) return;
    Sleep(20);   // let the relay pick up the last write
    for (int i = 0; i < 100; ++i) {
        const ULONGLONG now = GetTickCount64();
        if (now - static_cast<ULONGLONG>(InterlockedCompareExchange64(&g_relay_busy_ms, 0, 0)) >= 60) break;
        Sleep(10);
    }
}

void exit_report() {
    std::fprintf(stderr, "[EXIT] process exiting (guest esp=%08X)\n", g_esp);
    dump_guest_stack();
    tw_async_log_drain();
}

void tw_install_fault_handler() {
    AddVectoredExceptionHandler(1, veh_handler);
    SetUnhandledExceptionFilter(unhandled_filter);
    std::atexit(exit_report);
}
