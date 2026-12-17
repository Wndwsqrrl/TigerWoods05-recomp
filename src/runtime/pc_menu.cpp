// pc_menu.cpp - PC SETTINGS in the title's own Options menu.
//
// The front end's screens are data: each group (Data/FEnd/FEnd.xbx) holds its
// screens' objects, texts and byte code, run by the title's interpreter
// (0x183CA0), which calls the title through one function, 0x111E90(command,
// group, screen, argc, args, result). Group 10 is Options & Extras; its screen
// 0 is the list, screen 1 (Game Setup) eight rows over a scrolling list of 14,
// each a label and a left/right choice.
//
// PC SETTINGS is that second screen with other rows. The list gets an eighth
// entry that opens it, and three calls in Game Setup's code (start, read the
// values, store a value) come here first. Under PC SETTINGS they are answered
// from settings.cpp; otherwise the screen carries on as it was. Bars, font,
// arrows, highlight and sounds are the title's own. The code and text added
// live in parts of the two screens nothing uses: a debug block of the list's,
// and the option texts past the 12th that each row has room for.
//
// Everything is checked against the bytes expected, so a disc with other
// screens is left alone. Offsets below are within a screen (0x183C70 resolves
// them against its base), and byte code is
//   0F/10 imm32  push          1A  pick [n]      41  duplicate   42  drop
//   43 off32     call          44  return        3F  jump if 0   40  jump
//   6F           text n        57 off32 idx16    address of a member
//   0B           call the title: result, command, args..., argc; leaves the
//                result with the args on it, for the caller to drop

#include "settings.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

extern "C" {
extern ptrdiff_t g_xbox_mem_offset;
}
#if defined(_MSC_VER)
extern "C" __declspec(thread) uint32_t g_esp, g_eax;
#else
extern "C" thread_local uint32_t g_esp, g_eax;
#endif

namespace {

uint8_t *guest(uint32_t va) { return reinterpret_cast<uint8_t *>(static_cast<uintptr_t>(g_xbox_mem_offset) + va); }
uint32_t rd32(uint32_t va) { uint32_t v; std::memcpy(&v, guest(va), 4); return v; }
uint16_t rd16(uint32_t va) { uint16_t v; std::memcpy(&v, guest(va), 2); return v; }
void wr32(uint32_t va, uint32_t v) { std::memcpy(guest(va), &v, 4); }

constexpr uint32_t kGroup = 10;
constexpr uint32_t kListScreen = 0;
constexpr uint32_t kSetupFromList = 0x3438 - 0x44;   // both screens are in one block

// Commands of our own; the title's are small numbers.
constexpr uint32_t kCmdMode = 0x54570001, kCmdStart = 0x54570002, kCmdRead = 0x54570003, kCmdStore = 0x54570004,
                   kCmdKeep = 0x54570005;

bool g_pc = false;        // Game Setup is showing PC SETTINGS
uint32_t g_setup = 0;     // its base

struct Code {
    std::vector<uint8_t> b;
    uint32_t at;
    explicit Code(uint32_t start) : at(start) {}
    Code &op(std::initializer_list<uint8_t> l) { b.insert(b.end(), l); return *this; }
    Code &word(uint32_t v) {
        for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i)));
        return *this;
    }
    Code &push(uint32_t v) { b.push_back(0x10); return word(v); }
    Code &pick(int n) { return push(static_cast<uint32_t>(n)).op({0x1A}); }
    Code &call(uint32_t to) { b.push_back(0x43); return word(to); }
    Code &jump(uint32_t to) { return push(to - (at + static_cast<uint32_t>(b.size()) + 6)).op({0x40}); }
    void write(uint32_t base) const { std::memcpy(guest(base + at), b.data(), b.size()); }
    uint32_t end() const { return at + static_cast<uint32_t>(b.size()); }
};

bool is(uint32_t va, std::initializer_list<uint8_t> want) {
    return std::equal(want.begin(), want.end(), guest(va));
}

uint32_t screen_base(uint32_t group, uint32_t screen) {
    const uint32_t ui = rd32(0x398D14);
    const uint32_t ctx = ui ? rd32(ui) : 0;
    if (!ctx) return 0;
    const uint32_t n = std::min<uint32_t>(rd32(ctx + 0x3C), 256), list = rd32(ctx + 0x40);
    for (uint32_t i = 0; i < n; ++i)
        if (rd16(list + i * 0x14 + 4) == group && rd16(list + i * 0x14 + 6) == screen)
            return rd32(list + i * 0x14 + 0x10);
    return 0;
}

