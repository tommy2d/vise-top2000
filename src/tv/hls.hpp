// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The parts of HLS that the live video of NPO Radio 2 uses: playlists, H.264
// in MPEG transport streams, and AAC with ADTS headers.

#include <array>
#include <charconv>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace top2000::tv {

using Bytes = std::span<const std::uint8_t>;

inline std::string absolute_url(std::string_view base, std::string_view link)
{
    if (link.find("://") != std::string_view::npos)
        return std::string(link);
    base = base.substr(0u, base.find_first_of("?#")); // the query may hold slashes
    const auto host = base.find("://");
    const auto root = host == std::string_view::npos ? host : base.find('/', host + 3u);
    if (link.starts_with('/'))
        return std::string(base.substr(0u, root)) + std::string(link);
    if (root == std::string_view::npos)
        return std::string(base) + "/" + std::string(link);
    return std::string(base.substr(0u, base.rfind('/') + 1u)) + std::string(link);
}

template <class Fn>
void each_line(std::string_view text, Fn&& fn)
{
    while (!text.empty()) {
        const auto end = text.find('\n');
        std::string_view line = text.substr(0u, end);
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1u);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
            line.remove_suffix(1u);
        if (!line.empty())
            fn(line);
    }
}

// NAME=value or NAME="value" from a tag's attribute list.
inline std::string_view attribute(std::string_view line, std::string_view name)
{
    const auto colon = line.find(':');
    std::string_view rest = colon == std::string_view::npos ? std::string_view{} : line.substr(colon + 1u);
    while (!rest.empty()) {
        const auto equals = rest.find('=');
        if (equals == std::string_view::npos)
            break;
        const std::string_view key = rest.substr(0u, equals);
        rest.remove_prefix(equals + 1u);
        const bool quoted = rest.starts_with('"');
        if (quoted)
            rest.remove_prefix(1u);
        const auto end = std::min(rest.find(quoted ? '"' : ','), rest.size());
        const std::string_view value = rest.substr(0u, end);
        rest.remove_prefix(end);
        if (quoted && !rest.empty())
            rest.remove_prefix(1u);
        if (rest.starts_with(','))
            rest.remove_prefix(1u);
        if (key == name)
            return value;
    }
    return {};
}

template <class T>
T number(std::string_view text, T otherwise = {}) noexcept
{
    T value{};
    return std::from_chars(text.data(), text.data() + text.size(), value).ec == std::errc{} ? value : otherwise;
}

struct Variant {
    std::string video; // playlists
    std::string audio;
    int height = 0;
};

// The best H.264 picture up to that height, else the lowest there is. Empty
// when there is no picture with a sound playlist of its own.
inline std::optional<Variant> choose_variant(std::string_view master, std::string_view url, int max_height)
{
    std::optional<Variant> best;
    std::string group;
    std::string_view info;
    each_line(master, [&](std::string_view line) {
        if (line.starts_with("#EXT-X-STREAM-INF:")) {
            info = line;
        } else if (line[0] != '#' && !info.empty()) {
            const std::string_view size = attribute(info, "RESOLUTION");
            const auto x = size.find('x');
            const int height = x == std::string_view::npos ? 0 : number<int>(size.substr(x + 1u));
            const bool fits = height <= max_height;
            if (height > 0 && attribute(info, "CODECS").find("avc1") != std::string_view::npos &&
                (!best || (fits ? best->height > max_height || height > best->height : height < best->height))) {
                best = Variant{absolute_url(url, line), {}, height};
                group = attribute(info, "AUDIO");
            }
            info = {};
        }
    });
    if (best) {
        each_line(master, [&](std::string_view line) {
            if (best->audio.empty() && line.starts_with("#EXT-X-MEDIA:") && attribute(line, "TYPE") == "AUDIO" &&
                attribute(line, "GROUP-ID") == group && !attribute(line, "URI").empty())
                best->audio = absolute_url(url, attribute(line, "URI"));
        });
        if (best->audio.empty())
            best.reset();
    }
    return best;
}

struct MediaPlaylist {
    std::uint64_t first = 0u; // number of segments[0]
    std::vector<std::string> segments;

    [[nodiscard]] std::uint64_t end() const noexcept { return first + segments.size(); }
    [[nodiscard]] const std::string* find(std::uint64_t n) const noexcept
    {
        return n >= first && n < end() ? &segments[n - first] : nullptr;
    }
};

inline MediaPlaylist read_media_playlist(std::string_view text, std::string_view url)
{
    MediaPlaylist out;
    each_line(text, [&](std::string_view line) {
        constexpr std::string_view kFirst = "#EXT-X-MEDIA-SEQUENCE:";
        if (line.starts_with(kFirst))
            out.first = number<std::uint64_t>(line.substr(kFirst.size()));
        else if (line[0] != '#')
            out.segments.push_back(absolute_url(url, line));
    });
    return out;
}

inline constexpr std::int64_t kPtsPerSecond = 90000;
inline constexpr std::int64_t kNoPts = -1;

// Difference of two 33-bit timestamps, which start over every 26 hours.
constexpr std::int64_t pts_since(std::int64_t now, std::int64_t then) noexcept
{
    constexpr std::int64_t kWrap = std::int64_t{1} << 33;
    const std::int64_t gap = ((now - then) % kWrap + kWrap) % kWrap;
    return gap >= kWrap / 2 ? gap - kWrap : gap;
}

