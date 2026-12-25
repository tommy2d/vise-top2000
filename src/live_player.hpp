// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Receives the live stream on its own thread (WinHTTP -> MP3) and hands it to
// the game's radios, or plays it itself (XAudio2) when the game will not have it.
//
// It connects when someone first listens. The stream keeps running while muted, so tuning back in lands on what is on
// air now, not on where the listener left off.

#include "broadcast.hpp"
#include "radio_logic.hpp"

#include <memory>
#include <string>
#include <vector>

namespace top2000 {

class LivePlayer {
public:
    LivePlayer(Settings settings, Broadcast& broadcast);
    ~LivePlayer(); // stops and joins; never call it from DllMain
    LivePlayer(const LivePlayer&) = delete;
    LivePlayer& operator=(const LivePlayer&) = delete;

    // Call every game tick. When the calls stop (game paused or loading) the
    // sound fades out by itself.
    void update(bool tuned) noexcept;

    // Stop feeding the broadcast to the game and play it here instead.
    void play_outside_game() noexcept;

    // The song or programme being heard now; empty when unknown.
    [[nodiscard]] std::string title();
    // The last one received, a few seconds before it is heard.
    [[nodiscard]] std::string next_title();

    // Lines for the host log, which only the game thread may write.
    [[nodiscard]] std::vector<std::string> take_log();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace top2000
