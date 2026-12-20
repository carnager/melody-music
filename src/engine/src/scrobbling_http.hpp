// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <curl/curl.h>

#include <cstddef>
#include <string>

namespace trackknife::engine::scrobbling {

// A service's response is bounded even when the server sends no length.
inline std::size_t collect(char* data, std::size_t size, std::size_t count, void* target) {
    constexpr std::size_t limit = 1024U * 1024U;
    auto& body = *static_cast<std::string*>(target);
    if (size == 0 || count > (limit - body.size()) / size) {
        return 0;
    }
    body.append(data, size * count);
    return size * count;
}

// Each service sets its own authorization, request body and URL policy.
// URLs can contain credentials. Leave curl's diagnostic text out of errors.
[[nodiscard]] inline CURLcode perform(CURL* curl, const std::string& url, std::string& response) {
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, collect);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 8'000L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "melodyd");
    return curl_easy_perform(curl);
}

} // namespace trackknife::engine::scrobbling
