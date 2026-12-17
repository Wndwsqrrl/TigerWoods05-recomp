// settings.cpp - the rows of the in-game PC SETTINGS screen (pc_menu.cpp):
// what each offers, how it applies while the game runs, and tw2005.env, where
// the choices are kept.

#include "settings.h"
#include "tex_replace.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <system_error>
#include <vector>

extern "C" void nv2a_pb_exec_set_flip_pacing(int mode);   // xboxrecomp nv2a_pb_exec.c

namespace {

// TW05_SETTINGS_FILE: another place for it (a launcher keeps it with the saves).
const char *env_file() {
    const char *e = std::getenv("TW05_SETTINGS_FILE");
    return e && *e ? e : "tw2005.env";
}

using Env = std::vector<std::pair<const char *, const char *>>;
struct Option {
    const char *text;
    Env env;   // what tw2005.env gets for it
};
struct Row {
    const char *label;
    std::vector<Option> options;
    int (*initial)();      // from the environment the run started with
    void (*apply)(int);
    int (*live)() = nullptr;   // where something else can change it too
};

std::string env_str(const char *k) {
    const char *v = std::getenv(k);
    return v ? v : "";
}
bool env_on(const char *k, bool unset) {
    const std::string v = env_str(k);
    return v.empty() ? unset : v[0] != '0';
}

// The option whose number is nearest to v.
template <size_t N> int nearest(const std::array<float, N> &steps, float v) {
    int best = 0;
    for (size_t i = 1; i < N; ++i)
        if (std::fabs(steps[i] - v) < std::fabs(steps[static_cast<size_t>(best)] - v)) best = static_cast<int>(i);
    return best;
}

constexpr std::array<float, 5> kScale{1.0f, 1.5f, 2.25f, 3.0f, 4.5f};
constexpr std::array<float, 5> kAniso{1, 2, 4, 8, 16};
constexpr std::array<float, 6> kDeadzone{0.0f, 0.05f, 0.08f, 0.12f, 0.16f, 0.20f};

enum { kPreset, kRes, kWindow, kAspect, kFullFrame, kAf, kUpscale, kPacing, kPrompts, kSpin, kDz, kMods, kIntro, kFps, kRows };

void apply_frame() {
    tw_gfx_set_frame(kScale[static_cast<size_t>(tw_settings_get(kRes))], tw_settings_get(kAspect) == 0,
                     tw_settings_get(kFullFrame) == 0);
}

// PRESET: the three rows that cost speed, or (DEFAULTS) every row. Measured on
// the attract demo's course on a 2023 laptop (i7-13620H), pacing off: LOW END
// 67 fps on two hardware threads, with dips to 33; BALANCED, the default, 73
// on the integrated GPU; 1440p 70 there. 4K is not in a preset: 54 there, 63
// on an RTX 4050 with dips to 36.
enum { kCustom, kLow, kBalanced, kHigh, kDefaults, kXboxPs2 };
struct Graphics { int res, af, upscale; };
constexpr Graphics kGraphics[] = {{}, {0, 1, 1}, {2, 4, 0}, {3, 4, 0}};
constexpr int kKeep = -1;
constexpr int kDefault[kRows] = {kKeep, 2, kTwWindowed, 0, 0, 4, 0, 0, 0, kKeep, 2, 0, 0, 1};   // in row order

int initial_preset();
void spin_default();

// XBOX / PS2: the game as the consoles ran it. Only TW05_ORIGINAL=1 is kept
// for it: the player's own choices stay in tw2005.env and come back with any
// other preset. The window and the controls are theirs either way.
constexpr int kOriginal[kRows] = {kKeep, 0, kKeep, 1, 0, 0, 1, 0, kKeep, kKeep, kKeep, 1, 0, 0};   // in row order
bool g_original = false, g_original_changed = false;
std::array<int, kRows> g_own{};   // the rows kOriginal covers, as they were

void set_original(bool on) {
    g_original = on;
    g_original_changed = true;
}

void apply_preset(int o) {
    if (o == kXboxPs2) {
        for (int i = 0; i < kRows; ++i)
            if (kOriginal[i] != kKeep) {
                g_own[static_cast<size_t>(i)] = tw_settings_get(i);
                tw_settings_set(i, kOriginal[i]);
            }
        set_original(true);
        return;
    }
    if (g_original) {
        set_original(false);
        for (int i = 0; i < kRows; ++i)
            if (kOriginal[i] != kKeep) tw_settings_set(i, g_own[static_cast<size_t>(i)]);
    }
    if (o == kDefaults) {
        for (int i = 0; i < kRows; ++i)
            if (kDefault[i] != kKeep) tw_settings_set(i, kDefault[i]);
        spin_default();
    } else if (o != kCustom) {
        tw_settings_set(kRes, kGraphics[o].res);
        tw_settings_set(kAf, kGraphics[o].af);
        tw_settings_set(kUpscale, kGraphics[o].upscale);
    }
}

const std::vector<Row> &rows() {
    static const std::vector<Row> r = {
        {"PRESET",
         {{"CUSTOM", {}}, {"LOW END PC", {}}, {"BALANCED", {}}, {"HIGH END PC", {}}, {"DEFAULTS", {}}, {"XBOX / PS2", {}}},
         initial_preset, apply_preset},
        {"RESOLUTION",
         {{"NATIVE (480P)", {{"RECOMP_RES_SCALE", "native"}}},
          {"720P", {{"RECOMP_RES_SCALE", "720p"}}},
          {"1080P", {{"RECOMP_RES_SCALE", "1080p"}}},
          {"1440P", {{"RECOMP_RES_SCALE", "1440p"}}},
          {"4K", {{"RECOMP_RES_SCALE", "4k"}}}},
         [] { return nearest(kScale, tw_gfx_parse_scale(env_str("RECOMP_RES_SCALE").c_str())); },
         [](int) { apply_frame(); }},
        {"WINDOW MODE",
         {{"WINDOWED", {{"RECOMP_FULLSCREEN", "0"}}},
          {"BORDERLESS", {{"RECOMP_FULLSCREEN", "1"}}},
          {"FULLSCREEN", {{"RECOMP_FULLSCREEN", "exclusive"}}}},
         [] { return tw_gfx_window_mode(); },
         [](int o) { tw_gfx_set_window_mode(o); },
         [] { return tw_gfx_window_mode(); }},   // F11 changes it as well
        {"ASPECT RATIO",
         {{"16:9 WIDESCREEN", {{"RECOMP_WIDESCREEN", "1"}}}, {"4:3", {{"RECOMP_WIDESCREEN", "0"}}}},
         [] { return env_on("RECOMP_WIDESCREEN", false) ? 0 : 1; },
         [](int) { apply_frame(); }},
        {"4:3 FULL FRAME",
         {{"ON", {{"RECOMP_FULL_FRAME", "1"}}}, {"OFF", {{"RECOMP_FULL_FRAME", "0"}}}},
         [] { return env_on("RECOMP_FULL_FRAME", true) ? 0 : 1; },
         [](int) { apply_frame(); }},
        {"ANISOTROPIC FILTER",
         {{"OFF", {{"RECOMP_AF", "1"}}},
          {"2X", {{"RECOMP_AF", "2"}}},
          {"4X", {{"RECOMP_AF", "4"}}},
          {"8X", {{"RECOMP_AF", "8"}}},
          {"16X", {{"RECOMP_AF", "16"}}}},
         [] {
             const std::string v = env_str("RECOMP_AF");
             return nearest(kAniso, v.empty() ? 16.0f : static_cast<float>(std::atof(v.c_str())));
         },
         [](int o) { tw_gfx_set_aniso(static_cast<int>(kAniso[static_cast<size_t>(o)])); }},
        {"2D UI UPSCALER",
         {{"4X SMOOTH", {{"RECOMP_UI_UPSCALE", "4"}}}, {"OFF", {{"RECOMP_UI_UPSCALE", "0"}}}},
         [] { return env_on("RECOMP_UI_UPSCALE", true) ? 0 : 1; },
         [](int o) { tw_ui_upscale_set(o == 0 ? 4 : 0); }},
        {"FRAME PACING",
         {{"60 FPS PACED", {{"RECOMP_FLIP_PACING", "1"}, {"RECOMP_VSYNC", "0"}}},
          {"HOST VSYNC", {{"RECOMP_FLIP_PACING", "1"}, {"RECOMP_VSYNC", "1"}}},
          {"UNCAPPED", {{"RECOMP_FLIP_PACING", "0"}, {"RECOMP_VSYNC", "0"}}}},
         [] {
             if (env_on("RECOMP_VSYNC", true)) return 1;
             return env_on("RECOMP_FLIP_PACING", false) ? 0 : 2;
         },
         [](int o) {
             nv2a_pb_exec_set_flip_pacing(o == 2 ? 0 : 1);
             tw_gfx_set_vsync(o == 1);
         }},
        {"BUTTON PROMPTS",
         {{"AUTO (PORT 0)", {{"RECOMP_BUTTON_PROMPTS", "auto"}}},
          {"XBOX", {{"RECOMP_BUTTON_PROMPTS", "xbox"}}},
          {"PLAYSTATION", {{"RECOMP_BUTTON_PROMPTS", "ps"}}}},
         [] {
             const std::string v = env_str("RECOMP_BUTTON_PROMPTS");
             return v.empty() || v == "auto" ? 0 : v == "ps" ? 2 : 1;
         },
         [](int o) { tw_tex_set_prompts(o - 1); }},
        {"SPIN / BOOST LAYOUT",
         {{"PS2 (L1 SPIN)", {{"TW05_SPIN_LAYOUT", "ps2"}}}, {"XBOX (R1 SPIN)", {{"TW05_SPIN_LAYOUT", "xbox"}}}},
         [] { return tw_input_spin(); },
         [](int o) { tw_input_set_spin(o); },
         [] { return tw_input_spin(); }},   // unset, it follows the prompts
        {"STICK DEADZONE",
         {{"0%", {{"TW05_STICK_DEADZONE", "0"}}},
          {"5%", {{"TW05_STICK_DEADZONE", "0.05"}}},
          {"8%", {{"TW05_STICK_DEADZONE", "0.08"}}},
          {"12%", {{"TW05_STICK_DEADZONE", "0.12"}}},
          {"16%", {{"TW05_STICK_DEADZONE", "0.16"}}},
          {"20%", {{"TW05_STICK_DEADZONE", "0.20"}}}},
         [] {
             const std::string v = env_str("TW05_STICK_DEADZONE");
             return nearest(kDeadzone, v.empty() ? 0.08f : static_cast<float>(std::atof(v.c_str())));
         },
         [](int o) { tw_input_set_deadzone(kDeadzone[static_cast<size_t>(o)]); }},
        {"CUSTOM MODS",
         {{"ON", {{"TW05_MODS", "1"}}}, {"OFF", {{"TW05_MODS", "0"}}}},
         [] { return env_on("TW05_MODS", true) ? 0 : 1; },
         [](int o) { tw_mods_set(o == 0); }},
        {"SKIP INTRO MOVIES",
         {{"OFF", {{"TW05_SKIP_INTRO", "0"}}}, {"ON", {{"TW05_SKIP_INTRO", "1"}}}},
         [] { return env_on("TW05_SKIP_INTRO", false) ? 1 : 0; },
         [](int o) { tw_intro_set_skip(o == 1); }},
        {"FPS DISPLAY",
         {{"OFF", {{"TW05_FPS", "0"}}}, {"TITLE BAR", {{"TW05_FPS", "1"}}}},
         [] { return env_on("TW05_FPS", true) ? 1 : 0; },
         [](int o) { tw_gfx_set_fps_title(o == 1); }},
    };
    return r;
}

int initial_preset() {
    if (g_original) return kXboxPs2;
    for (int o = kLow; o <= kHigh; ++o)
        if (rows()[kRes].initial() == kGraphics[o].res && rows()[kAf].initial() == kGraphics[o].af &&
            rows()[kUpscale].initial() == kGraphics[o].upscale) return o;
    return kCustom;
}

struct Values {
    std::array<int, kRows> at{};
    std::array<bool, kRows> changed{};
    bool spin_auto = false;   // back to following the prompts, which no option says
    Values() {
        for (size_t i = 0; i < at.size(); ++i) at[i] = rows()[i].initial();
    }
};
Values &values() {
    static Values v;
    return v;
}

void spin_default() {
    tw_input_set_spin(-1);
    values().changed[kSpin] = values().spin_auto = true;
}

void put_env(const char *k, const char *v) {
#if defined(_WIN32)
    _putenv_s(k, v);
#else
    setenv(k, v, 1);
#endif
}

bool valid(int row) { return row >= 0 && row < kRows; }

std::string trimmed(const std::string &v) {
    const size_t a = v.find_first_not_of(" \t\r"), b = v.find_last_not_of(" \t\r");
    return a == std::string::npos ? std::string() : v.substr(a, b - a + 1);
}

// "KEY=VALUE" (spaces around either allowed) -> KEY; empty for a comment or
// anything else.
std::string key_of(const std::string &line) {
    const size_t eq = line.find('=');
    const std::string key = eq == std::string::npos ? std::string() : trimmed(line.substr(0, eq));
    return key.empty() || key[0] == '#' || key[0] == ';' || key[0] == '[' ? std::string() : key;
}

}  // namespace

