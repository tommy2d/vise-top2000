// Runs the built .asi through a listening session against tests/fake_core.cpp.
// Usage: top2000_drive <vise-top2000.asi>   (vise_core.dll beside this exe)
#include <vise.h>
#include <vise_natives.hpp>

#include <windows.h>

#include <cstdint>
#include <cstdio>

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
        c->returns[0] = 22u;
    else if (hash == A::GET_RADIO_STATION_NAME)
        c->returns[0] = wheel[c->args[0]];
    else if (hash == A::_GET_LOCAL_PLAYER_RADIO_IS_ON)
        c->returns[0] = tuned != 0u;
    else if (hash == A::_GET_PLAYER_RADIO_STATION_HASH)
        c->returns[0] = tuned;
    else
        return VISE_ERR_NOT_FOUND;
    return VISE_OK;
}
void phase(const char* what, std::uint32_t station, double seconds, bool ticking = true)
{
    std::printf("%6llu ms  -- %s\n", ::GetTickCount64() - start, what);
    std::fflush(stdout);
    tuned = station;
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
    for (std::uint32_t i = 0; i < 22u; ++i)
        wheel[i] = 100u + i;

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

    phase("loading, radio off", 0u, 6.0);
    phase("stock station", 105u, 2.0);
    phase("Top 2000", 0xABCD0001u, 8.0);
    phase("stock station", 105u, 3.0);
    phase("Top 2000 again", 0xABCD0001u, 4.0);
    phase("game paused (no ticks)", 0xABCD0001u, 3.0, false);
    phase("resumed", 0xABCD0001u, 3.0);
    std::printf("%6llu ms  -- shutdown\n", ::GetTickCount64() - start);
    shutdown(&host);
    std::printf("%6llu ms  done\n", ::GetTickCount64() - start);
    return ::FreeLibrary(plugin) ? 0 : 1;
}
