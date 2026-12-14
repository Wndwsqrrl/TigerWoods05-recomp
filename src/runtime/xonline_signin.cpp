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
#include <SDL3/SDL.h>
#include <SDL3_net/SDL_net.h>

#include <algorithm>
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
constexpr uint32_t kTaskFriends = 0xB21D0002;
constexpr uint32_t kTaskMutelist = 0xB21D0003;
constexpr uint32_t XONLINETASK_S_RUNNING = 0;
bool fake_task(uint32_t t) { return t == kTaskLogon || t == kTaskFriends || t == kTaskMutelist; }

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

// XOnlineTaskContinue(hTask): logon stays connected; the friends and mute
// list services keep running for as long as they are open.
bool on_task_continue(const uint32_t *a, uint32_t &ret) {
    if (!fake_task(a[0])) return false;
    ret = a[0] == kTaskLogon ? XONLINE_S_LOGON_CONNECTION_ESTABLISHED : XONLINETASK_S_RUNNING;
    return true;
}

// XOnlineTaskClose(hTask)
bool on_task_close(const uint32_t *a, uint32_t &ret) {
    if (!fake_task(a[0])) return false;
    if (a[0] == kTaskLogon) g_logged_on = false;
    ret = S_OK_;
    return true;
}

// 0x232B63 XOnlineFriendsStartup(hEvent, phTask) and 0x232B6E (the mute
// list's startup, hEvent, ?, phTask): the online menu starts both; failed
// ("XOnlineFriendsStartup returned FAILURE") it gave up on its services.
bool on_friends_startup(const uint32_t *a, uint32_t &ret) {
    if (a[1]) wr32(a[1], kTaskFriends);
    ret = S_OK_;
    return true;
}
bool on_mutelist_startup(const uint32_t *a, uint32_t &ret) {
    if (a[2]) wr32(a[2], kTaskMutelist);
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
// This console's address and MAC: one per runtime, so two titles playing
// each other are not the same machine (the host dropped a joiner whose game
// record carried its own MAC). 10.0.0.<2..251> and 00:50:F2:00:<hash> from
// the gamertag; TW05_P2P_ADDR=<last octet> picks the address.
uint8_t my_octet() {
    static const uint8_t o = [] {
        if (const char *v = std::getenv("TW05_P2P_ADDR"); v && *v) return static_cast<uint8_t>(std::atoi(v));
        uint32_t h = 2166136261u;
        for (unsigned char ch : config().name) h = (h ^ ch) * 16777619u;
        return static_cast<uint8_t>(2 + h % 250);
    }();
    return o;
}
uint32_t my_ina() { return 0x0000000Au | (static_cast<uint32_t>(my_octet()) << 24); }   // 10.0.0.x

void write_title_xnaddr(uint32_t va) {
    std::memset(guest(va), 0, 0x24);
    const uint32_t ina = my_ina();
    wr32(va + 0, ina);
    wr32(va + 4, ina);
    const uint8_t port[2] = {0x0E, 0x4B}, mac[6] = {0x00, 0x50, 0xF2, 0x00, 0x00, my_octet()};
    std::memcpy(guest(va + 8), port, 2);
    std::memcpy(guest(va + 10), mac, 6);
}

bool on_get_title_xnaddr(const uint32_t *a, uint32_t &ret) {
    if (a[0]) write_title_xnaddr(a[0]);
    ret = 0x02 | 0x08 | 0x20 | 0x40 | 0x80;
    return true;
}

// --- EA Sports Online capture (TW05_EA_CAPTURE=1) ---
// After sign-in the title opens a TCP stream to its EA service (port 20210)
// and waits for it to become writable before it sends a byte. With the
// servers gone it timed out ("Your connection has failed"). In capture mode
// a stream socket is virtual: connect succeeds at once, select reports it
// writable and never readable, and every byte sent is logged ([EA]) and
// appended to TW05_EA_CAPTURE_FILE (default build/ea_capture.bin). Datagram
// sockets and everything else stay on the lifted XNet stack.
// A SOCKET is the XNet socket object's address, and lifted calls not
// answered here write through it (getpeername did, at [s+8]): each virtual
// socket is a zeroed guest block, so such a call lands in memory of its own.
constexpr uint32_t kVSockMax = 16;
constexpr uint32_t kVSockSize = 0x400;
uint32_t g_vsock_va[kVSockMax] = {};
bool g_vsock_open[kVSockMax] = {};
uint32_t g_vsock_peer[kVSockMax][2] = {};   // sockaddr_in words 0 (family, port) and 1 (address)
std::string g_vsock_tx[kVSockMax];          // bytes sent, not yet a whole message
std::string g_vsock_rx[kVSockMax];          // the stand-in's replies, not yet received
// An external server (scripts/ea_online_server.py): TW05_EA_SERVER, else
// 127.0.0.1. A virtual socket connected there forwards what the title sends
// and queues what arrives; if the directory port does not answer, the
// built-in stand-in takes over for the rest of the run.
NET_StreamSocket *g_vsock_host[kVSockMax] = {};
bool g_vsock_eof[kVSockMax] = {};

NET_Address *ea_server_address() {
    static NET_Address *addr = [] () -> NET_Address * {
        if (!NET_Init()) {
            std::fprintf(stderr, "[EA] SDL_net: %s\n", SDL_GetError());
            return nullptr;
        }
        const char *h = std::getenv("TW05_EA_SERVER");
        const char *host = h && *h ? h : "127.0.0.1";
        NET_Address *a = NET_ResolveHostname(host);
        if (!a || NET_WaitUntilResolved(a, 3000) != NET_SUCCESS) {
            std::fprintf(stderr, "[EA] server %s: cannot resolve\n", host);
            if (a) NET_UnrefAddress(a);
            return nullptr;
        }
        std::fprintf(stderr, "[EA] server %s\n", host);
        return a;
    }();
    return addr;
}
bool g_ea_external_down = false;   // the server did not answer: built-in from here on

// Connect virtual socket i to the external server on `port`.
bool ea_host_connect(int i, uint16_t port) {
    if (g_ea_external_down) return false;
    NET_Address *a = ea_server_address();
    if (!a) { g_ea_external_down = true; return false; }
    NET_StreamSocket *sock = NET_CreateClient(a, port, 0);
    if (sock && NET_WaitUntilConnected(sock, 1500) == NET_SUCCESS) {
        g_vsock_host[i] = sock;
        g_vsock_eof[i] = false;
        std::fprintf(stderr, "[EA] connected to the server, port %u\n", port);
        return true;
    }
    if (sock) NET_DestroyStreamSocket(sock);
    std::fprintf(stderr, "[EA] no server on port %u: the built-in stand-in answers\n", port);
    g_ea_external_down = true;
    return false;
}

// What has arrived from the server, into the receive queue.
void ea_host_pump(int i) {
    NET_StreamSocket *sock = g_vsock_host[i];
    if (!sock || g_vsock_eof[i]) return;
    char buf[4096];
    for (;;) {
        const int n = NET_ReadFromStreamSocket(sock, buf, sizeof buf);
        if (n > 0) { g_vsock_rx[i].append(buf, static_cast<size_t>(n)); continue; }
        if (n < 0) {
            g_vsock_eof[i] = true;
            std::fprintf(stderr, "[EA] server closed the connection\n");
        }
        break;
    }
}

// TW05_EA=1: the built-in stand-in answers the lobby protocol on the virtual
// sockets (docs/phase5_ea_online.md); TW05_EA_CAPTURE=1 only records.
bool ea_server() {
    static const bool on = [] { const char *v = std::getenv("TW05_EA"); return v && v[0] == '1'; }();
    return on && config().on;
}
bool ea_capture() {
    static const bool on = [] { const char *v = std::getenv("TW05_EA_CAPTURE"); return v && v[0] == '1'; }();
    return (on || ea_server()) && config().on;
}
// The title reads WSAGetLastError after a SOCKET_ERROR; for a virtual socket
// it is ours (WSAEWOULDBLOCK when recv found nothing), once.
thread_local uint32_t g_wsa_error = 0;
int vsock_index(uint32_t s) {
    for (uint32_t i = 0; i < kVSockMax; ++i)
        if (g_vsock_open[i] && g_vsock_va[i] == s) return static_cast<int>(i);
    return -1;
}
bool vsock(uint32_t s) { return s && vsock_index(s) >= 0; }

void ea_log_bytes(const char *what, uint32_t s, uint32_t buf, uint32_t len) {
    std::fprintf(stderr, "[EA] %s sock %X, %u bytes\n", what, s, len);
    for (uint32_t o = 0; o < len && o < 4096; o += 16) {
        char hex[16 * 3 + 1] = {}, asc[17] = {};
        for (uint32_t k = 0; k < 16; ++k) {
            if (o + k < len) {
                const uint8_t c = guest(buf + o + k)[0];
                std::snprintf(hex + k * 3, 4, "%02X ", c);
                asc[k] = c >= 0x20 && c < 0x7F ? static_cast<char>(c) : '.';
            } else {
                std::snprintf(hex + k * 3, 4, "   ");
            }
        }
        std::fprintf(stderr, "[EA]   %04X  %s %s\n", o, hex, asc);
    }
    static std::FILE *f = [] {
        const char *p = std::getenv("TW05_EA_CAPTURE_FILE");
        return std::fopen(p && *p ? p : "build/ea_capture.bin", "ab");
    }();
    if (f) { std::fwrite(guest(buf), 1, len, f); std::fflush(f); }
}

// --- the stand-in -----------------------------------------------------------
// A lobby message: 4-byte command, 4-byte status (big-endian, 0 = success),
// 4-byte big-endian length of the whole message, then KEY=value lines and a
// terminating NUL.
std::string ea_msg(const char cmd[4], const std::string &body, uint32_t status = 0) {
    std::string m(cmd, 4);
    const uint32_t len = static_cast<uint32_t>(12 + body.size() + 1);
    for (int s = 24; s >= 0; s -= 8) m += static_cast<char>((status >> s) & 0xFF);
    for (int s = 24; s >= 0; s -= 8) m += static_cast<char>((len >> s) & 0xFF);
    m += body;
    m += '\0';
    return m;
}

constexpr uint16_t kLobbyPort = 10901;

// The value of KEY in a KEY=value body ("" when absent).
std::string ea_field(const std::string &body, const char *key) {
    const std::string k = std::string(key) + "=";
    size_t p = 0;
    while (p < body.size()) {
        size_t e = body.find('\n', p);
        if (e == std::string::npos) e = body.size();
        if (body.compare(p, k.size(), k) == 0) return body.substr(p + k.size(), e - p - k.size());
        p = e + 1;
    }
    return "";
}

// The stand-in's rooms: "<category>.<mode>.1" for the title's categories
// (Stroke, Match) and mode letters, numbered from 1 in this order.
const char *const kRoomCats[] = {"Stroke", "Match"};
const char *const kRoomModes[] = {"T", "I", "G", "E", "R", "C"};
int ea_room_ident(const std::string &name) {
    int id = 1;
    for (const char *cat : kRoomCats)
        for (const char *mode : kRoomModes) {
            if (name == std::string(cat) + "." + mode + ".1") return id;
            ++id;
        }
    return 0;
}
std::string ea_room_record(int id, const std::string &name, int count) {
    return "I=" + std::to_string(id) + "\nN=" + name + "\nH=EA\nD=" + name + "\nA=10.0.0.1\nT=" +
           std::to_string(count) + "\nL=50\nP=0\nC=0\n";
}
int g_ea_room = 0;            // the room the title is in (0: none)
std::string g_ea_room_name;

// One whole message from the title on socket i; replies go to g_vsock_rx[i].
void ea_handle(int i, const std::string &cmd, const std::string &body) {
    std::string printable;
    for (char c : body) printable += c == '\n' ? '|' : (c >= 0x20 && c < 0x7F ? c : '.');
    std::fprintf(stderr, "[EA] <- %s %s\n", cmd.c_str(), printable.c_str());
    std::string reply;
    if (cmd == "@tic") {
        return;   // the cipher offer: no answer (the title sends @dir straight after)
    } else if (cmd == "@dir") {
        // The directory points at the lobby server: the stand-in again.
        reply = ea_msg("@dir", "ADDR=10.0.0.1\nPORT=" + std::to_string(kLobbyPort) +
                                   "\nSESS=1\nMASK=0295f3f70ecb1757cd7001b9a7a5ac13\n");
    } else if (cmd == "auth") {
        // The account: its name, personas and last sign-in.
        const std::string &n = config().name;
        reply = ea_msg("auth", "NAME=" + n + "\nPERSONAS=" + n + "\nLAST=2004.9.20 12:0:0\nSINCE=2004.9.20 12:0:0\n"
                               "ADDR=10.0.0.1\nTOS=1\nGTAG=" + n + "\n");
    } else if (cmd == "pers") {
        // _PersCallback parses LAST / PLAST as "%u.%u.%u %u:%u:%u" and
        // converts the date: without them it used uninitialised values and
        // crashed. STAT (stats, "!"-terminated) and EX-GAME it can do without.
        const std::string &n = config().name;
        reply = ea_msg("pers", "PERS=" + n + "\nLAST=2004.9.20 12:0:0\nPLAST=2004.9.20 12:0:0\nLKEY=$0\n");
    } else if (cmd == "sele") {
        // The subscription (ROOMS=1 GAMES=1 ...): acknowledged, then the room
        // list pushed. Rooms are named "<category>.<mode>.<n>": the title
        // finds them by that prefix (Online_GetRoomAtIndex sprintfs "%s.%s."
        // from its category table -- Stroke, Match -- and its mode letters
        // T I G E R C), and Quick Play does nothing without one.
        reply = ea_msg("sele", body + "\n");
        int id = 1;
        for (const char *cat : kRoomCats)
            for (const char *mode : kRoomModes) {
                const std::string name = std::string(cat) + "." + mode + ".1";
                reply += ea_msg("+rom", ea_room_record(id++, name, 0));
            }
    } else if (cmd == "peek") {
        // A look into a room before entering: its record.
        const std::string name = ea_field(body, "NAME");
        reply = ea_msg("peek", "NAME=" + name + "\nIDENT=" + std::to_string(ea_room_ident(name)) + "\nCOUNT=0\n");
    } else if (cmd == "move") {
        // Into a room (NAME, IDENT) or out of it (no NAME). Entering, the
        // title's own user is pushed into the room's list (+usr: I N T S G).
        const std::string name = ea_field(body, "NAME");
        g_ea_room = name.empty() ? 0 : ea_room_ident(name);
        g_ea_room_name = name;
        if (name.empty()) {
            reply = ea_msg("move", "");
        } else {
            reply = ea_msg("move", "NAME=" + name + "\nIDENT=" + std::to_string(g_ea_room) + "\nCOUNT=1\n");
            reply += ea_msg("+usr", "I=1\nN=" + config().name + "\nT=0\nS=0\nG=0\n");
        }
    } else if (cmd == "gcre") {
        // A game created in the room: its record, the title as host and its
        // only player so far, pushed to the room's game list as well.
        const std::string &me = config().name;
        const std::string rec = "IDENT=1\nNAME=" + ea_field(body, "NAME") + "\nHOST=" + me + "\nROOM=" +
                                std::to_string(g_ea_room) + "\nPARAMS=" + ea_field(body, "PARAMS") +
                                "\nMAXSIZE=" + (ea_field(body, "MAXSIZE").empty() ? "2" : ea_field(body, "MAXSIZE")) +
                                "\nMINSIZE=" + (ea_field(body, "MINSIZE").empty() ? "2" : ea_field(body, "MINSIZE")) +
                                "\nCUSTFLAGS=" + ea_field(body, "CUSTFLAGS") + "\nSYSFLAGS=" + ea_field(body, "SYSFLAGS") +
                                "\nPRIV=0\nCOUNT=1\nNUMPART=1\nSEED=1\nWHEN=2004.9.20 12:0:0\nSELF=" + me +
                                "\nOPPO0=" + me + "\nOPID0=1\nADDR0=10.0.0.1\nLADDR0=10.0.0.1\nMADDR0=$0050f2000001\n";
        reply = ea_msg("gcre", rec);
        reply += ea_msg("+gam", rec);
    } else if (cmd == "gsea") {
        // Game search (Quick Play, START COUNT ASYNC): none open. An empty
        // success left the title waiting for asynchronous results.
        reply = ea_msg("gsea", "COUNT=0\n");
    } else if (cmd == "cusr") {
        // EA Sports queries (CMD=myrnk, tfrst, ...): the reply's body is the
        // query's own data, not KEY=value lines (tfrst's handler sscanfs six
        // integers from it; an empty body left them uninitialised and the
        // title crashed on them). Until each is served, a failure status:
        // every handler has a no-data path for it.
        reply = ea_msg("cusr", "", 0x6E646174u);   // "ndat"
    } else {
        // Not yet known: success with no fields, so the next message shows.
        reply = ea_msg(cmd.c_str(), "");
    }
    std::string shown;
    for (size_t k = 12; k + 1 < reply.size(); ++k) shown += reply[k] == '\n' ? '|' : reply[k];
    std::fprintf(stderr, "[EA] -> %.4s %s\n", reply.c_str(), shown.c_str());
    g_vsock_rx[i] += reply;
}

void ea_feed(int i, uint32_t buf, uint32_t len) {
    g_vsock_tx[i].append(reinterpret_cast<const char *>(guest(buf)), len);
    std::string &t = g_vsock_tx[i];
    while (t.size() >= 12) {
        const uint32_t n = (static_cast<uint8_t>(t[8]) << 24) | (static_cast<uint8_t>(t[9]) << 16) |
                           (static_cast<uint8_t>(t[10]) << 8) | static_cast<uint8_t>(t[11]);
        if (n < 12 || n > 0x10000) { t.clear(); break; }   // not lobby framing
        if (t.size() < n) break;
        std::string body = t.substr(12, n - 12);
        while (!body.empty() && body.back() == '\0') body.pop_back();
        ea_handle(i, t.substr(0, 4), body);
        t.erase(0, n);
    }
}

// socket(af, type, protocol): SOCK_STREAM becomes virtual.
bool on_socket(const uint32_t *a, uint32_t &ret) {
    if (!ea_capture() || a[1] != 1) return false;
    for (uint32_t i = 0; i < kVSockMax; ++i)
        if (!g_vsock_open[i]) {
            if (!g_vsock_va[i]) g_vsock_va[i] = xbox_ContiguousAlloc(kVSockSize, 16);
            if (!g_vsock_va[i]) return false;
            std::memset(guest(g_vsock_va[i]), 0, kVSockSize);
            g_vsock_tx[i].clear();
            g_vsock_rx[i].clear();
            g_vsock_host[i] = nullptr;
            g_vsock_eof[i] = false;
            g_vsock_open[i] = true;
            ret = g_vsock_va[i];
            std::fprintf(stderr, "[EA] socket(%u, %u, %u) -> virtual %X\n", a[0], a[1], a[2], ret);
            return true;
        }
    return false;
}
// closesocket(s) / shutdown(s, how)
bool on_closesocket(const uint32_t *a, uint32_t &ret) {
    if (!vsock(a[0])) return false;
    const int i = vsock_index(a[0]);
    if (g_vsock_host[i]) NET_DestroyStreamSocket(g_vsock_host[i]);
    g_vsock_host[i] = nullptr;
    g_vsock_open[i] = false;
    std::fprintf(stderr, "[EA] closesocket %X\n", a[0]);
    ret = 0;
    return true;
}
bool on_shutdown(const uint32_t *a, uint32_t &ret) {
    if (!vsock(a[0])) return false;
    ret = 0;
    return true;
}
// ioctlsocket(s, cmd, argp): FIONBIO accepted, FIONREAD reports nothing pending.
bool on_ioctlsocket(const uint32_t *a, uint32_t &ret) {
    if (!vsock(a[0])) return false;
    if (a[1] == 0x4004667Fu && a[2]) {                 // FIONREAD
        ea_host_pump(vsock_index(a[0]));
        wr32(a[2], static_cast<uint32_t>(g_vsock_rx[vsock_index(a[0])].size()));
    }
    ret = 0;
    return true;
}
// connect(s, name, namelen): logged (port, address) and connected at once.
bool on_connect(const uint32_t *a, uint32_t &ret) {
    if (!vsock(a[0])) return false;
    const uint8_t *sa = guest(a[1]);
    std::fprintf(stderr, "[EA] connect %X -> %u.%u.%u.%u:%u\n", a[0], sa[4], sa[5], sa[6], sa[7],
                 (sa[2] << 8) | sa[3]);
    const int i = vsock_index(a[0]);
    g_vsock_peer[i][0] = rd32(a[1]);
    g_vsock_peer[i][1] = rd32(a[1] + 4);
    // To the external server on the port the title asked for (the address is
    // the one the directory handed out, which only the server knows).
    if (ea_server()) ea_host_connect(i, static_cast<uint16_t>((sa[2] << 8) | sa[3]));
    ret = 0;
    return true;
}
// getpeername(s, name, namelen*): the address connect was given.
bool on_getpeername(const uint32_t *a, uint32_t &ret) {
    if (!vsock(a[0])) return false;
    const int i = vsock_index(a[0]);
    if (a[1]) {
        std::memset(guest(a[1]), 0, 16);
        wr32(a[1], g_vsock_peer[i][0]);
        wr32(a[1] + 4, g_vsock_peer[i][1]);
    }
    if (a[2]) wr32(a[2], 16);
    ret = 0;
    return true;
}
// getsockname(s, name, namelen*) / bind(s, name, namelen)
bool on_getsockname(const uint32_t *a, uint32_t &ret) {
    if (!vsock(a[0])) return false;
    if (a[1]) {
        std::memset(guest(a[1]), 0, 16);
        const uint8_t sa[8] = {2, 0, 0x4E, 0x20, 10, 0, 0, my_octet()};   // 10.0.0.x:20000
        std::memcpy(guest(a[1]), sa, 8);
    }
    if (a[2]) wr32(a[2], 16);
    ret = 0;
    return true;
}
bool on_bind(const uint32_t *a, uint32_t &ret) {
    if (!vsock(a[0])) return false;
    ret = 0;
    return true;
}
// select(nfds, readfds, writefds, exceptfds, timeout): fd_set is {u_int
// count; SOCKET fds[64]}. Only answered when every listed socket is virtual.
bool on_select(const uint32_t *a, uint32_t &ret) {
    bool any = false;
    for (int k = 1; k <= 3; ++k) {
        if (!a[k]) continue;
        const uint32_t n = rd32(a[k]);
        for (uint32_t i = 0; i < n && i < 64; ++i) {
            if (!vsock(rd32(a[k] + 4 + 4 * i))) return false;
            any = true;
        }
    }
    if (!any) return false;
    uint32_t ready = 0;
    if (a[1]) {                              // readable: a reply is waiting
        const uint32_t n = rd32(a[1]);
        uint32_t keep = 0;
        for (uint32_t k = 0; k < n && k < 64; ++k) {
            const uint32_t s = rd32(a[1] + 4 + 4 * k);
            const int i = vsock_index(s);
            ea_host_pump(i);
            if (!g_vsock_rx[i].empty() || g_vsock_eof[i]) wr32(a[1] + 4 + 4 * keep++, s);
        }
        wr32(a[1], keep);
        ready += keep;
    }
    if (a[2]) ready += rd32(a[2]);           // always writable
    if (a[3]) wr32(a[3], 0);                 // no errors
    ret = ready;
    return true;
}
// send(s, buf, len, flags): captured, all of it taken.
bool on_send(const uint32_t *a, uint32_t &ret) {
    if (!vsock(a[0])) return false;
    const int i = vsock_index(a[0]);
    if (g_vsock_host[i]) {
        if (!NET_WriteToStreamSocket(g_vsock_host[i], guest(a[1]), static_cast<int>(a[2]))) {
            g_vsock_eof[i] = true;
            g_wsa_error = 10054;   // WSAECONNRESET
            ret = 0xFFFFFFFFu;
            return true;
        }
    } else {
        ea_log_bytes("send", a[0], a[1], a[2]);
        if (ea_server()) ea_feed(i, a[1], a[2]);
    }
    ret = a[2];
    return true;
}
// recv(s, buf, len, flags): the stand-in's queued reply, or SOCKET_ERROR with
// WSAEWOULDBLOCK.
bool on_recv(const uint32_t *a, uint32_t &ret) {
    if (!vsock(a[0])) return false;
    const int vi = vsock_index(a[0]);
    ea_host_pump(vi);
    std::string &q = g_vsock_rx[vi];
    if (q.empty() && g_vsock_eof[vi]) {   // the server hung up: end of stream
        ret = 0;
        return true;
    }
    if (q.empty()) {
        g_wsa_error = 10035;   // WSAEWOULDBLOCK
        ret = 0xFFFFFFFFu;
        return true;
    }
    const uint32_t n = std::min<uint32_t>(a[2], static_cast<uint32_t>(q.size()));
    std::memcpy(guest(a[1]), q.data(), n);
    q.erase(0, n);
    ret = n;
    return true;
}
// WSAGetLastError(): ours after a virtual SOCKET_ERROR, else the lifted one.
bool on_wsa_get_last_error(const uint32_t *, uint32_t &ret) {
    if (!g_wsa_error) return false;
    ret = g_wsa_error;
    g_wsa_error = 0;
    return true;
}

using Gen = void (*)(void);

template <int NArgs>
void dispatch(const char *name, Gen gen, Handler handler, uint64_t &last) {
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
        // Per-frame polls (task pumps, select) only when something changed:
        // logged every call they buried the rest and stalled the run.
        uint64_t h = 0xCBF29CE484222325ull;
        for (int i = 0; i < NArgs; ++i) h = (h ^ args[i]) * 0x100000001B3ull;
        h = (h ^ ret) * 0x100000001B3ull;
        if (h == last) return;
        last = h;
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
    extern "C" void sub_##va(void) {                                           \
        static thread_local uint64_t last = 0;                                 \
        dispatch<nargs>(name, sub_##va##_gen, handler, last);                  \
    }

LIVE_WRAP(00232F98, 1, "XOnlineStartup", on_startup)
LIVE_WRAP(00232AB6, 2, "XOnlineGetUsers", on_get_users)
LIVE_WRAP(00232AC1, 5, "XOnlineLogon", on_logon)
LIVE_WRAP(00232AD0, 1, "XOnlineLogonTaskGetResults", on_logon_results)
LIVE_WRAP(00232ADB, 0, "XOnlineGetLogonUsers", on_get_logon_users)
LIVE_WRAP(00232AA0, 1, "XOnlineTaskContinue", on_task_continue)
LIVE_WRAP(00232AAB, 1, "XOnlineTaskClose", on_task_close)
LIVE_WRAP(00232AE6, 2, "XOnlineGetServiceInfo", on_get_service_info)
LIVE_WRAP(00232B63, 2, "XOnlineFriendsStartup", on_friends_startup)
LIVE_WRAP(00232B6E, 3, "XOnlineMutelistStartup", on_mutelist_startup)
LIVE_WRAP(00232B2B, 3, "XOnlineGetLogonKey", on_get_logon_key)
LIVE_WRAP(002533A5, 2, "XNetRegisterKey", on_xnet_ok)
LIVE_WRAP(002533B0, 1, "XNetUnregisterKey", on_xnet_ok)
LIVE_WRAP(002533F4, 5, "XNetQosListen", on_xnet_ok)
LIVE_WRAP(0025358F, 1, "XNetConnect", on_xnet_connect)
LIVE_WRAP(0025359A, 1, "XNetGetConnectStatus", on_xnet_connect_status)
LIVE_WRAP(00253435, 3, "socket", on_socket)
LIVE_WRAP(00253440, 1, "closesocket", on_closesocket)
LIVE_WRAP(0025344B, 2, "shutdown", on_shutdown)
LIVE_WRAP(00253456, 3, "ioctlsocket", on_ioctlsocket)
LIVE_WRAP(00253470, 3, "getsockname", on_getsockname)
LIVE_WRAP(0025347B, 3, "getpeername", on_getpeername)
LIVE_WRAP(00253486, 3, "bind", on_bind)
LIVE_WRAP(00253491, 3, "connect", on_connect)
LIVE_WRAP(002534B2, 5, "select", on_select)
LIVE_WRAP(002534DB, 4, "recv", on_recv)
LIVE_WRAP(00253504, 4, "send", on_send)
LIVE_WRAP(00251063, 0, "WSAGetLastError", on_wsa_get_last_error)
LIVE_WRAP(001EDE09, 0, "XNetGetEthernetLinkStatus", on_ethernet_link_status)
LIVE_WRAP(0025342A, 1, "XNetGetTitleXnAddr", on_get_title_xnaddr)
