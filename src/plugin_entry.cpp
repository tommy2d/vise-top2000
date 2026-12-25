// SPDX-License-Identifier: GPL-3.0-or-later
// vise-top2000.asi: the Top 2000 (live from NPO Radio 2) as a station on the in-game radio wheel.
//
// It is a station of the game itself (native_station). Where that cannot work,
// it falls back to a station VISE puts in a stock slot, with the sound played
// over the game (live_player).

#include "chart_client.hpp"
#include "live_player.hpp"
#include "native_station.hpp"
#include "panel.hpp"
#include "panel_window.hpp"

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

#include <atomic>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr double kAddRetrySeconds = 2.0;
constexpr double kPollSeconds = 0.1;
constexpr double kNativeSeconds = 60.0;    // of game time to get the native station ready
constexpr int kWheelTries = 5;
constexpr double kDetailSeconds = 4.0;     // the panel waits this long for what the site knows
constexpr double kPartSeconds = 12.0;      // each part of a song's description
constexpr double kTitleAfterSeconds = 1.0; // spinning past on the wheel shows nothing

struct Plugin {
    vise::Host host{nullptr};
    vise_handle_t tick{};
    top2000::Settings settings;
    std::unique_ptr<top2000::LivePlayer> player;
    std::uint64_t tile = 0u;
    bool native = false;    // still using, or trying, the native station
    bool named = false;     // hooked, and it has its name
    bool on_wheel = false;
    int wheel_fails = 0;
    double native_time = 0.0;
    double native_wait = 0.0;
    std::string wheel_song;
    std::unique_ptr<top2000::ChartClient> chart;
    std::optional<top2000::Place> place; // of the song whose details are still to be shown
    int described = 0;               // the place shown last in messages: once per song is enough
    vise_handle_t hud{};
    bool hud_on = false;
    std::unique_ptr<top2000::PanelWindow> window; // shows the panel when VISE's overlay does not
    bool told_window = false;
    double hud_wait = 0.0;
    std::string panel_title;         // the song in the panel
    double panel_age = 0.0;          // seconds since its title came
    double panel_shown = 0.0;        // seconds on screen
    std::shared_ptr<const top2000::Details> panel_details;
    std::vector<std::string> parts;  // of the description, still to be shown
    double part_wait = 0.0;
    std::uint32_t station = 0u; // the hash the game reports while we are tuned in
    bool gave_up = false;
    bool tuned = false;
    double wait = 0.0;
    double title_wait = 0.0;
    std::string shown_title;
    vise_status_t last_status = VISE_OK;
};

Plugin g;

// Outlives the plugin's shutdown: the game's radios keep reading from it.
top2000::Broadcast& broadcast()
{
    static auto& it = *new top2000::Broadcast;
    return it;
}

// Lines from the game's threads. Only the script thread may write the host log.
struct Lines {
    std::mutex mutex;
    std::vector<std::string> waiting;
};
Lines& lines()
{
    static auto& it = *new Lines;
    return it;
}
void later(const std::string& line)
{
    const std::lock_guard lock(lines().mutex);
    if (lines().waiting.size() < 64u)
        lines().waiting.push_back(line);
}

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

void say_waiting()
{
    const std::lock_guard lock(lines().mutex);
    for (const auto& line : lines().waiting)
        say(VISE_LOG_INFO, line);
    lines().waiting.clear();
}

// False while the picture has to wait.
bool load_tile(const vise_gameui_api_v1& ui)
{
    if (g.settings.tile.empty() || g.tile != 0u)
        return true;
    const auto loaded = ui.picture_load(ui.ctx, g.settings.tile.c_str(), "vise_top2000_tile", &g.tile);
    if (loaded == VISE_ERR_UNAVAILABLE)
        return false;
    if (loaded != VISE_OK) {
        say(VISE_LOG_WARN, "tile picture '" + g.settings.tile + "' did not load; going on without it");
        g.settings.tile.clear();
        g.tile = 0u;
    }
    return true;
}

