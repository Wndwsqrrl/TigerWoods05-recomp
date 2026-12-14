// Xbox Live sign-in without Xbox Live: the title's XOnline calls are
// answered here so its online menus open with a local account.
//
// TW05 links XONLINES 1.0.5849 (the XONLINE section, 0x232AA0-0x250FD9). The
// game calls the library through thunks that load the XOnline object from
// [0x3DA20C] into ecx and jump to the implementation; they were matched to
// the same library's thunks in another title by their implementations' bytes.
// Each is __stdcall with the arguments on the guest stack.
//
// XOnlineStartup is answered without starting the real stack, so the object
// stays null and every entry point not answered here fails cleanly with
// XONLINE_E_NOT_INITIALIZED (0x80150005) rather than waiting on a network.
// XOnlineGetUsers reports one local account (no passcode) instead of "no
// gamertags", which sent the player to the Xbox Dashboard and ended the game;
// XOnlineLogon completes at once, signed in.
//
// TW05_LIVE=0 restores the lifted calls. RECOMP_P2P_NAME sets the gamertag
// (15 characters at most). TW05_LIVE_TRACE=1 logs each call.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

extern "C" {
extern ptrdiff_t g_xbox_mem_offset;
uint32_t xbox_ContiguousAlloc(uint32_t size, uint32_t alignment);
}
#if defined(_MSC_VER)
extern "C" __declspec(thread) uint32_t g_esp, g_eax;
#else
extern "C" thread_local uint32_t g_esp, g_eax;
#endif

namespace {

constexpr uint32_t S_OK_ = 0;
constexpr uint32_t XONLINETASK_S_SUCCESS = 0x001500F0;
constexpr uint32_t XONLINE_S_LOGON_CONNECTION_ESTABLISHED = 0x001510F0;
// XONLINE_USER (0x70 bytes): XUID {u64 id; u32 flags} at 0, gamertag at 0x0C.
constexpr uint32_t kUserSize = 0x70;
constexpr uint32_t kUserName = 0x0C;
constexpr uint32_t kGamertagMax = 15;
constexpr uint32_t kLogonSlots = 4;
constexpr uint32_t kTaskLogon = 0xB21D0001;   // a handle no real task has

uint8_t *guest(uint32_t va) { return reinterpret_cast<uint8_t *>(static_cast<uintptr_t>(g_xbox_mem_offset) + va); }
uint32_t rd32(uint32_t va) { uint32_t v; std::memcpy(&v, guest(va), 4); return v; }
void wr32(uint32_t va, uint32_t v) { std::memcpy(guest(va), &v, 4); }

struct Config {
    bool on = true;
    bool trace = false;
    std::string name = "Player";
};
const Config &config() {
    static const Config c = [] {
        Config k;
        const char *v = std::getenv("TW05_LIVE");
        k.on = !(v && v[0] == '0');
        const char *t = std::getenv("TW05_LIVE_TRACE");
        k.trace = t && t[0] && t[0] != '0';
        const char *n = std::getenv("RECOMP_P2P_NAME");
        if (n && *n) k.name = n;
        if (k.name.size() > kGamertagMax) k.name.resize(kGamertagMax);
        return k;
    }();
    return c;
}

uint32_t g_logon_users = 0;
bool g_logged_on = false;

uint64_t xuid_for(const std::string &name) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (unsigned char ch : name) h = (h ^ static_cast<unsigned char>(ch | 0x20)) * 0x100000001B3ull;
    return (h & 0x00FFFFFFFFFFFFFFull) | 0x0009000000000000ull;   // top byte: a local account
}

void write_account(uint32_t va) {
    const Config &c = config();
    std::memset(guest(va), 0, kUserSize);
    const uint64_t id = xuid_for(c.name);
    std::memcpy(guest(va), &id, 8);
    std::memcpy(guest(va + kUserName), c.name.data(), c.name.size());
}

uint32_t logon_users() {
    if (!g_logon_users) {
        g_logon_users = xbox_ContiguousAlloc(kLogonSlots * kUserSize, 16);
        std::memset(guest(g_logon_users), 0, kLogonSlots * kUserSize);
    }
    return g_logon_users;
}

// --- handlers: return true when the call is answered (result in ret) ---
using Handler = bool (*)(const uint32_t *args, uint32_t &ret);

// XOnlineStartup(pParams)
bool on_startup(const uint32_t *, uint32_t &ret) { ret = S_OK_; return true; }

// XOnlineGetUsers(pUsers[16], pcUsers): one local account, no passcode.
bool on_get_users(const uint32_t *a, uint32_t &ret) {
    write_account(a[0]);
    wr32(a[1], 1);
    ret = S_OK_;
    return true;
}

