// SPDX-License-Identifier: GPL-3.0-or-later
#include "mp3_stream.hpp"

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wconversion"
#elif defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#define MINIMP3_IMPLEMENTATION
#define MINIMP3_ONLY_MP3
#include "../third_party/minimp3/minimp3.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif

#include <cstddef>

namespace top2000 {

namespace {
// minimp3 checks up to ten frames ahead to find real frame starts.
constexpr std::size_t kLookahead = 16u * 1024u;
} // namespace

struct Mp3Stream::State {
    mp3dec_t decoder;
};

Mp3Stream::Mp3Stream() : state_(std::make_unique<State>()) { mp3dec_init(&state_->decoder); }
Mp3Stream::~Mp3Stream() = default;

void Mp3Stream::reset()
{
    mp3dec_init(&state_->decoder);
    pending_.clear();
    at_ = 0;
}

void Mp3Stream::push(std::span<const std::uint8_t> bytes)
{
    pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(at_));
    at_ = 0;
    pending_.insert(pending_.end(), bytes.begin(), bytes.end());
}

bool Mp3Stream::next(Pcm& out)
{
    while (pending_.size() - at_ >= kLookahead) {
        out.samples.resize(MINIMP3_MAX_SAMPLES_PER_FRAME);
        mp3dec_frame_info_t info{};
        const int samples = mp3dec_decode_frame(&state_->decoder, pending_.data() + at_,
                                                static_cast<int>(pending_.size() - at_),
                                                out.samples.data(), &info);
        if (info.frame_bytes <= 0)
            return false;
        at_ += static_cast<std::size_t>(info.frame_bytes);
        if (samples <= 0)
            continue; // skipped junk, or a frame that needs data from before we joined
        out.channels = static_cast<std::uint32_t>(info.channels);
        out.rate = static_cast<std::uint32_t>(info.hz);
        out.samples.resize(static_cast<std::size_t>(samples) * out.channels);
        return true;
    }
    return false;
}

} // namespace top2000
