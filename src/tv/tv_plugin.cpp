// SPDX-License-Identifier: GPL-3.0-or-later
// vise-top2000-tv.asi: the live video of NPO Radio 2 on the televisions in the
// game. A key in front of a television starts and stops it.
//
// How a television is woken up and given a picture follows ViceTV; see NOTICE.md.

#include "tv_screen.hpp"
#include "video_player.hpp"

#include "../radio_logic.hpp"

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

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using top2000::tv::TvScreen;
using top2000::tv::VideoPlayer;
namespace N = vise::natives;

constexpr std::uint64_t kTelevisions[] = { // the game's models, prop_am_tv_01a to 11a
    0x7B6178E02AEE5083u, 0x1B1AAAA8EC59CBB0u, 0x962977A7F240E27Au, 0x19215DB8D4AB6AAEu, 0xF382DB93570459FFu,
    0x3E75232CF60C981Fu, 0x43B64B295D4236E7u, 0x5379173911241AC2u, 0x5E8929157760868Eu, 0xD7D2BDD6378113FEu,
    0xEE565D7A35A64654u, 0xB7E81CB83D1F4CC7u, 0xA19E723408A2E419u, 0x9206695734D015F7u, 0x739C36B7E3ABD74Bu,
    0x420EB3A4618FF6F8u, 0x7591E9E29B7AEB4Au, 0x2EDB4C399C8BFAD6u, 0x672C237754F9D0FFu};
// Films of the game, to wake a television up with: one that is off takes no picture.
constexpr std::uint32_t kFilms[] = {0x7C212375u, 0x0233319Eu};
constexpr std::uint32_t kTelevisionTarget = 0x05D79562u;
constexpr int kTargetFormat = 0x1C; // as the game's own for its phone

constexpr float kReach = 6.0f;      // metres to the television when starting
constexpr float kFullSound = 3.0f;  // up to here it is as loud as it gets
constexpr float kNoSound = 20.0f;
constexpr float kTooFar = 35.0f;    // walking off this far turns it off
constexpr double kFilmSeconds = 2.5;
constexpr double kWakeSeconds = 0.3;
constexpr double kPictureSeconds = 45.0; // until the first picture, or it is given up

enum class Step { off, direct3d, film, waking, picture, on };

struct Plugin {
    vise::Host host{nullptr};
    vise_handle_t tick{};
    vise_handle_t key_handle{};
    bool has_key = false;
    std::uint32_t key = VK_F3;
    float volume = 0.8f;
    top2000::tv::PlayerSettings player_settings;

    Step step = Step::off;
    double in_step = 0.0;
    vise::NativeHandle tv{};
    int film = -1;
    int target = 0;
    unsigned copies_before = 0u;
    double bind_wait = 0.0;
    std::unique_ptr<VideoPlayer> player;
    std::thread closing; // a player that is going away
    bool was_down = false;
    ULONGLONG last_press = 0u;
};
Plugin g;
std::atomic<bool> pressed{false};

void say(vise_log_level_t level, const std::string& text) { g.host.log(level, "[top2000-tv] " + text); }

void notice(const std::string& text)
{
    using GetApi = int(VISE_CALL*)(void*, std::uint32_t);
    const HMODULE core = ::GetModuleHandleW(L"vise_core.dll");
    const auto get = core ? reinterpret_cast<GetApi>(reinterpret_cast<void*>(
                                ::GetProcAddress(core, "vise_core_get_gameui_api")))
                          : nullptr;
    vise_gameui_api_v1 api{};
    std::uint32_t id = 0u;
    if (get && get(&api, sizeof(api)) != 0 &&
        api.size >= offsetof(vise_gameui_api_v1, notice_show) + sizeof(api.notice_show) && api.notice_show)
        (void)api.notice_show(api.ctx, VISE_GAMEUI_NOTICE_TOAST, text.c_str(), "", 0u, 0.0f, nullptr, 0u, &id);
}

