// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The station as one of the game's own: its place on the wheel, name, song
// lines, track and decoder. The game mixes, places and fades it like any other.
//
// Game build 1.0.2.1 only. Everything but heard() is for the game thread.

#include "broadcast.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace top2000::native {

constexpr std::uint32_t joaat(std::string_view text) noexcept
{
    std::uint32_t h = 0u;
    for (const char c : text) {
        h += static_cast<std::uint8_t>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    return h + (h << 15);
}

// Station and text label alike.
inline constexpr std::uint32_t kStation = joaat("VIP_RADIO_TOP2000");
// Thrillbilly Mud Club Radio, whose text object is the model for ours. The
// caller asks the game for this label until name() answers `ready`.
inline constexpr std::uint32_t kModelLabel = 0xFD094486u;

using Log = void (*)(const std::string& line);

enum class State { waiting, ready, failed };

// Hooks the game. `waiting`: the game is not in memory yet.
State install(Log log, Broadcast& broadcast);
// Gives the station its name.
State name(const std::string& text);
// Puts the station on the wheel, or back on it after a reload. `logo` is a
// picture key; 0 borrows a stock logo.
State keep_on_wheel(std::uint64_t logo);
// Every tick: keeps the station's own track table in place.
void tick();
// The two lines under the station's name on the wheel; empty for none.
void song(const std::string& title, const std::string& artist);
// A radio in the game played the station within the last `ms`.
bool heard(std::uint32_t ms) noexcept;

} // namespace top2000::native
