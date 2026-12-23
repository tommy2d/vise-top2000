// SPDX-License-Identifier: GPL-3.0-or-later
#include "live_player.hpp"

#include "icy_stream.hpp"
#include "mp3_stream.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <winhttp.h>
#include <xaudio2.h>

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cwchar>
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

// Every system library past kernel32 is loaded at run time, as in the other
// VISE plugins, so a missing one costs the radio and not the plugin load.
template <class Fn>
bool find(HMODULE module, const char* name, Fn& out) noexcept
{
    out = module ? reinterpret_cast<Fn>(reinterpret_cast<void*>(::GetProcAddress(module, name))) : nullptr;
    return out != nullptr;
}

HMODULE system_library(const wchar_t* name) noexcept
{
    return ::LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
}

struct HttpApi {
    decltype(&::WinHttpOpen) open = nullptr;
    decltype(&::WinHttpSetTimeouts) set_timeouts = nullptr;
    decltype(&::WinHttpCrackUrl) crack_url = nullptr;
    decltype(&::WinHttpConnect) connect = nullptr;
    decltype(&::WinHttpOpenRequest) open_request = nullptr;
    decltype(&::WinHttpSendRequest) send = nullptr;
    decltype(&::WinHttpReceiveResponse) receive = nullptr;
    decltype(&::WinHttpQueryHeaders) query_headers = nullptr;
    decltype(&::WinHttpReadData) read = nullptr;
    decltype(&::WinHttpCloseHandle) close = nullptr;

    bool load() noexcept
    {
        const HMODULE m = system_library(L"winhttp.dll");
        return find(m, "WinHttpOpen", open) && find(m, "WinHttpSetTimeouts", set_timeouts) &&
               find(m, "WinHttpCrackUrl", crack_url) && find(m, "WinHttpConnect", connect) &&
               find(m, "WinHttpOpenRequest", open_request) && find(m, "WinHttpSendRequest", send) &&
               find(m, "WinHttpReceiveResponse", receive) && find(m, "WinHttpQueryHeaders", query_headers) &&
               find(m, "WinHttpReadData", read) && find(m, "WinHttpCloseHandle", close);
    }
};

class Connection {
public:
    explicit Connection(const HttpApi& api) noexcept : api_(api) {}
    ~Connection()
    {
        for (const HINTERNET handle : {request_, connect_, session_}) {
            if (handle)
                api_.close(handle);
        }
    }
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    // Empty on success, otherwise what went wrong.
    std::string open(const std::string& url)
    {
        const std::wstring wide(url.begin(), url.end()); // URLs are ASCII
        std::array<wchar_t, 256> host{};
        std::array<wchar_t, 2048> path{};
        URL_COMPONENTS parts{};
        parts.dwStructSize = sizeof(parts);
        parts.lpszHostName = host.data();
        parts.dwHostNameLength = static_cast<DWORD>(host.size());
        parts.lpszUrlPath = path.data();
        parts.dwUrlPathLength = static_cast<DWORD>(path.size());
        if (!api_.crack_url(wide.c_str(), 0u, 0u, &parts))
            return "the url setting is not a valid address";
        session_ = api_.open(L"VISE-Radio/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                             WINHTTP_NO_PROXY_BYPASS, 0u);
        if (!session_)
            return failed("open");
        // Short waits: shutdown joins this thread, so it bounds the time to quit too.
        api_.set_timeouts(session_, 3000, 3000, 3000, 4000);
        connect_ = api_.connect(session_, host.data(), parts.nPort, 0u);
        if (!connect_)
            return failed("connect");
        request_ = api_.open_request(connect_, L"GET", path.data(), nullptr, WINHTTP_NO_REFERER,
                                     WINHTTP_DEFAULT_ACCEPT_TYPES,
                                     parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0u);
        if (!request_)
            return failed("request");
        if (!api_.send(request_, L"Icy-MetaData: 1", static_cast<DWORD>(-1),  WINHTTP_NO_REQUEST_DATA, 0u, 0u, 0u) ||
            !api_.receive(request_, nullptr))
            return failed("request");
        DWORD status = 0u;
        DWORD size = sizeof(status);
        if (!api_.query_headers(request_, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX))
            return failed("response");
        if (status != 200u)
            return "the server answered HTTP " + std::to_string(status);
        std::array<wchar_t, 16> interval{};
        size = sizeof(interval) - sizeof(wchar_t);
        if (api_.query_headers(request_, WINHTTP_QUERY_CUSTOM, L"icy-metaint", interval.data(), &size,
                               WINHTTP_NO_HEADER_INDEX))
            title_interval_ = std::wcstoul(interval.data(), nullptr, 10);
        return {};
    }

    [[nodiscard]] std::size_t title_interval() const noexcept { return title_interval_; }

    // 0 at the end of the stream or on an error.
    std::size_t read(std::span<std::uint8_t> into) noexcept
    {
        DWORD got = 0u;
        return api_.read(request_, into.data(), static_cast<DWORD>(into.size()), &got) ? got : 0u;
    }

private:
    static std::string failed(const char* step)
    {
        return std::string(step) + " failed (Windows error " + std::to_string(::GetLastError()) + ")";
    }

    const HttpApi& api_;
    HINTERNET session_ = nullptr;
    HINTERNET connect_ = nullptr;
    HINTERNET request_ = nullptr;
    std::size_t title_interval_ = 0u;
};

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
            if (!settings.always_connected && !tuned.load()) {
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
        if (std::string problem = connection.open(settings.url); !problem.empty())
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
    if (tuned)
        impl_->last_tuned.store(now);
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

std::vector<std::string> LivePlayer::take_log()
{
    const std::lock_guard lock(impl_->mutex);
    return std::exchange(impl_->log, {});
}

} // namespace top2000
