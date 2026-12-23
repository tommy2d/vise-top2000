// SPDX-License-Identifier: GPL-3.0-or-later
#include "game_memory.hpp"

#include <MinHook.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstring>

namespace top2000::game {
namespace {

// Unique code in game build 1.0.2.1, found by the Custom Radio authors.
constexpr std::uint64_t kAnchorRva = 0x496AAFu;
constexpr std::array<std::int16_t, 21> kAnchor{0x80, 0x3D, -1, -1, -1, -1, 0x01, 0x75, 0x27, 0x48, 0x8D,
                                               0x0D, -1,   -1, -1, -1, 0xBA, 0x90, 0xBD, 0x91, 0x17};

bool anchor_at(const std::uint8_t* p) noexcept
{
    for (std::size_t i = 0; i < kAnchor.size(); ++i) {
        if (i == 7u && p[i] == 0xEBu)
            continue; // a jne that no-vignette mods turn into a jmp
        if (kAnchor[i] >= 0 && p[i] != kAnchor[i])
            return false;
    }
    return true;
}

std::uint64_t scan(std::uint64_t from, std::uint64_t to) noexcept
{
    static std::array<std::uint8_t, 0x10000> chunk;
    constexpr std::size_t kStep = chunk.size() - kAnchor.size() + 1u;
    for (std::uint64_t at = from; at + kAnchor.size() <= to; at += kStep) {
        const auto size = static_cast<std::size_t>(std::min<std::uint64_t>(chunk.size(), to - at));
        if (!read(at, chunk.data(), size))
            continue;
        for (std::size_t i = 0; i + kAnchor.size() <= size; ++i) {
            const void* hit = std::memchr(&chunk[i], kAnchor[0], size - kAnchor.size() + 1u - i);
            if (!hit)
                break;
            i = static_cast<std::size_t>(static_cast<const std::uint8_t*>(hit) - chunk.data());
            if (anchor_at(&chunk[i]))
                return at + i;
        }
    }
    return 0u;
}

HMODULE self() noexcept
{
    HMODULE module = nullptr;
    ::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCWSTR>(reinterpret_cast<void*>(&anchor_at)), &module);
    return module;
}

std::uint64_t search() noexcept
{
    SYSTEM_INFO system{};
    ::GetSystemInfo(&system);
    const std::uint64_t end = address(system.lpMaximumApplicationAddress);
    const std::uint64_t own = address(self());
    MEMORY_BASIC_INFORMATION region{};
    for (std::uint64_t at = address(system.lpMinimumApplicationAddress);
         at < end && ::VirtualQuery(reinterpret_cast<void*>(at), &region, sizeof(region)) == sizeof(region);) {
        const DWORD access = region.Protect & 0xFFu;
        const bool code = access == PAGE_EXECUTE_READ || access == PAGE_EXECUTE_READWRITE ||
                          access == PAGE_EXECUTE_WRITECOPY;
        const std::uint64_t begin = address(region.BaseAddress);
        if (region.State == MEM_COMMIT && code && !(region.Protect & PAGE_GUARD) &&
            address(region.AllocationBase) != own) {
            if (const std::uint64_t hit = scan(begin, begin + region.RegionSize))
                return hit - kAnchorRva;
        }
        at = begin + region.RegionSize;
    }
    return 0u;
}

} // namespace

bool read(std::uint64_t from, void* into, std::size_t bytes) noexcept
{
    SIZE_T done = 0u;
    return from >= 0x10000u &&
           ::ReadProcessMemory(::GetCurrentProcess(), reinterpret_cast<const void*>(from), into, bytes, &done) &&
           done == bytes;
}

bool write(std::uint64_t to, const void* from, std::size_t bytes) noexcept
{
    SIZE_T done = 0u;
    return to >= 0x10000u &&
           ::WriteProcessMemory(::GetCurrentProcess(), reinterpret_cast<void*>(to), from, bytes, &done) &&
           done == bytes;
}

std::uint8_t* zeroed(std::size_t bytes) noexcept
{
    return static_cast<std::uint8_t*>(::VirtualAlloc(nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
}

std::uint64_t image() noexcept
{
    static std::uint64_t found = 0u;
    static ULONGLONG next_try = 0u;
    if (found == 0u && ::GetTickCount64() >= next_try) {
        found = search();
        next_try = ::GetTickCount64() + 5000u;
    }
    return found;
}

bool matches(std::uint64_t at, std::span<const std::uint8_t> bytes) noexcept
{
    std::array<std::uint8_t, 32> have{};
    return bytes.size() <= have.size() && read(at, have.data(), bytes.size()) &&
           std::equal(bytes.begin(), bytes.end(), have.begin());
}

bool hook(std::uint64_t at, void* detour, void** original) noexcept
{
    const MH_STATUS ready = ::MH_Initialize();
    void* const target = reinterpret_cast<void*>(at);
    return (ready == MH_OK || ready == MH_ERROR_ALREADY_INITIALIZED) &&
           ::MH_CreateHook(target, detour, original) == MH_OK && ::MH_EnableHook(target) == MH_OK;
}

void keep_loaded() noexcept
{
    HMODULE module = nullptr;
    ::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                         reinterpret_cast<LPCWSTR>(reinterpret_cast<void*>(&anchor_at)), &module);
}

} // namespace top2000::game
