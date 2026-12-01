// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/local_sources.hpp"
#include "trackknife/core/result.hpp"
#include "trackknife/metadata/document.hpp"
#include "trackknife/persistence/list_types.hpp"
#include "trackknife/persistence/tkq_row.hpp"
#include "trackknife/query/tkq.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace trackknife::persistence {

// ADR-0237 stage 2: the engine_state key naming the scale plain RATING tags
// are read on ("off", "5", "10", "100"), which indexing reads.
inline constexpr std::string_view plain_rating_scale_state_key = "ratings.rating-scale";

struct LibraryRoot {
    std::string raw_path;
    bool available{false};
    std::string error;
};

struct LibraryHistorySource {
    ListItem source;
    // Empty for unnamed albums, which remain singleton source groups.
    std::string album_hash;
};

// ADR-0254: `group` is a level of a library view.
enum class LibraryEntryKind { artist, album, track, group };

// ADR-0254: one level of a library view -- a tkfmt-1 expression in the
// tree-level host, which may use $each, and how its nodes are ordered: by
// `sort` when given, else by label.
struct LibraryViewLevel {
    std::string format;
    std::string sort;
    bool descending{false};

    friend bool operator==(const LibraryViewLevel&, const LibraryViewLevel&) = default;
};

// An album that came into the library whole: when its first track came and
// when its last did, as Unix seconds.
struct AlbumArrival {
    std::string album_key;
    std::int64_t first_added{0};
    std::int64_t last_added{0};

    friend bool operator==(const AlbumArrival&, const AlbumArrival&) = default;
};

struct LibraryQuery {
    LibraryEntryKind kind{LibraryEntryKind::artist};
    std::string text;
    std::optional<std::string> artist;
    std::optional<std::string> album_key;
    std::optional<std::string> raw_path;
    std::size_t offset{0};
    std::size_t limit{200};
    // Albums and tracks by when they came into the library, newest first,
    // rather than by artist and name.
    bool newest_first{false};
    // In no order at all: a random artist, album or tracks, as many as the
    // limit asks for. Outranks newest_first.
    bool random{false};
    // ADR-0254: browsing a view. Its levels, the labels opened so far -- as
    // many as there are levels lists that node's tracks -- and a tkq-1 query
    // narrowing it first. `kind` and the fields above are ignored then.
    std::vector<LibraryViewLevel> view;
    std::vector<std::string> view_path;
    std::string view_filter;
    // ADR-0254: browsing the index by folder -- the library's roots, or what
    // is in `folder`: its folders that hold tracks, then its own tracks. A
    // folder of one album and no folders below is that album's entry. Its
    // paths are everything below it.
    bool folders{false};
    std::optional<std::string> folder;

    friend bool operator==(const LibraryQuery&, const LibraryQuery&) = default;
};

struct LibraryEntry {
    LibraryEntryKind kind{LibraryEntryKind::track};
    std::string key;
    std::string label;
    std::string artist;
    std::string album;
    std::size_t tracks{0};
    std::size_t available{0};
    int track_number{0};
    std::size_t albums{0};
    // ADR-0179: the entry's content-identity rating key (track or album hash)
    // and its stored 0-10 rating; empty/0 for artists and unrated entries.
    std::string rating_hash{};
    unsigned rating{0};
    // A track's album's rating key and rating, so its album can be rated from
    // the track; an album's own, repeated; empty/0 for artists.
    std::string album_rating_hash{};
    unsigned album_rating{0};
    // An album's or a track's date, as tagged; empty for artists.
    std::string date{};
    // A track's own title, as tagged -- `label` is how the tree shows it.
    std::string title{};
    // When it came into the library (an album: its newest track), in Unix
    // seconds; 0 for artists.
    std::int64_t added{0};
    // A track's length, an album's total; -1 when any of it is unknown, as
    // for an artist. What a client queues needs it to show a duration.
    std::int64_t duration_ms{-1};
    // ADR-0254: a view's node -- a group, or an album standing for one -- by
    // the label its level gave it, which is what opening it adds to the path.
    std::string view_value{};
    // The query listing that node, filled in by the client that browses it:
    // what it opens to and what its files are, rather than its whole album.
    std::optional<LibraryQuery> view_node{};

    friend bool operator==(const LibraryEntry&, const LibraryEntry&) = default;
};

struct LibraryPage {
    std::vector<LibraryEntry> entries;
    bool more{false};
    // ADR-0273: a view's query that named a file answered with the way to
    // it -- its node at each level, from the top -- rather than a node's
    // children. Said, so an engine that does not know the question is not
    // read as having answered it.
    bool located{false};
};

// Presentation snapshot only; never a complete native metadata write baseline.
struct LibraryTrackSnapshot {
    std::string raw_path;
    TkqRowFacts facts;
    // The file as it was when its tags were indexed (ADR-0259).
    std::optional<core::LocalSourceRevision> revision;
};

// ADR-0254: an indexed track as a view groups it -- the entry the tree shows,
// its album, and every fact its levels can read.
struct LibraryViewTrack {
    LibraryEntry entry;
    std::string album_key;
    TkqRowFacts facts;
};

struct LibraryScanProgress {
    std::atomic<std::size_t> visited{0};
    std::atomic<std::size_t> indexed{0};
    std::atomic<std::size_t> failed{0};
};

// ADR-0232: one indexed file as the index last saw it, for a watcher on the
// files' own machine to compare with what is there now.
struct LibraryInventoryEntry {
    std::string raw_path;
    // As indexed; 0 and 0 when the row predates recording them, which
    // compares as changed.
    std::uint64_t size{0};
    std::int64_t modified_seconds{0};
    bool available{true};
};

struct LibraryInventoryPage {
    std::vector<LibraryInventoryEntry> entries;
    bool more{false};
};

// A folder as the library holds it: the names of the folders below it that
// hold indexed tracks, in byte order, and the tracks directly in it, in disc
// and track order. Read from the index only, so it is the same answer for a
// client with no access to the files.
struct LibraryFolder {
    std::vector<std::string> folders;
    std::vector<LibraryEntry> tracks;
};

// ADR-0352: a file a scan could not read, and why, in words for a person.
struct LibraryScanFailure {
    std::string raw_path;
    std::string reason;

    friend bool operator==(const LibraryScanFailure&, const LibraryScanFailure&) = default;
};

struct LibraryScanResult {
    // ADR-0352: at most this many unreadable files are named; the rest are
    // counted in the progress's `failed` only.
    static constexpr std::size_t unreadable_named = 1000;

    bool cancelled{false};
    bool incomplete{false};
    // Paths a scan was asked to walk that are in no library folder.
    std::vector<std::string> outside;
    // The files that could not be read, in the order met, up to
    // `unreadable_named` of them.
    std::vector<LibraryScanFailure> unreadable;
};

struct RatedTrack {
    std::string raw_path;
    std::string hash;
    unsigned rating{0};
    std::vector<std::string> indexed;
};

class LocalLibrary;

} // namespace trackknife::persistence
