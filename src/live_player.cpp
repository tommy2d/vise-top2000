// SPDX-License-Identifier: GPL-3.0-or-later
#include "live_player.hpp"

#include "http.hpp"
#include "icy_stream.hpp"
#include "mp3_stream.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <xaudio2.h>

#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace top2000 {
namespace {

constexpr ULONGLONG kTickTimeoutMs = 300u;    // no game tick for this long: mute
constexpr std::uint32_t kBlocksPerSecond = 5u; // 200 ms per XAudio2 buffer
constexpr std::uint32_t kStartBlocks = 8u;     // 1.6 s buffered before sound starts
constexpr std::uint64_t kFullMs = 8000u;       // buffered; past it the server has to wait
constexpr ULONGLONG kDecoderDelayMs = 700u;    // MP3 the decoder holds back, at 192 kbit/s
constexpr DWORD kFirstRetryMs = 1000u;
constexpr DWORD kLastRetryMs = 30000u;

// The game thread may stamp `then` just after the caller's clock read, so read
// the clock last: an unsigned difference below zero would look like ages.
ULONGLONG since(const std::atomic<ULONGLONG>& then) noexcept
{
    const ULONGLONG stamp = then.load();
    return ::GetTickCount64() - stamp;
}

// Runs on XAudio2's audio thread every pass (about 10 ms): fades towards the
// wanted volume, and to silence when game ticks stop.
class Fader final : public IXAudio2VoiceCallback {
public:
    IXAudio2SourceVoice* voice = nullptr;
    float volume = 0.0f;
    const std::atomic<bool>* tuned = nullptr;
    const std::atomic<ULONGLONG>* last_tick = nullptr;

    void STDMETHODCALLTYPE OnVoiceProcessingPassStart(UINT32) noexcept override
    {
        const bool heard = tuned->load() && since(*last_tick) < kTickTimeoutMs;
        const float next = ramp(gain_, heard ? volume : 0.0f, 10.0f);
        if (next != gain_) {
            gain_ = next;
            voice->SetVolume(gain_);
        }
    }
    void STDMETHODCALLTYPE OnVoiceProcessingPassEnd() noexcept override {}
    void STDMETHODCALLTYPE OnStreamEnd() noexcept override {}
    void STDMETHODCALLTYPE OnBufferStart(void*) noexcept override {}
    void STDMETHODCALLTYPE OnBufferEnd(void*) noexcept override {}
    void STDMETHODCALLTYPE OnLoopEnd(void*) noexcept override {}
    void STDMETHODCALLTYPE OnVoiceError(void*, HRESULT) noexcept override {}

private:
    float gain_ = 0.0f;
};

class EngineEvents final : public IXAudio2EngineCallback {
public:
    std::atomic<bool> lost{false};
    void STDMETHODCALLTYPE OnProcessingPassStart() noexcept override {}
    void STDMETHODCALLTYPE OnProcessingPassEnd() noexcept override {}
    void STDMETHODCALLTYPE OnCriticalError(HRESULT) noexcept override { lost.store(true); }
};

// One stream connection's sound output. Used by the worker thread only.
class Output {
public:
    Output(float volume, const std::atomic<bool>& tuned, const std::atomic<ULONGLONG>& last_tick) noexcept
    {
        fader_.volume = volume;
        fader_.tuned = &tuned;
        fader_.last_tick = &last_tick;
    }
    ~Output() { close(); }
    Output(const Output&) = delete;
    Output& operator=(const Output&) = delete;

    // False when there is no working sound device.
    bool add(const Pcm& pcm)
    {
        if (events_.lost.load())
            return false;
        if (!source_ || pcm.channels != channels_ || pcm.rate != rate_) {
            close();
            if (!open(pcm.channels, pcm.rate))
                return false;
        }
        block_.insert(block_.end(), pcm.samples.begin(), pcm.samples.end());
        if (block_.size() < static_cast<std::size_t>(rate_) * channels_ / kBlocksPerSecond)
            return true;
        XAUDIO2_BUFFER buffer{};
        buffer.AudioBytes = static_cast<UINT32>(block_.size() * sizeof(std::int16_t));
        buffer.pAudioData = reinterpret_cast<const BYTE*>(block_.data());
        if (FAILED(source_->SubmitSourceBuffer(&buffer)))
            return false;
        playing_.push_back(std::move(block_)); // moving keeps the address XAudio2 was given
        block_.clear();
        return true;
    }

    // Blocks waiting to be heard. Also starts the sound once enough is
    // buffered, and holds it again after a gap.
    std::uint32_t pump() noexcept
    {
        if (!source_)
            return 0u;
        XAUDIO2_VOICE_STATE state{};
        source_->GetState(&state, XAUDIO2_VOICE_NOSAMPLESPLAYED);
        while (playing_.size() > state.BuffersQueued)
            playing_.pop_front();
        if (!running_ && state.BuffersQueued >= kStartBlocks)
            running_ = SUCCEEDED(source_->Start());
        else if (running_ && state.BuffersQueued == 0u) {
            source_->Stop();
            running_ = false;
        }
        return state.BuffersQueued;
    }

