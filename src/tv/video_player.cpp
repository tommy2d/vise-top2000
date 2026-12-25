// SPDX-License-Identifier: GPL-3.0-or-later
#include "video_player.hpp"

#include "hls.hpp"

#include "../http.hpp"
#include "../json.hpp"

#include <mmsystem.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace top2000::tv {
namespace {

constexpr std::size_t kSegmentsAhead = 2u;
constexpr std::uint64_t kStartBack = 3u;    // segments behind the newest one to start at
constexpr std::size_t kFramesAhead = 12u;   // decoded; 1.4 MB each at 720p
constexpr double kStartSound = 0.5;         // seconds ready before playing
constexpr ULONGLONG kTickTimeoutMs = 300u;
constexpr std::size_t kMostBytes = 32u << 20u;
constexpr int kTriesPerLink = 4;

struct Segment {
    std::vector<std::uint8_t> video;
    std::vector<std::uint8_t> audio;
};
struct Sound {
    double time = 0.0; // of the first sample
    std::vector<std::int16_t> samples;
};

struct WaveApi {
    decltype(&::waveOutOpen) open = nullptr;
    decltype(&::waveOutClose) close = nullptr;
    decltype(&::waveOutReset) reset = nullptr;
    decltype(&::waveOutPrepareHeader) prepare = nullptr;
    decltype(&::waveOutUnprepareHeader) unprepare = nullptr;
    decltype(&::waveOutWrite) write = nullptr;
    decltype(&::waveOutGetPosition) position = nullptr;

    bool load() noexcept
    {
        const HMODULE m = system_library(L"winmm.dll");
        return find(m, "waveOutOpen", open) && find(m, "waveOutClose", close) && find(m, "waveOutReset", reset) &&
               find(m, "waveOutPrepareHeader", prepare) && find(m, "waveOutUnprepareHeader", unprepare) &&
               find(m, "waveOutWrite", write) && find(m, "waveOutGetPosition", position);
    }
};

// The default sound device. Without one it only keeps the time.
class SoundOut {
public:
    SoundOut(int rate, int channels) : rate_(rate), channels_(channels), opened_(std::chrono::steady_clock::now())
    {
        WAVEFORMATEX format{};
        format.wFormatTag = WAVE_FORMAT_PCM;
        format.nChannels = static_cast<WORD>(channels);
        format.nSamplesPerSec = static_cast<DWORD>(rate);
        format.wBitsPerSample = 16u;
        format.nBlockAlign = static_cast<WORD>(channels * 2);
        format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;
        if (api_.load() && api_.open(&device_, WAVE_MAPPER, &format, 0u, 0u, CALLBACK_NULL) != MMSYSERR_NOERROR)
            device_ = nullptr;
    }
    ~SoundOut()
    {
        if (!device_)
            return;
        api_.reset(device_);
        for (Block& block : blocks_) {
            if (block.head.dwFlags & WHDR_PREPARED)
                api_.unprepare(device_, &block.head, sizeof(block.head));
        }
        api_.close(device_);
    }
    SoundOut(const SoundOut&) = delete;
    SoundOut& operator=(const SoundOut&) = delete;

    [[nodiscard]] bool real() const noexcept { return device_ != nullptr; }
    [[nodiscard]] double queued() // seconds still to be heard
    {
        return static_cast<double>(static_cast<std::int64_t>(written_ - played())) / rate_;
    }
    // False when there is no room yet.
    bool write(std::vector<std::int16_t>&& samples)
    {
        const std::uint64_t count = samples.size() / static_cast<std::size_t>(channels_);
        if (!device_) {
            if (queued() > 0.15)
                return false;
            // Without sound to hear, an empty queue does not stop the clock by itself.
            skipped_ += std::max<std::int64_t>(0, static_cast<std::int64_t>(played() - written_));
            written_ += count;
            return true;
        }
        for (Block& block : blocks_) {
            if (block.head.dwFlags & WHDR_PREPARED) {
                if (!(block.head.dwFlags & WHDR_DONE))
                    continue;
                api_.unprepare(device_, &block.head, sizeof(block.head));
            }
            block.samples = std::move(samples);
            block.head = {};
            block.head.lpData = reinterpret_cast<LPSTR>(block.samples.data());
            block.head.dwBufferLength = static_cast<DWORD>(block.samples.size() * 2u);
            if (api_.prepare(device_, &block.head, sizeof(block.head)) != MMSYSERR_NOERROR ||
                api_.write(device_, &block.head, sizeof(block.head)) != MMSYSERR_NOERROR)
                lost_ = true;
            written_ += count;
            return true;
        }
        return false;
    }
    [[nodiscard]] bool lost() const noexcept { return lost_; }

private:
    struct Block {
        WAVEHDR head{};
        std::vector<std::int16_t> samples;
    };

