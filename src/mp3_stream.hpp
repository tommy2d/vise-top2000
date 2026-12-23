// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Turns an endless MP3 byte stream, joined at any point, into 16-bit PCM.

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace top2000 {

struct Pcm {
    std::vector<std::int16_t> samples; // interleaved
    std::uint32_t channels = 0;
    std::uint32_t rate = 0;
};

class Mp3Stream {
public:
    Mp3Stream();
    ~Mp3Stream();
    Mp3Stream(const Mp3Stream&) = delete;
    Mp3Stream& operator=(const Mp3Stream&) = delete;

    void push(std::span<const std::uint8_t> bytes);
    // Next decoded frame; false when more bytes are needed.
    bool next(Pcm& out);
    void reset();

private:
    struct State;
    std::unique_ptr<State> state_;
    std::vector<std::uint8_t> pending_;
    std::size_t at_ = 0;
};

} // namespace top2000
