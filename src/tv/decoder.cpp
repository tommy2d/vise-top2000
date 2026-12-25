// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <initguid.h>
#include <objbase.h>

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>

#include "decoder.hpp"

#include "../http.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>

namespace top2000::tv {
namespace {

constexpr GUID kH264Decoder{0x62CE7E72, 0x4C71, 0x4D20, {0xB1, 0x5D, 0x45, 0x28, 0x31, 0xA8, 0x7D, 0x9D}};
constexpr GUID kAacDecoder{0x32D186A7, 0x218F, 0x4C75, {0x88, 0x76, 0xDD, 0x77, 0x27, 0x3A, 0x89, 0x99}};

struct Api {
    decltype(&::MFStartup) startup = nullptr;
    decltype(&::MFShutdown) shutdown = nullptr;
    decltype(&::MFCreateMediaType) media_type = nullptr;
    decltype(&::MFCreateSample) sample = nullptr;
    decltype(&::MFCreateMemoryBuffer) buffer = nullptr;
    decltype(&::CoInitializeEx) co_init = nullptr;
    decltype(&::CoUninitialize) co_uninit = nullptr;
    decltype(&::CoCreateInstance) create = nullptr;
    bool ok = false;
};
const Api& api()
{
    static const Api found = [] {
        Api a;
        // Not in the N editions of Windows unless the Media Feature Pack is there.
        const HMODULE mf = system_library(L"mfplat.dll");
        const HMODULE ole = system_library(L"ole32.dll");
        a.ok = find(mf, "MFStartup", a.startup) && find(mf, "MFShutdown", a.shutdown) &&
               find(mf, "MFCreateMediaType", a.media_type) && find(mf, "MFCreateSample", a.sample) &&
               find(mf, "MFCreateMemoryBuffer", a.buffer) && find(ole, "CoInitializeEx", a.co_init) &&
               find(ole, "CoUninitialize", a.co_uninit) && find(ole, "CoCreateInstance", a.create);
        return a;
    }();
    return found;
}

template <class T>
class Com {
public:
    Com() = default;
    ~Com() { reset(); }
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    T** put() noexcept
    {
        reset();
        return &it_;
    }
    void reset() noexcept
    {
        if (it_)
            it_->Release();
        it_ = nullptr;
    }
    [[nodiscard]] T* get() const noexcept { return it_; }
    T* operator->() const noexcept { return it_; }
    explicit operator bool() const noexcept { return it_ != nullptr; }

private:
    T* it_ = nullptr;
};

std::string failed(const char* step, HRESULT hr)
{
    std::array<char, 96> text{};
    std::snprintf(text.data(), text.size(), "%s failed (0x%08lX)", step, static_cast<unsigned long>(hr));
    return text.data();
}

// One decoder: compressed bytes in, samples out.
struct Transform {
    Com<IMFTransform> mft;
    Com<IMFSample> room; // for the output, when the decoder does not bring its own
    DWORD room_size = 0u;
    GUID wanted{};

