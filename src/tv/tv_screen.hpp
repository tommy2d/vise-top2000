// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Puts pictures into a render target of the game, which the game itself shows
// on a television. The method is ViceTV's; see NOTICE.md.
//
// The game makes the render target (a native does) in a size it does not use
// itself, and hooks on Direct3D 12 recognise it by that size. Each picture is
// then copied into it on the game's own queue, between the game's own work.

#include "decoder.hpp"

#include <memory>
#include <string>
#include <vector>

namespace top2000::tv {

inline constexpr int kTargetWidth = 1280;
inline constexpr int kTargetHeight = 1084;

class TvScreen {
public:
    // One for the whole process: hooks in Direct3D stay until the game closes.
    static TvScreen& get();

    void start();                         // looks for Direct3D on a thread of its own
    [[nodiscard]] bool ready() const noexcept;
    [[nodiscard]] bool failed() const noexcept;

    void active(bool on) noexcept;        // whether pictures go to the game
    void feed(const Frame& frame);        // on one thread at a time
    [[nodiscard]] unsigned copies() const noexcept; // into the render target, so far
    [[nodiscard]] std::string status() const;       // for the log
    [[nodiscard]] std::vector<std::string> take_log();

private:
    TvScreen();
    ~TvScreen() = delete;
};

} // namespace top2000::tv
