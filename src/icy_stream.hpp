// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Splits an Icecast stream with in-band titles into MP3 bytes and song titles.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace top2000 {

// Length of the UTF-8 sequence at the start of `s`, 0 when it is not valid.
inline std::size_t utf8_length(std::string_view s) noexcept
{
    const auto byte = [s](std::size_t i) { return static_cast<unsigned char>(s[i]); };
    const unsigned char first = byte(0u);
    const std::size_t length = first < 0x80u                      ? 1u
                               : first >= 0xC2u && first <= 0xDFu ? 2u
                               : first >= 0xE0u && first <= 0xEFu ? 3u
                               : first >= 0xF0u && first <= 0xF4u ? 4u
                                                                  : 0u;
    if (length == 0u || length > s.size())
        return 0u;
    for (std::size_t i = 1; i < length; ++i) {
        if ((byte(i) & 0xC0u) != 0x80u)
            return 0u;
    }
    if ((first == 0xE0u && byte(1u) < 0xA0u) || (first == 0xEDu && byte(1u) > 0x9Fu) ||
        (first == 0xF0u && byte(1u) < 0x90u) || (first == 0xF4u && byte(1u) > 0x8Fu))
        return 0u;
    return length;
}

// The title as text the game can show: at most `most` bytes of UTF-8 with no
// control characters or text markup (~r~, <font>). Older encoders send Latin-1.
inline std::string clean_title(std::string_view raw, std::size_t most = 255u)
{
    std::string out;
    while (!raw.empty()) {
        const std::size_t length = utf8_length(raw);
        const auto first = static_cast<unsigned char>(raw[0]);
        std::string piece;
        if (length > 1u) {
            piece = raw.substr(0u, length);
        } else if (length == 0u) {
            if (first >= 0xA0u)
                piece = {static_cast<char>(0xC0u | (first >> 6u)), static_cast<char>(0x80u | (first & 0x3Fu))};
        } else if (first >= 0x20u && first != 0x7Fu && first != '~' && first != '<' && first != '>') {
            piece = raw[0];
        }
        if (out.size() + piece.size() > most)
            break;
        out += piece;
        raw.remove_prefix(std::max<std::size_t>(length, 1u));
    }
    const auto first = out.find_first_not_of(' ');
    return first == std::string::npos ? std::string{} : out.substr(first, out.find_last_not_of(' ') - first + 1u);
}

inline std::string clean_text(std::string_view raw) { return clean_title(raw, 4096u); }

// `StreamTitle='...';StreamUrl='...';` padded with NULs. Nothing when the block
// has no title; an empty string when the station cleared it.
inline std::optional<std::string> parse_title(std::string_view block)
{
    constexpr std::string_view key = "StreamTitle='";
    const auto start = block.find(key);
    if (start == std::string_view::npos)
        return std::nullopt;
    block.remove_prefix(start + key.size());
    const auto end = block.find("';"); // titles hold plain apostrophes: Don't Stop
    return end == std::string_view::npos ? std::nullopt : std::optional(clean_title(block.substr(0u, end)));
}

class IcyStream {
public:
    // The server's icy-metaint: a title block follows every `interval` audio bytes. 0: none.
    explicit IcyStream(std::size_t interval) noexcept : interval_(interval), left_(interval) {}

    // Replaces `audio` with the MP3 bytes of `in`. Returns the last title that completed in it.
    std::optional<std::string> split(std::span<const std::uint8_t> in, std::vector<std::uint8_t>& audio)
    {
        audio.clear();
        std::optional<std::string> title;
        while (!in.empty()) {
            if (interval_ == 0u || left_ > 0u) {
                const std::size_t take = interval_ == 0u ? in.size() : std::min(left_, in.size());
                audio.insert(audio.end(), in.begin(), in.begin() + static_cast<std::ptrdiff_t>(take));
                in = in.subspan(take);
                left_ -= interval_ == 0u ? 0u : take;
                continue;
            }
            if (!in_block_) {
                block_left_ = in[0] * 16u;
                in = in.subspan(1u);
                block_.clear();
                in_block_ = true;
            }
            const std::size_t take = std::min(block_left_, in.size());
            block_.append(reinterpret_cast<const char*>(in.data()), take);
            in = in.subspan(take);
            block_left_ -= take;
            if (block_left_ == 0u) {
                if (auto parsed = parse_title(block_))
                    title = std::move(parsed);
                in_block_ = false;
                left_ = interval_;
            }
        }
        return title;
    }

private:
    std::size_t interval_;
    std::size_t left_;
    std::size_t block_left_ = 0u;
    bool in_block_ = false;
    std::string block_;
};

} // namespace top2000