    std::string create(const GUID& id)
    {
        if (!api().ok)
            return "Windows' media decoders are missing (an N edition without the Media Feature Pack?)";
        const HRESULT hr = api().create(id, nullptr, CLSCTX_INPROC_SERVER, IID_IMFTransform,
                                        reinterpret_cast<void**>(mft.put()));
        return FAILED(hr) ? failed("decoder", hr) : "";
    }
    std::string choose_output()
    {
        for (DWORD i = 0;; ++i) {
            Com<IMFMediaType> type;
            HRESULT hr = mft->GetOutputAvailableType(0u, i, type.put());
            if (FAILED(hr))
                return failed("output type", hr);
            GUID sub{};
            if (FAILED(type->GetGUID(MF_MT_SUBTYPE, &sub)) || sub != wanted)
                continue;
            hr = mft->SetOutputType(0u, type.get(), 0u);
            return FAILED(hr) ? failed("setting the output", hr) : "";
        }
    }
    HRESULT send(Bytes data, LONGLONG time)
    {
        Com<IMFMediaBuffer> buffer;
        Com<IMFSample> sample;
        BYTE* to = nullptr;
        HRESULT hr = api().buffer(static_cast<DWORD>(data.size()), buffer.put());
        if (SUCCEEDED(hr))
            hr = buffer->Lock(&to, nullptr, nullptr);
        if (SUCCEEDED(hr)) {
            std::memcpy(to, data.data(), data.size());
            buffer->Unlock();
            hr = buffer->SetCurrentLength(static_cast<DWORD>(data.size()));
        }
        if (SUCCEEDED(hr))
            hr = api().sample(sample.put());
        if (SUCCEEDED(hr))
            hr = sample->AddBuffer(buffer.get());
        if (SUCCEEDED(hr))
            hr = sample->SetSampleTime(time);
        return SUCCEEDED(hr) ? mft->ProcessInput(0u, sample.get(), 0u) : hr;
    }
    // got(bytes, time) for everything that is ready.
    template <class Got, class Changed>
    std::string receive(Got&& got, Changed&& changed)
    {
        for (;;) {
            MFT_OUTPUT_STREAM_INFO info{};
            HRESULT hr = mft->GetOutputStreamInfo(0u, &info);
            if (FAILED(hr))
                return failed("stream info", hr);
            const bool brings = (info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES |
                                                 MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0u;
            if (!brings && (!room || room_size < info.cbSize)) {
                Com<IMFMediaBuffer> buffer;
                room_size = std::max<DWORD>(info.cbSize, 4096u);
                hr = api().buffer(room_size, buffer.put());
                if (SUCCEEDED(hr))
                    hr = api().sample(room.put());
                if (SUCCEEDED(hr))
                    hr = room->AddBuffer(buffer.get());
                if (FAILED(hr))
                    return failed("output buffer", hr);
            }
            if (!brings) { // empty it again: Windows' AAC decoder counts what is in it as taken
                Com<IMFMediaBuffer> buffer;
                hr = room->GetBufferByIndex(0u, buffer.put());
                if (SUCCEEDED(hr))
                    hr = buffer->SetCurrentLength(0u);
                if (FAILED(hr))
                    return failed("output buffer", hr);
            }
            MFT_OUTPUT_DATA_BUFFER out{};
            out.pSample = brings ? nullptr : room.get();
            DWORD status = 0u;
            hr = mft->ProcessOutput(0u, 1u, &out, &status);
            if (out.pEvents)
                out.pEvents->Release();
            Com<IMFSample> theirs;
            if (brings)
                *theirs.put() = out.pSample;
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT)
                return {};
            if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
                if (std::string problem = choose_output(); !problem.empty())
                    return problem;
                changed();
                continue;
            }
            if (FAILED(hr))
                return failed("decoding", hr);
            if (!out.pSample)
                continue;
            LONGLONG time = 0;
            (void)out.pSample->GetSampleTime(&time);
            Com<IMFMediaBuffer> buffer;
            BYTE* from = nullptr;
            DWORD size = 0u;
            if (SUCCEEDED(out.pSample->ConvertToContiguousBuffer(buffer.put())) &&
                SUCCEEDED(buffer->Lock(&from, nullptr, &size))) {
                got(Bytes{from, size}, time);
                buffer->Unlock();
            }
        }
    }
};

} // namespace

ComScope::ComScope()
{
    if (!api().ok)
        return;
    com_ = SUCCEEDED(api().co_init(nullptr, COINIT_MULTITHREADED));
    ready_ = SUCCEEDED(api().startup(MF_VERSION, MFSTARTUP_LITE));
}
ComScope::~ComScope()
{
    if (ready_)
        (void)api().shutdown();
    if (com_)
        api().co_uninit();
}

