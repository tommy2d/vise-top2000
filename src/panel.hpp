// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The panel about the song on air, drawn through VISE's overlay. Its place and
// look follow the "Now playing" card of Custom Radio (see NOTICE.md).

#include "chart.hpp"

#include <vise.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace top2000 {

inline constexpr std::uint32_t kCoverSize = 192u; // pixels, square

struct Panel {
    std::string station;
    Song song;
    std::optional<Place> place;
    Details details;
};

// `canvas` holds the cover; 0 for none. Returns the height in pixels.
float draw_panel(const vise_draw_api_v1& draw, const Panel& panel, std::uint32_t canvas, bool right, float alpha);

} // namespace top2000