struct AccessUnit {
    std::int64_t pts = kNoPts;
    std::vector<std::uint8_t> data;
};

// The H.264 pictures of one segment, in decoding order.
inline std::vector<AccessUnit> h264_of_ts(Bytes ts)
{
    constexpr std::size_t kPacket = 188u;
    std::vector<AccessUnit> out;
    int pmt = -1;
    int video = -1;
    bool started = false;
    for (std::size_t at = 0; at + kPacket <= ts.size(); at += kPacket) {
        const Bytes p = ts.subspan(at, kPacket);
        if (p[0] != 0x47u)
            break;
        const bool starts = (p[1] & 0x40u) != 0u;
        const int pid = (p[1] & 0x1F) << 8 | p[2];
        const unsigned control = p[3] >> 4u & 3u;
        std::size_t head = 4u;
        if (control & 2u)
            head += 1u + p[4];
        if (!(control & 1u) || head >= kPacket)
            continue;
        Bytes body = p.subspan(head);
        if (pid == 0 || pid == pmt) {
            // Program tables: small enough here to always fit one packet.
            if (!starts || body.size() < 1u + body[0] + 12u)
                continue;
            const Bytes table = body.subspan(1u + body[0]);
            const std::size_t length = std::size_t(table[1] & 0x0Fu) << 8u | table[2];
            const std::size_t end = std::min(table.size(), 3u + length) - 4u; // without the checksum
            if (pid == 0) {
                pmt = (table[10] & 0x1F) << 8 | table[11];
                continue;
            }
            std::size_t i = 12u + (std::size_t(table[10] & 0x0Fu) << 8u | table[11]);
            for (; i + 5u <= end; i += 5u + (std::size_t(table[i + 3] & 0x0Fu) << 8u | table[i + 4])) {
                if (table[i] == 0x1Bu) {
                    video = (table[i + 1] & 0x1F) << 8 | table[i + 2];
                    break;
                }
            }
            continue;
        }
        if (pid != video)
            continue;
        if (starts) {
            started = false;
            if (body.size() < 9u || body[0] != 0u || body[1] != 0u || body[2] != 1u || body.size() < 9u + body[8])
                continue;
            started = true;
            AccessUnit& unit = out.emplace_back();
            if ((body[7] & 0x80u) && body[8] >= 5u)
                unit.pts = std::int64_t(body[9] >> 1u & 7u) << 30 | std::int64_t(body[10]) << 22 |
                           std::int64_t(body[11] >> 1u) << 15 | std::int64_t(body[12]) << 7 | body[13] >> 1u;
            body = body.subspan(9u + body[8]);
        }
        if (started)
            out.back().data.insert(out.back().data.end(), body.begin(), body.end());
    }
    return out;
}

struct AacSegment {
    std::int64_t pts = kNoPts;      // of the first frame
    int rate = 0;
    int channels = 0;
    std::array<std::uint8_t, 2> config{}; // AudioSpecificConfig
    std::vector<Bytes> frames;      // raw AAC, pointing into the segment
};

inline AacSegment aac_of_segment(Bytes in)
{
    static constexpr std::array<int, 13> kRates{96000, 88200, 64000, 48000, 44100, 32000, 24000,
                                                22050, 16000, 12000, 11025, 8000,  7350};
    AacSegment out;
    while (in.size() >= 10u && in[0] == 'I' && in[1] == 'D' && in[2] == '3') {
        const std::size_t size = 10u + (std::size_t(in[6] & 0x7Fu) << 21u | std::size_t(in[7] & 0x7Fu) << 14u |
                                        std::size_t(in[8] & 0x7Fu) << 7u | (in[9] & 0x7Fu));
        const Bytes tag = in.first(std::min(size, in.size()));
        // The time is in a PRIV frame: its owner, a zero, and 8 bytes.
        constexpr std::string_view kOwner = "com.apple.streaming.transportStreamTimestamp";
        const std::string_view text(reinterpret_cast<const char*>(tag.data()), tag.size());
        if (const auto at = text.find(kOwner); at != std::string_view::npos && at + kOwner.size() + 9u <= tag.size()) {
            std::uint64_t value = 0u;
            for (const std::uint8_t byte : tag.subspan(at + kOwner.size() + 1u, 8u))
                value = value << 8u | byte;
            out.pts = static_cast<std::int64_t>(value & 0x1FFFFFFFFull);
        }
        in = in.subspan(tag.size());
    }
    while (in.size() >= 7u && in[0] == 0xFFu && (in[1] & 0xF6u) == 0xF0u) {
        const std::size_t head = in[1] & 1u ? 7u : 9u;
        const std::size_t size = std::size_t(in[3] & 3u) << 11u | std::size_t(in[4]) << 3u | in[5] >> 5u;
        const unsigned rate = in[2] >> 2u & 15u;
        const unsigned channels = (in[2] & 1u) << 2u | in[3] >> 6u;
        if (size <= head || size > in.size() || rate >= kRates.size())
            break;
        if (out.frames.empty()) {
            const unsigned type = (in[2] >> 6u) + 1u;
            out.rate = kRates[rate];
            out.channels = static_cast<int>(channels);
            out.config = {static_cast<std::uint8_t>(type << 3u | rate >> 1u),
                          static_cast<std::uint8_t>((rate & 1u) << 7u | channels << 3u)};
        }
        out.frames.push_back(in.subspan(head, size - head));
        in = in.subspan(size);
    }
    return out;
}

} // namespace top2000::tv