struct VideoDecoder::Impl {
    Transform decoder;
    int width = 0;   // of the picture
    int height = 0;
    int stride = 0;  // of the decoder's memory
    int rows = 0;
    std::vector<double> waiting; // times of the pictures sent in, in order

    // The stream's own time of the picture that came out. Pictures come out in
    // the order of their times, but not every decoder keeps those times exact.
    double time_of(double theirs)
    {
        if (waiting.empty())
            return theirs;
        auto it = std::find_if(waiting.begin(), waiting.end(), [&](double t) { return std::abs(t - theirs) < 0.002; });
        if (it == waiting.end())
            it = waiting.begin();
        const double time = *it;
        waiting.erase(waiting.begin(), it + 1);
        return time;
    }

    void look()
    {
        Com<IMFMediaType> type;
        UINT64 size = 0u;
        if (FAILED(decoder.mft->GetOutputCurrentType(0u, type.put())) ||
            FAILED(type->GetUINT64(MF_MT_FRAME_SIZE, &size)))
            return;
        width = stride = static_cast<int>(size >> 32u);
        height = rows = static_cast<int>(size & 0xFFFFFFFFu);
        UINT32 step = 0u;
        if (SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, &step)) && static_cast<INT32>(step) >= width)
            stride = static_cast<int>(step);
        MFVideoArea area{};
        if (SUCCEEDED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof(area),
                                    nullptr)) &&
            area.Area.cx > 0 && area.Area.cx <= width && area.Area.cy > 0 && area.Area.cy <= height) {
            width = static_cast<int>(area.Area.cx) & ~1;
            height = static_cast<int>(area.Area.cy) & ~1;
        }
    }
    FramePtr copy(Bytes from, double time) const
    {
        if (width <= 0 || height <= 0 ||
            from.size() < std::size_t(stride) * static_cast<std::size_t>(rows) * 3u / 2u)
            return nullptr;
        auto frame = std::make_shared<Frame>();
        frame->width = width;
        frame->height = height;
        frame->time = time;
        const auto w = static_cast<std::size_t>(width);
        frame->nv12.resize(w * static_cast<std::size_t>(height) * 3u / 2u);
        std::uint8_t* to = frame->nv12.data();
        for (int plane = 0; plane < 2; ++plane) {
            const std::uint8_t* row = from.data() + (plane ? std::size_t(stride) * static_cast<std::size_t>(rows) : 0u);
            for (int y = 0; y < (plane ? height / 2 : height); ++y, row += stride, to += w)
                std::memcpy(to, row, w);
        }
        return frame;
    }
};

VideoDecoder::VideoDecoder() : impl_(std::make_unique<Impl>()) {}
VideoDecoder::~VideoDecoder() = default;

std::string VideoDecoder::open()
{
    Transform& d = impl_->decoder;
    if (std::string problem = d.create(kH264Decoder); !problem.empty())
        return "video " + problem;
    Com<IMFMediaType> type;
    HRESULT hr = api().media_type(type.put());
    if (SUCCEEDED(hr))
        hr = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(hr))
        hr = type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    if (SUCCEEDED(hr))
        hr = type->SetUINT64(MF_MT_FRAME_SIZE, UINT64{1280u} << 32u | 720u); // the stream itself corrects it
    if (SUCCEEDED(hr))
        hr = type->SetUINT64(MF_MT_FRAME_RATE, UINT64{25u} << 32u | 1u);
    if (SUCCEEDED(hr))
        hr = type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_MixedInterlaceOrProgressive);
    if (SUCCEEDED(hr))
        hr = d.mft->SetInputType(0u, type.get(), 0u);
    if (FAILED(hr))
        return failed("video input type", hr);
    d.wanted = MFVideoFormat_NV12;
    if (std::string problem = d.choose_output(); !problem.empty())
        return "video " + problem;
    impl_->look();
    (void)d.mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0u);
    (void)d.mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0u);
    return {};
}