vise::game::NativeInvoker game() { return vise::game::NativeInvoker(g.host); }
bool exists(vise::NativeHandle entity)
{
    return entity.valid() && game().call<bool>(N::ENTITY::DOES_ENTITY_EXIST, entity);
}
vise::Vec3 place(vise::NativeHandle entity)
{
    return game().call<vise::Vec3>(N::ENTITY::GET_ENTITY_COORDS, entity, false);
}
float distance(const vise::Vec3& a, const vise::Vec3& b) { return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z); }

void to_step(Step step)
{
    g.step = step;
    g.in_step = 0.0;
}

void end_film()
{
    if (g.film < 0)
        return;
    if (exists(g.tv))
        game().call(N::GRAPHICS::_UPDATE_BINK_MOVIE_ON_ENTITY, g.tv, 0, -1);
    game().call(N::GRAPHICS::STOP_BINK_MOVIE, g.film);
    game().call(N::GRAPHICS::RELEASE_BINK_MOVIE, g.film);
    g.film = -1;
}

void close_player()
{
    if (!g.player)
        return;
    g.player->stop();
    for (const auto& line : g.player->take_log())
        say(VISE_LOG_INFO, line);
    // One after the other, and never on the game's thread: a download may take seconds to stop.
    g.closing = std::thread([before = std::move(g.closing), old = std::move(g.player)]() mutable {
        if (before.joinable())
            before.join();
        old.reset();
    });
}

void turn_off()
{
    if (g.step == Step::off)
        return;
    end_film();
    TvScreen::get().active(false);
    if (exists(g.tv)) {
        game().call(N::GRAPHICS::_REMOVE_PER_ENTITY_RENDER_TARGET, g.tv);
        game().call(N::ENTITY::_SET_ENTITY_APPEARANCE_VISIBLE, g.tv, false);
    }
    close_player();
    g.tv = {};
    to_step(Step::off);
}

void give_up(const std::string& why, const std::string& shown)
{
    say(VISE_LOG_WARN, why + ". " + TvScreen::get().status());
    notice(shown);
    turn_off();
}

void bind_target()
{
    game().call(N::ENTITY::_SET_ENTITY_APPEARANCE_VISIBLE, g.tv, true);
    game().call(N::GRAPHICS::_UPDATE_RENDER_TARGET_ON_ENTITY, g.tv, 0, g.target);
}

struct Seen {
    std::uint64_t model;
    vise::NativeHandle entity;
    int rays;
};
// What the camera looks at. The game's search for the closest object passes over
// some televisions, such as 5E8929157760868E in the first house; this finds them.
std::vector<Seen> look_around(vise::NativeHandle me, const vise::Vec3& here)
{
    constexpr int kAcross = 4, kUp = 3; // to each side, 3 degrees apart
    constexpr float kApart = 0.052f, kFrom = 1.25f, kTo = 15.0f;
    const auto from = game().call<vise::Vec3>(N::CAMERA::GET_GAMEPLAY_CAM_COORD);
    const auto turned = game().call<vise::Vec3>(N::CAMERA::GET_GAMEPLAY_CAM_ROT, 2); // radians
    if (!std::isfinite(from.x + from.y + from.z + turned.x + turned.z))
        return {};
    const vise::game::World world(game());
    std::vector<Seen> seen;
    int bare = 0; // walls and the like, which are no entity
    char text[200];
    for (int up = -kUp; up <= kUp; ++up) {
        for (int across = -kAcross; across <= kAcross; ++across) {
            const float pitch = turned.x + static_cast<float>(up) * kApart;
            const float yaw = turned.z + static_cast<float>(across) * kApart;
            const vise::Vec3 way{-std::sin(yaw) * std::cos(pitch), std::cos(yaw) * std::cos(pitch), std::sin(pitch)};
            const auto at = [&](float reach) {
                return vise::Vec3{from.x + way.x * reach, from.y + way.y * reach, from.z + way.z * reach};
            };
            const auto hit = world.raycast(at(kFrom), at(kTo), -1, me);
            if (!hit || !hit->hit)
                continue;
            const bool thing = exists(hit->entity);
            if (up == 0 && across == 0) {
                std::snprintf(text, sizeof(text), "straight ahead: %s at %.1f m",
                              thing ? "an entity" : "the world itself", static_cast<double>(distance(hit->coords, here)));
                say(VISE_LOG_INFO, text);
            }
            if (!thing) {
                ++bare;
                continue;
            }
            const auto same = std::find_if(seen.begin(), seen.end(), [&](const Seen& it) {
                return it.entity.lo == hit->entity.lo && it.entity.hi == hit->entity.hi;
            });
            if (same != seen.end())
                ++same->rays;
            else
                seen.push_back({game().call<std::uint64_t>(N::ENTITY::GET_ENTITY_MODEL, hit->entity), hit->entity, 1});
        }
    }
    std::snprintf(text, sizeof(text), "in view: %zu things, and the world itself %d times; you are at %.1f %.1f %.1f",
                  seen.size(), bare, static_cast<double>(here.x), static_cast<double>(here.y),
                  static_cast<double>(here.z));
    say(VISE_LOG_INFO, text);
    for (const Seen& it : seen) {
        std::snprintf(text, sizeof(text), "in view: model %016llX, %s, %.1f m, %d rays",
                      static_cast<unsigned long long>(it.model),
                      game().call<bool>(N::ENTITY::IS_ENTITY_AN_OBJECT, it.entity) ? "object" : "no object",
                      static_cast<double>(distance(place(it.entity), here)), it.rays);
        say(VISE_LOG_INFO, text);
    }
    return seen;
}