// Text n's entry: {1, longest length, characters}.
uint32_t text_entry(uint32_t base, uint32_t n) { return rd32(base + 0x0C) + (rd32(base + 0x0C) < 0x10000 ? base : 0) + 12 * n; }
uint32_t text_chars(uint32_t base, uint32_t entry) {
    const uint32_t p = rd32(entry + 8);
    return p < 0x10000 ? base + p : p;
}
void put_text(uint32_t base, uint32_t entry, const char *s) {
    const uint32_t cap = rd32(entry + 4), dst = text_chars(base, entry);
    const size_t n = std::min<size_t>(std::strlen(s), cap);
    std::memset(guest(dst), 0, cap + 1);
    std::memcpy(guest(dst), s, n);
}

// The list: a PC SETTINGS row that opens Game Setup.
bool patch_list(uint32_t b) {
    if (is(b + 0x2AD8, {0x10, 0x08, 0, 0, 0})) return true;   // done
    if (!is(b + 0x2AD8, {0x10, 0x07, 0, 0, 0, 0x57}) ||           // rows
        !is(b + 0x2BE9, {0x41, 0x10, 0, 0, 0, 0, 0x57, 0xB4}) ||  // after the last row's text
        !is(b + 0x271B, {0x55, 0x88, 0, 0, 0, 0xFB, 0xFF, 0x10, 0xB0, 0, 0, 0, 0x3F}) ||   // the debug block
        !is(b + 0x2D8F, {0x10, 0x61, 0, 0, 0, 0x40}) || !is(b + 0x2E9C, {0x10, 0xFA, 0, 0, 0, 0x40}) ||
        !is(b + 0x3029, {0x10, 0x49, 0, 0, 0, 0x40}) || !is(b + 0x2FD5, {0x10, 0x54, 0, 0, 0, 0x3E})) return false;
    constexpr uint32_t kText = 25;   // a debug message nothing prints
    const uint32_t entry = text_entry(b, kText);
    put_text(b, entry, "PC SETTINGS");
    wr32(entry + 4, 11);

    Code row(0x2728);
    row.op({0x41}).push(0).push(7).push(kText).op({0x6F, 0x57}).word(0xB4).op({0xFA, 0xFF});
    row.call(0x29A6).op({0x42, 0x42, 0x42, 0x42, 0x42});
    const uint8_t *tail = guest(b + 0x2BE9);   // the 22 bytes the jump below replaces
    row.b.insert(row.b.end(), tail, tail + 22);
    // Highlighting either entry loads the screen and starts it: say which first.
    auto mode = [](uint32_t at, uint32_t pc) {
        Code c(at);
        c.op({0x41}).push(kCmdMode).push(pc).push(1).op({0x0B, 0x42, 0x42}).jump(0x302F);
        return c;
    };
    const Code setup = mode(row.end(), 0), pc = mode(setup.end(), 1);
    if (pc.end() > 0x27D8) return false;
    row.write(b);
    setup.write(b);
    pc.write(b);
    Code to_row(0x2BE9);
    to_row.jump(row.at).write(b);
    wr32(b + 0x2FD6, setup.at - 0x2FDB);   // highlighted: GAME SETUP
    wr32(b + 0x302A, pc.at - 0x302F);      // highlighted: none of the title's seven
    wr32(b + 0x2E9D, 0);                   // chosen, and left: as GAME SETUP
    wr32(b + 0x2D90, 0);
    wr32(b + 0x2AD9, 8);
    return true;
}

// Game Setup: start, read and store come here first.
bool patch_setup(uint32_t b) {
    if (is(b + 0xF318, {0x10, 0x02, 0x00, 0x57, 0x54})) return true;
    if (!is(b + 0xF178, {0x43, 0xE7, 0xE6, 0, 0}) || !is(b + 0xF317, {0x55, 0xB8, 0, 0, 0, 0xFD, 0xFF, 0x10, 0x17}) ||
        text_chars(b, text_entry(b, 102)) != b + 0x96A8) return false;
    uint32_t store_call = 0;
    for (uint32_t a = 0xF102; a < 0xF164; ++a)
        if (is(b + a, {0x43, 0xA2, 0xEE, 0, 0})) store_call = a;
    if (!store_call) return false;

    Code start(0xF317);   // over a debug block; the title's start follows
    start.op({0x41}).push(kCmdStart).pick(-5).push(1).op({0x0B, 0x42, 0x42}).jump(0xF33B);
    if (start.end() > 0xF33B) return false;
    // Answered: return. Not ours (0): on to the title's routine.
    Code read(0x96A8);
    read.op({0x41}).push(kCmdRead).pick(-4).push(1).op({0x0B, 0x42}).push(1).op({0x3F, 0x44}).jump(0xE6E7);
    Code store(read.end());
    store.op({0x41}).push(kCmdStore).pick(-6).pick(-6).push(2).op({0x0B, 0x42, 0x42});
    // Ours: return, or first have the title fill the rows in again.
    Code ours(store.end() + 6);   // after the jump over it
    ours.op({0x41}).push(kCmdKeep).push(0).op({0x0B}).push(1).op({0x3F, 0x44});
    ours.op({0x41}).pick(-3).call(0xF164).op({0x42, 0x42, 0x44});
    store.push(static_cast<uint32_t>(ours.b.size())).op({0x3F});
    store.b.insert(store.b.end(), ours.b.begin(), ours.b.end());
    store.jump(0xEEA2);
    if (store.end() > 0x9988) return false;
    start.write(b);
    read.write(b);
    store.write(b);
    wr32(b + 0xF179, read.at);
    wr32(b + store_call + 1, store.at);
    return true;
}