std::string VideoDecoder::decode(Bytes unit, double time, const std::function<void(FramePtr)>& got)
{
    if (unit.empty())
        return {};
    Transform& d = impl_->decoder;
    const auto receive = [&] {
        return d.receive(
            [&](Bytes bytes, LONGLONG at) {
                if (auto frame = impl_->copy(bytes, impl_->time_of(static_cast<double>(at) / 1e7)))
                    got(std::move(frame));
            },
            [&] { impl_->look(); });
    };
    for (int tries = 0;; ++tries) {
        const HRESULT hr = d.send(unit, static_cast<LONGLONG>(time * 1e7));
        if (hr == MF_E_NOTACCEPTING && tries == 0) {
            if (std::string problem = receive(); !problem.empty())
                return "video " + problem;
            continue;
        }
        if (FAILED(hr))
            return failed("video input", hr);
        impl_->waiting.insert(std::upper_bound(impl_->waiting.begin(), impl_->waiting.end(), time), time);
        const std::string problem = receive();
        return problem.empty() ? problem : "video " + problem;
    }
}

struct AudioDecoder::Impl {
    Transform decoder;
};

AudioDecoder::AudioDecoder() : impl_(std::make_unique<Impl>()) {}
AudioDecoder::~AudioDecoder() = default;

std::string AudioDecoder::open(const AacSegment& format)
{
    Transform& d = impl_->decoder;
    if (std::string problem = d.create(kAacDecoder); !problem.empty())
        return "sound " + problem;
    // What follows WAVEFORMATEX in HEAACWAVEINFO: raw AAC, and its AudioSpecificConfig.
    std::array<UINT8, 14> user{};
    user[2] = 0x29u; // AAC profile, level 2
    user[12] = format.config[0];
    user[13] = format.config[1];
    Com<IMFMediaType> type;
    HRESULT hr = api().media_type(type.put());
    if (SUCCEEDED(hr))
        hr = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    if (SUCCEEDED(hr))
        hr = type->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
    const std::pair<const GUID*, int> numbers[] = {{&MF_MT_AUDIO_SAMPLES_PER_SECOND, format.rate},
                                                   {&MF_MT_AUDIO_NUM_CHANNELS, format.channels},
                                                   {&MF_MT_AUDIO_BITS_PER_SAMPLE, 16},
                                                   {&MF_MT_AUDIO_BLOCK_ALIGNMENT, 1},
                                                   {&MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 20000},
                                                   {&MF_MT_AAC_PAYLOAD_TYPE, 0},
                                                   {&MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, 0x29}};
    for (const auto& [key, value] : numbers) {
        if (SUCCEEDED(hr))
            hr = type->SetUINT32(*key, static_cast<UINT32>(value));
    }
    if (SUCCEEDED(hr))
        hr = type->SetBlob(MF_MT_USER_DATA, user.data(), static_cast<UINT32>(user.size()));
    if (SUCCEEDED(hr))
        hr = d.mft->SetInputType(0u, type.get(), 0u);
    if (FAILED(hr))
        return failed("sound input type", hr);
    d.wanted = MFAudioFormat_PCM;
    if (std::string problem = d.choose_output(); !problem.empty())
        return "sound " + problem;
    (void)d.mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0u);
    (void)d.mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0u);
    return {};
}

std::string AudioDecoder::decode(Bytes frame, std::vector<std::int16_t>& out)
{
    Transform& d = impl_->decoder;
    const HRESULT hr = d.send(frame, 0);
    if (FAILED(hr))
        return failed("sound input", hr);
    const std::string problem = d.receive(
        [&](Bytes bytes, LONGLONG) {
            const std::size_t old = out.size();
            out.resize(old + bytes.size() / 2u);
            std::memcpy(out.data() + old, bytes.data(), bytes.size() / 2u * 2u);
        },
        [] {});
    return problem.empty() ? problem : "sound " + problem;
}

} // namespace top2000::tv
