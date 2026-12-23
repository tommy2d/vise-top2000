// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A stand-in for the parts of game build 1.0.2.1 that native_station.cpp works on:
// the same code bytes at the same addresses, in front of simple versions of
// those functions. It shows that the plugin's hooks and records fit together,
// not that the real game behaves this way.

#include <cstdint>
#include <string>
#include <vector>

namespace fake_game {

void start(bool other_version);
std::vector<std::uint32_t> wheel();
bool label_exists(std::uint32_t label);
std::string text(std::uint32_t label);
void tune(std::uint32_t station); // 0: radio off
void pause(bool on);
void reload(); // forgets added stations and clears the track tables, as loading a save may
std::string wheel_entry(std::uint32_t station); // name, picture and song lines

} // namespace fake_game
