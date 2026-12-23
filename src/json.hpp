// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Just enough JSON to read the station's site.

#include <charconv>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace top2000 {

struct Json {
    std::string text; // of a string, or of a number, true, false and null as written
    std::vector<Json> items;
    std::map<std::string, Json, std::less<>> members;

    // Never fails: a missing member is an empty value.
    const Json& operator[](std::string_view key) const
    {
        static const Json none;
        const auto found = members.find(key);
        return found == members.end() ? none : found->second;
    }
    [[nodiscard]] int number() const noexcept
    {
        int value = 0;
        std::from_chars(text.data(), text.data() + text.size(), value);
        return value;
    }
};

class JsonReader {
public:
    static std::optional<Json> read(std::string_view text)
    {
        JsonReader reader{text};
        Json out;
        if (!reader.value(out, 0) || (reader.space(), !reader.rest_.empty()))
            return std::nullopt;
        return out;
    }

private:
    explicit JsonReader(std::string_view text) : rest_(text) {}

    void space() noexcept
    {
        const auto at = rest_.find_first_not_of(" \t\r\n");
        rest_.remove_prefix(at == std::string_view::npos ? rest_.size() : at);
    }
    bool take(char c) noexcept
    {
        space();
        if (!rest_.starts_with(c))
            return false;
        rest_.remove_prefix(1u);
        return true;
    }
    bool value(Json& out, int depth)
    {
        space();
        if (rest_.empty() || depth > 64)
            return false;
        if (rest_[0] == '"')
            return string(out.text);
        if (take('[')) {
            if (take(']'))
                return true;
            do {
                if (!value(out.items.emplace_back(), depth + 1))
                    return false;
            } while (take(','));
            return take(']');
        }
        if (take('{')) {
            if (take('}'))
                return true;
            do {
                std::string key;
                space();
                if (!string(key) || !take(':') || !value(out.members[key], depth + 1))
                    return false;
            } while (take(','));
            return take('}');
        }
        const auto end = std::min(rest_.find_first_of(",]} \t\r\n"), rest_.size());
        out.text = rest_.substr(0u, end);
        rest_.remove_prefix(end);
        return end > 0u;
    }
    bool hex(std::uint32_t& out) noexcept
    {
        if (rest_.size() < 4u)
            return false;
        const auto done = std::from_chars(rest_.data(), rest_.data() + 4, out, 16);
        const bool ok = done.ptr == rest_.data() + 4;
        rest_.remove_prefix(4u);
        return ok;
    }
    bool string(std::string& out)
    {
        if (!rest_.starts_with('"'))
            return false;
        rest_.remove_prefix(1u);
        for (;;) {
            const auto stop = rest_.find_first_of("\"\\");
            if (stop == std::string_view::npos || stop + 1u >= rest_.size() + (rest_[stop] == '"' ? 1u : 0u))
                return false;
            out += rest_.substr(0u, stop);
            const bool ends = rest_[stop] == '"';
            rest_.remove_prefix(stop + 1u);
            if (ends)
                return true;
            const char c = rest_[0];
            rest_.remove_prefix(1u);
            if (c != 'u') {
                out += c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' || c == 'b' || c == 'f' ? ' ' : c;
                continue;
            }
            std::uint32_t code = 0u;
            if (!hex(code))
                return false;
            if (code >= 0xD800u && code < 0xDC00u) {
                std::uint32_t low = 0u;
                if (!rest_.starts_with("\\u"))
                    return false;
                rest_.remove_prefix(2u);
                if (!hex(low) || low < 0xDC00u || low > 0xDFFFu)
                    return false;
                code = 0x10000u + ((code - 0xD800u) << 10u) + (low - 0xDC00u);
            }
            const auto add = [&out](std::uint32_t byte) { out += static_cast<char>(byte); };
            if (code < 0x80u) {
                add(code);
            } else if (code < 0x800u) {
                add(0xC0u | code >> 6u), add(0x80u | (code & 0x3Fu));
            } else if (code < 0x10000u) {
                add(0xE0u | code >> 12u), add(0x80u | (code >> 6u & 0x3Fu)), add(0x80u | (code & 0x3Fu));
            } else {
                add(0xF0u | code >> 18u), add(0x80u | (code >> 12u & 0x3Fu));
                add(0x80u | (code >> 6u & 0x3Fu)), add(0x80u | (code & 0x3Fu));
            }
        }
    }

    std::string_view rest_;
};

} // namespace top2000
