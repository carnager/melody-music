// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/local_sources.hpp"
#include "trackknife/core/result.hpp"
#include "trackknife/core/stable_id.hpp"
#include "trackknife/formats/decoder.hpp"
#include "trackknife/metadata/document.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace trackknife::persistence {

struct SnapshotField {
    std::string name;
    std::string value;
    std::string native_name{};
    metadata::FieldProvenance provenance{metadata::FieldProvenance::cached_snapshot};
    std::optional<std::string> language{};
    std::optional<std::string> description{};

    friend bool operator==(const SnapshotField&, const SnapshotField&) = default;
};

// An ordinary file has no selection stored. Stream and subsong zero
// are both explicit choices.
[[nodiscard]] inline std::optional<formats::AudioSourceSelection>
explicit_selection(formats::AudioSourceSelection selection) {
    return selection.stream_index || selection.subsong_index ? std::optional{selection}
                                                             : std::nullopt;
}

struct ListItem {
    // Identity of this entry within its list, distinct from the
    // track it points at. Assigned on construction so every in-memory entry
    // is addressable immediately, replaced by the persisted value on load,
    // and preserved across reordering because ordering lives in the separate
    // position column.
    //
    // Deliberately excluded from equality below: two entries for the same
    // track are equal in value and distinct in identity. Comparisons in this
    // codebase ask whether two rows describe the same track, and that meaning
    // must not change.
    core::StableId entry_id{core::StableId::random()};
    std::optional<core::StableId> profile_id;
    // MPD URIs and local raw OS paths are stored as SQLite BLOBs. No UTF-8 or
    // URL interpretation occurs at this boundary.
    std::string source_reference;
    // Opaque logical identity (for example, cue sheet + file/track indexes)
    // remains distinct from the physical source and survives duplicate paths.
    std::optional<std::string> logical_reference;
    std::optional<formats::SampleRange> segment;
    // Explicit decoder selection for independently playable content inside a
    // physical source. Ordinary rows leave this absent.
    std::optional<formats::AudioSourceSelection> source_selection;
    std::optional<std::int64_t> duration_ms;
    std::optional<core::LocalSourceRevision> source_revision{};
    std::vector<SnapshotField> fields;

    // Value equality over everything but entry_id; see the note above.
    friend bool operator==(const ListItem& left, const ListItem& right) {
        return std::tie(left.profile_id, left.source_reference, left.logical_reference,
                        left.segment, left.source_selection, left.duration_ms, left.source_revision,
                        left.fields) == std::tie(right.profile_id, right.source_reference,
                                                 right.logical_reference, right.segment,
                                                 right.source_selection, right.duration_ms,
                                                 right.source_revision, right.fields);
    }
};

struct ListDocument {
    core::StableId id;
    std::string name;
    bool pinned{false};
    // Edits its engine has not acknowledged yet.
    bool dirty{false};
    std::vector<ListItem> items;
    // The engine whose files these are, by the id it
    // keeps; empty for this computer's. Its paths name files on that
    // engine's machine, and it plays there. "remote" is the remote of an
    // older release's lists, until that engine has said who it is.
    std::string engine{};
    // The playlist whose contents this tab was given, and which Save writes
    // it over; nil, it is of none.
    core::StableId playlist{};
    // The playlist's revision when it was read or last written.
    std::uint64_t playlist_revision{0};
    // Whether the tab has changed since: what Save would write.
    bool modified{false};
    // Another window's tab, open here because its engine plays it: closing
    // it here is not closing it there.
    bool borrowed{false};

    friend bool operator==(const ListDocument&, const ListDocument&) = default;
};

// A list as a workspace save hands it over: always its header -- name,
// place, flags -- and its items only when they changed since they were last
// saved. A list left out is deleted.
struct ListDocumentWrite {
    ListDocument document;
    bool items{true};
};

// The other fields an entry can hold of a CUE sheet's track. No file has them
// as tags of its own, so what the entry does not keep is lost.
inline constexpr std::array<std::string_view, 6> listed_fields{
    "TRACKNUMBER", "DISCNUMBER", "TOTALDISCS", "GENRE", "COMPOSER", "ISRC"};

// One entry of a list, as its engine stores it. The track
// is named by its path on the engine's machine; the entry keeps its identity.
// Title, artist and album are what the client that saved it
// showed, for a file the library does not index.
struct EngineListItem {
    core::StableId entry_id{core::StableId::random()};
    std::string raw_path;
    std::optional<std::string> logical_reference;
    std::optional<formats::SampleRange> segment;
    std::optional<formats::AudioSourceSelection> source_selection;
    std::optional<std::int64_t> duration_ms;
    std::string title;
    std::string artist;
    std::string album;
    // What a queue entry needs that the engine cannot read for
    // itself -- the album shuffle groups by album artist and date, and a
    // sidecar's or CUE sheet's ReplayGain is not in the file.
    std::string album_artist;
    std::string date;
    std::optional<formats::ReplayGainInfo> replay_gain;
    // By their names in `listed_fields`; a CUE sheet's track alone has any.
    std::map<std::string, std::string> fields{};

    friend bool operator==(const EngineListItem&, const EngineListItem&) = default;
};

// A working list is a tab's, and goes when the tab is closed. A saved one is a
// playlist, with a file in the playlist folder.
enum class EngineListKind : std::uint8_t { working, saved };

struct EngineListSummary {
    core::StableId id;
    std::string name;
    EngineListKind kind{EngineListKind::working};
    // Goes up with every write: a client saves against the revision it read.
    std::uint64_t revision{0};
    std::size_t tracks{0};
    std::int64_t modified_ms{0};

    friend bool operator==(const EngineListSummary&, const EngineListSummary&) = default;
};

struct ListEdit;

struct EngineList {
    EngineListSummary summary;
    std::vector<EngineListItem> items;

    friend bool operator==(const EngineList&, const EngineList&) = default;
};

// Local listening state uses a repository-owned source identity plus decoder
// selection/range. Verified publications preserve identity.
struct LocalListeningHistory {
    std::string track_hash;
    std::uint64_t play_count{0U};
    std::int64_t last_played_ms{0};
    std::int64_t resume_position_ms{0};
    std::int64_t updated_at_ms{0};

    friend bool operator==(const LocalListeningHistory&, const LocalListeningHistory&) = default;
};

// Pure identity projection shared by repository and consistent query snapshots.
[[nodiscard]] core::Result<std::string> local_listening_observation(const ListItem& source);
[[nodiscard]] std::string local_listening_track_hash(const std::string& source_id,
                                                     const ListItem& source);

} // namespace trackknife::persistence
