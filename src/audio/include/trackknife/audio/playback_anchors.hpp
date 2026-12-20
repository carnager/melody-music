// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/audio/track_source.hpp"
#include "trackknife/core/stable_id.hpp"

namespace trackknife::audio {

// Where playback is, named so that the answer survives leaving this process.
struct PlaybackAnchors final {
    // Which list is playing. Nil means nothing is.
    core::StableId document;
    // The entry currently playing within that list.
    core::StableId current;
    // Where ordinary list playback resumes once the request queue drains.
    core::StableId request_return;
    // What is actually being decoded: path, selection within it, and span.
    TrackSource source;

    [[nodiscard]] bool playing() const noexcept { return !current.is_nil() && !document.is_nil(); }

    // Playback stopped entirely: nothing is playing, nothing is in flight, and
    // there is nowhere to return to.
    void clear() noexcept { *this = PlaybackAnchors{}; }

    friend bool operator==(const PlaybackAnchors&, const PlaybackAnchors&) = default;
};

} // namespace trackknife::audio
