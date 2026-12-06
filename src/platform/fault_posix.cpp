// POSIX host fault handler (Linux, Android): routes MMIO faults (APU, AC'97,
// OHCI) to the toolkit's instruction decoder through xbox_PosixMmioFault, and
// prints guest register state for real crashes. The counterpart of
// fault_win32.cpp; platform code lives here, outside src/runtime.

#include <fcntl.h>
#include <signal.h>
#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

extern "C" {
int xbox_PosixMmioFault(void *ucv, uintptr_t fault);
extern ptrdiff_t g_xbox_mem_offset;
extern uint32_t g_xbox_code_lo, g_xbox_code_hi;
extern __thread uint32_t g_eax, g_ecx, g_edx, g_esp, g_ebx, g_esi, g_edi;
}

namespace {

struct sigaction g_prev_segv, g_prev_bus;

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

void fault_handler(int sig, siginfo_t *si, void *ucv) {
    const auto fault = reinterpret_cast<uintptr_t>(si->si_addr);
    if (xbox_PosixMmioFault(ucv, fault)) return;   // emulated; resume after it

    // A handler installed before ours (SA_SIGINFO) gets its turn.
    const struct sigaction &prev = sig == SIGBUS ? g_prev_bus : g_prev_segv;
    if ((prev.sa_flags & SA_SIGINFO) && prev.sa_sigaction) {
        prev.sa_sigaction(sig, si, ucv);
        return;
    }

    std::fprintf(stderr,
                 "[CRASH] %s at addr=0x%llX guest VA=0x%08X\n"
                 "  eax=%08X ecx=%08X edx=%08X ebx=%08X\n"
                 "  esp=%08X esi=%08X edi=%08X\n",
                 sig == SIGBUS ? "SIGBUS" : "SIGSEGV", static_cast<unsigned long long>(fault),
                 static_cast<uint32_t>(fault - static_cast<uintptr_t>(g_xbox_mem_offset)), g_eax,
                 g_ecx, g_edx, g_ebx, g_esp, g_esi, g_edi);
    dump_guest_stack();
    std::fflush(stderr);
    // Default action on return: the access faults again and the process dies
    // with the signal (core dump where enabled).
    signal(sig, SIG_DFL);
}

void exit_report() {
    std::fprintf(stderr, "[EXIT] process exiting (guest esp=%08X)\n", g_esp);
    dump_guest_stack();
    std::fflush(stderr);
}

// Asynchronous stdout/stderr, as in fault_win32.cpp: the descriptors write
// into a pipe and a relay thread does the real (possibly slow) writes, so a
// log line never holds a guest thread or the DPC thread.
int g_relay_rd[2] = {-1, -1};

void log_relay_fd(int fd, int &rd_out) {
    int p[2];
    const int out = dup(fd);
    if (out < 0) return;
    if (pipe(p) != 0) {
        close(out);
        return;
    }
#ifdef F_SETPIPE_SZ
    fcntl(p[1], F_SETPIPE_SZ, 1 << 20);
#endif
    const int rd = p[0];
    try {
        std::thread([rd, out] {
            char buf[1 << 16];
            for (;;) {
                const ssize_t n = read(rd, buf, sizeof buf);
                if (n <= 0) break;
                for (ssize_t off = 0; off < n;) {
                    const ssize_t w = write(out, buf + off, static_cast<size_t>(n - off));
                    if (w <= 0) return;
                    off += w;
                }
            }
        }).detach();
    } catch (...) {
        close(p[0]);
        close(p[1]);
        close(out);
        return;
    }
    dup2(p[1], fd);
    close(p[1]);
    rd_out = rd;
}

}  // namespace

void tw_async_log_start() {
    const char *e = std::getenv("TW05_SYNC_LOG");
    if (e && *e && *e != '0') return;
    std::fflush(stdout);
    std::fflush(stderr);
    log_relay_fd(1, g_relay_rd[0]);
    log_relay_fd(2, g_relay_rd[1]);
}

void tw_async_log_drain() {
    std::fflush(stdout);
    std::fflush(stderr);
    if (g_relay_rd[0] >= 0 || g_relay_rd[1] >= 0) usleep(50000);
}

void tw_install_fault_handler() {
    struct sigaction sa;
    std::memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = fault_handler;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, &g_prev_segv);
    sigaction(SIGBUS, &sa, &g_prev_bus);
    std::atexit(exit_report);
}
