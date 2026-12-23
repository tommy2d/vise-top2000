// SPDX-License-Identifier: GPL-3.0-or-later
// Runs the built .asi through a listening session against tests/fake_core.cpp.
// Usage: top2000_drive <vise-top2000.asi> [other-version]
// (vise_core.dll beside this exe). other-version: a game the native station
// does not know, so the plugin has to fall back.
#include "fake_game.hpp"

#include <vise.h>
#include <vise_natives.hpp>

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace {
std::uint32_t* wheel = nullptr;
std::uint32_t tuned = 0u; // 0: radio off
vise_tick_fn tick = nullptr;
void* tick_user = nullptr;
ULONGLONG start = 0u;

void VISE_CALL log_line(void*, vise_log_level_t, vise_str_view_t m)
{
    std::printf("%6llu ms  %.*s\n", ::GetTickCount64() - start, static_cast<int>(m.len), m.data);
    std::fflush(stdout);
}
vise_status_t VISE_CALL register_tick(void*, vise_tick_fn fn, void* user, vise_handle_t* out)
{
    tick = fn;
    tick_user = user;
    *out = {1u, 1u};
    return VISE_OK;
}
vise_status_t VISE_CALL unregister_tick(void*, vise_handle_t)
{
    tick = nullptr;
    return VISE_OK;
}
vise_status_t VISE_CALL capability(void*, vise_str_view_t, int32_t* present)
{
    *present = 1;
    return VISE_OK;
}
vise_status_t VISE_CALL native(void*, std::uint64_t hash, vise_native_ctx_v1* c)
{
    namespace A = vise::natives::AUDIO;
    c->return_count = 1u;
    if (hash == A::GET_NUM_UNLOCKED_RADIO_STATIONS)
        c->returns[0] = fake_game::wheel().size();
    else if (hash == A::GET_RADIO_STATION_NAME)
        c->returns[0] = c->args[0] == 20u && wheel[20] ? wheel[20] : fake_game::wheel()[c->args[0]];
    else if (hash == A::_GET_LOCAL_PLAYER_RADIO_IS_ON)
        c->returns[0] = tuned != 0u;
    else if (hash == A::_GET_PLAYER_RADIO_STATION_HASH)
        c->returns[0] = tuned;
    else if (hash == vise::natives::HUD::DOES_TEXT_LABEL_EXIST)
        c->returns[0] = fake_game::label_exists(static_cast<std::uint32_t>(c->args[0]));
    else
        return VISE_ERR_NOT_FOUND;
    return VISE_OK;
}
constexpr std::uint32_t kOurs = 1u;
void phase(const char* what, std::uint32_t station, double seconds, bool ticking = true)
{
    std::printf("%6llu ms  -- %s\n", ::GetTickCount64() - start, what);
    std::fflush(stdout);
    if (station == kOurs)
        station = wheel[20] ? wheel[20] : fake_game::wheel().back();
    tuned = station;
    fake_game::pause(!ticking);
    fake_game::tune(station);
    const ULONGLONG end = ::GetTickCount64() + static_cast<ULONGLONG>(seconds * 1000.0);
    while (::GetTickCount64() < end) {
        if (ticking)
            tick(tick_user, 0.016);
        ::Sleep(16u);
    }
}
} // namespace

int main(int argc, char** argv)
{
    start = ::GetTickCount64();
    const HMODULE core = ::LoadLibraryA("vise_core.dll");
    const HMODULE plugin = argc > 1 ? ::LoadLibraryA(argv[1]) : nullptr;
    if (!core || !plugin)
        return std::puts("cannot load the plugin or the fake core"), 1;
    wheel = reinterpret_cast<std::uint32_t*>(reinterpret_cast<void*>(::GetProcAddress(core, "fake_wheel")));
    const auto init = reinterpret_cast<vise_plugin_entry_fn>(
        reinterpret_cast<void*>(::GetProcAddress(plugin, "vise_plugin_init")));
    const auto shutdown = reinterpret_cast<vise_plugin_shutdown_fn>(
        reinterpret_cast<void*>(::GetProcAddress(plugin, "vise_plugin_shutdown")));
    fake_game::start(argc > 2 && std::strcmp(argv[2], "other-version") == 0);

    vise_host_api_v1 host{};
    host.size = sizeof(host);
    host.abi_major = VISE_ABI_MAJOR;
    host.abi_minor = VISE_ABI_MINOR;
    host.log = &log_line;
    host.register_tick = &register_tick;
    host.unregister_tick = &unregister_tick;
    host.query_capability = &capability;
    host.invoke_native = &native;
    vise_plugin_info_v1 info{};
    info.size = sizeof(info);
    if (init(&host, &info) != VISE_OK || !tick)
        return std::puts("init failed"), 1;

    phase("loading, radio off", 0u, 7.0);
    phase("stock station", 1005u, 1.0);
    phase("Top 2000", kOurs, 7.0);
    const auto show = [] {
        std::printf("%6llu ms  wheel: %u stations, last: %s\n", ::GetTickCount64() - start,
                    static_cast<unsigned>(fake_game::wheel().size()),
                    fake_game::wheel_entry(fake_game::wheel().back()).c_str());
    };
    show();
    phase("stock station", 1005u, 2.0);
    phase("Top 2000 again", kOurs, 3.0);
    phase("game paused (no ticks)", kOurs, 3.0, false);
    phase("resumed", kOurs, 3.0);
    fake_game::reload();
    phase("a save was loaded", 0u, 3.0);
    phase("Top 2000 after the load", kOurs, 3.0);
    show();
    std::printf("%6llu ms  -- shutdown\n", ::GetTickCount64() - start);
    shutdown(&host);
    ::Sleep(1500u); // the game's radios outlive the plugin
    std::printf("%6llu ms  done\n", ::GetTickCount64() - start);
    std::fflush(stdout);
    ::ExitProcess(0u);
}
