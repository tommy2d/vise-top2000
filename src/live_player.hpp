#pragma once
// Plays the live stream on its own thread (WinHTTP -> MP3 -> XAudio2).
//
// The stream keeps running while muted, so tuning back in lands on what is on
// air now, not on where the listener left off.

#include "radio_logic.hpp"

#include <memory>
#include <string>
#include <vector>

namespace top2000 {

class LivePlayer {
public:
    explicit LivePlayer(Settings settings);
    ~LivePlayer(); // stops and joins; never call it from DllMain
    LivePlayer(const LivePlayer&) = delete;
    LivePlayer& operator=(const LivePlayer&) = delete;

    // Call every game tick. When the calls stop (game paused or loading) the
    // sound fades out by itself.
    void update(bool tuned) noexcept;

    // The song or programme being heard now; empty when unknown.
    [[nodiscard]] std::string title();

    // Lines for the host log, which only the game thread may write.
    [[nodiscard]] std::vector<std::string> take_log();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace top2000
