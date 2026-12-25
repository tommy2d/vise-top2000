// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// HTTP(S) downloads through WinHTTP.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <winhttp.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cwchar>
#include <span>
#include <string>

namespace top2000 {

// Every system library past kernel32 is loaded at run time, as in the other
// VISE plugins, so a missing one costs the radio and not the plugin load.
template <class Fn>
bool find(HMODULE module, const char* name, Fn& out) noexcept
{
    out = module ? reinterpret_cast<Fn>(reinterpret_cast<void*>(::GetProcAddress(module, name))) : nullptr;
    return out != nullptr;
}

inline HMODULE system_library(const wchar_t* name) noexcept
{
    return ::LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
}

struct HttpApi {
    decltype(&::WinHttpOpen) open = nullptr;
    decltype(&::WinHttpSetTimeouts) set_timeouts = nullptr;
    decltype(&::WinHttpCrackUrl) crack_url = nullptr;
    decltype(&::WinHttpConnect) connect = nullptr;
    decltype(&::WinHttpOpenRequest) open_request = nullptr;
    decltype(&::WinHttpSendRequest) send = nullptr;
    decltype(&::WinHttpReceiveResponse) receive = nullptr;
    decltype(&::WinHttpQueryHeaders) query_headers = nullptr;
    decltype(&::WinHttpReadData) read = nullptr;
    decltype(&::WinHttpCloseHandle) close = nullptr;

    bool load() noexcept
    {
        const HMODULE m = system_library(L"winhttp.dll");
        return find(m, "WinHttpOpen", open) && find(m, "WinHttpSetTimeouts", set_timeouts) &&
               find(m, "WinHttpCrackUrl", crack_url) && find(m, "WinHttpConnect", connect) &&
               find(m, "WinHttpOpenRequest", open_request) && find(m, "WinHttpSendRequest", send) &&
               find(m, "WinHttpReceiveResponse", receive) && find(m, "WinHttpQueryHeaders", query_headers) &&
               find(m, "WinHttpReadData", read) && find(m, "WinHttpCloseHandle", close);
    }
};

class Connection {
public:
    explicit Connection(const HttpApi& api) noexcept : api_(api) {}
    ~Connection()
    {
        for (const HINTERNET handle : {request_, connect_, session_}) {
            if (handle)
                api_.close(handle);
        }
    }
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    // Empty on success, otherwise what went wrong.
    // With a body it is a POST; headers are lines that end in \r\n.
    std::string open(const std::string& url, bool song_titles = false, std::wstring headers = {},
                     const std::string& body = {})
    {
        if (song_titles)
            headers += L"Icy-MetaData: 1\r\n";
        const std::wstring wide(url.begin(), url.end()); // URLs are ASCII
        std::array<wchar_t, 256> host{};
        std::array<wchar_t, 2048> path{};
        URL_COMPONENTS parts{};
        parts.dwStructSize = sizeof(parts);
        parts.lpszHostName = host.data();
        parts.dwHostNameLength = static_cast<DWORD>(host.size());
        parts.lpszUrlPath = path.data();
        parts.dwUrlPathLength = static_cast<DWORD>(path.size());
        if (!api_.crack_url(wide.c_str(), 0u, 0u, &parts))
            return "'" + url + "' is not a valid address";
        session_ = api_.open(L"VISE-Radio/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                             WINHTTP_NO_PROXY_BYPASS, 0u);
        if (!session_)
            return failed("open");
        // Short waits: shutdown joins this thread, so it bounds the time to quit too.
        api_.set_timeouts(session_, 3000, 3000, 3000, 4000);
        connect_ = api_.connect(session_, host.data(), parts.nPort, 0u);
        if (!connect_)
            return failed("connect");
        request_ = api_.open_request(connect_, body.empty() ? L"GET" : L"POST", path.data(), nullptr, WINHTTP_NO_REFERER,
                                     WINHTTP_DEFAULT_ACCEPT_TYPES,
                                     parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0u);
        if (!request_)
            return failed("request");
        const auto size_of_body = static_cast<DWORD>(body.size());
        if (!api_.send(request_, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
                       headers.empty() ? 0u : static_cast<DWORD>(-1),
                       body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body.data()), size_of_body,
                       size_of_body, 0u) ||
            !api_.receive(request_, nullptr))
            return failed("request");
        DWORD status = 0u;
        DWORD size = sizeof(status);
        if (!api_.query_headers(request_, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX))
            return failed("response");
        if (status != 200u)
            return "the server answered HTTP " + std::to_string(status);
        std::array<wchar_t, 16> interval{};
        size = sizeof(interval) - sizeof(wchar_t);
        if (api_.query_headers(request_, WINHTTP_QUERY_CUSTOM, L"icy-metaint", interval.data(), &size,
                               WINHTTP_NO_HEADER_INDEX))
            title_interval_ = std::wcstoul(interval.data(), nullptr, 10);
        return {};
    }

    [[nodiscard]] std::size_t title_interval() const noexcept { return title_interval_; }

    // 0 at the end of the stream or on an error.
    std::size_t read(std::span<std::uint8_t> into) noexcept
    {
        DWORD got = 0u;
        return api_.read(request_, into.data(), static_cast<DWORD>(into.size()), &got) ? got : 0u;
    }

private:
    static std::string failed(const char* step)
    {
        return std::string(step) + " failed (Windows error " + std::to_string(::GetLastError()) + ")";
    }

    const HttpApi& api_;
    HINTERNET session_ = nullptr;
    HINTERNET connect_ = nullptr;
    HINTERNET request_ = nullptr;
    std::size_t title_interval_ = 0u;
};

} // namespace top2000
