// SPDX-License-Identifier: GPL-3.0-only

// Playback policy must be exercisable without constructing
// BenchMainWindow. This suite links only Trackknife::Audio -- no Qt, no
// widgets -- which is the property the phase is actually after. The behaviour
// itself is unchanged; it simply lives somewhere a headless engine can reach.

#include "test_checks.hpp"
#include "trackknife/audio/album_grouping.hpp"
#include "trackknife/audio/listen_observation.hpp"
#include "trackknife/audio/playback_anchors.hpp"
#include "trackknife/audio/playback_modes.hpp"
#include "trackknife/audio/playback_selection.hpp"
#include "trackknife/audio/request_queue.hpp"
#include "trackknife/audio/resume_checkpoint.hpp"
#include "trackknife/audio/track_source.hpp"

#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using checks::require;

void request_occurrences_survive_a_detour() {
    trackknife::audio::RequestQueue<std::string> queue;
    require(queue.insert({"A", "A"}, 0), "queue two copies");
    const auto first = queue.pending()[0];
    const auto second = queue.pending()[1];
    require(first.id != second.id, "requests have distinct identities");
    require(queue.insert({"X"}, 0) && queue.pending()[0].source == "X", "prepend a request");
    require(queue.canUndo() && queue.undo() && queue.pending().size() == 2, "undo the insertion");
    require(queue.move(second.id, 0) && queue.pending()[0].id == second.id, "move the second copy");
    queue.started(second);
    require(!queue.canUndo() && queue.pending().front().id == first.id,
            "playback consumes only that copy");
    queue.clear();
    require(queue.active() && queue.pending().empty(),
            "clearing pending leaves the active request");
    queue.finished();
    require(!queue.active(), "finish the detour");
}

void request_edits_use_the_displayed_order() {
    using trackknife::audio::RequestEdit;
    trackknife::audio::RequestQueue<char> queue;
    queue.replace({'A', 'B', 'C', 'D', 'E'});
    const auto order = [&] {
        std::string result;
        for (const auto& entry : queue.pending())
            result.push_back(entry.source);
        return result;
    };
    const std::vector<bool> rows{false, true, false, true, false};
    const auto revision = queue.revision();
    require(!queue.edit(revision, RequestEdit::drop, {false, true, true, false, false}, 2) &&
                !queue.edit(revision, RequestEdit::move_up, {true, false, true, false, false}) &&
                !queue.edit(revision, RequestEdit::move_down, {false, false, true, false, true}) &&
                !queue.edit(revision, RequestEdit::remove, {true}) &&
                queue.revision() == revision && !queue.canUndo(),
            "a blocked or unchanged edit leaves the queue and undo untouched");
    require(queue.edit(revision, RequestEdit::move_down, rows) && order() == "ACBED" &&
                queue.revision() == revision + 1,
            "move separated selections one place together");
    require(queue.undo() && order() == "ABCDE" && !queue.undo(),
            "one undo restores the entire edit");
    require(queue.edit(queue.revision(), RequestEdit::drop, rows, 2) && order() == "ABDCE",
            "a drop between selected rows preserves their relative order");
    const auto displayed = queue.revision();
    queue.replace({'E', 'D', 'C', 'B', 'A'});
    require(!queue.edit(displayed, RequestEdit::remove, rows) && order() == "EDCBA" &&
                !queue.canUndo(),
            "a stale selection cannot remove newly arrived requests at the same positions");
}

void modes_default_to_off() {
    namespace audio = trackknife::audio;
    const audio::PlaybackModes modes;
    require(!modes.repeat && !modes.random && !modes.album_random, "toggles must default to off");
    require(!modes.single_active() && !modes.consume_active(),
            "tri-state modes must default to inactive");
}

void cycling_visits_off_on_oneshot_and_wraps() {
    namespace audio = trackknife::audio;
    auto state = audio::ModeState::off;
    state = audio::next_mode_state(state);
    require(state == audio::ModeState::on, "off must cycle to on");
    state = audio::next_mode_state(state);
    require(state == audio::ModeState::oneshot, "on must cycle to one-shot");
    state = audio::next_mode_state(state);
    require(state == audio::ModeState::off, "one-shot must cycle back to off");
}