    [[nodiscard]] bool lost() const noexcept { return events_.lost.load(); }

private:
    bool open(std::uint32_t channels, std::uint32_t rate) noexcept
    {
        using CreateWithVersion = HRESULT(WINAPI*)(IXAudio2**, UINT32, XAUDIO2_PROCESSOR, DWORD);
        using Create = HRESULT(WINAPI*)(IXAudio2**, UINT32, XAUDIO2_PROCESSOR);
        const HMODULE module = system_library(L"xaudio2_9.dll");
        CreateWithVersion create_with_version = nullptr;
        Create create = nullptr;
        HRESULT result = E_FAIL;
        if (find(module, "XAudio2CreateWithVersionInfo", create_with_version))
            result = create_with_version(&engine_, 0u, XAUDIO2_DEFAULT_PROCESSOR, 0x0A000000u);
        else if (find(module, "XAudio2Create", create))
            result = create(&engine_, 0u, XAUDIO2_DEFAULT_PROCESSOR);
        if (FAILED(result) || !engine_) {
            engine_ = nullptr;
            return false;
        }
        WAVEFORMATEX format{};
        format.wFormatTag = WAVE_FORMAT_PCM;
        format.nChannels = static_cast<WORD>(channels);
        format.nSamplesPerSec = rate;
        format.wBitsPerSample = 16u;
        format.nBlockAlign = static_cast<WORD>(channels * sizeof(std::int16_t));
        format.nAvgBytesPerSec = rate * format.nBlockAlign;
        if (FAILED(engine_->RegisterForCallbacks(&events_)) ||
            FAILED(engine_->CreateMasteringVoice(&master_, XAUDIO2_DEFAULT_CHANNELS, XAUDIO2_DEFAULT_SAMPLERATE,
                                                 0u, nullptr, nullptr, AudioCategory_GameMedia)) ||
            FAILED(engine_->CreateSourceVoice(&source_, &format, 0u, XAUDIO2_DEFAULT_FREQ_RATIO, &fader_)) ||
            FAILED(source_->SetVolume(0.0f))) {
            close();
            return false;
        }
        fader_.voice = source_;
        channels_ = channels;
        rate_ = rate;
        return true;
    }

    void close() noexcept
    {
        if (source_)
            source_->DestroyVoice(); // waits for the audio thread, so the blocks can go after it
        if (master_)
            master_->DestroyVoice();
        if (engine_) {
            engine_->UnregisterForCallbacks(&events_);
            engine_->Release();
        }
        source_ = nullptr;
        master_ = nullptr;
        engine_ = nullptr;
        running_ = false;
        playing_.clear();
        block_.clear();
    }

    Fader fader_;
    EngineEvents events_;
    IXAudio2* engine_ = nullptr;
    IXAudio2MasteringVoice* master_ = nullptr;
    IXAudio2SourceVoice* source_ = nullptr;
    std::uint32_t channels_ = 0u;
    std::uint32_t rate_ = 0u;
    bool running_ = false;
    std::vector<std::int16_t> block_;
    std::deque<std::vector<std::int16_t>> playing_;
};

} // namespace

struct LivePlayer::Impl {
    Impl(Settings s, Broadcast& b)
        : settings(std::move(s)), broadcast(b), through_game(settings.native), worker([this] { run(); })
    {
    }

    ~Impl()
    {
        {
            const std::lock_guard lock(mutex);
            stopping = true;
        }
        wake.notify_all();
        worker.join();
    }

    void say(std::string line)
    {
        const std::lock_guard lock(mutex);
        if (log.size() < 64u)
            log.push_back(std::move(line));
    }

    void forget_titles()
    {
        const std::lock_guard lock(mutex);
        titles.clear();
    }

    // The sound that goes with a title is still `delay_ms` from being heard.
    void add_title(std::string text, ULONGLONG delay_ms)
    {
        const std::lock_guard lock(mutex);
        titles.push_back({::GetTickCount64() + delay_ms, std::move(text)});
    }

    // True when the player should stop.
    bool pause(DWORD ms)
    {
        std::unique_lock lock(mutex);
        return wake.wait_for(lock, std::chrono::milliseconds(ms), [this] { return stopping; });
    }

    bool still_wanted() const noexcept
    {
        return settings.always_connected || tuned.load() || since(last_tuned) < settings.linger_seconds * 1000ull;
    }

    void run() noexcept
    {
        try {
            // XAudio2 needs COM on this thread.
            HRESULT(WINAPI * co_initialize)(LPVOID, DWORD) = nullptr;
            void(WINAPI * co_uninitialize)() = nullptr;
            const HMODULE ole = system_library(L"ole32.dll");
            find(ole, "CoUninitialize", co_uninitialize);
            const bool com = find(ole, "CoInitializeEx", co_initialize) && co_uninitialize &&
                             SUCCEEDED(co_initialize(nullptr, 0u /* multithreaded */));
            HttpApi http;
            if (http.load())
                listen(http);
            else
                say("winhttp.dll is missing; no radio");
            if (com)
                co_uninitialize();
        } catch (...) {
            // Out of memory: the radio goes quiet, the game carries on.
        }
    }

