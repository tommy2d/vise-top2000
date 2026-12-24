// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Turns a downloaded cover picture into pixels, with Windows' own decoders.

#include <cstdint>
#include <string>
#include <vector>

namespace top2000 {

// `size` x `size` RGBA pixels; empty when it is not a picture. The thread needs COM.
std::vector<std::uint8_t> decode_picture(const std::string& bytes, std::uint32_t size);

} // namespace top2000
