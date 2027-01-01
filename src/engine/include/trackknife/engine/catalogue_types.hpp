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

// How far the engine is in fetching the photos its library's artists lack, or
// how the last time ended.
struct ArtistImageFetch {
    bool running{false};
    std::size_t done{0};
    std::size_t total{0};
    std::size_t fetched{0};
};

} // namespace trackknife::engine
