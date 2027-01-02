// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdint>

namespace trackknife::bench {

enum class SettingsPage : std::uint8_t {
    general,
    // What a track's right-click menu has.
    track_menu,
    playback,
    // Engines -- the engines, the library's music folders.
    engine,
    file_operations,
    ratings,
    covers,
    metadata_services,
    // The plugins found, each enabled here.
    plugins,
    scrobbling,
    shortcuts,
    // Not pages: File operations, opened at its tab -- naming layouts,
    // ReplayGain, Undo. (Move destinations: showDestinationsOf.)
    naming,
    replaygain,
    undo
};

} // namespace trackknife::bench
