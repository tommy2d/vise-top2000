// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Guarded access to the game's memory, and hooks into its code.

#include <cstddef>
#include <cstdint>
#include <span>

namespace top2000::game {

// False instead of a crash when the address is not readable or writable.
bool read(std::uint64_t from, void* into, std::size_t bytes) noexcept;
bool write(std::uint64_t to, const void* from, std::size_t bytes) noexcept;

template <class T>
T get(std::uint64_t from) noexcept // zero when unreadable
{
    T value{};
    return read(from, &value, sizeof(value)) ? value : T{};
}

template <class T>
bool put(std::uint64_t to, const T& value) noexcept
{
    return write(to, &value, sizeof(value));
}

inline std::uint64_t address(const void* p) noexcept { return reinterpret_cast<std::uintptr_t>(p); }

// Zeroed memory that is never freed: the game may hold on to it.
std::uint8_t* zeroed(std::size_t bytes) noexcept;

// Start of the game image, or 0 while it is not found. Slow on a miss, so
// misses are remembered for a few seconds.
std::uint64_t image() noexcept;

bool matches(std::uint64_t at, std::span<const std::uint8_t> bytes) noexcept;

bool hook(std::uint64_t at, void* detour, void** original) noexcept;

template <class Fn>
bool hook(std::uint64_t at, Fn* detour, Fn*& original) noexcept
{
    return hook(at, reinterpret_cast<void*>(detour), reinterpret_cast<void**>(&original));
}

// Hooked code points into this module: it must stay loaded until the game exits.
void keep_loaded() noexcept;

} // namespace top2000::game
