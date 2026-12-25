// SPDX-License-Identifier: GPL-3.0-or-later
// Runs the built .asi through a listening session against tests/fake_core.cpp.
// Usage: top2000_drive <vise-top2000.asi> [other-version] [no-overlay] [window]
// (vise_core.dll beside this exe). other-version: a game the native station
// does not know, so the plugin has to fall back. window: no overlay, but a game
// window for the panel to go over; the panel is saved as panel.bmp.
#include "fake_game.hpp"

#include <vise.h>
#include <vise_natives.hpp>

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

namespace {
std::uint32_t* wheel = nullptr;
std::uint32_t tuned = 0u; // 0: radio off
vise_tick_fn tick = nullptr;
void* tick_user = nullptr;
ULONGLONG start = 0u;
int connected = 0; // times the stream started

void VISE_CALL log_line(void*, vise_log_level_t, vise_str_view_t m)
{
    connected += std::string_view(m.data, m.len).starts_with("[top2000] live:");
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
        c->returns[0] = 0u; // as in the game, also with the car's radio on
    else if (hash == vise::natives::PLAYER::PLAYER_PED_ID || hash == vise::natives::PED::GET_VEHICLE_PED_IS_USING) {
        c->return_count = 2u;
        c->returns[0] = hash == vise::natives::PLAYER::PLAYER_PED_ID ? 7u : c->args[0] == 7u ? 8u : 0u;
        c->returns[1] = 0u;
    } else if (hash == A::_GET_ENTITY_RADIO_IS_ON)
        c->returns[0] = c->args[0] == 8u && tuned != 0u;
    else if (hash == A::_GET_PLAYER_RADIO_STATION_HASH)
        c->returns[0] = tuned;
    else if (hash == vise::natives::HUD::DOES_TEXT_LABEL_EXIST)
        c->returns[0] = fake_game::label_exists(static_cast<std::uint32_t>(c->args[0]));
    else
        return VISE_ERR_NOT_FOUND;
    return VISE_OK;
}
// The overlay: a thread that draws, and reports what is on screen when that changes.
std::mutex hud_mutex;
vise_hud_fn hud = nullptr; // under hud_mutex
std::string seen;
float alpha = 0.0f;
bool overlay = true;

vise_status_t VISE_CALL register_hud(void*, vise_hud_fn fn, void*, vise_handle_t* out)
{
    if (!overlay)
        return VISE_ERR_NOT_SUPPORTED;
    const std::lock_guard lock(hud_mutex);
    hud = fn;
    *out = {2u, 1u};
    return VISE_OK;
}
vise_status_t VISE_CALL unregister_hud(void*, vise_handle_t)
{
    const std::lock_guard lock(hud_mutex);
    hud = nullptr;
    return VISE_OK;
}
vise_draw_api_v1 draw_api()
{
    vise_draw_api_v1 d{};
    d.size = sizeof(d);
    d.viewport_width = 1920.0f;
    d.viewport_height = 1080.0f;
    d.draw_rect = [](void*, float, float, float, float, float, float, float, float a, float) { alpha = std::max(alpha, a); };
    d.draw_line = [](void*, float, float, float, float, float, float, float, float, float) {};
    d.draw_text_px = [](void*, float, float, vise_str_view_t t, float, int32_t, float, float, float, float, int32_t) {
        seen.append(t.data, t.len) += " | ";
    };
    d.measure_text_px = [](void*, vise_str_view_t t, float size, int32_t, float* w, float* h) {
        *w = static_cast<float>(t.len) * size * 0.5f;
        *h = size;
    };
    d.create_canvas = [](void*, uint32_t, uint32_t) -> uint32_t { return 5u; };
    d.update_canvas = [](void*, uint32_t, const uint8_t* p, size_t n, uint32_t) -> int32_t {
        const auto* mid = p + n / 2u;
        std::printf("overlay: cover of %u bytes, middle %u,%u,%u,%u\n", static_cast<unsigned>(n), mid[0], mid[1], mid[2], mid[3]);
        return 1;
    };
    d.draw_canvas = [](void*, uint32_t, float, float, float, float, float, float, float, float) -> int32_t {
        seen += "[cover] ";
        return 1;
    };
    return d;
}
void overlay_thread()
{
    const auto draw = draw_api();
    std::string before;
    for (;; ::Sleep(16u)) {
        const std::lock_guard lock(hud_mutex);
        seen.clear();
        alpha = 0.0f;
        if (hud)
            hud(nullptr, &draw);
        if (seen != before) {
            std::printf("%6llu ms  overlay: %s\n", ::GetTickCount64() - start, seen.empty() ? "(nothing)" : seen.c_str());
            std::fflush(stdout);
            before = seen;
        }
    }
}
// A game window, and a report on the panel's own window over it.
HWND game_window = nullptr;
void open_game_window()
{
    ::SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2); // real pixels, as the plugin has them
    std::thread([] {
        game_window = ::CreateWindowExW(0u, L"STATIC", L"Top 2000 test", WS_POPUP | WS_VISIBLE | WS_DISABLED, 40, 40, 1920, 1080,
                                        nullptr, nullptr, nullptr, nullptr);
        ::SetWindowPos(game_window, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE); // out of the way
        for (MSG m{}; ::GetMessageW(&m, nullptr, 0u, 0u) > 0;)
            ::DispatchMessageW(&m);
    }).detach();
}
void save_bmp(HWND window, int w, int h)
{
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), w, h, 1, 32, BI_RGB, static_cast<DWORD>(w * h * 4), 0, 0, 0, 0};
    void* bits = nullptr;
    const HDC dc = ::CreateCompatibleDC(nullptr);
    const HBITMAP bitmap = ::CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0u);
    ::SelectObject(dc, bitmap);
    ::PrintWindow(window, dc, 2u); // PW_RENDERFULLCONTENT
    ::GdiFlush();
    if (std::FILE* const f = std::fopen("panel.bmp", "wb")) {
        BITMAPFILEHEADER head{0x4D42, 0, 0, 0, sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER)};
        head.bfSize = head.bfOffBits + info.bmiHeader.biSizeImage;
        std::fwrite(&head, sizeof(head), 1u, f);
        std::fwrite(&info.bmiHeader, sizeof(info.bmiHeader), 1u, f);
        std::fwrite(bits, 1u, info.bmiHeader.biSizeImage, f);
        std::fclose(f);
    }
    ::DeleteDC(dc);
    ::DeleteObject(bitmap);
}
void report_panel(bool save = false)
{
    if (!game_window)
        return;
    HWND panel = nullptr; // of this process: another run may have one too
    for (DWORD process = 0u; process != ::GetCurrentProcessId();) {
        panel = ::FindWindowExW(nullptr, panel, L"vise_top2000_panel", nullptr);
        if (!panel)
            break;
        ::GetWindowThreadProcessId(panel, &process);
    }
    RECT r{};
    if (!panel || !::IsWindowVisible(panel) || !::GetWindowRect(panel, &r)) {
        std::puts("panel window: hidden");
    } else {
        bool above = false;
        for (HWND it = game_window; it && !above; it = ::GetWindow(it, GW_HWNDPREV))
            above = it == panel;
        std::printf("panel window: %ldx%ld at %ld,%ld in the game, %s it, %s\n", r.right - r.left, r.bottom - r.top, r.left - 40,
                    r.top - 40, above ? "above" : "BELOW", ::GetForegroundWindow() == panel ? "TOOK THE FOCUS" : "no focus");
        if (save)
            save_bmp(panel, r.right - r.left, r.bottom - r.top);
    }
    std::fflush(stdout);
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
    report_panel(std::strcmp(what, "Top 2000") == 0);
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
    bool other = false;
    for (int i = 2; i < argc; ++i) {
        other |= std::strcmp(argv[i], "other-version") == 0;
        overlay &= std::strcmp(argv[i], "no-overlay") != 0 && std::strcmp(argv[i], "window") != 0;
        if (std::strcmp(argv[i], "window") == 0)
            open_game_window();
    }
    fake_game::start(other);
    std::thread(&overlay_thread).detach();

    vise_host_api_v1 host{};
    host.size = sizeof(host);
    host.abi_major = VISE_ABI_MAJOR;
    host.abi_minor = VISE_ABI_MINOR;
    host.log = &log_line;
    host.register_tick = &register_tick;
    host.unregister_tick = &unregister_tick;
    host.register_hud = &register_hud;
    host.unregister_hud = &unregister_hud;
    host.query_capability = &capability;
    host.invoke_native = &native;
    vise_plugin_info_v1 info{};
    info.size = sizeof(info);
    if (init(&host, &info) != VISE_OK || !tick)
        return std::puts("init failed"), 1;

    phase("loading, radio off", 0u, 7.0);
    phase("stock station", 1005u, 1.0);
    const bool early = connected != 0; // it has to wait for the first listener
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
    std::printf("the stream started %d times%s\n", connected, early ? ", TOO EARLY" : "");
    std::fflush(stdout);
    ::ExitProcess(early || connected == 0 ? 1u : 0u);
}
