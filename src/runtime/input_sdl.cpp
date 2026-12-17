// SDL3 Gamepad -> Xbox controller state.
//
// Replaces the toolkit's xinput_device.c: these symbols are linked as objects
// ahead of the xbox_input static library, so its XInput backend is never
// pulled in. Xbox, PlayStation, Switch Pro and Android pads all go through
// SDL's gamepad mapping database.
//
// Mapping:
//   A/B/X/Y   <- South/East/West/North (analog 0 or 255)
//   Black     <- right shoulder (RB / R1)
//   White     <- left shoulder  (LB / L1)
//   LT/RT     <- triggers, 0..32767 scaled to 0..255
//   Sticks    <- radial deadzone + linear rescale (TrueSwing): the full
//                16-bit range survives outside the deadzone, no quantization.
//
// TW05_STICK_DEADZONE (0..0.5, default 0.08) sets the radial deadzone.
//
// TW05_PAD_<BUTTON>=<button> (A B X Y LB RB LT RT BACK START LS RS): the
// physical button that does what <BUTTON> does by default. Applied before the
// mapping above, so spin and the menus' PlayStation layout follow it.
//
// The on-screen touch pad (touch_pad.cpp) is port 0's pad while it is shown
// (RECOMP_TOUCH_CONTROLS=1: merged with a physical pad there).

#include <SDL3/SDL.h>

#include "settings.h"
#include "tex_replace.h"

extern "C" int tw_gfx_in_world(void);   // gfx_nv2a.cpp
#include "touch_pad.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <mutex>
#include <string>

