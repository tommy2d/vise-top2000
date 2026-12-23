// vise-top2000.asi: the Top 2000 (live from NPO Radio 2) as a station on the in-game radio wheel.
//
// VISE puts the station on the wheel but has no sound for it. This plugin asks
// the game which station is on and plays the live stream while it is ours.

#include "live_player.hpp"

#include <vise.hpp>
#include <vise_game.hpp>

#include <vise/game_ui.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {

constexpr double kAddRetrySeconds = 2.0;
constexpr double kPollSeconds = 0.1;
constexpr double kTitleAfterSeconds = 1.0; // spinning past on the wheel shows nothing

struct Plugin {
    vise::Host host{nullptr};
    vise_handle_t tick{};
    top2000::Settings settings;
    std::unique_ptr<top2000::LivePlayer> player;
    std::uint64_t tile = 0u;
    std::uint32_t station = 0u; // the hash the game reports while we are tuned in
    bool gave_up = false;
    bool tuned = false;
    double wait = 0.0;
    double title_wait = 0.0;
    std::string shown_title;
    vise_status_t last_status = VISE_OK;
};

Plugin g;

void say(vise_log_level_t level, const std::string& text) { g.host.log(level, "[top2000] " + text); }

std::filesystem::path settings_path()
{
    HMODULE self = nullptr;
    ::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCWSTR>(&settings_path), &self);
    std::wstring path(32768u, L'\0');
    path.resize(::GetModuleFileNameW(self, path.data(), static_cast<DWORD>(path.size())));
    return std::filesystem::path(path).replace_extension(L".ini");
}

bool game_ui(vise_gameui_api_v1& api) noexcept
{
    using GetApi = int(VISE_CALL*)(void*, std::uint32_t);
    const HMODULE core = ::GetModuleHandleW(L"vise_core.dll");
    const auto get = core ? reinterpret_cast<GetApi>(reinterpret_cast<void*>(
                                ::GetProcAddress(core, "vise_core_get_gameui_api")))
                          : nullptr;
    api = {};
    return get && get(&api, sizeof(api)) != 0 &&
           api.size >= offsetof(vise_gameui_api_v1, picture_load) + sizeof(api.picture_load) &&
           api.radio_station_add && api.picture_load && api.notice_show;
}

std::vector<std::uint32_t> wheel(const vise::game::Audio& audio)
{
    // The stock wheel has 22 stations. VISE only swaps those, never adds past them.
    const std::int32_t count = std::clamp(audio.get_num_unlocked_radio_stations(), 0, 64);
    std::vector<std::uint32_t> hashes;
    for (std::int32_t i = 0; i < count; ++i)
        hashes.push_back(audio.get_radio_station_hash(i));
    return hashes;
}

void add_station(const vise::game::Audio& audio)
{
    vise_gameui_api_v1 ui{};
    if (!game_ui(ui))
        return; // the core publishes the table once the game is up
    if (!g.settings.tile.empty() && g.tile == 0u) {
        const auto loaded = ui.picture_load(ui.ctx, g.settings.tile.c_str(), "vise_top2000_tile", &g.tile);
        if (loaded == VISE_ERR_UNAVAILABLE)
            return; // not ready yet
        if (loaded != VISE_OK) {
            say(VISE_LOG_WARN, "tile picture '" + g.settings.tile + "' did not load; going on without it");
            g.settings.tile.clear();
            g.tile = 0u;
        }
    }
    const auto before = wheel(audio);
    if (before.empty())
        return;
    std::uint32_t id = 0u;
    const auto status = ui.radio_station_add(ui.ctx, g.settings.label.c_str(), g.tile, &id);
    if (status != VISE_OK) {
        // NOT_SUPPORTED too: the core answers it while the game's radio is still loading.
        if (status != g.last_status)
            say(VISE_LOG_INFO, "station not on the wheel yet (status " + std::to_string(status) + "); trying again");
        g.last_status = status;
        return;
    }
    g.station = top2000::changed_station(before, wheel(audio));
    if (g.station == 0u) {
        g.gave_up = true;
        say(VISE_LOG_ERROR, "station added, but it cannot be told apart from the stock ones; staying silent. "
                            "Is another mod adding a station with the same name?");
        return;
    }
    say(VISE_LOG_INFO, "'" + g.settings.label + "' is on the radio wheel");
}

// Shows the title a moment after tuning in, and again whenever it changes.
void show_title(double dt)
{
    if (!g.settings.show_titles)
        return;
    if (!g.tuned) {
        g.title_wait = kTitleAfterSeconds;
        g.shown_title.clear();
        return;
    }
    g.title_wait -= dt;
    if (g.title_wait > 0.0)
        return;
    g.title_wait = kPollSeconds;
    const std::string title = g.player->title();
    vise_gameui_api_v1 ui{};
    if (title.empty() || title == g.shown_title || !game_ui(ui))
        return;
    std::uint32_t id = 0u;
    const auto status =
        ui.notice_show(ui.ctx, VISE_GAMEUI_NOTICE_TOAST, title.c_str(), "", 0u, 0.0f, nullptr, 0u, &id);
    if (status == VISE_OK) {
        g.shown_title = title;
    } else if (status == VISE_ERR_UNAVAILABLE) {
        g.title_wait = kAddRetrySeconds;
    } else {
        g.settings.show_titles = false;
        say(VISE_LOG_WARN, "the game does not take notices (status " + std::to_string(status) + "); titles are off");
    }
}

void VISE_CALL on_tick(void*, double dt)
{
    for (const auto& line : g.player->take_log())
        say(VISE_LOG_INFO, line);
    g.wait -= dt;
    if (g.wait <= 0.0 && !g.gave_up) {
        const vise::game::Audio audio(g.host);
        if (g.station == 0u) {
            g.wait = kAddRetrySeconds;
            add_station(audio);
        } else {
            g.wait = kPollSeconds;
            g.tuned = audio.is_local_player_radio_on() && audio.get_player_radio_station_hash() == g.station;
        }
    }
    g.player->update(g.tuned);
    show_title(dt);
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    const vise::Host api(host);
    if (const auto status = api.check(); status != VISE_OK)
        return status;
    if (g.host)
        return VISE_ERR_ALREADY_REGISTERED;
    if (const auto status = vise::fill_info(info, "vise-top2000", "1.0.0", "VISE community"); status != VISE_OK)
        return status;
    if (!api.has_natives()) {
        api.log(VISE_LOG_INFO, "[top2000] no game natives in this host; standby");
        return VISE_OK;
    }
    try {
        g.host = api;
        std::ifstream file(settings_path(), std::ios::binary);
        const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        g.settings = top2000::parse_settings(text);
        g.player = std::make_unique<top2000::LivePlayer>(g.settings);
        const auto status = api.register_tick(&on_tick, nullptr, &g.tick);
        if (status != VISE_OK)
            g = Plugin{};
        return status;
    } catch (...) {
        g = Plugin{};
        return VISE_ERR_OUT_OF_MEMORY;
    }
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)
{
    if (!g.host || g.host.get() != host)
        return;
    (void)g.host.unregister_tick(g.tick);
    // The wheel entry stays until the game restarts: VISE cannot unlink it, and
    // game UI calls are refused on this thread anyway.
    g = Plugin{}; // joins the player's thread
}
