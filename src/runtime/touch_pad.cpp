// On-screen touch gamepad: layout, finger tracking, state. See touch_pad.h.
//
// Layout, in units of u = min(window width, height):
//   D-pad          bottom-left (aim, club select); a finger owns it until
//                  lifted and presses the directions it leans toward, so
//                  diagonals work and a slide changes direction
//   swing strip    right edge, a tall track: TrueSwing. The finger's landing
//                  point is the neutral stick; pulling down is the backswing,
//                  pushing up the downswing, full deflection at 0.30u of
//                  travel. Sideways travel bends the stroke only past a dead
//                  band (a thumb drifts), so a straight pull-and-flick is a
//                  straight swing. The strip drives the left stick
//                  (TW05_TOUCH_SWING_STICK=right: the right one).
//   Cross / Circle / Triangle / Square
//                  diamond left of the strip: A / B / Y / X
//   L1 / R1        top corners: White / Black (as input_sdl.cpp maps LB / RB);
//                  L2 / R2 just below them: left / right trigger
//   Select / Start top centre: Back / Start
// A finger on a button may slide to another; the D-pad and swing fingers
// stay theirs.

#include "touch_pad.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <mutex>

namespace {

constexpr uint16_t kDpadUp = 0x0001, kDpadDown = 0x0002, kDpadLeft = 0x0004,
                   kDpadRight = 0x0008, kStart = 0x0010, kBack = 0x0020;
enum { kA, kB, kX, kY, kBlack, kWhite, kLTrig, kRTrig };

enum Control { kNone = -1, kDpad = 0, kSwing, kCross, kCircle, kSquare, kTriangle,
               kL1, kR1, kL2, kR2, kSelect, kStartBtn, kControls };
constexpr int kFirstButton = kCross;

struct Zone {
    float cx, cy, hw, hh, r;
};

struct Finger {
    SDL_FingerID id = 0;
    int control = kNone;
};

std::mutex g_mu;
Finger g_fingers[10];
bool g_down[kControls] = {};
float g_dpad_x = 0, g_dpad_y = 0;     // D-pad lean, -1..1 (+y down)
float g_swing_ox = 0, g_swing_oy = 0; // swing finger's landing point (pixels)
float g_swing_x = 0, g_swing_y = 0;   // swing deflection, -1..1 (+y down)
std::atomic<bool> g_seen_touch{false};
std::atomic<bool> g_active{false};
std::atomic<bool> g_pad_open{false};  // last reported by the input layer
int g_mode = -1;                      // 0 off, 1 on, 2 auto
int g_swing_right = -1;               // strip drives the right stick

int mode() {
    if (g_mode < 0) {
        const char *e = std::getenv("RECOMP_TOUCH_CONTROLS");
        g_mode = !e || !*e || std::strcmp(e, "auto") == 0 ? 2 : (e[0] == '0' ? 0 : 1);
        const char *s = std::getenv("TW05_TOUCH_SWING_STICK");
        g_swing_right = s && std::strcmp(s, "right") == 0;
    }
    return g_mode;
}

void layout(int w, int h, Zone z[kControls]) {
    const float u = static_cast<float>(std::min(w, h));
    const float W = static_cast<float>(w), H = static_cast<float>(h);
    z[kDpad] = {0.24f * u, H - 0.27f * u, 0.15f * u, 0.15f * u, 0.15f * u};
    // Swing strip: right edge, from below the shoulder buttons to the bottom.
    const float sw = 0.085f * u, top = 0.30f * u, bot = H - 0.04f * u;
    z[kSwing] = {W - 0.05f * u - sw, 0.5f * (top + bot), sw, 0.5f * (bot - top), sw};
    const float fx = z[kSwing].cx - z[kSwing].hw - 0.26f * u, fy = H - 0.26f * u;
    const float d = 0.105f * u, br = 0.062f * u;
    z[kCross] = {fx, fy + d, br, br, br};
    z[kCircle] = {fx + d, fy, br, br, br};
    z[kSquare] = {fx - d, fy, br, br, br};
    z[kTriangle] = {fx, fy - d, br, br, br};
    const float pw = 0.11f * u, ph = 0.045f * u;   // shoulder pills (half sizes)
    z[kL1] = {0.04f * u + pw, 0.04f * u + ph, pw, ph, ph};
    z[kR1] = {W - 0.04f * u - pw, 0.04f * u + ph, pw, ph, ph};
    z[kL2] = {z[kL1].cx, z[kL1].cy + 2.6f * ph, pw * 0.8f, ph, ph};
    z[kR2] = {z[kR1].cx, z[kR1].cy + 2.6f * ph, pw * 0.8f, ph, ph};
    const float mw = 0.06f * u, mh = 0.03f * u;
    z[kSelect] = {W * 0.5f - 0.09f * u, 0.04f * u + mh, mw, mh, mh};
    z[kStartBtn] = {W * 0.5f + 0.09f * u, 0.04f * u + mh, mw, mh, mh};
}

bool inside(const Zone &z, float x, float y, float slack) {
    return std::fabs(x - z.cx) <= z.hw + slack && std::fabs(y - z.cy) <= z.hh + slack;
}

// The control under (x, y), with some slack around each zone. D-pad and
// strip only when free (one finger each).
int hit(const Zone z[kControls], float x, float y, bool claim) {
    if (claim) {
        const float dx = x - z[kDpad].cx, dy = y - z[kDpad].cy, rr = 1.4f * z[kDpad].r;
        if (!g_down[kDpad] && dx * dx + dy * dy <= rr * rr) return kDpad;
        if (!g_down[kSwing] && inside(z[kSwing], x, y, 0.4f * z[kSwing].hw)) return kSwing;
    }
    int best = kNone;
    float best_d = 0;
    for (int c = kFirstButton; c < kControls; ++c) {
        const float dx = std::max(std::fabs(x - z[c].cx) - z[c].hw, 0.0f);
        const float dy = std::max(std::fabs(y - z[c].cy) - z[c].hh, 0.0f);
        const float dist = std::sqrt(dx * dx + dy * dy);
        const float slack = 0.35f * std::min(z[c].hw, z[c].hh) + 4.0f;
        if (dist <= slack && (best == kNone || dist < best_d)) {
            best = c;
            best_d = dist;
        }
    }
    return best;
}

void move_dpad(const Zone z[kControls], float x, float y) {
    float dx = (x - z[kDpad].cx) / z[kDpad].r, dy = (y - z[kDpad].cy) / z[kDpad].r;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len > 1.0f) {
        dx /= len;
        dy /= len;
    }
    g_dpad_x = dx;
    g_dpad_y = dy;
}