namespace {

// ABI mirrors of the toolkit's xinput_xbox.h (which pulls in <windows.h>).
struct XboxGamepad {
    uint16_t wButtons;
    uint8_t bAnalogButtons[8];
    int16_t sThumbLX, sThumbLY, sThumbRX, sThumbRY;
};
struct XboxInputState {
    uint32_t dwPacketNumber;
    XboxGamepad Gamepad;
};
struct XboxVibration {
    uint16_t wLeftMotorSpeed;
    uint16_t wRightMotorSpeed;
};
struct XboxInputCapabilities {
    uint8_t Type;
    uint8_t SubType;
    uint16_t Flags;
    XboxGamepad Gamepad;
    XboxVibration Vibration;
};
static_assert(sizeof(XboxGamepad) == 18);
static_assert(sizeof(XboxInputState) == 24);
static_assert(sizeof(XboxVibration) == 4);
static_assert(sizeof(XboxInputCapabilities) == 26);

constexpr uint32_t kMaxPorts = 4;
constexpr uint32_t kErrorSuccess = 0;
constexpr uint32_t kErrorDeviceNotConnected = 1167;

constexpr uint16_t kDpadUp = 0x0001, kDpadDown = 0x0002, kDpadLeft = 0x0004,
                   kDpadRight = 0x0008, kStart = 0x0010, kBack = 0x0020,
                   kLeftThumb = 0x0040, kRightThumb = 0x0080;
enum { kA, kB, kX, kY, kBlack, kWhite, kLTrig, kRTrig };

struct Port {
    SDL_Gamepad *pad = nullptr;
    SDL_JoystickID id = 0;
    uint32_t packet = 0;
    XboxGamepad last{};
};

std::mutex g_lock;
std::array<Port, kMaxPorts> g_ports;
// Whether the gamepad on port 0 is a PlayStation pad: button prompts in
// RECOMP_BUTTON_PROMPTS=auto follow it, switching live when it changes.
std::atomic<int> g_port0_ps{0};
std::atomic<bool> g_port0_open{false};
bool g_sdl_ok = false;
std::chrono::steady_clock::time_point g_next_scan{};
std::atomic<float> g_deadzone{0.08f};
// Which physical button each one's job is on (kTwPad*).
struct PadMap {
    std::array<std::atomic<uint8_t>, kTwPadButtons> at;
    PadMap() {
        for (int i = 0; i < kTwPadButtons; ++i) {
            const std::string key = std::string("TW05_PAD_") + tw_input_pad_name(i);
            const char *e = std::getenv(key.c_str());
            int from = i;
            for (int k = 0; e && k < kTwPadButtons; ++k)
                if (SDL_strcasecmp(e, tw_input_pad_name(k)) == 0) from = k;
            at[static_cast<size_t>(i)] = static_cast<uint8_t>(from);
        }
    }
};
std::atomic<int> g_pad_revision{0};
PadMap &pad_map() {
    static PadMap m;
    return m;
}

std::atomic<int> g_spin{-2};   // TW05_SPIN_LAYOUT: -1 as the prompts, 0 ps2, 1 xbox; -2 not read yet

// Touch pad as port 0 (caller holds g_lock for the packet state).
uint32_t g_touch_packet = 0;
XboxGamepad g_touch_last{};

bool any_pad_open_locked() {
    return std::any_of(g_ports.begin(), g_ports.end(), [](const Port &p) { return p.pad; });
}

bool touch_on_locked() { return tw_touch_active(any_pad_open_locked()); }

XboxGamepad from_touch(const TouchPadState &t) {
    XboxGamepad g{};
    g.wButtons = t.buttons;
    std::memcpy(g.bAnalogButtons, t.analog, sizeof g.bAnalogButtons);
    g.sThumbLX = t.lx;
    g.sThumbLY = t.ly;
    g.sThumbRX = t.rx;
    g.sThumbRY = t.ry;
    return g;
}

uint8_t trigger_to_byte(int16_t v) {
    return static_cast<uint8_t>(std::clamp<int32_t>(v, 0, 32767) * 255 / 32767);
}

// Radial deadzone with rescale: magnitude in [dz, 1] maps to [0, 1] along the
// same direction. y is flipped (SDL +Y is down, Xbox +Y is up).
void stick(int16_t sx, int16_t sy, int16_t &ox, int16_t &oy) {
    const float x = std::max(-1.0f, sx / 32767.0f);
    const float y = std::max(-1.0f, -sy / 32767.0f);
    const float mag = std::sqrt(x * x + y * y);
    const float dz = g_deadzone.load(std::memory_order_relaxed);
    if (mag <= dz) {
        ox = oy = 0;
        return;
    }
    const float scale = std::min(1.0f, (mag - dz) / (1.0f - dz)) / mag;
    ox = static_cast<int16_t>(std::lround(std::clamp(x * scale, -1.0f, 1.0f) * 32767.0f));
    oy = static_cast<int16_t>(std::lround(std::clamp(y * scale, -1.0f, 1.0f) * 32767.0f));
}

void close_port(Port &p) {
    if (p.pad) SDL_CloseGamepad(p.pad);
    p = Port{};
}

// Caller holds g_lock. Drops detached pads, then fills empty ports with newly
// attached gamepads in SDL enumeration order.
void rescan_locked() {
    SDL_UpdateGamepads();
    for (auto &p : g_ports)
        if (p.pad && !SDL_GamepadConnected(p.pad)) close_port(p);

    int count = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&count);
    if (!ids) return;
    for (int i = 0; i < count; ++i) {
        const SDL_JoystickID id = ids[i];
        const bool taken = std::any_of(g_ports.begin(), g_ports.end(),
                                       [id](const Port &p) { return p.pad && p.id == id; });
        if (taken) continue;
        for (auto &p : g_ports) {
            if (p.pad) continue;
            if (SDL_Gamepad *pad = SDL_OpenGamepad(id)) {
                p.pad = pad;
                p.id = id;
                SDL_Log("[input] port %d <- %s", int(&p - g_ports.data()),
                        SDL_GetGamepadName(pad) ? SDL_GetGamepadName(pad) : "gamepad");
            }
            break;
        }
    }
    SDL_free(ids);
    int ps = 0;
    g_port0_open = g_ports[0].pad != nullptr;
    if (SDL_Gamepad *pad = g_ports[0].pad) {
        // The real type too: a mapping may call a PlayStation pad standard.
        for (const SDL_GamepadType t : {SDL_GetGamepadType(pad), SDL_GetRealGamepadType(pad)})
            ps |= t == SDL_GAMEPAD_TYPE_PS3 || t == SDL_GAMEPAD_TYPE_PS4 || t == SDL_GAMEPAD_TYPE_PS5;
    }
    if (g_port0_ps.exchange(ps) != ps)
        SDL_Log("[input] port 0 prompts: %s", ps ? "PlayStation" : "Xbox");
}

void maybe_rescan_locked() {
    const auto now = std::chrono::steady_clock::now();
    if (now < g_next_scan) {
        SDL_UpdateGamepads();
        return;
    }
    g_next_scan = now + std::chrono::milliseconds(500);
    rescan_locked();
}

