// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// NV12 (BT.709, video range) to the 32-bit pixels of the render target.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace top2000::tv {

class PictureWriter {
public:
    // linear: the target has no colour curve of its own, so the picture gets it here.
    void write(const std::uint8_t* nv12, int width, int height, std::uint8_t* to, std::size_t pitch, int to_width,
               int to_height, bool bgr, bool linear)
    {
        const auto columns = static_cast<std::size_t>(to_width);
        for (Row& row : rows_) {
            row.y = -1;
            row.pixels.resize(columns);
        }
        out_.resize(columns);
        if (linear && !std::exchange(has_curve_, true)) {
            for (std::size_t i = 0; i < curve_.size(); ++i)
                curve_[i] = static_cast<std::uint8_t>(std::lround(std::pow(static_cast<double>(i) / 255.0, 2.2) * 255.0));
        }
        for (int y = 0; y < to_height; ++y) {
            // 8 bits of fraction between two rows of the picture.
            const int at = std::clamp((2 * y + 1) * height * 128 / to_height - 128, 0, (height - 1) * 256);
            const std::uint32_t* a = row(nv12, width, height, at >> 8, to_width, bgr);
            const auto weight = static_cast<std::uint32_t>(at & 255);
            const std::uint32_t* b = weight ? row(nv12, width, height, (at >> 8) + 1, to_width, bgr) : a;
            for (std::size_t x = 0; x < columns; ++x) {
                const std::uint32_t even = (a[x] & 0xFF00FFu) * (256u - weight) + (b[x] & 0xFF00FFu) * weight;
                const std::uint32_t odd = (a[x] >> 8u & 0xFFu) * (256u - weight) + (b[x] >> 8u & 0xFFu) * weight;
                out_[x] = 0xFF000000u | (even >> 8u & 0xFF00FFu) | (odd & 0xFF00u);
            }
            if (linear) {
                for (std::uint32_t& p : out_)
                    p = 0xFF000000u | curve_[p & 255u] | std::uint32_t{curve_[p >> 8u & 255u]} << 8u |
                        std::uint32_t{curve_[p >> 16u & 255u]} << 16u;
            }
            std::memcpy(to + static_cast<std::size_t>(y) * pitch, out_.data(), columns * 4u);
        }
    }

private:
    struct Row {
        int y = -1;
        std::vector<std::uint32_t> pixels;
    };

    const std::uint32_t* row(const std::uint8_t* nv12, int width, int height, int y, int to_width, bool bgr)
    {
        Row& row = rows_[static_cast<std::size_t>(y & 1)];
        if (row.y == y)
            return row.pixels.data();
        row.y = y;
        const std::uint8_t* luma = nv12 + static_cast<std::ptrdiff_t>(y) * width;
        const std::uint8_t* chroma = nv12 + static_cast<std::ptrdiff_t>(height + y / 2) * width;
        for (int x = 0; x < to_width; ++x) {
            const int from = width == to_width ? x : static_cast<int>(std::int64_t{x} * width / to_width);
            const int l = (luma[from] - 16) * 298 + 128;
            const int u = chroma[from & ~1] - 128;
            const int v = chroma[from | 1] - 128;
            const auto r = static_cast<std::uint32_t>(std::clamp((l + 459 * v) >> 8, 0, 255));
            const auto g = static_cast<std::uint32_t>(std::clamp((l - 55 * u - 136 * v) >> 8, 0, 255));
            const auto b = static_cast<std::uint32_t>(std::clamp((l + 541 * u) >> 8, 0, 255));
            row.pixels[static_cast<std::size_t>(x)] = bgr ? b | g << 8u | r << 16u : r | g << 8u | b << 16u;
        }
        return row.pixels.data();
    }

    std::array<Row, 2> rows_;
    std::vector<std::uint32_t> out_;
    std::array<std::uint8_t, 256> curve_{};
    bool has_curve_ = false;
};

} // namespace top2000::tv