void move_swing(const Zone z[kControls], float x, float y) {
    const float travel = 1.75f * z[kSwing].hw;   // 0.30u for full deflection
    g_swing_y = std::clamp((y - g_swing_oy) / travel, -1.0f, 1.0f);
    // Sideways: a dead band of 35% of full travel, then linear.
    const float sx = (x - g_swing_ox) / travel, band = 0.35f;
    const float m = std::max(std::fabs(sx) - band, 0.0f) / (1.0f - band);
    g_swing_x = std::copysign(std::min(m, 1.0f), sx);
}

void recompute_locked() {
    std::fill(std::begin(g_down), std::end(g_down), false);
    for (const Finger &f : g_fingers)
        if (f.control != kNone) g_down[f.control] = true;
    if (!g_down[kDpad]) g_dpad_x = g_dpad_y = 0;
    if (!g_down[kSwing]) g_swing_x = g_swing_y = 0;
}

int16_t axis(float v) { return static_cast<int16_t>(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f)); }

}  // namespace

void tw_touch_event(const SDL_Event &ev, int win_w, int win_h) {
    if (ev.type != SDL_EVENT_FINGER_DOWN && ev.type != SDL_EVENT_FINGER_MOTION &&
        ev.type != SDL_EVENT_FINGER_UP && ev.type != SDL_EVENT_FINGER_CANCELED)
        return;
    g_seen_touch = true;
    if (win_w <= 0 || win_h <= 0) return;
    Zone z[kControls];
    layout(win_w, win_h, z);
    const float x = ev.tfinger.x * static_cast<float>(win_w);
    const float y = ev.tfinger.y * static_cast<float>(win_h);
    std::lock_guard lk(g_mu);
    Finger *f = nullptr;
    for (Finger &g : g_fingers)
        if (g.control != kNone && g.id == ev.tfinger.fingerID) f = &g;
    switch (ev.type) {
    case SDL_EVENT_FINGER_DOWN: {
        if (!f)
            for (Finger &g : g_fingers)
                if (g.control == kNone) { f = &g; break; }
        if (!f) return;
        f->id = ev.tfinger.fingerID;
        f->control = hit(z, x, y, true);
        if (f->control == kDpad) move_dpad(z, x, y);
        if (f->control == kSwing) {
            g_swing_ox = x;
            g_swing_oy = y;
            g_swing_x = g_swing_y = 0;
        }
        break;
    }
    case SDL_EVENT_FINGER_MOTION:
        if (!f) return;
        if (f->control == kDpad) {
            move_dpad(z, x, y);
        } else if (f->control == kSwing) {
            move_swing(z, x, y);   // may leave the strip: the swing follows
        } else {
            const int c = hit(z, x, y, false);
            if (c != kNone) f->control = c;   // slide between buttons
        }
        break;
    default:   // up, canceled
        if (!f) return;
        f->control = kNone;
        break;
    }
    recompute_locked();
}

