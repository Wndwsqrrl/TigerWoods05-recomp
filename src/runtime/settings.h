// Runtime settings behind the in-game PC SETTINGS screen (settings.cpp), and
// the live setters each subsystem offers for them.
#pragma once

#include <string>

// tw2005.env in the working directory: KEY=VALUE lines, # comments. Loaded
// before the title defaults. A variable already in the process environment
// wins unless override is set (Android, which has no shell to set one).
void tw_settings_load_env(bool override_process);

// TW05_ORIGINAL=1, the XBOX / PS2 preset: its rows' variables replace the ones
// loaded. After the title defaults, before anything reads them.
void tw_settings_start_original();

// The rows come in pages: row 0 picks the page, and the rest change with it.
void tw_settings_open();   // back to the first page
int tw_settings_count();
const char *tw_settings_label(int row);
int tw_settings_options(int row);
const char *tw_settings_option(int row, int option);
int tw_settings_get(int row);
void tw_settings_set(int row, int option);   // applies at once
void tw_settings_save();                     // changed rows to tw2005.env

// gfx_nv2a.cpp. Thread-safe: picked up at the next flip / window event pass.
enum { kTwWindowed = 0, kTwBorderless = 1, kTwFullscreen = 2 };
float tw_gfx_parse_scale(const char *v);   // RECOMP_RES_SCALE: a name or a factor
void tw_gfx_set_frame(float scale, bool wide, bool full_frame, bool ultrawide);
void tw_gfx_set_aniso(int level);
void tw_gfx_set_vsync(bool on);
void tw_gfx_set_window_mode(int mode);
int tw_gfx_window_mode();
void tw_gfx_set_fps_title(bool on);
// tex_replace.cpp: -1 auto, 0 Xbox, 1 PlayStation.
void tw_tex_set_prompts(int mode);
// ui_upscale.cpp: 0 off, 2 or 4.
void tw_ui_upscale_set(int factor);
// input_sdl.cpp. Spin: -1 follows the prompts, 0 PS2 (L1), 1 Xbox (R1).
void tw_input_set_deadzone(float dz);
void tw_input_set_spin(int layout);
int tw_input_spin();
// The controller's buttons, and which of them each one's job is on.
enum { kTwPadA, kTwPadB, kTwPadX, kTwPadY, kTwPadLb, kTwPadRb, kTwPadLt, kTwPadRt, kTwPadBack, kTwPadStart, kTwPadLs, kTwPadRs, kTwPadButtons };
const char *tw_input_pad_name(int button);   // as in TW05_PAD_<name>
int tw_input_pad_map(int job);
void tw_input_set_pad_map(int job, int button);
int tw_input_pad_revision();   // another number after each change
// vfs_io.cpp: loose files and textures from the mod folder.
void tw_mods_set(bool on);
bool tw_mods_on();
// pc_menu.cpp: startup movies.
void tw_intro_set_skip(bool skip);