XboxGamepad read_pad(SDL_Gamepad *pad) {
    XboxGamepad g{};
    auto btn = [pad](SDL_GamepadButton b) { return SDL_GetGamepadButton(pad, b); };
    // A button's job, read from the physical button it is mapped to.
    auto pressure = [&](int job) -> uint8_t {
        static constexpr SDL_GamepadButton kButton[] = {
            SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_WEST, SDL_GAMEPAD_BUTTON_NORTH,
            SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,
            SDL_GAMEPAD_BUTTON_INVALID, SDL_GAMEPAD_BUTTON_INVALID,
            SDL_GAMEPAD_BUTTON_BACK, SDL_GAMEPAD_BUTTON_START,
            SDL_GAMEPAD_BUTTON_LEFT_STICK, SDL_GAMEPAD_BUTTON_RIGHT_STICK};
        static_assert(std::size(kButton) == kTwPadButtons);
        const int from = tw_input_pad_map(job);
        if (from == kTwPadLt || from == kTwPadRt)
            return trigger_to_byte(SDL_GetGamepadAxis(
                pad, from == kTwPadLt ? SDL_GAMEPAD_AXIS_LEFT_TRIGGER : SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));
        return btn(kButton[from]) ? 255 : 0;
    };
    auto held = [&](int job) { return pressure(job) >= 96; };   // a trigger as a button: past a third
    auto analog = [&](int job) -> uint8_t { return held(job) ? 255 : 0; };

    if (btn(SDL_GAMEPAD_BUTTON_DPAD_UP)) g.wButtons |= kDpadUp;
    if (btn(SDL_GAMEPAD_BUTTON_DPAD_DOWN)) g.wButtons |= kDpadDown;
    if (btn(SDL_GAMEPAD_BUTTON_DPAD_LEFT)) g.wButtons |= kDpadLeft;
    if (btn(SDL_GAMEPAD_BUTTON_DPAD_RIGHT)) g.wButtons |= kDpadRight;
    if (held(kTwPadStart)) g.wButtons |= kStart;
    if (held(kTwPadBack)) g.wButtons |= kBack;
    if (held(kTwPadLs)) g.wButtons |= kLeftThumb;
    if (held(kTwPadRs)) g.wButtons |= kRightThumb;

    g.bAnalogButtons[kA] = analog(kTwPadA);
    // Under PlayStation prompts the buttons follow the PS2 release, which
    // does not map the Xbox one's functions the same way everywhere:
    //   menus:   Back (B) is Triangle, GameFace (Y) is Circle, the tabs
    //            (White/Black) are L1/R1;
    //   in play: zoom out (B) is Circle, spin (Black) is L1, White is R1.
    // "In play" is a course drawn in the last half second (tw_gfx_in_world).
    const bool ps = tw_tex_style() == 1;
    const bool menu_ps = ps && !tw_gfx_in_world();
    const bool l1_spin = tw_gfx_in_world() && tw_input_spin() == 0;   // TW05_SPIN_LAYOUT
    g.bAnalogButtons[kB] = analog(menu_ps ? kTwPadY : kTwPadB);
    g.bAnalogButtons[kX] = analog(kTwPadX);
    g.bAnalogButtons[kY] = analog(menu_ps ? kTwPadB : kTwPadY);
    g.bAnalogButtons[kBlack] = analog(l1_spin ? kTwPadLb : kTwPadRb);
    g.bAnalogButtons[kWhite] = analog(l1_spin ? kTwPadRb : kTwPadLb);
    g.bAnalogButtons[kLTrig] = pressure(kTwPadLt);
    g.bAnalogButtons[kRTrig] = pressure(kTwPadRt);

    stick(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX), SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY),
          g.sThumbLX, g.sThumbLY);
    stick(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX), SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY),
          g.sThumbRX, g.sThumbRY);
    return g;
}