void tw_settings_load_env(bool override_process) {
    std::ifstream f(env_file());
    for (std::string line; std::getline(f, line);) {
        const std::string key = key_of(line);
        if (key.empty()) continue;
        if (!override_process && std::getenv(key.c_str())) continue;
        const std::string value = trimmed(line.substr(line.find('=') + 1));
        put_env(key.c_str(), value.c_str());
        std::printf("[BOOT] env %s\n", line.c_str());
    }
}

void tw_settings_start_original() {
    if (!env_on("TW05_ORIGINAL", false)) return;
    for (int i = 0; i < kRows; ++i) {
        if (kOriginal[i] == kKeep) continue;
        const Row &r = rows()[static_cast<size_t>(i)];
        g_own[static_cast<size_t>(i)] = r.initial();
        for (const auto &[k, val] : r.options[static_cast<size_t>(kOriginal[i])].env) put_env(k, val);
    }
    g_original = true;
    std::printf("[BOOT] XBOX / PS2 preset: the original picture, no extras\n");
}

int tw_settings_count() { return kRows; }
const char *tw_settings_label(int row) { return valid(row) ? rows()[static_cast<size_t>(row)].label : ""; }
int tw_settings_options(int row) {
    return valid(row) ? static_cast<int>(rows()[static_cast<size_t>(row)].options.size()) : 0;
}
const char *tw_settings_option(int row, int option) {
    if (option < 0 || option >= tw_settings_options(row)) return "";
    // Why PLAYSTATION would change nothing.
    if (row == kPrompts && option == 2 && !tw_tex_ps_pack()) return "PS (NO PACK)";
    return rows()[static_cast<size_t>(row)].options[static_cast<size_t>(option)].text;
}

