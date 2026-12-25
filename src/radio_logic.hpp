// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Portable parts of the plugin: settings, station detection and the volume ramp.

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace top2000 {

struct Settings {
    std::string url = "https://icecast.omroep.nl/radio2-bb-mp3";
    std::string label = "NPO Radio 2 Top 2000";
    std::string tile = "top2000/tile.png"; // relative to the scripts folder; empty: no tile
    std::string info_url = "https://www.nporadio2.nl";
    bool show_positions = true;               // the song's place in the Top 2000
    bool show_descriptions = true;            // what the station's site tells about it
    bool native = true;                       // a station of the game itself; false: played over the game
    float boost_db = 6.0f;                    // native: the game plays its radio quietly
    float volume = 0.8f;                      // not native: 0..1
    bool always_connected = true;             // from the first time someone listens, so tuning in again is instant
    std::uint32_t linger_seconds = 120u;      // otherwise: stay connected this long after tuning away
    bool show_titles = true;
    bool show_panel = true;                   // the song in a panel; false: in the game's own messages
    float panel_seconds = 25.0f;              // 0: as long as the station is on
    bool panel_right = false;
};

inline std::string_view trim(std::string_view s) noexcept
{
    constexpr std::string_view blank = " \t\r\n";
    const auto first = s.find_first_not_of(blank);
    if (first == std::string_view::npos)
        return {};
    return s.substr(first, s.find_last_not_of(blank) - first + 1u);
}

// `key = value` lines; `;`, `#` and `[section]` lines are skipped. A value that
// does not parse leaves the default in place.
inline Settings parse_settings(std::string_view text)
{
    Settings out;
    if (text.starts_with("\xEF\xBB\xBF"))
        text.remove_prefix(3u);
    while (!text.empty()) {
        const auto end = text.find('\n');
        const std::string_view line = trim(text.substr(0u, end));
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1u);
        const auto equals = line.find('=');
        if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[' ||
            equals == std::string_view::npos)
            continue;
        const std::string_view key = trim(line.substr(0u, equals));
        const std::string_view value = trim(line.substr(equals + 1u));
        const auto number = [value](auto& target) {
            auto parsed = target;
            const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
            if (result.ec == std::errc{} && result.ptr == value.data() + value.size())
                target = parsed;
        };
        if (key == "url" && (value.starts_with("https://") || value.starts_with("http://")))
            out.url = value;
        else if (key == "label" && !value.empty() && value.size() <= 255u)
            out.label = value;
        else if (key == "tile")
            out.tile = value;
        else if (key == "info_url" && (value.starts_with("http://") || value.starts_with("https://")))
            out.info_url = value;
        else if (key == "show_panel" && (value == "true" || value == "false"))
            out.show_panel = value == "true";
        else if (key == "panel_seconds")
            number(out.panel_seconds);
        else if (key == "panel_side" && (value == "left" || value == "right"))
            out.panel_right = value == "right";
        else if (key == "show_positions" && (value == "true" || value == "false"))
            out.show_positions = value == "true";
        else if (key == "show_descriptions" && (value == "true" || value == "false"))
            out.show_descriptions = value == "true";
        else if (key == "native" && (value == "true" || value == "false"))
            out.native = value == "true";
        else if (key == "boost_db")
            number(out.boost_db);
        else if (key == "volume")
            number(out.volume);
        else if (key == "linger_seconds")
            number(out.linger_seconds);
        else if (key == "always_connected" && (value == "true" || value == "false"))
            out.always_connected = value == "true";
        else if (key == "show_titles" && (value == "true" || value == "false"))
            out.show_titles = value == "true";
    }
    out.volume = std::isfinite(out.volume) ? std::clamp(out.volume, 0.0f, 1.0f) : 0.8f;
    out.panel_seconds = std::isfinite(out.panel_seconds) ? std::clamp(out.panel_seconds, 0.0f, 600.0f) : 25.0f;
    out.boost_db = std::isfinite(out.boost_db) ? std::clamp(out.boost_db, -24.0f, 18.0f) : 6.0f;
    out.linger_seconds = std::min(out.linger_seconds, 3600u);
    return out;
}

// station_add gives no hash back, so the station is found as the one wheel
// entry that changed. 0 when none, or more than one, did.
inline std::uint32_t changed_station(std::span<const std::uint32_t> before,
                                     std::span<const std::uint32_t> after) noexcept
{
    if (before.size() != after.size())
        return 0u;
    std::uint32_t found = 0u;
    for (std::size_t i = 0; i < before.size(); ++i) {
        if (before[i] == after[i])
            continue;
        if (found != 0u)
            return 0u;
        found = after[i];
    }
    return found;
}

struct Song {
    std::string artist;
    std::string title;
};

// "Artist - Title", as the stream sends it. Without a dash it is all title.
inline Song split_song(const std::string& text)
{
    const auto dash = text.find(" - ");
    if (dash == std::string::npos)
        return {{}, text};
    return {std::string(trim(text.substr(0u, dash))), std::string(trim(text.substr(dash + 3u)))};
}

// Moves `current` towards `target` without clicks: full scale in fade_ms.
inline float ramp(float current, float target, float elapsed_ms, float fade_ms = 250.0f) noexcept
{
    const float step = elapsed_ms / fade_ms;
    return current < target ? std::min(target, current + step) : std::max(target, current - step);
}

} // namespace top2000
