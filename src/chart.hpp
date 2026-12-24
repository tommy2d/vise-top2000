// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The Top 2000 list and the song pages of nporadio2.nl.

#include "icy_stream.hpp"
#include "json.hpp"
#include "radio_logic.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace top2000 {

struct Place {
    int now = 0;
    int before = 0;    // last year; 0 when it was not in the list
    int year = 0;
    std::string page;    // paths on the site; empty when the song has none
    std::string history;
    std::string cover;   // address of a picture
};

// Letters and digits only, without accents, bracketed notes ("(Albumversie)")
// and small words, so that small differences in spelling do not matter.
inline std::string plain_name(std::string_view text)
{
    // U+00C0 to U+00FF
    static constexpr std::string_view letters = "aaaaaaaceeeeiiiidnooooo ouuuuypsaaaaaaaceeeeiiiidnooooo ouuuuypy";
    static constexpr std::string_view skipped[] = {"the", "and", "en", "ft", "feat", "featuring"};
    std::string out, word;
    int depth = 0;
    const auto end_word = [&] {
        if (std::ranges::find(skipped, word) == std::end(skipped))
            out += word;
        word.clear();
    };
    for (std::size_t i = 0; i < text.size(); ++i) {
        const auto c = static_cast<unsigned char>(text[i]);
        char letter = 0;
        if (c == '(' || c == ')')
            depth = std::max(0, depth + (c == '(' ? 1 : -1));
        else if (c >= 'A' && c <= 'Z')
            letter = static_cast<char>(c - 'A' + 'a');
        else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
            letter = static_cast<char>(c);
        else if (c == 0xC3u && i + 1u < text.size() && static_cast<unsigned char>(text[i + 1u]) >= 0x80u)
            letter = letters[static_cast<unsigned char>(text[++i]) & 0x3Fu];
        else if (c == '\'' || c == '.')
            continue; // Don't, R.E.M.
        if (letter == 0 || letter == ' ')
            end_word();
        else if (depth == 0)
            word += letter;
    }
    end_word();
    return out;
}

class Chart {
public:
    // From /api/charts/<edition>. False when it is not the list.
    bool read(std::string_view json, int year)
    {
        const auto parsed = JsonReader::read(json);
        if (!parsed)
            return false;
        for (const Json& entry : (*parsed)["positions"].items) {
            const Json& track = entry["track"];
            const Json& position = entry["position"];
            Song song{plain_name(track["artist"].text), plain_name(track["title"].text)};
            if (song.title.empty() || position["current"].number() <= 0)
                continue;
            const auto starting = [&track](std::string_view key, std::string_view start) {
                const std::string& text = track[key].text;
                return text.starts_with(start) ? text : std::string{};
            };
            songs_.emplace(song.title,
                           Listed{song.artist, Place{position["current"].number(), position["previous"].number(), year,
                                                     starting("detailUrl", "/"), starting("historyUrl", "/"),
                                                     starting("coverUrl", "http")}});
        }
        return !songs_.empty();
    }

    [[nodiscard]] std::size_t size() const noexcept { return songs_.size(); }

    // Null when the song is not in the list, or it is not clear which one it is.
    [[nodiscard]] const Place* find(const std::string& text) const
    {
        const Song song = split_song(text);
        const std::string artist = plain_name(song.artist), title = plain_name(song.title);
        if (artist.empty() || title.empty())
            return nullptr;
        const Place* close = nullptr;
        int count = 0;
        const auto [first, last] = songs_.equal_range(title);
        for (auto it = first; it != last; ++it) {
            const std::string& listed = it->second.artist;
            if (listed == artist)
                return &it->second.place;
            // One names a guest that the other leaves out.
            if (std::min(listed.size(), artist.size()) >= 3u && (listed.starts_with(artist) || artist.starts_with(listed))) {
                close = &it->second.place;
                ++count;
            }
        }
        return count == 1 ? close : nullptr;
    }

private:
    struct Listed {
        std::string artist;
        Place place;
    };
    std::multimap<std::string, Listed> songs_; // by title
};

// "101 omlaag": against last year. In Dutch, like the station.
inline std::string change(const Place& place)
{
    const std::string before = std::to_string(place.year - 1);
    if (place.before <= 0)
        return "niet in de lijst van " + before;
    if (place.before == place.now)
        return "gelijk aan " + before;
    return std::to_string(std::abs(place.now - place.before)) + (place.now < place.before ? " omhoog" : " omlaag") +
           " t.o.v. " + before;
}

