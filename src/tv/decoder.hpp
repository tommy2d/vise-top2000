// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// H.264 and AAC through the decoders that come with Windows.

#include "hls.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace top2000::tv {

struct Frame {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> nv12; // rows without padding
    double time = 0.0;              // seconds
};
using FramePtr = std::shared_ptr<Frame>;

// Use them on one thread, which holds a ComScope.
class VideoDecoder {
public:
    VideoDecoder();
    ~VideoDecoder();
    std::string open(); // empty on success, otherwise what went wrong
    std::string decode(Bytes unit, double time, const std::function<void(FramePtr)>& got);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class AudioDecoder {
public:
    AudioDecoder();
    ~AudioDecoder();
    std::string open(const AacSegment& format);
    // Adds 16-bit samples, interleaved.
    std::string decode(Bytes frame, std::vector<std::int16_t>& out);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// COM and Media Foundation for the thread.
class ComScope {
public:
    ComScope();
    ~ComScope();
    [[nodiscard]] bool ready() const noexcept { return ready_; }

private:
    bool com_ = false;
    bool ready_ = false;
};

} // namespace top2000::tv