int tw_settings_get(int row) {
    if (!valid(row)) return 0;
    const Row &r = rows()[static_cast<size_t>(row)];
    return r.live ? r.live() : values().at[static_cast<size_t>(row)];
}

void tw_settings_set(int row, int option) {
    if (option < 0 || option >= tw_settings_options(row) || tw_settings_get(row) == option) return;
    Values &v = values();
    v.at[static_cast<size_t>(row)] = option;
    v.changed[static_cast<size_t>(row)] = true;
    if (row == kSpin) v.spin_auto = false;
    rows()[static_cast<size_t>(row)].apply(option);
    if (g_original && row != kPreset) {
        if (kOriginal[row] == kKeep) {   // not part of it
            std::fprintf(stderr, "[SETTINGS] %s: %s\n", tw_settings_label(row), tw_settings_option(row, option));
            return;
        }
        // The rest stays as it is on screen, so all of it is written.
        set_original(false);
        for (int i = 0; i < kRows; ++i)
            if (kOriginal[i] != kKeep) v.changed[static_cast<size_t>(i)] = true;
    }
    // Any other row makes it a custom set; a preset's own changes do not.
    v.at[kPreset] = row == kPreset ? option : static_cast<int>(kCustom);
    std::fprintf(stderr, "[SETTINGS] %s: %s\n", tw_settings_label(row), tw_settings_option(row, option));
}