// One step towards a native station, or a check that it is still there. False
// when it will not work here.
bool native_step(double dt)
{
    namespace native = top2000::native;
    const vise::game::NativeInvoker game(g.host);
    if (g.on_wheel) {
        (void)native::keep_on_wheel(g.tile);
        return true;
    }
    if (!g.named) {
        g.native_time += dt;
        if (g.native_time > kNativeSeconds) {
            say(VISE_LOG_WARN, "the game did not become ready for a native station");
            return false;
        }
        const auto installed = native::install(&later, broadcast());
        if (installed != native::State::ready)
            return installed == native::State::waiting;
        // Asking for a label makes the game look it up, which is where the name's model comes from.
        (void)game.call<bool>(vise::natives::HUD::DOES_TEXT_LABEL_EXIST, native::kModelLabel);
        const auto named = native::name(g.settings.label);
        if (named != native::State::ready)
            return named == native::State::waiting;
        if (!game.call<bool>(vise::natives::HUD::DOES_TEXT_LABEL_EXIST, native::kStation)) {
            say(VISE_LOG_WARN, "the game does not find the station's name");
            return false;
        }
        g.named = true;
    }
    vise_gameui_api_v1 ui{};
    if (game_ui(ui) && !load_tile(ui))
        return true;
    const auto state = native::keep_on_wheel(g.tile);
    if (state == native::State::ready) {
        g.on_wheel = true;
        g.station = native::kStation;
    }
    return state != native::State::failed || ++g.wheel_fails < kWheelTries;
}