bool tw_touch_active(bool pad_open) {
    g_pad_open = pad_open;
    const int m = mode();
    bool on = m == 1;
    if (m == 2) {
#if defined(__ANDROID__)
        const bool touch_host = true;
#else
        const bool touch_host = g_seen_touch.load();
#endif
        on = touch_host && !pad_open;
    }
    if (g_active.exchange(on) != on)
        SDL_Log("[input] touch controls %s", on ? "shown" : "hidden");
    return on;
}

bool tw_touch_state(TouchPadState *out) {
    if (!g_active) return false;
    std::lock_guard lk(g_mu);
    std::memset(out, 0, sizeof *out);
    constexpr float kLean = 0.38f;   // D-pad: lean past this presses a direction
    if (g_down[kDpad]) {
        if (g_dpad_y < -kLean) out->buttons |= kDpadUp;
        if (g_dpad_y > kLean) out->buttons |= kDpadDown;
        if (g_dpad_x < -kLean) out->buttons |= kDpadLeft;
        if (g_dpad_x > kLean) out->buttons |= kDpadRight;
    }
    if (g_down[kStartBtn]) out->buttons |= kStart;
    if (g_down[kSelect]) out->buttons |= kBack;
    out->analog[kA] = g_down[kCross] ? 255 : 0;
    out->analog[kB] = g_down[kCircle] ? 255 : 0;
    out->analog[kX] = g_down[kSquare] ? 255 : 0;
    out->analog[kY] = g_down[kTriangle] ? 255 : 0;
    out->analog[kBlack] = g_down[kR1] ? 255 : 0;
    out->analog[kWhite] = g_down[kL1] ? 255 : 0;
    out->analog[kLTrig] = g_down[kL2] ? 255 : 0;
    out->analog[kRTrig] = g_down[kR2] ? 255 : 0;
    const int16_t sx = axis(g_swing_x), sy = axis(-g_swing_y);   // +Y up
    if (g_swing_right) {
        out->rx = sx;
        out->ry = sy;
    } else {
        out->lx = sx;
        out->ly = sy;
    }
    return true;
}

