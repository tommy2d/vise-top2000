// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Fetches the Top 2000 list once, and what the site knows about a song when
// asked, on a thread of its own.

#include "chart.hpp"

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace top2000 {

class ChartClient {
public:
    explicit ChartClient(std::string site);
    ~ChartClient();
    ChartClient(const ChartClient&) = delete;
    ChartClient& operator=(const ChartClient&) = delete;

    // Nothing while the list is not there, or when the song is not in it.
    [[nodiscard]] std::optional<Place> find(const std::string& title);

    // What the site knows about the song at that place. The first call starts
    // fetching it; there is nothing until that is done.
    [[nodiscard]] std::shared_ptr<const Details> details(const Place& place);

    // Lines for the host log.
    [[nodiscard]] std::vector<std::string> take_log();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace top2000
