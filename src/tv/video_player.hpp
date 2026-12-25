// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Plays the live video of NPO Radio 2: gets the link from the station's site,
// downloads and decodes it, plays the sound and hands out the pictures when
// they are due. Everything happens on threads of its own.

#include "decoder.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace top2000::tv {

struct PlayerSettings {
    std::string info_url = "https://www.nporadio2.nl/api/miniplayer/info?channel=npo-radio-2";
    std::string stream; // an HLS address to play instead of asking the site
    int quality = 720;
};

class VideoPlayer {
public:
    using Show = std::function<void(const Frame&)>; // on a thread of the player
    VideoPlayer(PlayerSettings settings, Show show);
    ~VideoPlayer(); // waits for downloads to stop: seconds at worst, so not on the game's thread
    VideoPlayer(const VideoPlayer&) = delete;
    VideoPlayer& operator=(const VideoPlayer&) = delete;

    void stop() noexcept; // silent at once; the destructor does the rest

    // Loudness, 0 to 1. Call it every game tick: when the calls stop (game
    // paused or loading), the sound goes away by itself.
    void volume(float value) noexcept;

    [[nodiscard]] bool playing() const noexcept;
    [[nodiscard]] std::vector<std::string> take_log();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace top2000::tv
