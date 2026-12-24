// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A see-through window over the game for the panel, for when VISE's overlay is
// not there. VISE leaves it out to keep frame generation working; a window of
// its own touches nothing of the game's rendering.

#include "panel.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <thread>

namespace top2000 {

class PanelWindow {
public:
    struct View {
        std::shared_ptr<const Panel> panel; // null: nothing to show
        bool right = false;
        float alpha = 0.0f;
    };
    // `view` is called on the window's thread.
    explicit PanelWindow(std::function<View()> view);
    ~PanelWindow();
    PanelWindow(const PanelWindow&) = delete;
    PanelWindow& operator=(const PanelWindow&) = delete;

    // True while there is a game window to show the panel on.
    [[nodiscard]] bool ready() const noexcept { return ready_.load(); }

private:
    void run();

    std::function<View()> view_;
    std::atomic<bool> ready_{false};
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

} // namespace top2000