int tw_touch_shapes(TouchShape *out, int max, int win_w, int win_h) {
    // Evaluated here too: the title polls pads only from its menus on.
    if (!tw_touch_active(g_pad_open) || win_w <= 0 || win_h <= 0) return 0;
    Zone z[kControls];
    layout(win_w, win_h, z);
    static const float kColor[kControls][3] = {
        {1.0f, 1.0f, 1.0f},                              // D-pad base
        {1.0f, 1.0f, 1.0f},                              // swing strip
        {0.40f, 0.60f, 1.00f}, {0.95f, 0.30f, 0.30f},    // Cross blue, Circle red
        {0.95f, 0.50f, 0.80f}, {0.30f, 0.85f, 0.65f},    // Square pink, Triangle green
        {0.80f, 0.80f, 0.80f}, {0.80f, 0.80f, 0.80f},    // L1, R1
        {0.65f, 0.65f, 0.65f}, {0.65f, 0.65f, 0.65f},    // L2, R2
        {0.85f, 0.85f, 0.85f}, {0.85f, 0.85f, 0.85f}};   // Select, Start
    std::lock_guard lk(g_mu);
    int n = 0;
    auto push = [&](float cx, float cy, float hw, float hh, float r, const float *c, float a) {
        if (n < max) out[n++] = {cx, cy, hw, hh, r, {c[0], c[1], c[2], a}};
    };
    const float white[3] = {1.0f, 1.0f, 1.0f};
    // D-pad: a faint base and four arms, lit when pressed.
    {
        const Zone &d = z[kDpad];
        push(d.cx, d.cy, d.hw, d.hh, d.r, white, 0.12f);
        const float al = 0.62f * d.r, aw = 0.22f * d.r, off = 0.55f * d.r;
        const bool up = g_down[kDpad] && g_dpad_y < -0.38f, down = g_down[kDpad] && g_dpad_y > 0.38f;
        const bool left = g_down[kDpad] && g_dpad_x < -0.38f, right = g_down[kDpad] && g_dpad_x > 0.38f;
        push(d.cx, d.cy - off, aw, al * 0.5f, aw * 0.4f, white, up ? 0.75f : 0.35f);
        push(d.cx, d.cy + off, aw, al * 0.5f, aw * 0.4f, white, down ? 0.75f : 0.35f);
        push(d.cx - off, d.cy, al * 0.5f, aw, aw * 0.4f, white, left ? 0.75f : 0.35f);
        push(d.cx + off, d.cy, al * 0.5f, aw, aw * 0.4f, white, right ? 0.75f : 0.35f);
    }
    // Swing strip: the track, a centre notch, and the thumb where it is.
    {
        const Zone &s = z[kSwing];
        push(s.cx, s.cy, s.hw, s.hh, s.r, white, g_down[kSwing] ? 0.22f : 0.14f);
        push(s.cx, s.cy, 0.55f * s.hw, 0.04f * s.hw, 0.04f * s.hw, white, 0.30f);
        if (g_down[kSwing]) {
            const float travel = 1.75f * s.hw, kr = 0.75f * s.hw;
            const float ky = std::clamp(g_swing_oy + g_swing_y * travel, s.cy - s.hh + kr, s.cy + s.hh - kr);
            const float kx = s.cx + g_swing_x * 0.5f * s.hw;
            push(s.cx, g_swing_oy, 0.45f * s.hw, 0.03f * s.hw, 0.03f * s.hw, white, 0.45f);
            push(kx, ky, kr, kr, kr, white, 0.70f);
        }
    }
    for (int c = kFirstButton; c < kControls; ++c)
        push(z[c].cx, z[c].cy, z[c].hw, z[c].hh, z[c].r, kColor[c], g_down[c] ? 0.75f : 0.35f);
    return n;
}

bool tw_touch_shown() { return g_active.load(std::memory_order_relaxed); }
