// SPDX-License-Identifier: GPL-3.0-only

#include "test_checks.hpp"
#include "trackknife/engine/track_description.hpp"

#include <cstdlib>
#include <iostream>
#include <string_view>

namespace {

using checks::failures;

// What list.describe tells of a track comes back as it was sent -- its
// tags, technicals, ratings, and when it came into the library.
void aDescriptionRoundTrips() {
    trackknife::persistence::LibraryTrackSnapshot track;
    track.raw_path = "/music/one.flac";
    track.facts.fields["title"] = {{"One", "one"}};
    track.facts.duration_ms = 61'000;
    track.facts.codec = "flac";
    track.facts.sample_rate = 44'100;
    track.facts.bits = 16;
    track.facts.channels = 2;
    track.facts.rating = 8;
    track.facts.album_rating = -1;
    track.facts.added = 1'700'000'000;
    track.facts.album_added = 1'700'086'400;
    const auto sent = trackknife::engine::describe_track(track);
    const auto read = trackknife::engine::described_track(sent, track.raw_path);
    CHECK(read.has_value());
    if (!read) {
        return;
    }
    CHECK(read->facts.fields.at("title").front().first == "One");
    CHECK(read->facts.duration_ms == 61'000 && read->facts.codec == "flac");
    CHECK(read->facts.rating == 8 && read->facts.album_rating == -1);
    CHECK(read->facts.added == 1'700'000'000 && read->facts.album_added == 1'700'086'400);
    // An older engine's description has no dates: not known.
    auto older = sent;
    older.erase("added");
    older.erase("album_added");
    const auto old_read = trackknife::engine::described_track(older, track.raw_path);
    CHECK(old_read && old_read->facts.added == 0 && old_read->facts.album_added == 0);
}

// Query snapshots keep the original and folded spellings, and have a
// different representation of the revision from a tab's description.
void snapshotsKeepSearchFactsAndRawPaths() {
    using namespace trackknife;
    persistence::LibraryTrackSnapshot track;
    track.raw_path = "/music/\xff.flac";
    track.facts.fields["artist"] = {{"One", "one"}, {"Two", "two"}};
    track.facts.search_text = "one two";
    track.facts.title = "An untagged title";
    track.facts.history = {1, 2, 3, 4, 5, 6};
    track.revision = core::LocalSourceRevision{.device = 12,
                                               .inode = 23,
                                               .size = 34,
                                               .modification_time_seconds = -1,
                                               .modification_time_nanoseconds = 42};
    const auto description = engine::describe_track(track);
    CHECK(description.at("revision").is_object());
    CHECK(!description.contains("path") && !description.contains("history"));
    const auto tab = engine::described_track(description, track.raw_path);
    CHECK(tab && tab->revision == track.revision);
    auto snapshot = engine::describe_track(track, engine::TrackForm::snapshot);
    CHECK(snapshot.at("revision").is_array() && !snapshot.contains("album_added"));
    const auto decoded = engine::read_snapshot(snapshot);
    CHECK(decoded && decoded->raw_path == track.raw_path && decoded->revision == track.revision);
    CHECK(decoded && decoded->facts.fields == track.facts.fields);
    CHECK(decoded && decoded->facts.search_text == track.facts.search_text);
    CHECK(decoded && decoded->facts.history == track.facts.history);
    CHECK(decoded && decoded->facts.title == track.facts.title);
    snapshot["history"] = nullptr;
    auto without = engine::read_snapshot(snapshot);
    CHECK(without && !without->facts.history);
    snapshot["history"] = {1, 2, 3, 4, 5, "invalid"};
    CHECK(!engine::read_snapshot(snapshot));
    snapshot["history"] = nullptr;
    snapshot["fields"]["artist"][0][1] = false;
    CHECK(!engine::read_snapshot(snapshot));
}

// Level 32: an untagged track keeps the name the library gives it -- its
// file's -- across the wire; an older engine's description has none.
void anUntaggedTrackKeepsItsName() {
    trackknife::persistence::LibraryTrackSnapshot track;
    track.raw_path = "/music/there.wav";
    track.facts.title = "there";
    track.facts.artist = "Unknown artist";
    track.facts.album = "music";
    track.facts.date = "2001";
    const auto sent = trackknife::engine::describe_track(track);
    const auto read = trackknife::engine::described_track(sent, track.raw_path);
    CHECK(read && read->facts.fields.empty());
    CHECK(read && read->facts.title == "there" && read->facts.artist == "Unknown artist");
    CHECK(read && read->facts.album == "music" && read->facts.date == "2001");
    auto older = sent;
    older.erase("title");
    const auto old_read = trackknife::engine::described_track(older, track.raw_path);
    CHECK(old_read && old_read->facts.title.empty());
}

} // namespace

int main() {
    aDescriptionRoundTrips();
    snapshotsKeepSearchFactsAndRawPaths();
    anUntaggedTrackKeepsItsName();
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
