// SPDX-License-Identifier: GPL-3.0-or-later
// Stands in for vise_core.dll in drive.cpp: a wheel of 22 stations where
// station_add swaps slot 20, as VISE does.
#include <vise/game_ui.hpp>

#include <cstdint>
#include <cstdio>
#include <cstring>

#define FAKE_EXPORT extern "C" __declspec(dllexport)

FAKE_EXPORT std::uint32_t fake_wheel[22];
std::uint32_t fake_wheel[22];

namespace {
int attempts = 0;

vise_status_t VISE_CALL picture_load(void*, const char* path, const char*, std::uint64_t* key)
{
    std::printf("core: picture_load %s\n", path);
    *key = 77u;
    return VISE_OK;
}

vise_status_t VISE_CALL notice_show(void*, std::int32_t kind, const char* title, const char*, std::uint64_t, float,
                                    const char* const*, std::uint32_t, std::uint32_t* id)
{
    std::printf("core: notice kind=%d '%s'\n", kind, title);
    std::fflush(stdout);
    *id = 1u;
    return VISE_OK;
}

vise_status_t VISE_CALL station_add(void*, const char* label, std::uint64_t picture, std::uint32_t* id)
{
    if (++attempts < 3)
        return VISE_ERR_NOT_SUPPORTED; // the game's radio is still loading
    std::printf("core: station_add '%s' picture=%llu\n", label, static_cast<unsigned long long>(picture));
    fake_wheel[20] = 0xABCD0001u;
    *id = 1u;
    return VISE_OK;
}
} // namespace

FAKE_EXPORT int VISE_CALL vise_core_get_gameui_api(void* out, std::uint32_t size)
{
    vise_gameui_api_v1 api{};
    api.size = sizeof(api);
    api.notice_show = &notice_show;
    api.picture_load = &picture_load;
    api.radio_station_add = &station_add;
    std::memcpy(out, &api, size < sizeof(api) ? size : sizeof(api));
    return 1;
}