void turn_on()
{
    const auto me = game().call<vise::NativeHandle>(N::PLAYER::PLAYER_PED_ID);
    if (!exists(me))
        return;
    const vise::Vec3 here = place(me);
    float nearest = kReach;
    std::uint64_t model = 0u;
    for (const std::uint64_t it : kTelevisions) {
        const auto found =
            game().call<vise::NativeHandle>(N::OBJECT::GET_CLOSEST_OBJECT_OF_TYPE, here, kReach, it, false, false, false);
        if (!exists(found))
            continue;
        if (const float gap = distance(place(found), here); gap < nearest) {
            nearest = gap;
            g.tv = found;
            model = it;
        }
    }
    if (model == 0u) {
        for (const Seen& it : look_around(me, here)) {
            const float gap = distance(place(it.entity), here);
            if (gap < nearest && std::find(std::begin(kTelevisions), std::end(kTelevisions), it.model) != std::end(kTelevisions)) {
                nearest = gap;
                g.tv = it.entity;
                model = it.model;
            }
        }
    }
    if (model == 0u) {
        say(VISE_LOG_INFO, "no television within reach");
        notice("Top 2000: geen bekende televisie in de buurt");
        return;
    }
    char text[96];
    std::snprintf(text, sizeof(text), "television %016llX at %.1f m", static_cast<unsigned long long>(model),
                  static_cast<double>(nearest));
    say(VISE_LOG_INFO, text);
    notice("Top 2000: de televisie gaat aan");
    TvScreen::get().start();
    g.player = std::make_unique<VideoPlayer>(
        g.player_settings, [](const top2000::tv::Frame& frame) { TvScreen::get().feed(frame); });
    to_step(Step::direct3d);
}