void one_shot_modes_expire_once_and_report_the_change() {
    namespace audio = trackknife::audio;
    audio::PlaybackModes modes;

    // Off and on are stable: expiring them is a no-op, and reporting no change
    // is what keeps the workspace from writing settings on every track.
    require(!modes.expire_single(), "expiring an off mode must report no change");
    modes.single = audio::ModeState::on;
    require(!modes.expire_single(), "a plain on mode must survive a track");
    require(modes.single == audio::ModeState::on, "expiry must not disturb on");

    modes.single = audio::ModeState::oneshot;
    require(modes.expire_single(), "a one-shot mode must report its expiry");
    require(modes.single == audio::ModeState::off, "a one-shot mode must revert to off");
    require(!modes.expire_single(), "expiry must not repeat");

    modes.consume = audio::ModeState::oneshot;
    require(modes.expire_consume(), "consume must expire independently of single");
    require(modes.consume == audio::ModeState::off, "consume must revert to off");
    require(modes.single == audio::ModeState::off, "expiring one mode must not touch the other");
}

void persisted_values_are_clamped_rather_than_trusted() {
    namespace audio = trackknife::audio;
    require(audio::mode_state_from_int(0) == audio::ModeState::off, "0 is off");
    require(audio::mode_state_from_int(1) == audio::ModeState::on, "1 is on");
    require(audio::mode_state_from_int(2) == audio::ModeState::oneshot, "2 is one-shot");
    // A settings file is user-writable and may hold anything.
    require(audio::mode_state_from_int(3) == audio::ModeState::off, "out of range means off");
    require(audio::mode_state_from_int(-1) == audio::ModeState::off, "negative means off");
    require(audio::mode_state_from_int(99'999) == audio::ModeState::off, "far out of range is off");
}

void active_predicates_cover_both_live_states() {
    namespace audio = trackknife::audio;
    audio::PlaybackModes modes;
    modes.single = audio::ModeState::on;
    modes.consume = audio::ModeState::oneshot;
    require(modes.single_active(), "on counts as active");
    require(modes.consume_active(), "one-shot counts as active");
    modes.single = audio::ModeState::off;
    require(!modes.single_active(), "off does not count as active");
}

void a_track_source_reports_emptiness_and_compares_by_value() {
    namespace audio = trackknife::audio;
    namespace formats = trackknife::formats;

    const audio::TrackSource nothing;
    require(nothing.empty(), "a default source means nothing is playing");

    audio::TrackSource file;
    file.raw_path = "/music/track.flac";
    require(!file.empty(), "a source with a path is not empty");

    // Raw OS bytes, not assumed to be UTF-8.
    audio::TrackSource invalid_utf8;
    invalid_utf8.raw_path = "/music/broken-\xff.flac";
    require(!invalid_utf8.empty(), "an undecodable path is still a path");

    // The selection and segment are part of identity: the same file, a
    // different subsong, is a different source.
    auto subsong = file;
    subsong.selection.subsong_index = 2;
    require(!(file == subsong), "a different subsong is a different source");

    auto ranged = file;
    ranged.segment = formats::SampleRange{.start_sample = 0, .end_sample = 44'100};
    require(!(file == ranged), "a different span is a different source");
    require(ranged == ranged, "a source equals itself");
}

void anchors_describe_position_without_rows() {
    namespace audio = trackknife::audio;
    namespace core = trackknife::core;

    audio::PlaybackAnchors anchors;
    require(!anchors.playing(), "default anchors mean nothing is playing");

    // A current entry alone is not playback: without a document there is no
    // list to resolve it against.
    anchors.current = core::StableId::random();
    require(!anchors.playing(), "an entry without a document is not playback");
    anchors.document = core::StableId::random();
    require(anchors.playing(), "an entry in a document is playback");

    anchors.request_return = core::StableId::random();
    anchors.source.raw_path = "/music/track.flac";
    anchors.clear();
    require(!anchors.playing() && anchors.source.empty() && anchors.request_return.is_nil(),
            "clearing must leave nothing behind");
}

void anchors_compare_by_value() {
    namespace audio = trackknife::audio;
    namespace core = trackknife::core;
    audio::PlaybackAnchors left;
    left.document = core::StableId::random();
    left.current = core::StableId::random();
    auto right = left;
    require(left == right, "a copy equals its source");
    right.current = core::StableId::random();
    require(!(left == right), "a different current entry is a different position");
}

struct Fixture {
    struct Entry {
        trackknife::core::StableId entry_id{trackknife::core::StableId::random()};
    };
    std::vector<Entry> entries;
    trackknife::audio::EntryRows<Entry> rows{entries};
    trackknife::audio::PlaybackAnchors anchors;
    trackknife::audio::PlaybackModes modes;
    trackknife::audio::PlaybackOrder order{7U};

    explicit Fixture(const int count) : entries(static_cast<std::size_t>(count)) {
        anchors.document = trackknife::core::StableId::random();
        anchors.current = entries.front().entry_id;
        anchors.source.raw_path = "/music/0.flac";
        order.reset(count, 0, false);
    }
    auto position(int hint) const { return rows.resolve(anchors, hint); }
};

void advancing_walks_the_list_and_stops_at_the_end() {
    namespace audio = trackknife::audio;
    Fixture fixture{3};
    const audio::RequestQueueState idle;

    const auto next =
        audio::adjacent_playback_row(fixture.position(0), fixture.modes, fixture.order, idle, 1);
    require(next == 1, "advancing must land on the following row");

    // Walk to the end; without repeat there is nothing after the last row.
    fixture.order.reset(3, 2, false);
    fixture.anchors.current = fixture.entries[2].entry_id;
    const auto past_end =
        audio::adjacent_playback_row(fixture.position(2), fixture.modes, fixture.order, idle, 1);
    require(!past_end, "the end of a list without repeat stops playback");
}

void an_entry_that_left_the_list_stops_playback() {
    namespace audio = trackknife::audio;
    Fixture fixture{3};
    require(fixture.position(-1).current == 0, "the current entry is indexed");
    fixture.entries.erase(fixture.entries.begin());
    fixture.rows.clear();
    const auto choice =
        audio::adjacent_playback_row(fixture.position(0), fixture.modes, fixture.order, {}, 1);
    require(!choice, "an identity that outlived its row must not resolve to a guess");
}

void a_request_return_point_outranks_the_order() {
    namespace audio = trackknife::audio;
    Fixture fixture{4};
    fixture.anchors.request_return = fixture.entries[3].entry_id;
    const audio::RequestQueueState serving{.active = true, .pending_empty = false};

    const auto forward =
        audio::adjacent_playback_row(fixture.position(0), fixture.modes, fixture.order, serving, 1);
    require(forward == 3, "a served request returns where the list was left");

    // Backwards never uses the return point.
    fixture.order.reset(4, 2, false);
    fixture.anchors.current = fixture.entries[2].entry_id;
    const auto backward = audio::adjacent_playback_row(fixture.position(2), fixture.modes,
                                                       fixture.order, serving, -1);
    require(backward == 1, "going back ignores the return point");

    // Nor does it when no request is being served.
    const auto quiet =
        audio::adjacent_playback_row(fixture.position(2), fixture.modes, fixture.order, {}, 1);
    require(quiet == 3, "without an active request the order decides");
}

void consume_refuses_to_land_back_on_the_playing_row() {
    namespace audio = trackknife::audio;
    Fixture fixture{1};
    fixture.modes.repeat = true;
    fixture.modes.consume = audio::ModeState::on;
    // A single-row list with repeat would otherwise return row 0 forever, but
    // consume is about to remove it.
    const auto choice =
        audio::adjacent_playback_row(fixture.position(0), fixture.modes, fixture.order, {}, 1);
    require(!choice, "consume must not replay the row it is about to drop");
}

void single_stops_unless_repeat_turns_it_into_a_loop() {
    namespace audio = trackknife::audio;
    Fixture fixture{3};
    const audio::RequestQueueState idle;

    fixture.modes.single = audio::ModeState::on;
    require(!audio::automatic_playback_row(fixture.position(0), fixture.modes, fixture.order, idle),
            "single stops after the current track");

    fixture.modes.repeat = true;
    const auto looped =
        audio::automatic_playback_row(fixture.position(0), fixture.modes, fixture.order, idle);
    require(looped == 0, "single with repeat repeats this track");

    // Consume outranks the loop: repeating a row about to be dropped is
    // incoherent.
    fixture.modes.consume = audio::ModeState::on;
    require(!audio::automatic_playback_row(fixture.position(0), fixture.modes, fixture.order, idle),
            "consume outranks single+repeat");
    fixture.modes.consume = audio::ModeState::off;

    // So does anything waiting in the request queue: a request is an explicit
    // ask and single+repeat must not starve it.
    require(!audio::automatic_playback_row(fixture.position(0), fixture.modes, fixture.order,
                                           {.active = false, .pending_empty = false}),
            "a pending request outranks single+repeat");
    require(!audio::automatic_playback_row(fixture.position(0), fixture.modes, fixture.order,
                                           {.active = true, .pending_empty = true}),
            "an active request outranks single+repeat");
}

void nothing_playing_chooses_nothing() {
    namespace audio = trackknife::audio;
    Fixture fixture{3};
    fixture.anchors.source = {};
    require(!audio::adjacent_playback_row(fixture.position(0), fixture.modes, fixture.order, {}, 1),
            "with no source there is nothing to advance from");
}

trackknife::audio::LocalAuditionSnapshot playing_snapshot() {
    namespace audio = trackknife::audio;
    namespace formats = trackknife::formats;
    audio::LocalAuditionSnapshot snapshot;
    snapshot.state = audio::LocalAuditionState::playing;
    snapshot.source_revision = trackknife::core::LocalSourceRevision{};
    formats::PcmFormat format;
    format.sample_rate = 44'100;
    snapshot.format = format;
    snapshot.position_sample = 0;
    return snapshot;
}

void only_live_measurable_playback_is_resumable() {
    namespace audio = trackknife::audio;
    auto snapshot = playing_snapshot();
    require(audio::resumable(snapshot), "ordinary playback is resumable");

    for (const auto state :
         {audio::LocalAuditionState::paused, audio::LocalAuditionState::buffering,
          audio::LocalAuditionState::draining}) {
        snapshot.state = state;
        require(audio::resumable(snapshot), "every live state is resumable");
    }
    for (const auto state : {audio::LocalAuditionState::loading, audio::LocalAuditionState::empty,
                             audio::LocalAuditionState::ended, audio::LocalAuditionState::failed}) {
        snapshot.state = state;
        require(!audio::resumable(snapshot), "a state with no offset is not resumable");
    }

    // Without a revision a restore could seek into a file that changed.
    snapshot = playing_snapshot();
    snapshot.source_revision.reset();
    require(!audio::resumable(snapshot), "an unrevisioned source is not resumable");

    snapshot = playing_snapshot();
    snapshot.format.reset();
    require(!audio::resumable(snapshot), "an unknown format is not resumable");

    snapshot = playing_snapshot();
    snapshot.format->sample_rate = 0;
    require(!audio::resumable(snapshot), "a zero rate would divide by zero downstream");

    snapshot = playing_snapshot();
    snapshot.position_sample = -1;
    require(!audio::resumable(snapshot), "a negative offset is not a position");

    // At or past a segment end is a finished track, not a place to return to.
    snapshot = playing_snapshot();
    snapshot.position_sample = 1'000;
    snapshot.end_sample = 1'000;
    require(!audio::resumable(snapshot), "a position at the segment end is finished");
    snapshot.position_sample = 999;
    require(audio::resumable(snapshot), "a position inside the segment is resumable");
}

void resume_position_matches_the_direct_computation() {
    namespace audio = trackknife::audio;
    auto snapshot = playing_snapshot();

    require(audio::resume_position_ms(snapshot) == 0, "the start is zero");
    snapshot.position_sample = 44'100;
    require(audio::resume_position_ms(snapshot) == 1'000, "one second is a thousand milliseconds");
    snapshot.position_sample = 22'050;
    require(audio::resume_position_ms(snapshot) == 500, "half a second is five hundred");

    // Truncation, not rounding: 44 samples is 0.997ms.
    snapshot.position_sample = 44;
    require(audio::resume_position_ms(snapshot) == 0, "sub-millisecond offsets truncate to zero");

    // The split form is exactly the direct computation, just without forming
    // the large intermediate product. Check that across awkward remainders.
    for (const auto rate : {8'000, 44'100, 48'000, 96'000, 192'000}) {
        snapshot.format->sample_rate = rate;
        for (const auto samples : {0, 1, 7, 999, 44'099, 44'100, 123'457, 7'654'321}) {
            snapshot.position_sample = samples;
            const auto direct = static_cast<std::int64_t>(samples) * 1'000 / rate;
            require(audio::resume_position_ms(snapshot) == direct,
                    "the split form must equal the direct computation");
        }
    }

    // A long file: three hours at 192 kHz is still exact.
    snapshot.format->sample_rate = 192'000;
    snapshot.position_sample = 192'000LL * 60 * 60 * 3;
    require(audio::resume_position_ms(snapshot) == 3LL * 60 * 60 * 1'000,
            "a long offset stays exact");
}

trackknife::audio::AlbumRowKey album_row(std::string album_artist, std::string artist,
                                         std::string album, std::string date = "2001") {
    return {.album_artist = std::move(album_artist),
            .artist = std::move(artist),
            .album = std::move(album),
            .date = std::move(date)};
}

void album_grouping_follows_the_album_artist_and_keeps_list_order() {
    namespace audio = trackknife::audio;
    audio::AlbumGrouper grouper;
    require(grouper.admits(10), "an ordinary list may be grouped");

    // Rows 0 and 2 are one release, row 1 another; grouping must not disturb
    // the order within a group.
    require(grouper.add(album_row("Credit", "First", "A"), 0), "row 0");
    require(grouper.add(album_row("Credit", "First", "B"), 1), "row 1");
    require(grouper.add(album_row("Credit", "Second", "A"), 2), "row 2");
    const auto groups = grouper.take();
    require(groups.size() == 2U, "two distinct albums make two groups");
    require(groups[0] == std::vector<int>{0, 2}, "a group keeps its rows in list order");
    require(groups[1] == std::vector<int>{1}, "the second album holds its own row");
}

void a_track_artist_stands_in_for_a_missing_album_artist() {
    namespace audio = trackknife::audio;
    audio::AlbumGrouper grouper;
    // Tagged only per-track: the release must still group.
    require(grouper.add(album_row("", "Only Artist", "Record"), 0), "row 0");
    require(grouper.add(album_row("", "Only Artist", "Record"), 1), "row 1");
    // And a row that does carry the album artist joins the same release only
    // when that artist matches the fallback.
    require(grouper.add(album_row("Only Artist", "Guest", "Record"), 2), "row 2");
    const auto groups = grouper.take();
    require(groups.size() == 1U, "the album artist fallback must group the release");
    require(groups[0] == std::vector<int>{0, 1, 2}, "all three rows belong to it");
}

void untitled_rows_each_stand_alone() {
    namespace audio = trackknife::audio;
    audio::AlbumGrouper grouper;
    require(grouper.add(album_row("Artist", "Artist", ""), 0), "row 0");
    require(grouper.add(album_row("Artist", "Artist", ""), 1), "row 1");
    const auto groups = grouper.take();
    // Unrelated untagged files sharing an empty album name are not a release.
    require(groups.size() == 2U, "rows with no album must not be merged into one");
    require(groups[0] == std::vector<int>{0} && groups[1] == std::vector<int>{1},
            "each untitled row is its own group");
}

void the_date_separates_editions() {
    namespace audio = trackknife::audio;
    audio::AlbumGrouper grouper;
    require(grouper.add(album_row("Artist", "Artist", "Record", "1994"), 0), "row 0");
    require(grouper.add(album_row("Artist", "Artist", "Record", "2011"), 1), "row 1");
    const auto groups = grouper.take();
    require(groups.size() == 2U, "a reissue is a different release");
}

void grouping_is_refused_rather_than_truncated() {
    namespace audio = trackknife::audio;
    const audio::AlbumGroupingLimits tight{
        .max_row_key_bytes = 16U, .max_total_key_bytes = 64U, .max_rows = 4U};

    require(!audio::AlbumGrouper{tight}.admits(5), "a list beyond the row limit is refused");
    require(audio::AlbumGrouper{tight}.admits(4), "a list at the row limit is allowed");

    // One row carrying an enormous key is refused on its own.
    audio::AlbumGrouper single{tight};
    require(!single.add(album_row("", "", std::string(100U, 'x'), ""), 0),
            "a single oversized key is refused");

    // So is an accumulation of individually acceptable ones. A truncated album
    // order would silently play the tail of the list in the wrong order.
    audio::AlbumGrouper accumulating{tight};
    bool refused = false;
    for (int row = 0; row < 20 && !refused; ++row) {
        refused = !accumulating.add(album_row("", "", "album" + std::to_string(row), ""), row);
    }
    require(refused, "an accumulated budget overrun must be refused");
}

void only_audible_playback_counts_as_listening() {
    namespace audio = trackknife::audio;
    auto snapshot = playing_snapshot();
    snapshot.raw_path = "/music/track.flac";
    snapshot.playback_instance = 7;
    snapshot.position_sample = 22'050;
    snapshot.end_sample = 44'100 * 200;

    const auto base = audio::listen_observation(snapshot);
    require(base.qualified(), "ordinary playback is creditable");
    require(base.identity == "7", "the playback instance is the identity");
    require(base.position_seconds == 0.5, "position converts to seconds");
    require(base.duration_seconds == 200.0, "duration converts to seconds");
    require(base.playing, "playing audible output counts");

    // The instance distinguishes replaying a file from continuing it, so
    // without one there is nothing to accumulate against.
    auto anonymous = snapshot;
    anonymous.playback_instance = 0;
    require(!audio::listen_observation(anonymous).qualified(),
            "a snapshot with no playback instance is not creditable");

    auto unrevisioned = snapshot;
    unrevisioned.source_revision.reset();
    require(!audio::listen_observation(unrevisioned).qualified(),
            "an unrevisioned source is not creditable");

    auto pathless = snapshot;
    pathless.raw_path.clear();
    require(!audio::listen_observation(pathless).qualified(),
            "a snapshot with no source is not creditable");

    // Time only counts while the user can actually hear it.
    auto unavailable = snapshot;
    unavailable.output_target_available = false;
    require(audio::listen_observation(unavailable).qualified(),
            "an unavailable output does not make the snapshot uncreditable");
    require(!audio::listen_observation(unavailable).playing,
            "time does not accumulate while the output is unavailable");

    auto suspended = snapshot;
    suspended.output_suspended = true;
    require(!audio::listen_observation(suspended).playing,
            "time does not accumulate while the output is suspended");

    // Draining still counts: the tail of a track is still being heard.
    auto draining = snapshot;
    draining.state = audio::LocalAuditionState::draining;
    require(audio::listen_observation(draining).playing, "draining audio is still being heard");

    for (const auto state : {audio::LocalAuditionState::paused, audio::LocalAuditionState::loading,
                             audio::LocalAuditionState::buffering}) {
        auto other = snapshot;
        other.state = state;
        require(!audio::listen_observation(other).playing, "silence does not accumulate");
    }
}

} // namespace

int main() {
    request_occurrences_survive_a_detour();
    request_edits_use_the_displayed_order();
    only_audible_playback_counts_as_listening();
    album_grouping_follows_the_album_artist_and_keeps_list_order();
    a_track_artist_stands_in_for_a_missing_album_artist();
    untitled_rows_each_stand_alone();
    the_date_separates_editions();
    grouping_is_refused_rather_than_truncated();
    only_live_measurable_playback_is_resumable();
    resume_position_matches_the_direct_computation();
    advancing_walks_the_list_and_stops_at_the_end();
    an_entry_that_left_the_list_stops_playback();
    a_request_return_point_outranks_the_order();
    consume_refuses_to_land_back_on_the_playing_row();
    single_stops_unless_repeat_turns_it_into_a_loop();
    nothing_playing_chooses_nothing();
    anchors_describe_position_without_rows();
    anchors_compare_by_value();
    a_track_source_reports_emptiness_and_compares_by_value();
    modes_default_to_off();
    cycling_visits_off_on_oneshot_and_wraps();
    one_shot_modes_expire_once_and_report_the_change();
    persisted_values_are_clamped_rather_than_trusted();
    active_predicates_cover_both_live_states();
    return EXIT_SUCCESS;
}
