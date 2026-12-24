// SPDX-License-Identifier: GPL-3.0-or-later
#include "panel.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <utility>

namespace top2000 {
namespace {

using Color = std::array<float, 3>;
constexpr Color kBack{0.09f, 0.085f, 0.145f}, kRed{0.90f, 0.13f, 0.16f}, kWhite{1.0f, 1.0f, 1.0f},
    kGrey{0.72f, 0.72f, 0.76f}, kGreen{0.38f, 0.85f, 0.50f}, kFallen{1.0f, 0.47f, 0.45f}, kFaint{0.34f, 0.33f, 0.42f};
constexpr std::size_t kMostLines = 9u;

struct Pen {
    const vise_draw_api_v1& api;
    float alpha;

    void box(float x, float y, float w, float h, const Color& c, float a = 1.0f) const
    {
        api.draw_rect(api.ctx, x, y, w, h, c[0], c[1], c[2], a * alpha, 0.0f);
    }
    void line(float x1, float y1, float x2, float y2, const Color& c, float thick) const
    {
        api.draw_line(api.ctx, x1, y1, x2, y2, c[0], c[1], c[2], alpha, thick);
    }
    void text(float x, float y, const std::string& s, float size, int weight, const Color& c,
              int align = VISE_TEXT_ALIGN_LEFT) const
    {
        api.draw_text_px(api.ctx, x, y, {s.data(), s.size()}, size, weight, c[0], c[1], c[2], alpha, align);
    }
    [[nodiscard]] float width(const std::string& s, float size, int weight) const
    {
        float w = 0.0f, h = 0.0f;
        api.measure_text_px(api.ctx, {s.data(), s.size()}, size, weight, &w, &h);
        return w;
    }
};

// Words over lines of at most `room` pixels; the last line ends in "..." when
// there is more.
std::vector<std::string> wrap(const Pen& pen, const std::string& text, float room, float size, int weight,
                              std::size_t most)
{
    std::vector<std::string> lines;
    std::string line;
    for (std::size_t at = 0; at < text.size();) {
        const auto end = std::min(text.find(' ', at), text.size());
        const std::string word = text.substr(at, end - at);
        at = end + 1u;
        if (word.empty())
            continue;
        const std::string longer = line.empty() ? word : line + " " + word;
        if (line.empty() || pen.width(longer, size, weight) <= room) {
            line = longer;
            continue;
        }
        if (lines.size() + 1u == most) {
            lines.push_back(line + "...");
            return lines;
        }
        lines.push_back(std::exchange(line, word));
    }
    if (!line.empty())
        lines.push_back(line);
    return lines;
}

// The song's places through the years, first place at the top. Years without
// the song leave a gap.
void draw_history(const Pen& pen, const std::vector<YearPlace>& history, float x, float y, float w, float h, float u)
{
    const int first = history.front().year, last = history.back().year;
    const auto [best, worst] = std::ranges::minmax(history, {}, &YearPlace::place);
    const float years = static_cast<float>(std::max(1, last - first));
    const float places = static_cast<float>(std::max(1, worst.place - best.place));
    const auto across = [&](const YearPlace& p) { return x + w * static_cast<float>(p.year - first) / years; };
    const auto down = [&](const YearPlace& p) {
        return worst.place == best.place ? y + h * 0.5f : y + h * static_cast<float>(p.place - best.place) / places;
    };
    pen.box(x, y + h + 5.0f * u, w, std::max(1.0f, u), kFaint);
    for (std::size_t i = 0; i < history.size(); ++i) {
        const float px = across(history[i]), py = down(history[i]);
        if (i > 0u && history[i - 1u].year + 1 == history[i].year)
            pen.line(across(history[i - 1u]), down(history[i - 1u]), px, py, kRed, 2.0f * u);
        const float dot = (i + 1u == history.size() ? 7.0f : 3.0f) * u;
        pen.box(px - dot * 0.5f, py - dot * 0.5f, dot, dot, i + 1u == history.size() ? kWhite : kRed);
    }
    pen.text(x, y + h + 9.0f * u, std::to_string(first), 13.0f * u, VISE_TEXT_WEIGHT_REGULAR, kGrey);
    pen.text(x + w, y + h + 9.0f * u, std::to_string(last), 13.0f * u, VISE_TEXT_WEIGHT_REGULAR, kGrey,
             VISE_TEXT_ALIGN_RIGHT);
}

} // namespace

float draw_panel(const vise_draw_api_v1& draw, const Panel& panel, std::uint32_t canvas, bool right, float alpha)
{
    const float u = std::max(0.5f, std::min(draw.viewport_height / 1080.0f, draw.viewport_width / 1280.0f));
    const Pen pen{draw, alpha};
    const float pad = 18.0f * u, w = 400.0f * u, room = w - 2.0f * pad;
    const float cover = canvas != 0u ? 84.0f * u : 0.0f;
    const float beside = cover > 0.0f ? cover + 14.0f * u : 0.0f;
    const auto& place = panel.place;
    const auto& history = panel.details.history;
    const bool graph = history.size() >= 2u && history.front().year < history.back().year;
    const auto title = wrap(pen, panel.song.title, room - beside, 21.0f * u, VISE_TEXT_WEIGHT_BOLD, 2u);
    std::string by = panel.song.artist;
    if (panel.details.release > 0)
        by += (by.empty() ? "" : " \xC2\xB7 ") + std::to_string(panel.details.release);
    const auto artist = wrap(pen, by, room - beside, 16.0f * u, VISE_TEXT_WEIGHT_REGULAR, 2u);
    const auto story = wrap(pen, panel.details.summary, room, 15.0f * u, VISE_TEXT_WEIGHT_REGULAR, kMostLines);
    const auto lines = [](const auto& text, float height) { return static_cast<float>(text.size()) * height; };

    // Heights first: the panel grows up from a fixed bottom, clear of the radar.
    const float head = pad + 16.0f * u + 9.0f * u + 2.0f * u + 12.0f * u;
    const float song = std::max(cover, (place ? 44.0f * u : 0.0f) + lines(title, 26.0f * u) + lines(artist, 21.0f * u));
    const float record = history.empty() ? 0.0f : 30.0f * u;
    const float chart = graph ? 84.0f * u : 0.0f;
    const float tale = story.empty() ? 0.0f : 10.0f * u + lines(story, 20.0f * u);
    const float h = head + song + record + chart + tale + pad;
    const float x = right ? draw.viewport_width * 0.9835f - w : draw.viewport_width * 0.0165f;
    const float bottom = std::max(draw.viewport_height * 0.695f, h + 12.0f * u);
    float y = bottom - h;

    pen.box(x, y, w, h, kBack, 0.86f);
    pen.text(x + pad, y + pad - 3.0f * u, panel.station, 15.0f * u, VISE_TEXT_WEIGHT_BOLD, kWhite);
    pen.box(x + pad, y + pad + 23.0f * u, room, 2.0f * u, kRed);
    y += head;
    if (cover > 0.0f)
        draw.draw_canvas(draw.ctx, canvas, x + pad, y, cover, cover, 1.0f, 1.0f, 1.0f, alpha);
    float line = y;
    const float left = x + pad + beside;
    if (place) {
        const std::string now = "#" + std::to_string(place->now);
        pen.text(left, line - 7.0f * u, now, 38.0f * u, VISE_TEXT_WEIGHT_BOLD, kWhite);
        const int up = place->before - place->now;
        pen.text(left + pen.width(now, 38.0f * u, VISE_TEXT_WEIGHT_BOLD) + 12.0f * u, line + 12.0f * u, change(*place),
                 15.0f * u, VISE_TEXT_WEIGHT_SEMIBOLD,
                 place->before <= 0 || up == 0 ? kGrey : up > 0 ? kGreen : kFallen);
        line += 44.0f * u;
    }
    for (const auto& part : title) {
        pen.text(left, line, part, 21.0f * u, VISE_TEXT_WEIGHT_BOLD, kWhite);
        line += 26.0f * u;
    }
    for (const auto& part : artist) {
        pen.text(left, line, part, 16.0f * u, VISE_TEXT_WEIGHT_REGULAR, kGrey);
        line += 21.0f * u;
    }
    y += song;
    if (!history.empty())
        pen.text(x + pad, y + 10.0f * u, record_line(history), 15.0f * u, VISE_TEXT_WEIGHT_SEMIBOLD, kWhite);
    y += record;
    if (graph)
        draw_history(pen, history, x + pad + 4.0f * u, y + 12.0f * u, room - 8.0f * u, 42.0f * u, u);
    y += chart + 10.0f * u;
    for (const auto& part : story) {
        pen.text(x + pad, y, part, 15.0f * u, VISE_TEXT_WEIGHT_REGULAR, kWhite);
        y += 20.0f * u;
    }
    return h;
}

} // namespace top2000
