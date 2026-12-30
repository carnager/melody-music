// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/musicbrainz/web_service.hpp"

#include <algorithm>

namespace trackknife::musicbrainz {

core::Result<std::string> server_address(std::string_view typed) {
    constexpr std::string_view blanks = " \t\r\n";
    const auto start = typed.find_first_not_of(blanks);
    if (start == std::string_view::npos) {
        return std::string{};
    }
    typed = typed.substr(start, typed.find_last_not_of(blanks) - start + 1U);
    std::string address{typed};
    if (!address.contains("://")) {
        address.insert(0, "http://");
    }
    const auto trim_slashes = [&address] {
        while (address.ends_with('/')) {
            address.pop_back();
        }
    };
    trim_slashes();
    if (address.ends_with("/ws/2")) {
        address.resize(address.size() - 5U);
        trim_slashes();
    }
    const std::string_view rest =
        address.starts_with("https://")  ? std::string_view{address}.substr(8U)
        : address.starts_with("http://") ? std::string_view{address}.substr(7U)
                                         : std::string_view{};
    const auto host = rest.substr(0, rest.find_first_of("/:"));
    if (host.empty() || std::ranges::any_of(rest, [](const char character) {
            const auto byte = static_cast<unsigned char>(character);
            return byte <= 0x20U || byte == 0x7FU || character == '?' || character == '#';
        })) {
        return core::fail(core::ErrorCode::invalid_argument,
                          "a MusicBrainz server's address is like http://server:5000");
    }
    if (host == "musicbrainz.org" || host == "www.musicbrainz.org") {
        return std::string{};
    }
    return address;
}

} // namespace trackknife::musicbrainz