    std::uint64_t played()
    {
        if (!device_) {
            const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - opened_).count();
            return static_cast<std::uint64_t>(static_cast<std::int64_t>(s * rate_) - skipped_);
        }
        MMTIME time{};
        time.wType = TIME_SAMPLES;
        if (api_.position(device_, &time, sizeof(time)) == MMSYSERR_NOERROR) {
            const DWORD now = time.wType == TIME_SAMPLES ? time.u.sample
                              : time.wType == TIME_BYTES ? time.u.cb / static_cast<DWORD>(channels_ * 2)
                                                         : last_;
            if (static_cast<std::int32_t>(now - last_) > 0) {
                played_ += now - last_;
                last_ = now;
            }
        }
        return std::min(played_, written_);
    }

    WaveApi api_;
    HWAVEOUT device_ = nullptr;
    int rate_;
    int channels_;
    std::array<Block, 8> blocks_;
    std::uint64_t written_ = 0u;
    std::uint64_t played_ = 0u;
    std::int64_t skipped_ = 0;
    DWORD last_ = 0u;
    bool lost_ = false;
    std::chrono::steady_clock::time_point opened_;
};

} // namespace

struct VideoPlayer::Impl {
    PlayerSettings settings;
    Show show;
    HttpApi http;
    std::atomic<bool> stop{false};
    std::atomic<bool> playing{false};
    std::atomic<float> volume{0.0f};
    std::atomic<ULONGLONG> ticked{0u};

    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Segment> segments; // under mutex, down to log
    std::deque<Sound> sounds;
    std::deque<FramePtr> frames;
    int rate = 0;
    int channels = 0;
    std::vector<std::string> log;
    std::thread loader, decoder, output;

    Impl(PlayerSettings s, Show f) : settings(std::move(s)), show(std::move(f)) {}

    void say(std::string line)
    {
        const std::lock_guard lock(mutex);
        if (log.size() < 64u)
            log.push_back(std::move(line));
    }
    // False when stopping.
    bool pause(DWORD ms)
    {
        std::unique_lock lock(mutex);
        return !changed.wait_for(lock, std::chrono::milliseconds(ms), [&] { return stop.load(); });
    }

    // Empty on success.
    std::string get(const std::string& url, std::vector<std::uint8_t>& out, std::wstring headers = {},
                    const std::string& body = {})
    {
        Connection connection(http);
        if (std::string problem = connection.open(url, false, std::move(headers), body); !problem.empty())
            return problem;
        out.clear();
        std::array<std::uint8_t, 16384> part{};
        while (const std::size_t got = connection.read(part)) {
            if (stop || out.size() > kMostBytes)
                return "stopped";
            out.insert(out.end(), part.begin(), part.begin() + static_cast<std::ptrdiff_t>(got));
        }
        return out.empty() ? "empty answer" : "";
    }
    std::string get(const std::string& url, std::string& out, std::wstring headers = {}, const std::string& body = {})
    {
        std::vector<std::uint8_t> bytes;
        std::string problem = get(url, bytes, std::move(headers), body);
        out.assign(bytes.begin(), bytes.end());
        return problem;
    }

