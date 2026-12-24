// SPDX-License-Identifier: GPL-3.0-or-later
#include "cover.hpp"

#include "http.hpp"

#include <objbase.h>
#include <wincodec.h>

namespace top2000 {
namespace {

// Spelled out, so that no import library is needed.
constexpr GUID kFactoryClass{0xcacaf262, 0x9370, 0x4615, {0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a}};
constexpr GUID kFactory{0xec5ec8a9, 0xc395, 0x4314, {0x9c, 0x77, 0x54, 0xd7, 0xa9, 0x35, 0xff, 0x70}};
constexpr GUID kRgba{0xf5c7ad2d, 0x6a8d, 0x43dd, {0xa7, 0xa8, 0xa2, 0x99, 0x35, 0x26, 0x1a, 0xe9}};

template <class T>
struct Com {
    T* it = nullptr;
    Com() = default;
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    ~Com()
    {
        if (it)
            it->Release();
    }
    T* operator->() const noexcept { return it; }
};

} // namespace

std::vector<std::uint8_t> decode_picture(const std::string& bytes, std::uint32_t size)
{
    decltype(&::CoCreateInstance) create = nullptr;
    if (bytes.empty() || !find(system_library(L"ole32.dll"), "CoCreateInstance", create))
        return {};
    Com<IWICImagingFactory> factory;
    Com<IWICStream> stream;
    Com<IWICBitmapDecoder> decoder;
    Com<IWICBitmapFrameDecode> frame;
    Com<IWICBitmapScaler> scaler;
    Com<IWICFormatConverter> pixels;
    std::vector<std::uint8_t> out(std::size_t{size} * size * 4u);
    auto* const data = reinterpret_cast<BYTE*>(const_cast<char*>(bytes.data())); // only read
    const bool ok =
        SUCCEEDED(create(kFactoryClass, nullptr, CLSCTX_INPROC_SERVER, kFactory, reinterpret_cast<void**>(&factory.it))) &&
        SUCCEEDED(factory->CreateStream(&stream.it)) &&
        SUCCEEDED(stream->InitializeFromMemory(data, static_cast<DWORD>(bytes.size()))) &&
        SUCCEEDED(factory->CreateDecoderFromStream(stream.it, nullptr, WICDecodeMetadataCacheOnDemand, &decoder.it)) &&
        SUCCEEDED(decoder->GetFrame(0u, &frame.it)) && SUCCEEDED(factory->CreateBitmapScaler(&scaler.it)) &&
        SUCCEEDED(scaler->Initialize(frame.it, size, size, WICBitmapInterpolationModeFant)) &&
        SUCCEEDED(factory->CreateFormatConverter(&pixels.it)) &&
        SUCCEEDED(pixels->Initialize(scaler.it, kRgba, WICBitmapDitherTypeNone, nullptr, 0.0,
                                     WICBitmapPaletteTypeCustom)) &&
        SUCCEEDED(pixels->CopyPixels(nullptr, size * 4u, static_cast<UINT>(out.size()), out.data()));
    return ok ? out : std::vector<std::uint8_t>{};
}

} // namespace top2000