// TW05_INPUT_HOLD=<file>: a test aid. While the file exists, port 0 also
// holds what it lists, re-read every 10 ms: button names (A B X Y BLACK WHITE
// LT RT UP DOWN LEFT RIGHT START BACK) and stick values (LX= LY= RX= RY=,
// -32767..32767, +Y up). Lets a script swing and set spin where adb can only
// tap one finger at a time.
bool hold_file(XboxGamepad &g) {
    static const char *path = std::getenv("TW05_INPUT_HOLD");
    static XboxGamepad held{};
    static bool have = false;
    static std::chrono::steady_clock::time_point next{};
    if (!path || !*path) return false;
    const auto now = std::chrono::steady_clock::now();
    if (now >= next) {
        next = now + std::chrono::milliseconds(10);
        have = false;
        held = XboxGamepad{};
        if (std::FILE *f = std::fopen(path, "rb")) {
            have = true;
            char tok[32];
            while (std::fscanf(f, "%31s", tok) == 1) {
                static const struct { const char *n; uint16_t bit; int an; } kNames[] = {
                    {"UP", kDpadUp, -1}, {"DOWN", kDpadDown, -1}, {"LEFT", kDpadLeft, -1},
                    {"RIGHT", kDpadRight, -1}, {"START", kStart, -1}, {"BACK", kBack, -1},
                    {"A", 0, kA}, {"B", 0, kB}, {"X", 0, kX}, {"Y", 0, kY}, {"BLACK", 0, kBlack},
                    {"WHITE", 0, kWhite}, {"LT", 0, kLTrig}, {"RT", 0, kRTrig}};
                for (const auto &n : kNames)
                    if (std::strcmp(tok, n.n) == 0) {
                        held.wButtons |= n.bit;
                        if (n.an >= 0) held.bAnalogButtons[n.an] = 255;
                    }
                const int16_t v = static_cast<int16_t>(std::clamp(std::atoi(tok + 3), -32767, 32767));
                if (std::strncmp(tok, "LX=", 3) == 0) held.sThumbLX = v;
                if (std::strncmp(tok, "LY=", 3) == 0) held.sThumbLY = v;
                if (std::strncmp(tok, "RX=", 3) == 0) held.sThumbRX = v;
                if (std::strncmp(tok, "RY=", 3) == 0) held.sThumbRY = v;
            }
            std::fclose(f);
        }
    }
    if (!have) return false;
    g = held;
    return true;
}

}  // namespace

void tw_input_set_deadzone(float dz) { g_deadzone = std::clamp(dz, 0.0f, 0.5f); }
void tw_input_set_spin(int layout) { g_spin = layout; }

const char *tw_input_pad_name(int button) {
    static constexpr const char *kNames[] = {"A", "B", "X", "Y", "LB", "RB", "LT", "RT", "BACK", "START", "LS", "RS"};
    static_assert(std::size(kNames) == kTwPadButtons);
    return button >= 0 && button < kTwPadButtons ? kNames[button] : "";
}
int tw_input_pad_map(int job) { return pad_map().at[static_cast<size_t>(job)].load(std::memory_order_relaxed); }
void tw_input_set_pad_map(int job, int button) {
    if (pad_map().at[static_cast<size_t>(job)].exchange(static_cast<uint8_t>(button)) != button) ++g_pad_revision;
}
int tw_input_pad_revision() { return g_pad_revision.load(std::memory_order_relaxed); }
int tw_input_spin() {
    int v = g_spin;
    if (v == -2) {
        const char *e = std::getenv("TW05_SPIN_LAYOUT");
        v = !e ? -1 : !std::strcmp(e, "ps2") ? 0 : !std::strcmp(e, "xbox") ? 1 : -1;
        g_spin = v;
    }
    return v >= 0 ? v : tw_tex_style() == 1 ? 0 : 1;
}

// Toolkit keyboard fallback (keyboard.c / input_map.c, MIT). Port 0 only.
extern "C" int xbox_InputKeyboardPoll(XboxInputState *out);
extern "C" void xbox_InputMap_PadMerge(XboxGamepad *dst, const XboxGamepad *src);

extern "C" void xbox_InputInit(void) {
    std::lock_guard lk(g_lock);
    if (g_sdl_ok) return;
    if (const char *e = std::getenv("TW05_STICK_DEADZONE"); e && *e)
        g_deadzone = std::clamp(static_cast<float>(std::atof(e)), 0.0f, 0.5f);
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    g_sdl_ok = SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    if (!g_sdl_ok) {
        SDL_Log("[input] SDL gamepad init failed: %s", SDL_GetError());
        return;
    }
    rescan_locked();
}