    // The way the player on the station's site gets its link.
    std::string find_link(std::string& link)
    {
        if (!settings.stream.empty()) {
            link = settings.stream;
            return {};
        }
        std::string text;
        if (std::string problem = get(settings.info_url, text); !problem.empty())
            return "the station's site: " + problem;
        const auto info = JsonReader::read(text);
        const Json none;
        const Json& channels_there = (info ? *info : none)["data"]["coreChannels"]["data"];
        const std::string token_url =
            channels_there.items.empty() ? "" : channels_there.items[0]["liveVideo"]["tokenUrl"].text;
        if (token_url.empty())
            return "the station's site has no live video now";
        if (std::string problem = get(token_url, text); !problem.empty())
            return "the video's token: " + problem;
        const auto token = JsonReader::read(text);
        const std::string key = (token ? *token : none)["playerToken"].text;
        std::string server = (token ? *token : none)["environmentDomain"].text;
        if (key.empty() || server.empty() || key.find_first_of("\r\n") != std::string::npos)
            return "the video's token is not as expected";
        if (server.find("://") == std::string::npos)
            server = "https://" + server;
        if (std::string problem =
                get(server + "/stream-link", text,
                    L"Content-Type: application/json\r\nAuthorization: " + std::wstring(key.begin(), key.end()) + L"\r\n",
                    R"({"profileName":"hls","referrerUrl":"https://www.nporadio2.nl/live"})");
            !problem.empty())
            return "the video's link: " + problem;
        const auto answer = JsonReader::read(text);
        link = (answer ? *answer : none)["stream"]["streamURL"].text;
        return link.empty() ? "no link to the video" : "";
    }

    // Plays from one link until it stops working. Empty when stopping.
    std::string follow(const std::string& link)
    {
        std::string text;
        if (std::string problem = get(link, text); !problem.empty())
            return "the video: " + problem;
        const auto variant = choose_variant(text, link, settings.quality);
        if (!variant)
            return "the video has no picture this plugin can play";
        say("live video at " + std::to_string(variant->height) + "p");
        MediaPlaylist video;
        MediaPlaylist audio;
        std::uint64_t next = 0u;
        int fails = 0;
        while (!stop) {
            std::string problem;
            if (next == 0u || next >= video.end() || next >= audio.end()) {
                if (problem = get(variant->video, text); problem.empty()) {
                    video = read_media_playlist(text, variant->video);
                    if (problem = get(variant->audio, text); problem.empty())
                        audio = read_media_playlist(text, variant->audio);
                }
                if (problem.empty() && (video.segments.empty() || audio.segments.empty()))
                    problem = "empty playlist";
                const std::uint64_t first = std::max(video.first, audio.first);
                const std::uint64_t end = std::min(video.end(), audio.end());
                if (problem.empty() && (next < first || next > end + 1u)) // the first time, or too far behind
                    next = std::max(first, end > kStartBack ? end - kStartBack : 0u);
            }
            const std::string* v = problem.empty() ? video.find(next) : nullptr;
            const std::string* a = problem.empty() ? audio.find(next) : nullptr;
            if (v && a) {
                Segment segment;
                if (problem = get(*v, segment.video); problem.empty())
                    problem = get(*a, segment.audio);
                if (problem.empty()) {
                    fails = 0;
                    ++next;
                    std::unique_lock lock(mutex);
                    changed.wait(lock, [&] { return stop || segments.size() < kSegmentsAhead; });
                    segments.push_back(std::move(segment));
                    changed.notify_all();
                    continue;
                }
            }
            if (!problem.empty() && ++fails >= kTriesPerLink)
                return "the video stopped: " + problem;
            if (!pause(1000u))
                break;
        }
        return {};
    }

    void load()
    {
        if (!http.load()) {
            say("no video: Windows' WinHTTP library is missing");
            return;
        }
        DWORD wait = 1000u;
        while (!stop) {
            std::string link;
            std::string problem = find_link(link);
            const ULONGLONG began = ::GetTickCount64();
            if (problem.empty())
                problem = follow(link);
            if (stop)
                return;
            if (::GetTickCount64() - began > 60000u)
                wait = 1000u;
            say(problem + "; trying again in " + std::to_string(wait / 1000u) + " s");
            if (!pause(wait))
                return;
            wait = std::min<DWORD>(wait * 2u, 30000u);
        }
    }

    void decode()
    {
        const ComScope com;
        if (!com.ready()) {
            say("no video: Windows' media decoders are missing (an N edition without the Media Feature Pack?)");
            return;
        }
        std::optional<VideoDecoder> video;
        std::optional<AudioDecoder> audio;
        std::int64_t zero = kNoPts;
        int problems = 0;
        while (!stop) {
            Segment segment;
            {
                std::unique_lock lock(mutex);
                changed.wait(lock, [&] { return stop || !segments.empty(); });
                if (stop)
                    return;
                segment = std::move(segments.front());
                segments.pop_front();
                changed.notify_all();
            }
            const auto units = h264_of_ts(segment.video);
            const auto aac = aac_of_segment(segment.audio);
            std::string problem;
            if (units.empty() || units.front().pts == kNoPts || aac.frames.empty() || aac.pts == kNoPts ||
                aac.channels < 1 || aac.channels > 2)
                problem = "a part of the video is not as expected";
            if (zero == kNoPts)
                zero = aac.pts;
            if (problem.empty() && !video)
                problem = video.emplace().open();
            if (problem.empty() && !audio) {
                problem = audio.emplace().open(aac);
                const std::lock_guard lock(mutex);
                rate = aac.rate;
                channels = aac.channels;
            }
            // The sound first: it is small, and the pictures wait for it.
            double time = static_cast<double>(pts_since(aac.pts, zero)) / kPtsPerSecond;
            for (const Bytes frame : aac.frames) {
                if (!problem.empty())
                    break;
                Sound sound;
                sound.time = time;
                time += 1024.0 / aac.rate;
                problem = audio->decode(frame, sound.samples);
                const std::lock_guard lock(mutex);
                if (!sound.samples.empty())
                    sounds.push_back(std::move(sound));
            }
            for (const AccessUnit& unit : units) {
                if (!problem.empty() || stop)
                    break;
                const double at = static_cast<double>(pts_since(unit.pts, zero)) / kPtsPerSecond;
                problem = video->decode(unit.data, at, [&](FramePtr frame) {
                    std::unique_lock lock(mutex);
                    changed.wait(lock, [&] { return stop || frames.size() < kFramesAhead; });
                    frames.push_back(std::move(frame));
                });
            }
            if (problem.empty())
                continue;
            say(problem);
            video.reset();
            audio.reset();
            if (++problems >= 5) {
                say("the video cannot be decoded here; giving up");
                return;
            }
        }
    }

    void play()
    {
        std::optional<SoundOut> out;
        double written = 0.0; // stream time at the end of what was written
        float gain = 0.0f;
        std::uint64_t shown = 0u, late = 0u;
        int out_rate = 0;
        int out_channels = 0;
        while (!stop) {
            if (!out) {
                bool go = false;
                {
                    const std::lock_guard lock(mutex);
                    go = frames.size() >= 4u && !sounds.empty() && rate > 0 &&
                         sounds.back().time - sounds.front().time > kStartSound;
                    out_rate = rate;
                    out_channels = channels;
                }
                if (!go) {
                    ::Sleep(10u);
                    continue;
                }
                out.emplace(out_rate, out_channels);
                if (!out->real())
                    say("no sound device; the video plays without sound");
                playing = true;
                say("the video plays");
            }
            // Sound: a few blocks ahead.
            for (;;) {
                Sound sound;
                {
                    const std::lock_guard lock(mutex);
                    if (sounds.empty())
                        break;
                    sound = sounds.front(); // kept until it is accepted
                }
                const float heard = ::GetTickCount64() - ticked.load() < kTickTimeoutMs ? volume.load() : 0.0f;
                const std::size_t count = sound.samples.size() / static_cast<std::size_t>(out_channels);
                const float step = (heard - gain) / static_cast<float>(std::max<std::size_t>(count, 1u));
                float g = gain;
                for (std::size_t i = 0; i < sound.samples.size(); ++i) {
                    if (i % static_cast<std::size_t>(out_channels) == 0u)
                        g += step;
                    sound.samples[i] = static_cast<std::int16_t>(std::lround(static_cast<float>(sound.samples[i]) * g));
                }
                if (!out->write(std::move(sound.samples)))
                    break;
                gain = heard;
                written = sound.time + static_cast<double>(count) / out_rate;
                const std::lock_guard lock(mutex);
                sounds.pop_front();
            }
            if (out->lost()) {
                say("the sound device went away; opening it again");
                out.reset();
                continue;
            }
            const double now = written - out->queued();
            FramePtr frame;
            {
                const std::lock_guard lock(mutex);
                while (!frames.empty() && frames.front()->time <= now) {
                    late += frame ? 1u : 0u;
                    frame = std::move(frames.front());
                    frames.pop_front();
                }
            }
            if (frame) {
                changed.notify_all();
                show(*frame);
                ++shown;
            }
            ::Sleep(4u);
        }
        say("pictures shown: " + std::to_string(shown) + ", skipped: " + std::to_string(late));
    }
};

VideoPlayer::VideoPlayer(PlayerSettings settings, Show show)
    : impl_(std::make_unique<Impl>(std::move(settings), std::move(show)))
{
    impl_->ticked = ::GetTickCount64();
    impl_->loader = std::thread([it = impl_.get()] { it->load(); });
    impl_->decoder = std::thread([it = impl_.get()] { it->decode(); });
    impl_->output = std::thread([it = impl_.get()] { it->play(); });
}
VideoPlayer::~VideoPlayer()
{
    stop();
    for (std::thread* thread : {&impl_->output, &impl_->decoder, &impl_->loader})
        thread->join();
}
void VideoPlayer::stop() noexcept
{
    {
        const std::lock_guard lock(impl_->mutex);
        impl_->stop = true;
    }
    impl_->changed.notify_all();
}
void VideoPlayer::volume(float value) noexcept
{
    impl_->volume = std::clamp(value, 0.0f, 1.0f);
    impl_->ticked = ::GetTickCount64();
}
bool VideoPlayer::playing() const noexcept { return impl_->playing; }
std::vector<std::string> VideoPlayer::take_log()
{
    const std::lock_guard lock(impl_->mutex);
    return std::exchange(impl_->log, {});
}

} // namespace top2000::tv