// Game Setup's own object.
constexpr uint32_t kTotal = 0x70, kVisible = 0x74, kLabels = 0xC0 + 8, kTexts = 0x100 + 12, kCounts = 0x17C + 8,
                   kValues = 0x1BC + 8, kCursor = 0x1FC, kScroll = 0x200, kMaxRows = 14;
constexpr uint32_t kRow0 = 0x210, kRowSize = 0x5F0, kRowTexts = 0x9C + 8, kRowTextCount = 35;

// Texts of rows 1..3 past the 12 the title uses: our labels and first two choices.
uint32_t spare_text(uint32_t obj, uint32_t set, uint32_t i) {
    return obj + kRow0 + (1 + set) * kRowSize + kRowTexts + 4 * (12 + i);
}
// A member holding a text is its entry's address, or its number where the
// screen's loader left it so.
uint32_t entry_of(uint32_t member) {
    const uint32_t v = rd32(member);
    return v < 0x1000 ? text_entry(g_setup, v) : v;
}

struct Saved {
    bool have = false;
    uint32_t total = 0, label[kMaxRows]{}, text[2 * kMaxRows]{}, count[kMaxRows]{};
} g_saved;

void show_rows(uint32_t obj) {
    wr32(obj + kTotal, static_cast<uint32_t>(tw_settings_count()));
    for (int i = 0; i < tw_settings_count(); ++i) {
        const auto n = static_cast<uint32_t>(i);
        put_text(g_setup, entry_of(spare_text(obj, 0, n)), tw_settings_label(i));
        put_text(g_setup, entry_of(spare_text(obj, 1, n)), tw_settings_option(i, 0));
        put_text(g_setup, entry_of(spare_text(obj, 2, n)), tw_settings_option(i, 1));
        wr32(obj + kLabels + 4 * n, rd32(spare_text(obj, 0, n)));
        wr32(obj + kTexts + 8 * n, rd32(spare_text(obj, 1, n)));
        wr32(obj + kTexts + 8 * n + 4, rd32(spare_text(obj, 2, n)));
        wr32(obj + kCounts + 4 * n, static_cast<uint32_t>(tw_settings_options(i)));
    }
}

// The screen starts: put the rows of the entry it was opened from in place.
void on_start(uint32_t obj) {
    const bool ours = rd32(obj + kLabels) == rd32(spare_text(obj, 0, 0));
    if (g_pc) tw_settings_open();
    if (g_pc == ours) return;
    if (g_pc) {
        g_saved.have = true;
        g_saved.total = rd32(obj + kTotal);
        std::memcpy(g_saved.label, guest(obj + kLabels), sizeof g_saved.label);
        std::memcpy(g_saved.text, guest(obj + kTexts), sizeof g_saved.text);
        std::memcpy(g_saved.count, guest(obj + kCounts), sizeof g_saved.count);
        show_rows(obj);
    } else if (g_saved.have) {
        wr32(obj + kTotal, g_saved.total);
        std::memcpy(guest(obj + kLabels), g_saved.label, sizeof g_saved.label);
        std::memcpy(guest(obj + kTexts), g_saved.text, sizeof g_saved.text);
        std::memcpy(guest(obj + kCounts), g_saved.count, sizeof g_saved.count);
    }
    wr32(obj + kCursor, 0);
    wr32(obj + kScroll, 0);
}

