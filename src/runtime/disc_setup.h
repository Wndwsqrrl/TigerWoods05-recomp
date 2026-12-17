// First start on a PC: the game's files from the player's own disc image.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>

// FNV-1a, which names the default.xbe this program was made from.
constexpr uint64_t kTwFnvStart = 0xCBF29CE484222325ull, kTwXbeHash = 0xEDECA0B085890309ull;
uint64_t tw_fnv1a(const void *data, size_t n, uint64_t h = kTwFnvStart);

// Unpacks an Original Xbox disc image (.iso, .xiso) into game_dir: the one
// given, else one lying in the working directory, else one the player picks.
// True once game_dir/default.xbe is there.
bool tw_disc_setup(const std::filesystem::path &game_dir, const std::filesystem::path &image);
