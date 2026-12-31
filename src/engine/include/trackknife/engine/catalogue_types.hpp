// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace trackknife::engine {

// What changed in the library: the paths re-read or dropped, the albums
// they touched before and after (a cover's too), or, after a scan or a
// change of folders, everything.
struct CatalogueChange {
    std::vector<std::string> paths;
    std::vector<std::string> albums;
    bool everything{false};
};

// The engine's walk through the library's artists for the photos missing: how
// far it is, or how the last one ended.
struct ArtistImageFetch {
    bool running{false};
    std::size_t done{0};
    std::size_t total{0};
    std::size_t fetched{0};
    std::size_t existing{0};
    std::size_t missing{0};
    std::size_t failed{0};
    bool cancelled{false};
    // Why it ended early; empty when it did not.
    std::string error{};
};

} // namespace trackknife::engine