// Only rows changed here are written: a switch given on the command line for
// one run is not made permanent. Other lines and comments stay as they are.
void tw_settings_save() {
    Values &v = values();
    std::map<std::string, std::string> put;
    for (int i = 0; i < kRows; ++i) {
        if (!v.changed[static_cast<size_t>(i)] || (g_original && kOriginal[i] != kKeep)) continue;
        for (const auto &[k, val] : rows()[static_cast<size_t>(i)].options[static_cast<size_t>(tw_settings_get(i))].env)
            put[k] = val;
    }
    if (v.changed[kSpin] && v.spin_auto) put["TW05_SPIN_LAYOUT"] = "auto";
    if (g_original_changed) put["TW05_ORIGINAL"] = g_original ? "1" : "0";
    if (put.empty()) return;
    std::vector<std::string> lines;
    {
        std::ifstream f(env_file());
        for (std::string line; std::getline(f, line);) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (const auto it = put.find(key_of(line)); it != put.end()) {
                line = it->first + "=" + it->second;
                put.erase(it);
            }
            lines.push_back(line);
        }
    }
    if (lines.empty()) lines.push_back("# Written by the in-game PC SETTINGS screen; KEY=VALUE, # comments.");
    for (const auto &[k, val] : put) lines.push_back(k + "=" + val);
    // Whole or not at all: a temporary file renamed over the old one.
    const std::string tmp = std::string(env_file()) + ".tmp";
    {
        std::ofstream f(tmp, std::ios::trunc);
        for (const std::string &l : lines) f << l << '\n';
        if (!f.flush()) {
            std::fprintf(stderr, "[SETTINGS] cannot write %s\n", tmp.c_str());
            return;
        }
    }
    std::error_code ec;
    std::filesystem::rename(tmp, env_file(), ec);
    if (ec) {
        std::fprintf(stderr, "[SETTINGS] cannot replace %s: %s\n", env_file(), ec.message().c_str());
        return;
    }
    v.changed.fill(false);
    g_original_changed = false;
    std::fprintf(stderr, "[SETTINGS] saved to %s\n", env_file());
}