// "#1647, 101 omlaag t.o.v. 2025"
inline std::string describe(const Place& place) { return "#" + std::to_string(place.now) + ", " + change(place); }

struct YearPlace {
    int year = 0;
    int place = 0;
};

// What the site knows about one song. Every part may be missing.
struct Details {
    std::string summary;
    int release = 0;                  // year
    std::vector<YearPlace> history;   // the years it was in the list, oldest first
    std::vector<std::uint8_t> cover;  // RGBA pixels
};

// "Hoogste: #31 in 2005 \xC2\xB7 28 keer in de lijst"
inline std::string record_line(const std::vector<YearPlace>& history)
{
    if (history.empty())
        return {};
    if (history.size() == 1u)
        return "Voor het eerst in de lijst";
    const YearPlace best = *std::ranges::min_element(history, {}, &YearPlace::place);
    return "Hoogste: #" + std::to_string(best.place) + " in " + std::to_string(best.year) + " \xC2\xB7 " +
           std::to_string(history.size()) + " keer in de lijst";
}

// The page data that nporadio2.nl puts in its HTML.
inline std::optional<Json> page_data(std::string_view html)
{
    const auto script = html.find("id=\"__NEXT_DATA__\"");
    const auto start = script == std::string_view::npos ? script : html.find('>', script);
    const auto end = start == std::string_view::npos ? start : html.find("</script>", start);
    return end == std::string_view::npos ? std::nullopt : JsonReader::read(html.substr(start + 1u, end - start - 1u));
}

// The number of the song on a history page; 0 when there is none.
inline int page_song_id(std::string_view html)
{
    const auto data = page_data(html);
    return data ? (*data)["props"]["pageProps"]["initialTrack"]["id"].number() : 0;
}

// From /api/statistics/positions/track/<id>. The site gives some songs the
// history of another one, so it only counts when it ends at `place`.
inline void read_history(std::string_view json, const Place& place, Details& out)
{
    const auto parsed = JsonReader::read(json);
    if (!parsed)
        return;
    std::vector<YearPlace> history;
    int release = 0;
    for (const Json& entry : parsed->items) {
        const YearPlace year{entry["name"].number(), entry["position"].number()};
        if (year.year < 1999 || year.place <= 0 || (!history.empty() && year.year <= history.back().year))
            continue;
        history.push_back(year);
        release = entry["release_year"].number();
    }
    if (history.empty() || history.back().year != place.year || history.back().place != place.now)
        return;
    out.history = std::move(history);
    out.release = release > 1000 && release <= place.year ? release : 0;
}

// What a song page tells about the song; empty when it tells nothing.
inline std::string page_summary(std::string_view html)
{
    const auto parsed = page_data(html);
    if (!parsed)
        return {};
    const std::string& raw = (*parsed)["props"]["pageProps"]["track"]["summary"].text;
    std::string out;
    bool tag = false;
    for (const char c : raw == "null" ? std::string{} : raw) {
        if (c == '<' || c == '>') {
            tag = c == '<';
            continue;
        }
        const char next = c == '\n' || c == '\t' ? ' ' : c;
        if (!tag && !(next == ' ' && (out.empty() || out.back() == ' ')))
            out += next;
    }
    for (const auto& [entity, plain] : {std::pair{"&nbsp;", " "}, {"&quot;", "\""}, {"&#39;", "'"}, {"&amp;", "&"}}) {
        for (std::size_t at = 0; (at = out.find(entity, at)) != std::string::npos; ++at)
            out.replace(at, std::string_view(entity).size(), plain);
    }
    return out;
}

// Pieces short enough for one notice, cut after a sentence where possible, or
// else between words.
inline std::vector<std::string> notice_parts(std::string_view text, std::size_t most = 240u)
{
    std::vector<std::string> parts;
    while (!text.empty()) {
        std::size_t cut = text.size();
        if (cut > most) {
            const auto sentence = text.substr(0u, most).rfind(". ");
            const auto word = text.substr(0u, most).rfind(' ');
            cut = sentence != std::string_view::npos && sentence > most / 3u ? sentence + 1u
                  : word != std::string_view::npos && word > 0u              ? word
                                                                              : most;
            while (cut > 1u && (static_cast<unsigned char>(text[cut]) & 0xC0u) == 0x80u)
                --cut; // whole characters
        }
        if (std::string part = clean_title(text.substr(0u, cut)); !part.empty())
            parts.push_back(std::move(part));
        text.remove_prefix(cut);
    }
    return parts;
}

} // namespace top2000