    void listen(const HttpApi& http)
    {
        DWORD retry = kFirstRetryMs;
        std::string last_problem;
        for (;;) {
            if (!tuned.load() && !(settings.always_connected && begun.load())) {
                if (pause(50u))
                    return;
                continue;
            }
            bool played = false;
            const std::optional<std::string> problem = play_once(http, played);
            forget_titles();
            if (!problem) {
                retry = kFirstRetryMs;
                last_problem.clear();
                if (pause(0u))
                    return;
                continue; // tuned away long enough
            }
            if (played) {
                retry = kFirstRetryMs;
                last_problem.clear();
            }
            if (*problem != last_problem) // once, not on every retry
                say(*problem + "; retrying");
            last_problem = *problem;
            if (pause(retry))
                return;
            retry = std::min(retry * 2u, kLastRetryMs);
        }
    }

    // One connection. Nothing when the stream was closed on purpose.
    std::optional<std::string> play_once(const HttpApi& http, bool& played)
    {
        Connection connection(http);
        if (std::string problem = connection.open(settings.url, true); !problem.empty())
            return "stream: " + problem;
        IcyStream icy(connection.title_interval());
        std::vector<std::uint8_t> audio;
        Mp3Stream mp3;
        Pcm pcm;
        Output output(settings.volume, tuned, last_tick);
        std::array<std::uint8_t, 4096> bytes{};
        std::size_t undecoded = 0u;
        for (;;) {
            const auto buffered = [&]() -> std::uint64_t {
                return through_game.load() ? broadcast.ahead(::GetTickCount64()) * 1000u / Broadcast::kRate
                                           : output.pump() * (1000u / kBlocksPerSecond);
            };
            std::uint64_t queued_ms = 0u;
            while ((queued_ms = buffered()) >= kFullMs) {
                if (pause(50u) || !still_wanted())
                    return std::nullopt;
                if (output.lost())
                    return "the sound device went away";
            }
            if (pause(0u) || !still_wanted())
                return std::nullopt;
            const std::size_t got = connection.read(bytes);
            if (got == 0u)
                return "stream: the connection dropped";
            if (auto title = icy.split(std::span(bytes).first(got), audio))
                add_title(std::move(*title), queued_ms + kDecoderDelayMs);
            mp3.push(audio);
            undecoded += audio.size();
            while (mp3.next(pcm)) {
                undecoded = 0u;
                if (through_game.load())
                    broadcast.push(pcm.samples, pcm.channels, pcm.rate);
                else if (!output.add(pcm))
                    return "no working sound device";
                if (!played) {
                    played = true;
                    say("live: " + std::to_string(pcm.rate) + " Hz, " + std::to_string(pcm.channels) + " ch");
                }
            }
            if (undecoded > 256u * 1024u)
                return "the stream is not MP3; check the url setting";
        }
    }

    struct Title {
        ULONGLONG due;
        std::string text;
    };

    const Settings settings;
    Broadcast& broadcast;
    std::atomic<bool> through_game;
    std::atomic<bool> tuned{false};
    std::atomic<bool> begun{false}; // someone has listened: from then on it may stay connected
    std::atomic<ULONGLONG> last_tick{0u};
    std::atomic<ULONGLONG> last_tuned{0u};
    std::mutex mutex;
    std::condition_variable wake;
    bool stopping = false;        // under mutex
    std::vector<std::string> log; // under mutex
    std::deque<Title> titles;     // under mutex
    std::thread worker;           // last: it uses everything above
};

LivePlayer::LivePlayer(Settings settings, Broadcast& broadcast)
    : impl_(std::make_unique<Impl>(std::move(settings), broadcast))
{
}
LivePlayer::~LivePlayer() = default;

void LivePlayer::update(bool tuned) noexcept
{
    const ULONGLONG now = ::GetTickCount64();
    impl_->last_tick.store(now);
    if (tuned) {
        impl_->last_tuned.store(now);
        impl_->begun.store(true);
    }
    impl_->tuned.store(tuned);
}

void LivePlayer::play_outside_game() noexcept { impl_->through_game.store(false); }

std::string LivePlayer::title()
{
    const std::lock_guard lock(impl_->mutex);
    auto& titles = impl_->titles;
    const ULONGLONG now = ::GetTickCount64();
    while (titles.size() > 1u && titles[1].due <= now)
        titles.pop_front();
    return !titles.empty() && titles[0].due <= now ? titles[0].text : std::string{};
}

std::string LivePlayer::next_title()
{
    const std::lock_guard lock(impl_->mutex);
    return impl_->titles.empty() ? std::string{} : impl_->titles.back().text;
}

std::vector<std::string> LivePlayer::take_log()
{
    const std::lock_guard lock(impl_->mutex);
    return std::exchange(impl_->log, {});
}

} // namespace top2000
