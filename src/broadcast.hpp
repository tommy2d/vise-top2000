// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The live broadcast as every radio in the game hears it: a ring of 48 kHz
// stereo with one playhead that runs on the clock. A radio that starts (or
// resumes) reads from the playhead, so all of them are live and in step.
//
// The resampler and limiter come from Custom Radio (see NOTICE.md).

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <vector>

namespace top2000 {

class Broadcast {
public:
    static constexpr std::uint32_t kRate = 48000u;
    static constexpr std::uint64_t kStart = kRate * 16ull / 10ull;  // buffered before it plays: 1.6 s
    static constexpr std::uint64_t kFull = kRate * 8ull;            // past it the server has to wait
    static constexpr std::uint64_t kMaxLag = kRate * 3ull / 2ull;   // a radio further off than this jumps to live

    void set_gain_db(float db) noexcept { gain_ = std::pow(10.0f, std::clamp(db, -24.0f, 18.0f) / 20.0f); }

    // Interleaved 16-bit samples, 1 or 2 channels, any rate.
    void push(std::span<const std::int16_t> in, std::uint32_t channels, std::uint32_t rate)
    {
        const std::size_t frames = channels ? in.size() / channels : 0u;
        if (!frames || !rate || channels > 2u)
            return;
        const std::lock_guard lock(mutex_);
        if (ring_.empty())
            ring_.resize(kRing * 2u);
        if (rate != in_rate_) {
            in_rate_ = rate;
            in_at_ = 1.0;
            work_.assign(6u, 0.0f);
        }
        for (std::size_t i = 0; i < frames; ++i) {
            work_.push_back(in[i * channels] / 32768.0f);
            work_.push_back(in[i * channels + channels - 1u] / 32768.0f);
        }
        const std::size_t total = work_.size() / 2u;
        const double step = static_cast<double>(rate) / kRate;
        for (; in_at_ + 2.0 < static_cast<double>(total); in_at_ += step) {
            const auto i = static_cast<std::size_t>(in_at_);
            const auto t = static_cast<float>(in_at_ - static_cast<double>(i));
            float out[2];
            for (std::size_t c = 0; c < 2u; ++c)
                out[c] = cubic(&work_[(i - 1u) * 2u + c], t) * gain_;
            // Rides the volume down just enough for a peak, and back up over a quarter second.
            const float peak = std::max(std::fabs(out[0]), std::fabs(out[1]));
            const float want = peak > kCeiling ? kCeiling / peak : 1.0f;
            limit_ = want < limit_ ? want : limit_ + (want - limit_) * kRelease;
            for (std::size_t c = 0; c < 2u; ++c)
                ring_[(written_ % kRing) * 2u + c] =
                    static_cast<std::int16_t>(std::lround(std::clamp(out[c] * limit_, -1.0f, 1.0f) * 32767.0f));
            ++written_;
        }
        work_.erase(work_.begin(), work_.begin() + static_cast<std::ptrdiff_t>((total - 3u) * 2u));
        in_at_ -= static_cast<double>(total - 3u);
    }

    // Frames buffered past the playhead at `now_ms`.
    std::uint64_t ahead(std::uint64_t now_ms)
    {
        const std::lock_guard lock(mutex_);
        advance(now_ms);
        return written_ - play_;
    }

    // One radio's place in the broadcast.
    struct Listener {
        std::uint64_t at = 0u;
        bool started = false;
    };

    // The next frames for that radio; fewer than asked, or none, while the stream is short.
    std::size_t read(Listener& who, std::int16_t* out, std::size_t frames, std::uint64_t now_ms)
    {
        const std::lock_guard lock(mutex_);
        advance(now_ms);
        if (waiting_)
            return 0u;
        const std::uint64_t off = who.at > play_ ? who.at - play_ : play_ - who.at;
        if (!who.started || off > kMaxLag) {
            who.at = play_;
            who.started = true;
        }
        const std::size_t count = who.at < written_ ? std::min<std::uint64_t>(frames, written_ - who.at) : 0u;
        for (std::size_t i = 0; i < count; ++i, ++who.at) {
            out[i * 2u] = ring_[(who.at % kRing) * 2u];
            out[i * 2u + 1u] = ring_[(who.at % kRing) * 2u + 1u];
        }
        return count;
    }

private:
    static constexpr std::uint64_t kRing = kRate * 16ull;
    static constexpr float kCeiling = 0.95f;
    static constexpr float kRelease = 1.0f / (0.25f * kRate);

    static float cubic(const float* p, float t) noexcept // Catmull-Rom over p[0], p[2], p[4], p[6]
    {
        const float a = -0.5f * p[0] + 1.5f * p[2] - 1.5f * p[4] + 0.5f * p[6];
        const float b = p[0] - 2.5f * p[2] + 2.0f * p[4] - 0.5f * p[6];
        return ((a * t + b) * t - 0.5f * p[0] + 0.5f * p[4]) * t + p[2];
    }

    void advance(std::uint64_t now_ms) noexcept
    {
        const std::uint64_t passed = now_ms > clock_ms_ ? now_ms - clock_ms_ : 0u;
        clock_ms_ = std::max(clock_ms_, now_ms);
        if (!waiting_)
            play_ = std::min(written_, play_ + std::min<std::uint64_t>(passed, 60000u) * (kRate / 1000u));
        if (written_ - play_ >= kStart)
            waiting_ = false;
        else if (written_ == play_)
            waiting_ = true; // ran dry: buffer again first, not a string of tiny gaps
    }

    std::mutex mutex_;
    std::vector<std::int16_t> ring_;
    std::vector<float> work_; // the last input frames, for the resampler
    std::uint32_t in_rate_ = 0u;
    double in_at_ = 1.0;
    float gain_ = 1.0f;
    float limit_ = 1.0f;
    std::uint64_t written_ = 0u;
    std::uint64_t play_ = 0u;
    std::uint64_t clock_ms_ = 0u;
    bool waiting_ = true;
};

} // namespace top2000
