// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Fetches the Top 2000 list once, and the page of a song when asked, on a
// thread of its own.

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

    // What the site tells about the song of `page`, once it is fetched. Empty
    // when it tells nothing.
    [[nodiscard]] std::optional<std::string> summary(const std::string& page);

    // Lines for the host log.
    [[nodiscard]] std::vector<std::string> take_log();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace top2000
