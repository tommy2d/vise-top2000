// SPDX-License-Identifier: GPL-3.0-or-later
#include "chart_client.hpp"

#include "http.hpp"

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
            HttpApi http;
            if (http.load() && load_chart(http))
                serve_pages(http);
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
    std::string get(const HttpApi& http, const std::string& path, std::string& body)
    {
        Connection connection(http);
        body.clear();
        if (std::string problem = connection.open(site + path); !problem.empty())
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
            std::string problem = get(http, path, body);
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

    void serve_pages(const HttpApi& http)
    {
        for (;;) {
            std::string page;
            {
                std::unique_lock lock(mutex);
                wake.wait(lock, [this] { return stopping || wanted != fetched; });
                if (stopping)
                    return;
                page = wanted;
            }
            std::string body;
            const bool ok = get(http, page, body).empty(); // without a page there is just no summary
            std::string text = ok ? page_summary(body) : std::string{};
            const std::lock_guard lock(mutex);
            fetched = std::move(page);
            fetched_text = std::move(text);
        }
    }

    const std::string site;
    std::mutex mutex;
    std::condition_variable wake;
    bool stopping = false;         // all under mutex
    Chart chart;
    std::string wanted, fetched, fetched_text;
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

std::optional<std::string> ChartClient::summary(const std::string& page)
{
    const std::lock_guard lock(impl_->mutex);
    if (page.empty())
        return std::string{};
    if (impl_->fetched == page)
        return impl_->fetched_text;
    impl_->wanted = page;
    impl_->wake.notify_all();
    return std::nullopt;
}

std::vector<std::string> ChartClient::take_log()
{
    const std::lock_guard lock(impl_->mutex);
    return std::exchange(impl_->log, {});
}

} // namespace top2000