// XOnlineLogon(pUsers[4], pServices, cServices, hEvent, phTask)
bool on_logon(const uint32_t *a, uint32_t &ret) {
    std::memcpy(guest(logon_users()), guest(a[0]), kLogonSlots * kUserSize);
    g_logged_on = true;
    if (a[4]) wr32(a[4], kTaskLogon);
    ret = S_OK_;
    return true;
}

// XOnlineLogonTaskGetResults(hTask)
bool on_logon_results(const uint32_t *a, uint32_t &ret) {
    if (a[0] != kTaskLogon) return false;
    ret = XONLINE_S_LOGON_CONNECTION_ESTABLISHED;
    return true;
}

// XOnlineGetLogonUsers(): XONLINE_USER[4]; empty slots have no gamertag.
bool on_get_logon_users(const uint32_t *, uint32_t &ret) {
    ret = g_logged_on ? logon_users() : 0;
    return true;
}

// XOnlineTaskContinue(hTask)
bool on_task_continue(const uint32_t *a, uint32_t &ret) {
    if (a[0] != kTaskLogon) return false;
    ret = XONLINE_S_LOGON_CONNECTION_ESTABLISHED;
    return true;
}

// XOnlineTaskClose(hTask)
bool on_task_close(const uint32_t *a, uint32_t &ret) {
    if (a[0] != kTaskLogon) return false;
    g_logged_on = false;
    ret = S_OK_;
    return true;
}

// XOnlineGetServiceInfo(dwServiceID, pServiceInfo): the title service the
// logon asked for (XONLINE_SERVICE_INFO: id, IN_ADDR, port, reserved). The
// connect screen calls it right after logon and took any failure for
// "cannot connect to Xbox Live".
bool on_get_service_info(const uint32_t *a, uint32_t &ret) {
    if (a[1]) {
        wr32(a[1] + 0, a[0]);
        wr32(a[1] + 4, 0x0100000Au);   // 10.0.0.1
        wr32(a[1] + 8, 0);
    }
    ret = S_OK_;
    return true;
}

// XNetConnect(ina) / XNetGetConnectStatus(ina): the secure link to the title
// service from XOnlineGetServiceInfo. With nothing to connect to, the status
// read LOST (3) and the connect screen ended at "Unable to load Gamertags".
bool on_xnet_connect(const uint32_t *, uint32_t &ret) { ret = 0; return true; }
bool on_xnet_connect_status(const uint32_t *, uint32_t &ret) { ret = 2; return true; }   // CONNECTED

// 0x232B2B(pXnAddr, pXnKid, pXnKey): the signed-in console's address and the
// key id / key the logon handed out ([obj+0x14E4], 8 bytes; [obj+0x14EC], 16).
// The connect screen registers them (XNetRegisterKey) and listens for QoS
// probes with them; unanswered it stayed on "Signing in to Xbox Live".
void write_title_xnaddr(uint32_t va);
bool on_get_logon_key(const uint32_t *a, uint32_t &ret) {
    if (a[0]) write_title_xnaddr(a[0]);
    static const uint8_t kid[8] = {0x54, 0x57, 0x30, 0x35, 0x4C, 0x49, 0x56, 0x45};
    static const uint8_t key[16] = {0x31, 0x9E, 0x5A, 0x07, 0xC2, 0x44, 0x18, 0xB3,
                                    0x6D, 0xF0, 0x2A, 0x95, 0x0E, 0x7B, 0xD1, 0x63};
    if (a[1]) std::memcpy(guest(a[1]), kid, 8);
    if (a[2]) std::memcpy(guest(a[2]), key, 16);
    ret = S_OK_;
    return true;
}

// XNetRegisterKey(pxnkid, pxnkey), XNetUnregisterKey(pxnkid),
// XNetQosListen(pxnkid, pb, cb, bitsPerSec, flags): the logon key is ours, not
// one the XNet library generated, so the lifted RegisterKey rejected it
// (WSAEINVAL) and sign-in waited for good.
bool on_xnet_ok(const uint32_t *, uint32_t &ret) { ret = 0; return true; }

// XNetGetEthernetLinkStatus(): ACTIVE | 100MBPS | FULL_DUPLEX. With the NIC
// absent the connect screen stopped at "cannot connect to Xbox Live" before
// it tried to log on.
bool on_ethernet_link_status(const uint32_t *, uint32_t &ret) {
    ret = 0x01 | 0x02 | 0x08;
    return true;
}

// XNetGetTitleXnAddr(pxna): an XNADDR (0x24 bytes: ina, inaOnline, wPortOnline,
// abEnet[6], abOnline[20]) and PENDING-free flags: ETHERNET | DHCP | GATEWAY |
// DNS | ONLINE.
void write_title_xnaddr(uint32_t va) {
    std::memset(guest(va), 0, 0x24);
    const uint32_t ina = 0x0100000Au;   // 10.0.0.1
    wr32(va + 0, ina);
    wr32(va + 4, ina);
    const uint8_t port[2] = {0x0E, 0x4B}, mac[6] = {0x00, 0x50, 0xF2, 0x00, 0x00, 0x01};
    std::memcpy(guest(va + 8), port, 2);
    std::memcpy(guest(va + 10), mac, 6);
}