// The film only has to run for a moment; then the television takes our picture.
void start_film()
{
    g.film = -1;
    for (const std::uint32_t film : kFilms) {
        const auto id = game().try_call<std::int32_t>(N::GRAPHICS::_SET_BINK_MOVIE_FROM_HASH, film);
        if (id && *id >= 0) {
            g.film = *id;
            break;
        }
    }
    if (g.film < 0)
        say(VISE_LOG_WARN, "the game gives no film to wake the television with; trying without");
    to_step(g.film < 0 ? Step::waking : Step::film);
}
void play_film()
{
    const auto play = game();
    play.call(N::GRAPHICS::SET_BINK_MOVIE_VOLUME, g.film, 0.0f);
    play.call(N::GRAPHICS::_UPDATE_BINK_MOVIE_ON_ENTITY, g.tv, 0, g.film);
    play.call(N::GRAPHICS::_ATTACH_BINK_MOVIE_TO_ENTITY, g.film, g.tv);
    play.call(N::ENTITY::_SET_ENTITY_APPEARANCE_VISIBLE, g.tv, true);
    play.call(N::GRAPHICS::_ATTACH_BINK_MOVIE_TO_ENTITY_RENDER_TARGET, g.film, g.tv, kTelevisionTarget);
    play.call(N::GRAPHICS::PLAY_BINK_MOVIE, g.film);
    play.call(N::GRAPHICS::SET_BINK_MOVIE_VOLUME, g.film, 0.0f);
}

void show_target()
{
    TvScreen& screen = TvScreen::get();
    screen.active(true); // before the game makes it
    if (g.target <= 0) {
        g.target = game().call<std::int32_t>(N::GRAPHICS::_ALLOCATE_RENDER_TARGET, top2000::tv::kTargetWidth,
                                             top2000::tv::kTargetHeight, kTargetFormat, false);
        say(VISE_LOG_INFO, "render target " + std::to_string(g.target));
        if (g.target <= 0) {
            give_up("the game gives no render target", "Top 2000: het beeld wil hier niet");
            return;
        }
    }
    bind_target();
    g.copies_before = screen.copies();
    g.bind_wait = 1.0;
    to_step(Step::picture);
}

void run(double dt)
{
    TvScreen& screen = TvScreen::get();
    if (g.step == Step::off)
        return;
    g.in_step += dt;
    const auto me = game().call<vise::NativeHandle>(N::PLAYER::PLAYER_PED_ID);
    const float gap = exists(g.tv) && exists(me) ? distance(place(g.tv), place(me)) : kTooFar;
    if (gap >= kTooFar) {
        say(VISE_LOG_INFO, "too far from the television, or it is gone; off");
        turn_off();
        return;
    }
    const float near_by = 1.0f - std::clamp((gap - kFullSound) / (kNoSound - kFullSound), 0.0f, 1.0f);
    g.player->volume(g.volume * near_by * near_by);

    switch (g.step) {
    case Step::direct3d:
        if (screen.failed())
            give_up("no picture possible", "Top 2000: het beeld wil hier niet");
        else if (screen.ready())
            start_film();
        else if (g.in_step > 15.0)
            give_up("Direct3D does not answer", "Top 2000: het beeld wil hier niet");
        break;
    case Step::film:
        if (game().call<std::int32_t>(N::GRAPHICS::_GET_BINK_MOVIE_LOAD_STATE, g.film) == 2) {
            play_film();
            to_step(Step::waking);
        } else if (g.in_step > kFilmSeconds) {
            say(VISE_LOG_WARN, "the film to wake the television with does not load; trying without");
            end_film();
            to_step(Step::waking);
        }
        break;
    case Step::waking:
        if (g.in_step >= kWakeSeconds) {
            end_film();
            show_target();
        }
        break;
    case Step::picture:
        g.bind_wait -= dt;
        if (screen.copies() - g.copies_before >= 10u) {
            say(VISE_LOG_INFO, "the picture goes to the television. " + screen.status());
            to_step(Step::on);
        } else if (g.in_step > kPictureSeconds) {
            give_up(g.player->playing() ? "the video plays, but the picture does not reach the game"
                                        : "the video did not start",
                    "Top 2000: het beeld wil hier niet");
        } else if (g.bind_wait <= 0.0) {
            g.bind_wait = 2.0;
            bind_target(); // the object may have been loaded again
        }
        break;
    case Step::on:
    case Step::off: break;
    }
}