void add_station(const vise::game::Audio& audio)
{
    vise_gameui_api_v1 ui{};
    if (!game_ui(ui) || !load_tile(ui))
        return;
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

// What the overlay's thread draws.
struct Screen {
    std::mutex mutex;
    std::shared_ptr<const top2000::Panel> panel; // under mutex
    std::atomic<float> alpha{0.0f};
    std::atomic<bool> right{false};
    std::atomic<ULONGLONG> ticked{0u};
    std::atomic<ULONGLONG> drawn{0u};
    std::uint32_t canvas = 0u;                   // the overlay's thread only, from here
    std::shared_ptr<const top2000::Panel> painted;
    bool has_cover = false;
};
Screen& screen()
{
    static auto& it = *new Screen;
    return it;
}

// Whether VISE's overlay draws. It starts a while after the game, players can
// turn it off, and VISE leaves it out where frame generation may be used.
bool hud_draws()
{
    const ULONGLONG drawn = screen().drawn.load();
    return drawn != 0u && ::GetTickCount64() - drawn < 1500u;
}

// For the panel's own window; on its thread.
top2000::PanelWindow::View window_view()
{
    Screen& s = screen();
    top2000::PanelWindow::View view;
    view.right = s.right.load();
    view.alpha = s.alpha.load();
    if (hud_draws() || view.alpha <= 0.0f || ::GetTickCount64() - s.ticked.load() > 300u)
        return view;
    const std::lock_guard lock(s.mutex);
    view.panel = s.panel;
    return view;
}

void VISE_CALL on_hud(void*, const vise_draw_api_v1* draw)
{
    if (!draw || draw->size < offsetof(vise_draw_api_v1, destroy_canvas) + sizeof(draw->destroy_canvas))
        return;
    Screen& s = screen();
    s.drawn.store(::GetTickCount64());
    const float alpha = s.alpha.load();
    const ULONGLONG ticked = s.ticked.load();
    if (alpha <= 0.0f || ::GetTickCount64() - ticked > 300u) // no ticks: the game is paused or loading
        return;
    std::shared_ptr<const top2000::Panel> panel;
    {
        const std::lock_guard lock(s.mutex);
        panel = s.panel;
    }
    if (!panel)
        return;
    if (panel != s.painted) {
        const auto& cover = panel->details.cover;
        if (!cover.empty() && s.canvas == 0u)
            s.canvas = draw->create_canvas(draw->ctx, top2000::kCoverSize, top2000::kCoverSize);
        s.has_cover = !cover.empty() && s.canvas != 0u &&
                      draw->update_canvas(draw->ctx, s.canvas, cover.data(), cover.size(), top2000::kCoverSize * 4u) != 0;
        s.painted = panel;
    }
    (void)top2000::draw_panel(*draw, *panel, s.has_cover ? s.canvas : 0u, s.right.load(), alpha);
}

// True while there is something to show the panel on: VISE's overlay, or else a
// window of our own.
bool panel_runs(double dt)
{
    if (!g.settings.show_panel)
        return false;
    g.hud_wait -= dt;
    if (!g.hud_on && g.hud_wait <= 0.0) {
        g.hud_wait = kAddRetrySeconds;
        g.hud_on = g.host.register_hud(&on_hud, nullptr, &g.hud) == VISE_OK;
    }
    if (g.hud_on && hud_draws())
        return true;
    if (!g.window && g.tuned)
        g.window = std::make_unique<top2000::PanelWindow>(&window_view);
    if (!g.window || !g.window->ready())
        return false;
    if (!std::exchange(g.told_window, true))
        say(VISE_LOG_INFO, "VISE's overlay does not draw here; the song panel has its own window");
    return true;
}

std::optional<top2000::Place> place_of(const std::string& title)
{
    return g.chart && !title.empty() ? g.chart->find(title) : std::nullopt;
}

// Keeps the panel on the song being heard, and fades it in and out.
void run_panel(double dt)
{
    Screen& s = screen();
    s.ticked.store(::GetTickCount64());
    if (g.tuned && g.title_wait > 0.0) {
        if (const auto coming = place_of(g.player->next_title()))
            (void)g.chart->details(*coming); // so that the panel is complete at once
    }
    const std::string title = g.tuned && g.title_wait <= 0.0 ? g.player->title() : std::string{};
    const auto fade = static_cast<float>(dt / 0.3);
    if (title.empty() || title != g.panel_title) {
        // The old song goes first.
        s.alpha.store(std::max(0.0f, s.alpha.load() - fade));
        if (s.alpha.load() > 0.0f)
            return;
        g.panel_title = title;
        g.panel_age = 0.0;
        g.panel_shown = 0.0;
        g.panel_details.reset();
        const std::lock_guard lock(s.mutex);
        s.panel.reset();
        return;
    }
    const auto place = place_of(title);
    if (!place) {
        // The news, talk, or a song that is not in the list: no panel.
        s.alpha.store(std::max(0.0f, s.alpha.load() - fade));
        if (const auto next = place_of(g.player->next_title()))
            (void)g.chart->details(*next); // so that it is there when the song starts
        return;
    }
    g.panel_age += dt;
    bool changed = false;
    if (!g.panel_details) {
        g.panel_details = g.chart->details(*place);
        changed = g.panel_details != nullptr;
    } else if (const auto next = place_of(g.player->next_title()); next && next->now != place->now) {
        (void)g.chart->details(*next); // so that it is there when the song starts
    }
    if (!g.panel_details && g.panel_age < kDetailSeconds)
        return;
    if (g.panel_shown == 0.0 || changed) {
        auto panel = std::make_shared<top2000::Panel>();
        panel->station = g.settings.label;
        panel->song = top2000::split_song(title);
        if (g.settings.show_positions) {
            panel->place = place;
            if (g.panel_details)
                panel->details = *g.panel_details;
        } else if (g.panel_details) {
            panel->details.summary = g.panel_details->summary;
            panel->details.cover = g.panel_details->cover;
        }
        panel->details.summary = g.settings.show_descriptions ? top2000::clean_text(panel->details.summary) : "";
        const std::lock_guard lock(s.mutex);
        s.panel = std::move(panel);
    }
    g.panel_shown += dt;
    const bool on = g.settings.panel_seconds <= 0.0f || g.panel_shown < g.settings.panel_seconds;
    s.alpha.store(std::clamp(s.alpha.load() + (on ? fade : -fade), 0.0f, 1.0f));
}

// A line on screen. VISE_ERR_UNAVAILABLE: not at this moment.
vise_status_t show_notice(int kind, const std::string& text, double seconds)
{
    vise_gameui_api_v1 ui{};
    if (!game_ui(ui))
        return VISE_ERR_UNAVAILABLE;
    std::uint32_t id = 0u;
    return ui.notice_show(ui.ctx, kind, text.c_str(), "", 0u, static_cast<float>(seconds), nullptr, 0u, &id);
}

// Without the panel: the title in one of the game's own messages, and then, in
// parts, what the station's site tells about the song.
void run_notices(double dt)
{
    g.part_wait -= dt;
    if (!g.tuned || g.title_wait > 0.0)
        return;
    if (const std::string title = g.player->title(); !title.empty() && title != g.shown_title) {
        const auto place = place_of(title);
        std::string text = title;
        if (place && g.settings.show_positions)
            text = top2000::clean_title(title.substr(0u, 200u)) + " (" + top2000::describe(*place) + ")";
        const auto status = show_notice(VISE_GAMEUI_NOTICE_TOAST, text, 0.0);
        if (status == VISE_OK) {
            g.shown_title = title;
            g.place = place && g.settings.show_descriptions && place->now != g.described ? place : std::nullopt;
            g.parts.clear();
            g.part_wait = kTitleAfterSeconds;
        } else if (status == VISE_ERR_UNAVAILABLE) {
            g.title_wait = kAddRetrySeconds;
        } else {
            g.settings.show_titles = false;
            say(VISE_LOG_WARN,
                "the game does not take notices (status " + std::to_string(status) + "); titles are off");
        }
        return;
    }
    if (g.place) {
        if (const auto details = g.chart->details(*g.place)) {
            g.parts = top2000::notice_parts(details->summary);
            g.described = g.place->now;
            g.place.reset();
        }
    }
    if (g.parts.empty() || g.part_wait > 0.0)
        return;
    const auto status = show_notice(VISE_GAMEUI_NOTICE_TIP, g.parts.front(), kPartSeconds);
    if (status == VISE_ERR_UNAVAILABLE) {
        g.part_wait = kAddRetrySeconds;
    } else {
        g.parts.erase(g.parts.begin());
        g.part_wait = kPartSeconds;
    }
}

// Shows the song a moment after tuning in, and again whenever it changes.
void show_song(double dt)
{
    if (!g.settings.show_titles)
        return;
    g.title_wait -= dt;
    if (!g.tuned) {
        g.title_wait = kTitleAfterSeconds;
        g.shown_title.clear();
        g.place.reset();
        g.parts.clear();
    }
    if (panel_runs(dt)) {
        run_panel(dt);
        g.shown_title = g.panel_title; // no message about it when the panel stops
    } else {
        run_notices(dt);
    }
}

// The game's "local player radio" is off while the radio of the player's car
// plays, so that one is asked too.
bool radio_on(const vise::game::Audio& audio)
{
    if (audio.is_local_player_radio_on())
        return true;
    const vise::game::NativeInvoker game(g.host);
    const auto ped = game.call<vise::NativeHandle>(vise::natives::PLAYER::PLAYER_PED_ID);
    if (!ped.valid())
        return false;
    const auto car = game.call<vise::NativeHandle>(vise::natives::PED::GET_VEHICLE_PED_IS_USING, ped, false);
    return car.valid() && game.call<bool>(vise::natives::AUDIO::_GET_ENTITY_RADIO_IS_ON, car, false);
}

void VISE_CALL on_tick(void*, double dt)
{
    for (const auto& line : g.player->take_log())
        say(VISE_LOG_INFO, line);
    if (g.chart) {
        for (const auto& line : g.chart->take_log())
            say(VISE_LOG_INFO, line);
    }
    say_waiting();
    if (g.native) {
        top2000::native::tick();
        g.native_wait -= dt;
        if (g.native_wait <= 0.0) {
            const double step = g.named ? kAddRetrySeconds : kPollSeconds;
            g.native_wait = step;
            if (!native_step(step)) {
                say_waiting(); // why
                say(VISE_LOG_WARN, "no native station here; the broadcast plays over the game instead");
                g.native = false;
                g.player->play_outside_game();
            }
        }
        const std::string title = g.player->title();
        const auto place = g.settings.show_positions ? place_of(title) : std::nullopt; // the list may come later
        const std::string number = place ? "#" + std::to_string(place->now) + " " : "";
        if (number + title != g.wheel_song) {
            const auto song = top2000::split_song(title);
            top2000::native::song(number + song.title, song.artist);
            g.wheel_song = number + title;
        }
    }
    g.wait -= dt;
    if (g.wait <= 0.0 && !g.gave_up && (!g.native || g.on_wheel)) {
        const vise::game::Audio audio(g.host);
        if (g.station == 0u) {
            g.wait = kAddRetrySeconds;
            add_station(audio);
        } else {
            g.wait = kPollSeconds;
            g.tuned = audio.get_player_radio_station_hash() == g.station && radio_on(audio);
        }
    }
    g.player->update(g.tuned || (g.native && top2000::native::heard(1000u))); // other cars and shops count
    show_song(dt);
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    const vise::Host api(host);
    if (const auto status = api.check(); status != VISE_OK)
        return status;
    if (g.host)
        return VISE_ERR_ALREADY_REGISTERED;
    if (const auto status = vise::fill_info(info, "vise-top2000", "2.4.0", "VISE community"); status != VISE_OK)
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
        g.native = g.settings.native;
        broadcast().set_gain_db(g.settings.boost_db);
        g.player = std::make_unique<top2000::LivePlayer>(g.settings, broadcast());
        screen().right.store(g.settings.panel_right);
        if (g.settings.show_titles && (g.settings.show_positions || g.settings.show_descriptions))
            g.chart = std::make_unique<top2000::ChartClient>(g.settings.info_url);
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
    if (g.hud_on)
        (void)g.host.unregister_hud(g.hud);
    screen().alpha.store(0.0f);
    // The station stays on the wheel, silent, until the game restarts.
    g = Plugin{}; // joins the player's and the chart's threads
}