// Values count from 1. The title's loop then gives each visible row its label,
// count, value and first two choices; the others are put there now.
uint32_t on_read(uint32_t obj) {
    if (!g_pc) return 0;
    show_rows(obj);
    for (int i = 0; i < tw_settings_count(); ++i)
        wr32(obj + kValues + 4 * static_cast<uint32_t>(i), static_cast<uint32_t>(tw_settings_get(i) + 1));
    const uint32_t top = rd32(obj + kScroll), shown = std::min<uint32_t>(rd32(obj + kVisible), 8);
    for (uint32_t r = 0; r < shown; ++r) {
        const int row = static_cast<int>(top + r);
        const int n = std::min<int>(tw_settings_options(row), 12);
        for (int o = 2; o < n; ++o)
            put_text(g_setup, entry_of(obj + kRow0 + r * kRowSize + kRowTexts + 4 * static_cast<uint32_t>(o)),
                     tw_settings_option(row, o));
    }
    return 1;
}

bool g_refresh = false;   // the last store changed other rows too
uint32_t on_store(uint32_t row, uint32_t value) {
    if (!g_pc) return 0;
    std::vector<int> before;
    for (int i = 0; i < tw_settings_count(); ++i) before.push_back(tw_settings_get(i));
    tw_settings_set(static_cast<int>(row), static_cast<int>(value) - 1);
    // Another page, or a choice that was not taken.
    g_refresh = row == 0 || tw_settings_get(static_cast<int>(row)) != static_cast<int>(value) - 1;
    for (int i = 0; !g_refresh && i < tw_settings_count(); ++i)
        if (i != static_cast<int>(row) && tw_settings_get(i) != before[static_cast<size_t>(i)]) g_refresh = true;
    tw_settings_save();
    return 1;
}

std::atomic<int> g_skip_intro{-1};
bool skip_intro() {
    int v = g_skip_intro.load(std::memory_order_relaxed);
    if (v < 0) {
        const char *e = std::getenv("TW05_SKIP_INTRO");
        v = e && *e && *e != '0' ? 1 : 0;
        g_skip_intro = v;
    }
    return v != 0;
}

}  // namespace

void tw_intro_set_skip(bool skip) { g_skip_intro = skip ? 1 : 0; }

// The screens' way into the title (cdecl).
extern "C" void sub_00111E90_gen(void);
extern "C" void sub_00111E90(void) {
    const uint32_t sp = g_esp, cmd = rd32(sp + 4);
    const uint32_t group = rd32(sp + 8) & 0xFFFF, screen = rd32(sp + 12) & 0xFFFF, argc = rd32(sp + 16),
                   args = rd32(sp + 20), result = rd32(sp + 24);
    static const bool trace = std::getenv("TW05_MENU_TRACE") != nullptr;
    if (trace) std::fprintf(stderr, "[MENUCB] cmd %u group %08X screen %08X argc %u a0 %08X\n", cmd, rd32(sp + 8), rd32(sp + 12), argc, argc && args ? rd32(args) : 0);
    if (cmd >= kCmdMode && cmd <= kCmdKeep) {
        uint32_t r = 0;
        if (cmd == kCmdMode) g_pc = rd32(args) != 0;
        if (cmd == kCmdStart) on_start(rd32(args));
        if (cmd == kCmdRead) r = on_read(rd32(args));
        if (cmd == kCmdStore) r = on_store(rd32(args), rd32(args + 4));
        if (cmd == kCmdKeep) r = g_refresh ? 0 : 1;
        wr32(result, r);
        g_eax = r;
        g_esp = sp + 4;
        return;
    }
    if (group == kGroup && screen == kListScreen && cmd == 26) {   // the list starts (before its rows are made)
        g_pc = false;
        const uint32_t list = screen_base(kGroup, kListScreen);
        g_setup = list ? list + kSetupFromList : 0;
        const bool ok = list && patch_setup(g_setup) && patch_list(list);
        static int told = 0;
        if (told++ == 0)
            std::fprintf(stderr, "[MENU] PC SETTINGS %s (list %08X)\n", ok ? "added" : "not added: screens differ", list);
    }

    sub_00111E90_gen();
}

// Plays a movie to its end or a button: (path, abort check, ...), cdecl.
extern "C" void sub_00175890_gen(void);
extern "C" void sub_00175890(void) {
    if (skip_intro()) {
        std::string p(reinterpret_cast<const char *>(guest(rd32(g_esp + 4))));
        for (char &c : p) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        // The EA logo, the clip of Tiger picked at random after it, and the opening.
        if (p.find("movies\\eas.") != std::string::npos || p.find("movies\\intro.") != std::string::npos ||
            p.find("cameos\\tigcam") != std::string::npos) {
            std::fprintf(stderr, "[MENU] skipped %s\n", p.c_str());
            g_eax = 0;
            g_esp += 4;
            return;
        }
    }
    sub_00175890_gen();
}