bool on_get_title_xnaddr(const uint32_t *a, uint32_t &ret) {
    if (a[0]) write_title_xnaddr(a[0]);
    ret = 0x02 | 0x08 | 0x20 | 0x40 | 0x80;
    return true;
}

using Gen = void (*)(void);

template <int NArgs>
void dispatch(const char *name, Gen gen, Handler handler) {
    const uint32_t sp = g_esp;
    uint32_t args[NArgs > 0 ? NArgs : 1] = {};
    for (int i = 0; i < NArgs; ++i) args[i] = rd32(sp + 4 + 4 * i);
    const Config &c = config();
    uint32_t ret = 0;
    const bool answered = c.on && handler(args, ret);
    if (answered) {
        g_eax = ret;
        g_esp = sp + 4 + 4 * NArgs;   // ret N: the return address and the arguments
    } else {
        gen();
        ret = g_eax;
    }
    if (c.trace) {
        char buf[160];
        int n = std::snprintf(buf, sizeof buf, "[LIVE] %s(", name);
        for (int i = 0; i < NArgs && n < static_cast<int>(sizeof buf) - 12; ++i)
            n += std::snprintf(buf + n, sizeof buf - n, i ? ", %X" : "%X", args[i]);
        std::fprintf(stderr, "%s) = %08X%s\n", buf, ret, answered ? "" : " (lifted)");
    }
}

// A call not answered here, logged with its first four stack words (the
// argument count is not known) when they or the result change.
void trace_through(const char *name, Gen gen, uint64_t &last) {
    const uint32_t sp = g_esp;
    if (!config().trace) { gen(); return; }
    uint32_t a[4];
    for (int i = 0; i < 4; ++i) a[i] = rd32(sp + 4 + 4 * i);
    static const bool enter = [] { const char *v = std::getenv("TW05_LIVE_TRACE"); return v && v[0] == '2'; }();
    if (enter) { std::fprintf(stderr, "[LIVE] > %s\n", name); std::fflush(stderr); }
    gen();
    uint64_t h = 0xCBF29CE484222325ull;
    for (uint32_t v : a) h = (h ^ v) * 0x100000001B3ull;
    h = (h ^ g_eax) * 0x100000001B3ull;
    if (h == last) return;
    last = h;
    std::fprintf(stderr, "[LIVE] %s(%X, %X, %X, %X ...) = %08X (lifted)\n", name, a[0], a[1], a[2], a[3], g_eax);
}

}  // namespace

#define LIVE_TRACE(va, name)                                                   \
    extern "C" void sub_##va##_gen(void);                                      \
    extern "C" void sub_##va(void) {                                           \
        static thread_local uint64_t last = 0;                                 \
        trace_through(name, sub_##va##_gen, last);                             \
    }
#include "live_trace.inc"

// gen_wraps.h renames the lifted thunks to sub_<va>_gen.
#define LIVE_WRAP(va, nargs, name, handler)                                    \
    extern "C" void sub_##va##_gen(void);                                      \
    extern "C" void sub_##va(void) { dispatch<nargs>(name, sub_##va##_gen, handler); }

LIVE_WRAP(00232F98, 1, "XOnlineStartup", on_startup)
LIVE_WRAP(00232AB6, 2, "XOnlineGetUsers", on_get_users)
LIVE_WRAP(00232AC1, 5, "XOnlineLogon", on_logon)
LIVE_WRAP(00232AD0, 1, "XOnlineLogonTaskGetResults", on_logon_results)
LIVE_WRAP(00232ADB, 0, "XOnlineGetLogonUsers", on_get_logon_users)
LIVE_WRAP(00232AA0, 1, "XOnlineTaskContinue", on_task_continue)
LIVE_WRAP(00232AAB, 1, "XOnlineTaskClose", on_task_close)
LIVE_WRAP(00232AE6, 2, "XOnlineGetServiceInfo", on_get_service_info)
LIVE_WRAP(00232B2B, 3, "XOnlineGetLogonKey", on_get_logon_key)
LIVE_WRAP(002533A5, 2, "XNetRegisterKey", on_xnet_ok)
LIVE_WRAP(002533B0, 1, "XNetUnregisterKey", on_xnet_ok)
LIVE_WRAP(002533F4, 5, "XNetQosListen", on_xnet_ok)
LIVE_WRAP(0025358F, 1, "XNetConnect", on_xnet_connect)
LIVE_WRAP(0025359A, 1, "XNetGetConnectStatus", on_xnet_connect_status)
LIVE_WRAP(001EDE09, 0, "XNetGetEthernetLinkStatus", on_ethernet_link_status)
LIVE_WRAP(0025342A, 1, "XNetGetTitleXnAddr", on_get_title_xnaddr)
