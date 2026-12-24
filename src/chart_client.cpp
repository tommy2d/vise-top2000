// SPDX-License-Identifier: GPL-3.0-or-later
#include "chart_client.hpp"

#include "cover.hpp"
#include "http.hpp"
#include "panel.hpp"

#include <objbase.h>

#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>

namespace top2000 {
namespace {
constexpr std::size_t kMostBytes = 16u * 1024u * 1024u;
constexpr auto kFirstRetry = std::chrono::seconds(30);
constexpr auto kLastRetry = std::chrono::minutes(30);
} // namespace

struct ChartClient::Impl {
    explicit Impl(std::string s) : site(std::move(s)), worker([this] { run(); }) {}
    ~Impl()
    {
        {
            const std::lock_guard lock(mutex);
            stopping = true;
        }
        wake.notify_all();
        worker.join();
    }

    void run() noexcept
    {
        try {
            decltype(&::CoInitializeEx) co_initialize = nullptr; // for the covers
            top2000::find(system_library(L"ole32.dll"), "CoInitializeEx", co_initialize);
            if (co_initialize)
                (void)co_initialize(nullptr, COINIT_MULTITHREADED);
            HttpApi http;
            if (http.load() && load_chart(http))
                serve_songs(http);
        } catch (...) {
            // Out of memory: the radio goes on without the list.
        }
    }

    bool stopped()
    {
        const std::lock_guard lock(mutex);
        return stopping;
    }

    // Empty on success, otherwise what went wrong.
    std::string get(const HttpApi& http, const std::string& url, std::string& body)
    {
        Connection connection(http);
        body.clear();
        if (std::string problem = connection.open(url); !problem.empty())
            return problem;
        std::array<std::uint8_t, 16384> bytes{};
        while (const std::size_t got = connection.read(bytes)) {
            body.append(reinterpret_cast<const char*>(bytes.data()), got);
            if (body.size() > kMostBytes || stopped())
                return "stopped";
        }
        return {};
    }

    // False when the plugin stops first.
    bool load_chart(const HttpApi& http)
    {
        SYSTEMTIME today{};
        ::GetLocalTime(&today);
        const int year = today.wMonth == 12u ? today.wYear : today.wYear - 1; // the list comes out in December
        const std::string path = "/api/charts/npo-radio-2-top-2000-van-" + std::to_string(year) + "-12-25";
        std::chrono::seconds retry = kFirstRetry;
        for (bool told = false;;) {
            std::string body;
            std::string problem = get(http, site + path, body);
            Chart fresh;
            if (problem.empty() && !fresh.read(body, year))
                problem = "the answer is not the list";
            std::unique_lock lock(mutex);
            if (problem.empty()) {
                log.push_back("Top 2000 of " + std::to_string(year) + ": " + std::to_string(fresh.size()) + " songs");
                chart = std::move(fresh);
                return !stopping;
            }
            if (!told && !stopping)
                log.push_back("no Top 2000 list yet: " + problem + "; trying again later");
            told = true;
            if (wake.wait_for(lock, retry, [this] { return stopping; }))
                return false;
            retry = std::min<std::chrono::seconds>(retry * 2, kLastRetry);
        }
    }

    void serve_songs(const HttpApi& http)
    {
        for (;;) {
            Place place;
            {
                std::unique_lock lock(mutex);
                wake.wait(lock, [this] { return stopping || wanted; });
                if (stopping)
                    return;
                place = *std::exchange(wanted, std::nullopt);
                if (known.contains(place.now))
                    continue;
            }
            auto details = std::make_shared<Details>(); // whatever fails is just missing
            std::string body;
            if (!place.page.empty() && get(http, site + place.page, body).empty())
                details->summary = page_summary(body);
            if (!place.history.empty() && get(http, site + place.history, body).empty()) {
                const int id = page_song_id(body);
                if (id > 0 && get(http, site + "/api/statistics/positions/track/" + std::to_string(id), body).empty())
                    read_history(body, place, *details);
            }
            if (!place.cover.empty() && get(http, place.cover, body).empty())
                details->cover = decode_picture(body, kCoverSize);
            const std::lock_guard lock(mutex);
            if (known.size() >= 8u)
                known.clear();
            known[place.now] = std::move(details);
        }
    }

    const std::string site;
    std::mutex mutex;
    std::condition_variable wake;
    bool stopping = false;         // all under mutex
    Chart chart;
    std::optional<Place> wanted;
    std::map<int, std::shared_ptr<const Details>> known; // by place
    std::vector<std::string> log;
    std::thread worker;            // last: it uses everything above
};

ChartClient::ChartClient(std::string site) : impl_(std::make_unique<Impl>(std::move(site))) {}
ChartClient::~ChartClient() = default;

std::optional<Place> ChartClient::find(const std::string& title)
{
    const std::lock_guard lock(impl_->mutex);
    const Place* const place = impl_->chart.find(title);
    return place ? std::optional(*place) : std::nullopt;
}

std::shared_ptr<const Details> ChartClient::details(const Place& place)
{
    const std::lock_guard lock(impl_->mutex);
    if (const auto found = impl_->known.find(place.now); found != impl_->known.end())
        return found->second;
    impl_->wanted = place;
    impl_->wake.notify_all();
    return nullptr;
}

std::vector<std::string> ChartClient::take_log()
{
    const std::lock_guard lock(impl_->mutex);
    return std::exchange(impl_->log, {});
}

} // namespace top2000
