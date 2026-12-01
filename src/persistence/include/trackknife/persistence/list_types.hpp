// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/local_sources.hpp"
#include "trackknife/core/result.hpp"
#include "trackknife/core/stable_id.hpp"
#include "trackknife/metadata/document.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace trackknife::persistence {

enum class ListKind : std::uint8_t { scratch, saved };

struct SnapshotField {
    std::string name;
    std::string value;
    std::string native_name{};
    metadata::FieldProvenance provenance{metadata::FieldProvenance::cached_snapshot};
    std::optional<std::string> language{};
    std::optional<std::string> description{};

    friend bool operator==(const SnapshotField&, const SnapshotField&) = default;
};

struct ListItemSegment {
    std::int64_t start_sample{0};
    std::optional<std::int64_t> end_sample;

    friend bool operator==(const ListItemSegment&, const ListItemSegment&) = default;
};

struct ListItemSourceSelection {
    std::optional<int> audio_stream_index;
    std::optional<int> subsong_index;

    friend bool operator==(const ListItemSourceSelection&,
                           const ListItemSourceSelection&) = default;
};

struct ListItem {
    // ADR-0221: identity of this entry within its list, distinct from the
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
    std::optional<ListItemSegment> segment;
    // Explicit decoder selection for independently playable content inside a
    // physical source. Ordinary rows leave this absent.
    std::optional<ListItemSourceSelection> source_selection;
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
    ListKind kind{ListKind::scratch};
    std::string name;
    bool pinned{false};
    bool dirty{false};
    std::vector<ListItem> items;
    // ADR-0227, ADR-0234: the engine whose files these are, by the id it
    // keeps; empty for this computer's. Its paths name files on that
    // engine's machine, and it plays there. "remote" is the remote of an
    // older release's lists, until that engine has said who it is.
    std::string engine{};

    friend bool operator==(const ListDocument&, const ListDocument&) = default;
};

// A list as a workspace save hands it over: always its header -- name, kind,
// place, flags -- and its items only when they changed since they were last
// saved. A list left out is deleted.
struct ListDocumentWrite {
    ListDocument document;
    bool items{true};
};

// A ReplayGain given with a list entry rather than read from its file.
struct ListItemReplayGain {
    std::optional<double> track_gain_db;
    std::optional<double> track_peak;
    std::optional<double> album_gain_db;
    std::optional<double> album_peak;

    friend bool operator==(const ListItemReplayGain&, const ListItemReplayGain&) = default;
};

// ADR-0233: one entry of a list, as its engine stores it. The track
// is named by its path on the engine's machine; the entry keeps its identity
// (ADR-0221). Title, artist and album are what the client that saved it
// showed, for a file the library does not index.
struct EngineListItem {
    core::StableId entry_id{core::StableId::random()};
    std::string raw_path;
    std::optional<std::string> logical_reference;
    std::optional<ListItemSegment> segment;
    std::optional<ListItemSourceSelection> source_selection;
    std::optional<std::int64_t> duration_ms;
    std::string title;
    std::string artist;
    std::string album;
    // ADR-0256: what a queue entry needs that the engine cannot read for
    // itself -- the album shuffle groups by album artist and date, and a
    // sidecar's or CUE sheet's ReplayGain (ADR-0139/0141) is not in the file.
    std::string album_artist;
    std::string date;
    std::optional<ListItemReplayGain> replay_gain;

    friend bool operator==(const EngineListItem&, const EngineListItem&) = default;
};

// A working list goes with the tab it was open in; a saved one stays until
// it is deleted. "Save" turns the one into the other.
enum class EngineListKind : std::uint8_t { working, saved };

struct EngineListSummary {
    core::StableId id;
    std::string name;
    EngineListKind kind{EngineListKind::working};
    // Goes up with every write: a client saves against the revision it read.
    std::uint64_t revision{0};
    std::size_t tracks{0};
    std::int64_t modified_ms{0};
    // ADR-0259: a draft -- a working list holding the unsaved edits of the
    // saved list `draft_of`, begun when that was at revision `draft_base`.
    std::optional<core::StableId> draft_of;
    std::uint64_t draft_base{0};

    friend bool operator==(const EngineListSummary&, const EngineListSummary&) = default;
};

struct ListEdit;

struct EngineList {
    EngineListSummary summary;
    std::vector<EngineListItem> items;

    friend bool operator==(const EngineList&, const EngineList&) = default;
};

// Local listening state uses a repository-owned source identity plus decoder
// selection/range. Verified publications preserve identity (ADR-0207).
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
