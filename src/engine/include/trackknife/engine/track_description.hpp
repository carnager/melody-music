// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "trackknife/persistence/library_types.hpp"
#include "trackknife/protocol/message.hpp"

#include <optional>
#include <string>

namespace trackknife::engine {

// An indexed track as list.describe and catalogue.describe return it --
// its tags, technical facts, ratings and the file's revision -- leaner than
// `catalogue.cached_tracks`, which also carries what a query matches on:
//
//   {"fields": {name: [value]}, "duration_ms", "codec", "sample_rate",
//    "bits", "channels", "rating", "album_rating",
//    "revision": {device, inode, size, seconds, nanoseconds} | null}
// A snapshot also includes the raw path, case-folded tags and history.
enum class TrackForm : std::uint8_t { description, snapshot };
[[nodiscard]] protocol::Json describe_track(const persistence::LibraryTrackSnapshot& track,
                                            TrackForm form = TrackForm::description);

// The track `description` describes, as the file at `raw_path`; nothing for
// one that is not a description.
[[nodiscard]] std::optional<persistence::LibraryTrackSnapshot>
described_track(const protocol::Json& description, std::string raw_path);

[[nodiscard]] std::optional<persistence::LibraryTrackSnapshot>
read_snapshot(const protocol::Json& snapshot);

} // namespace trackknife::engine