extern "C" uint32_t xbox_InputGetState(uint32_t port, XboxInputState *state) {
    if (port >= kMaxPorts || !state) return kErrorDeviceNotConnected;
    std::memset(state, 0, sizeof *state);

    bool have_pad = false;
    {
        std::lock_guard lk(g_lock);
        if (g_sdl_ok) {
            maybe_rescan_locked();
            Port &p = g_ports[port];
            if (p.pad) {
                const XboxGamepad g = read_pad(p.pad);
                if (std::memcmp(&g, &p.last, sizeof g) != 0) {
                    p.last = g;
                    ++p.packet;
                }
                state->dwPacketNumber = p.packet;
                state->Gamepad = g;
                have_pad = true;
            }
            TouchPadState t;
            if (port == 0 && touch_on_locked() && tw_touch_state(&t)) {
                const XboxGamepad g = from_touch(t);
                if (std::memcmp(&g, &g_touch_last, sizeof g) != 0) {
                    g_touch_last = g;
                    ++g_touch_packet;
                }
                if (have_pad) {
                    xbox_InputMap_PadMerge(&state->Gamepad, &g);
                    state->dwPacketNumber += g_touch_packet;
                } else {
                    state->Gamepad = g;
                    state->dwPacketNumber = g_touch_packet;
                    have_pad = true;
                }
            }
        }
    }

    if (port == 0) {
        static uint32_t hold_packet = 0;
        static XboxGamepad hold_last{};
        XboxGamepad h;
        if (hold_file(h)) {
            if (std::memcmp(&h, &hold_last, sizeof h) != 0) {
                hold_last = h;
                ++hold_packet;
            }
            if (have_pad) {
                xbox_InputMap_PadMerge(&state->Gamepad, &h);
                state->dwPacketNumber += hold_packet;
            } else {
                state->Gamepad = h;
                state->dwPacketNumber = hold_packet;
                have_pad = true;
            }
        }
        XboxInputState kb{};
        if (xbox_InputKeyboardPoll(&kb)) {
            if (have_pad)
                xbox_InputMap_PadMerge(&state->Gamepad, &kb.Gamepad);
            else
                *state = kb;
            return kErrorSuccess;
        }
    }
    return have_pad ? kErrorSuccess : kErrorDeviceNotConnected;
}

extern "C" uint32_t xbox_InputSetState(uint32_t port, const XboxVibration *vib) {
    if (port >= kMaxPorts || !vib) return kErrorDeviceNotConnected;
    std::lock_guard lk(g_lock);
    SDL_Gamepad *pad = g_ports[port].pad;
    if (!pad) return kErrorDeviceNotConnected;
    // Xbox rumble is level-triggered; refresh well past one frame.
    SDL_RumbleGamepad(pad, vib->wLeftMotorSpeed, vib->wRightMotorSpeed, 1000);
    return kErrorSuccess;
}

extern "C" int xbox_InputIsConnected(uint32_t port) {
    if (port >= kMaxPorts) return 0;
    std::lock_guard lk(g_lock);
    return g_ports[port].pad != nullptr || (port == 0 && touch_on_locked());
}

extern "C" uint32_t xbox_InputGetCapabilities(uint32_t port, uint32_t /*flags*/,
                                              XboxInputCapabilities *caps) {
    if (port >= kMaxPorts || !caps) return kErrorDeviceNotConnected;
    std::lock_guard lk(g_lock);
    if (!g_ports[port].pad && !(port == 0 && touch_on_locked())) return kErrorDeviceNotConnected;
    std::memset(caps, 0, sizeof *caps);
    caps->Type = 1;     // XINPUT_DEVTYPE_GAMEPAD
    caps->SubType = 1;  // XINPUT_DEVSUBTYPE_GAMEPAD
    return kErrorSuccess;
}

// POSIX-only toolkit hooks (declared under !_WIN32 in xinput_xbox.h).
extern "C" void xbox_InputSetMainPump(int /*on*/) {}
extern "C" int xbox_InputAnyOpen(void) {
    std::lock_guard lk(g_lock);
    return any_pad_open_locked() || touch_on_locked();
}

// tex_replace.cpp: RECOMP_BUTTON_PROMPTS=auto picks PlayStation prompts while
// a PlayStation pad holds port 0 (updated on each rescan, every 500 ms), or
// while the touch pad (PlayStation shapes) is shown without a physical pad.
extern "C" int tw_input_port0_playstation(void) {
    return g_port0_ps.load(std::memory_order_relaxed) ||
           (tw_touch_shown() && !g_port0_open.load(std::memory_order_relaxed));
}