bool key_pressed()
{
    // VISE tells about keys, but only while its overlay runs, and it does not say
    // when that is off, as with frame generation. So Windows is asked as well.
    DWORD process = 0u;
    ::GetWindowThreadProcessId(::GetForegroundWindow(), &process);
    const bool down =
        process == ::GetCurrentProcessId() && (::GetAsyncKeyState(static_cast<int>(g.key)) & 0x8000) != 0;
    const bool went_down = down && !std::exchange(g.was_down, down);
    g.was_down = down;
    const bool told = pressed.exchange(false);
    const ULONGLONG now = ::GetTickCount64();
    if ((!told && !went_down) || now - g.last_press < 200u) // both tell about the same press
        return false;
    g.last_press = now;
    return true;
}
void VISE_CALL on_key(void*, std::uint32_t key, std::int32_t down, std::uint32_t modifiers)
{
    if (down != 0 && key == g.key && (modifiers & VISE_KEY_MOD_REPEAT) == 0u)
        pressed = true;
}

void VISE_CALL on_tick(void*, double dt)
{
    try {
        if (g.player) {
            for (const auto& line : g.player->take_log())
                say(VISE_LOG_INFO, line);
        }
        for (const auto& line : TvScreen::get().take_log())
            say(VISE_LOG_INFO, line);
        if (key_pressed()) {
            if (g.step == Step::off) {
                turn_on();
            } else {
                say(VISE_LOG_INFO, "off. " + TvScreen::get().status());
                turn_off();
            }
        }
        run(dt);
    } catch (...) {
        turn_off();
    }
}

std::string settings_text()
{
    HMODULE self = nullptr;
    ::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCWSTR>(reinterpret_cast<void*>(&settings_text)), &self);
    std::wstring path(32768u, L'\0');
    path.resize(::GetModuleFileNameW(self, path.data(), static_cast<DWORD>(path.size())));
    std::ifstream file(std::filesystem::path(path).replace_extension(L".ini"), std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}
void read_settings(const std::string& text)
{
    top2000::tv::each_line(text, [](std::string_view line) {
        const auto equals = line.find('=');
        if (line[0] == ';' || equals == std::string_view::npos)
            return;
        const auto name = top2000::trim(line.substr(0u, equals));
        const auto value = top2000::trim(line.substr(equals + 1u));
        const bool address = value.starts_with("https://") || value.starts_with("http://");
        if (name == "key" && value.size() >= 2u && (value[0] == 'F' || value[0] == 'f')) {
            if (const int n = top2000::tv::number<int>(value.substr(1u)); n >= 1 && n <= 12)
                g.key = VK_F1 + static_cast<std::uint32_t>(n) - 1u;
        } else if (name == "quality") {
            g.player_settings.quality = std::clamp(top2000::tv::number<int>(value, 720), 360, 1080);
        } else if (name == "volume") {
            const float v = top2000::tv::number<float>(value, 0.8f);
            g.volume = std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.8f;
        } else if (name == "stream" && address) {
            g.player_settings.stream = value;
        } else if (name == "info_url" && address) {
            g.player_settings.info_url = value;
        }
    });
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    const vise::Host api(host);
    if (const auto status = api.check(); status != VISE_OK)
        return status;
    if (g.host)
        return VISE_ERR_ALREADY_REGISTERED;
    if (const auto status = vise::fill_info(info, "vise-top2000-tv", "0.1.0", "VISE community"); status != VISE_OK)
        return status;
    if (!api.has_natives())
        return VISE_OK;
    try {
        g.host = api;
        read_settings(settings_text());
        g.has_key = api.register_key(&on_key, nullptr, &g.key_handle) == VISE_OK;
        const auto status = api.register_tick(&on_tick, nullptr, &g.tick);
        if (status != VISE_OK) {
            if (g.has_key)
                (void)api.unregister_key(g.key_handle);
            g = Plugin{};
            return status;
        }
        say(VISE_LOG_INFO, "test version 0.1.0; F" + std::to_string(g.key - VK_F1 + 1u) + " turns a television on and off");
        return VISE_OK;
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
    if (g.has_key)
        (void)g.host.unregister_key(g.key_handle);
    TvScreen::get().active(false);
    close_player();
    if (g.closing.joinable())
        g.closing.join();
    g = Plugin{};
}
