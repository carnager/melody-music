// SPDX-License-Identifier: GPL-3.0-only

// Playback owned by the engine rather than by a window,
// which is what lets the UI exit without the music stopping. No audio device
// is required to check the queue, the anchors and the advance rules -- what is
// being tested is who owns the state, not whether PipeWire is present.

#include "recording_audition.hpp"
#include "test_checks.hpp"
#include "trackknife/audio/audition.hpp"
#include "trackknife/core/local_sources.hpp"
#include "trackknife/engine/list_methods.hpp"
#include "trackknife/engine/outputs.hpp"
#include "trackknife/engine/playback_methods.hpp"
#include "trackknife/engine/playback_store.hpp"
#include "trackknife/engine/player.hpp"
#include "trackknife/engine/recorder.hpp"
#include "trackknife/engine/workspace.hpp"
#include "trackknife/metadata/loudness_sidecar.hpp"
#include "trackknife/protocol/message.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace engine = trackknife::engine;
namespace core = trackknife::core;
namespace audio = trackknife::audio;

using checks::require;

[[nodiscard]] engine::QueueEntry entry(const std::string& path) {
    engine::QueueEntry made;
    made.source.raw_path = path;
    made.duration_ms = 180'000;
    return made;
}

void the_queue_is_the_engines(std::unique_ptr<engine::Player>& player) {
    require(player->queue().empty(), "a fresh engine has an empty queue");

    const std::vector<engine::QueueEntry> entries{entry("/music/a.flac"), entry("/music/b.flac"),
                                                  entry("/music/c.flac")};
    player->replace_queue(entries);
    const auto held = player->queue();
    require(held.size() == 3U, "the engine holds what it was given");
    require(held[0].entry_id == entries[0].entry_id, "identities survive being handed over");

    const auto state = player->state();
    require(state.queue_size == 3U, "and the state reports the queue");
    require(state.status == "stopped", "nothing plays until asked");
    require(state.entry.is_nil(), "with no entry anchored");
}

void an_entry_that_is_not_there_is_refused(std::unique_ptr<engine::Player>& player) {
    const auto missing = player->play_entry(core::StableId::random());
    require(!missing, "playing an unknown entry fails");
    require(missing.error().code == core::ErrorCode::not_found, "as not_found");
    // The identity is reported so a client can say which entry, without
    // parsing the message.
    require(!missing.error().context.empty(), "naming the entry it could not find");
}

void reordering_follows_the_entry_not_the_row(std::unique_ptr<engine::Player>& player) {
    auto entries = player->queue();
    require(entries.size() == 3U, "the queue is still as it was");

    // Pretend the second entry is the one playing, without needing a device.
    const auto playing = entries[1].entry_id;
    static_cast<void>(player->play_entry(playing));

    // Reversing the queue moves it from row 1 to row 1 in a three-entry list,
    // so use a rotation that actually moves it.
    std::vector<engine::QueueEntry> rotated{entries[2], entries[0], entries[1]};
    player->replace_queue(rotated);
    const auto after = player->state();
    require(after.queue_size == 3U, "the queue is replaced wholesale");
    // Whether it is still anchored depends on whether the device let it
    // start; what must hold either way is that the engine never re-anchors to
    // a different entry because a row number stayed the same.
    require(after.entry.is_nil() || after.entry == playing,
            "the anchor follows its identity or is dropped, never reassigned by row");
}

void an_entry_leaving_the_queue_drops_the_anchor(std::unique_ptr<engine::Player>& player) {
    const auto entries = player->queue();
    const auto playing = entries.front().entry_id;
    static_cast<void>(player->play_entry(playing));

    // Replace with entries that share nothing with the old queue.
    player->replace_queue({entry("/music/x.flac"), entry("/music/y.flac")});
    const auto after = player->state();
    require(after.queue_size == 2U, "the new queue is held");
    require(after.entry.is_nil(),
            "an anchor whose entry has gone is dropped rather than pointed at a stranger");
}

void modes_are_engine_state(std::unique_ptr<engine::Player>& player) {
    auto modes = player->modes();
    require(!modes.repeat && !modes.random, "modes start off");
    require(modes.single == audio::ModeState::off, "including the tri-states");

    modes.repeat = true;
    modes.single = audio::ModeState::oneshot;
    player->set_modes(modes);

    const auto stored = player->modes();
    require(stored.repeat, "a mode set on the engine stays set");
    require(stored.single == audio::ModeState::oneshot, "including one-shot");
    require(player->state().modes.repeat, "and the state reports it, so a client can render it");
}

void stepping_past_the_end_reports_rather_than_wrapping(std::unique_ptr<engine::Player>& player) {
    player->replace_queue({entry("/music/only.flac")});
    auto modes = player->modes();
    modes.repeat = false;
    modes.single = audio::ModeState::off;
    player->set_modes(modes);

    // Nothing is anchored, so there is nowhere to step from.
    const auto nowhere = player->step(1);
    require(!nowhere, "stepping with nothing playing fails");
    require(nowhere.error().code == core::ErrorCode::not_found,
            "as not_found rather than silently starting the first entry");
}

namespace protocol = trackknife::protocol;

[[nodiscard]] protocol::Response invoke(const protocol::Dispatcher& dispatcher,
                                        const std::string& method, const protocol::Json& params) {
    return dispatcher.dispatch(protocol::Request{.id = 1, .method = method, .params = params});
}

// The decoder's own tags the engine can read for itself; a
// sidecar value or a CUE sheet's REM lines it cannot, so they travel with the
// entry. Losing them means a normalised library plays unnormalised through the
// engine and sounds different from the same track played locally.
void an_explicit_replay_gain_travels_with_the_entry(engine::Player& player) {
    protocol::Dispatcher dispatcher;
    engine::register_playback_methods(dispatcher, player);

    protocol::Json gain = protocol::Json::object();
    gain["track_gain_db"] = -7.5;
    gain["album_peak"] = 0.98;
    protocol::Json one = protocol::Json::object();
    one["path"] = protocol::encode_raw_path("/music/normalised.flac");
    one["replay_gain"] = gain;
    protocol::Json entries = protocol::Json::array();
    entries.push_back(one);

    const auto replaced =
        invoke(dispatcher, "playback.replace_queue", protocol::Json{{"entries", entries}});
    require(replaced.result.has_value(), "an entry carrying a gain is accepted");
    const auto held = player.queue();
    require(held.size() == 1U, "and lands in the queue");
    require(held[0].replay_gain.has_value(), "carrying its override");
    require(held[0].replay_gain->track_gain_db == -7.5, "with the gain it was sent");
    require(held[0].replay_gain->album_peak == 0.98, "and the peak");
    require(!held[0].replay_gain->album_gain_db.has_value(),
            "members that were not sent stay absent rather than becoming zero");

    const auto listed = invoke(dispatcher, "playback.queue", protocol::Json::object());
    require(listed.result.has_value(), "the queue reads back");
    require(listed.result->at("entries")[0].at("replay_gain").at("track_gain_db") == -7.5,
            "and reports the override, so a second client sees the same decision");

    // No override is not an override of nothing: the decoder's tags must still
    // apply, so an empty object is the same as sending none.
    protocol::Json bare = protocol::Json::object();
    bare["path"] = protocol::encode_raw_path("/music/plain.flac");
    bare["replay_gain"] = protocol::Json::object();
    protocol::Json second = protocol::Json::array();
    second.push_back(bare);
    const auto plain =
        invoke(dispatcher, "playback.replace_queue", protocol::Json{{"entries", second}});
    require(plain.result.has_value(), "an empty override is accepted");
    require(!player.queue()[0].replay_gain.has_value(), "and means the decoder's own tags apply");

    protocol::Json wrong = protocol::Json::object();
    wrong["path"] = protocol::encode_raw_path("/music/plain.flac");
    wrong["replay_gain"] = protocol::Json{{"track_gain_db", "loud"}};
    protocol::Json third = protocol::Json::array();
    third.push_back(wrong);
    const auto refused =
        invoke(dispatcher, "playback.replace_queue", protocol::Json{{"entries", third}});
    require(refused.error.has_value(), "a gain that is not a number is refused");

    player.replace_queue({});
}

void the_method_surface_speaks_for_the_player(engine::Player& player) {
    protocol::Dispatcher dispatcher;
    engine::register_playback_methods(dispatcher, player);

    // Paths cross as base64, because a path is bytes.
    const std::string raw{"/music/broken-\xff.flac"};
    protocol::Json entries = protocol::Json::array();
    protocol::Json one = protocol::Json::object();
    one["path"] = protocol::encode_raw_path(raw);
    one["duration_ms"] = 1234;
    entries.push_back(one);

    const auto replaced =
        invoke(dispatcher, "playback.replace_queue", protocol::Json{{"entries", entries}});
    require(replaced.result.has_value(), "replacing the queue succeeds");
    require(replaced.result->at("queue_size") == 1, "and reports the new size");

    const auto listed = invoke(dispatcher, "playback.queue", protocol::Json::object());
    require(listed.result.has_value(), "the queue can be read back");
    const auto& listed_entries = listed.result->at("entries");
    require(listed_entries.size() == 1U, "with what was put in it");
    auto decoded = protocol::decode_raw_path(listed_entries[0].at("path").get<std::string>());
    require(decoded.has_value() && *decoded == raw,
            "an undecodable path survives the round trip exactly");

    // A client may name its own entries and recognise them coming back.
    const auto named = listed_entries[0].at("entry").get<std::string>();
    protocol::Json again = protocol::Json::array();
    protocol::Json keep = protocol::Json::object();
    keep["path"] = protocol::encode_raw_path(raw);
    keep["entry"] = named;
    again.push_back(keep);
    const auto kept =
        invoke(dispatcher, "playback.replace_queue", protocol::Json{{"entries", again}});
    require(kept.result.has_value(), "a client-supplied identity is accepted");
    const auto relisted = invoke(dispatcher, "playback.queue", protocol::Json::object());
    require(relisted.result->at("entries")[0].at("entry") == named,
            "and honoured rather than replaced");

    // Setting one mode leaves the others alone, so two clients changing
    // different modes do not overwrite each other.
    auto set = invoke(dispatcher, "playback.set_modes", protocol::Json{{"repeat", true}});
    require(set.result.has_value(), "setting a mode succeeds");
    set = invoke(dispatcher, "playback.set_modes", protocol::Json{{"single", 2}});
    require(set.result.has_value(), "setting another succeeds");
    require(set.result->at("modes").at("repeat") == true, "the first mode is still set");
    require(set.result->at("modes").at("single") == 2, "and the second took");

    const auto bad = invoke(dispatcher, "playback.set_modes", protocol::Json{{"single", 5}});
    require(bad.error.has_value(), "an out of range tri-state is refused");
    require(bad.error->context.at("param") == "single", "naming the parameter");

    const auto unknown_entry =
        invoke(dispatcher, "playback.play",
               protocol::Json{{"entry", core::StableId::random().to_string()}});
    require(unknown_entry.error.has_value(), "playing an entry not in the queue fails");
    require(unknown_entry.error->code == "not_found", "as not_found");

    const auto not_identity =
        invoke(dispatcher, "playback.play", protocol::Json{{"entry", "nonsense"}});
    require(not_identity.error.has_value(), "a malformed identity is refused");
    require(not_identity.error->context.at("param") == "entry", "naming the parameter");
}

void changes_are_pushed_without_asking(engine::Player& player) {
    static_cast<void>(player.stop());
    std::mutex mutex;
    std::vector<protocol::Event> seen;
    engine::PlaybackWatcher watcher{player,
                                    [&](const protocol::Event& event) {
                                        const std::lock_guard guard{mutex};
                                        seen.push_back(event);
                                    },
                                    std::chrono::milliseconds{10}};
    watcher.start();

    // Never sleep holding the lock: the watcher needs it to push, and this
    // loop would otherwise starve the thread it is waiting for.
    const auto wait_for_an_event = [&]() {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{2};
        while (std::chrono::steady_clock::now() < deadline) {
            {
                const std::lock_guard guard{mutex};
                if (!seen.empty()) {
                    return true;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds{5});
        }
        return false;
    };

    // The first sample is always emitted, so a client that connects mid-life
    // learns the current state without having to ask for it.
    require(wait_for_an_event(), "the watcher emits the state it finds");
    {
        const std::lock_guard guard{mutex};
        require(seen.front().name == "playback.changed", "as playback.changed");
        seen.clear();
    }

    // A real change is noticed.
    auto modes = player.modes();
    modes.random = !modes.random;
    player.set_modes(modes);
    require(wait_for_an_event(), "a mode change is pushed");
    watcher.stop();
    watcher.stop();
    seen.clear();
    watcher.start();
    watcher.start();
    require(wait_for_an_event(), "a restart publishes the same current state again");
    watcher.stop();
    require(seen.size() == 1U, "starting an active watcher does not start a second worker");
}

// These have to exist in the engine before playback can move, or
// switching the workspace over would silently cost the user up-next, play
// counts and resume.
void requests_outrank_the_order_but_only_forward(engine::Player& player) {
    const std::vector<engine::QueueEntry> entries{entry("/music/a.flac"), entry("/music/b.flac"),
                                                  entry("/music/c.flac")};
    player.replace_queue(entries);
    require(player.requests().empty(), "a fresh player has no requests");

    // A request must name something the engine has: asking for what it does
    // not hold is a mistake worth reporting, not a second way to add tracks.
    const auto absent = player.request(core::StableId::random());
    require(!absent, "requesting an entry not in the queue fails");
    require(absent.error().code == core::ErrorCode::not_found, "as not_found");

    require(player.request(entries[2].entry_id).has_value(), "requesting a held entry");
    require(player.requests().size() == 1U, "and it is queued");

    // A request whose entry leaves the queue goes with it, rather than
    // lingering to be skipped over later.
    player.replace_queue({entries[0], entries[1]});
    require(player.requests().empty(), "a request for a removed entry is forgotten");

    player.replace_queue(entries);
    require(player.request(entries[2].entry_id).has_value(), "requesting again");
    // Stepping back is "the track before this one", not "undo a request".
    static_cast<void>(player.step(-1));
    require(player.requests().size() == 1U, "stepping back leaves a request alone");
    player.clear_requests();
    require(player.requests().empty(), "requests can be abandoned");
}

void listening_and_resume_are_observed_not_pushed(engine::Player& player) {
    player.replace_queue({entry("/music/a.flac")});
    // Nothing is playing, so there is nothing to credit and nowhere to resume
    // to. Both must be absent rather than zeroed: a resume position of zero
    // means the start of a track, not the absence of one.
    const auto idle = player.observe(1000);
    require(!idle.listened_entry.has_value(), "silence credits no listening");
    require(!idle.resume_entry.has_value(), "and offers no resume point");

    // Observing repeatedly must stay quiet rather than accumulating against
    // nothing.
    for (std::int64_t at = 2000; at <= 6000; at += 1000) {
        const auto again = player.observe(at);
        require(!again.listened_entry.has_value(), "still nothing to credit");
    }
}

// Decodes one of the repository's real audio fixtures, because the gapless
// bookkeeping only runs while something is actually playing -- a queue with
// nothing playing takes an early return, which is how the first version of
// this test passed against a deliberately broken lookahead.
[[nodiscard]] bool materialise(const std::filesystem::path& encoded,
                               const std::filesystem::path& destination) {
    std::ifstream input{encoded};
    if (!input) {
        return false;
    }
    std::string base64((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    std::erase(base64, '\n');
    auto decoded = trackknife::protocol::decode_raw_path(base64);
    if (!decoded) {
        return false;
    }
    std::ofstream output{destination, std::ios::binary};
    output.write(decoded->data(), static_cast<std::streamsize>(decoded->size()));
    return output.good();
}

// Gapless is the last feature the workspace has and the engine did not, and
// the one that would be noticed immediately: an album that gaps between its
// tracks is obviously broken in a way a missing play count is not.
//
// What is checked here is the bookkeeping rather than the audio -- whether a
// continuation is offered, withdrawn and recomputed at the right moments --
// because whether two buffers actually join is the audition service's job and
// is tested there.
// A track ends and the next one starts. Nothing in the engine did this: a
// gapless handover covers the case where the continuation was accepted, and
// everything else left the output stopped at the end of the track -- which
// from the outside is playback stalling on every track boundary.
//
// The two sources are deliberately different formats, so the continuation is
// refused and the ordinary advance is what has to run. Handing it two copies
// of one file would prove the gapless path again and nothing else.
void a_finished_track_is_followed_by_the_next(engine::Player& player,
                                              const std::filesystem::path& first,
                                              const std::filesystem::path& second) {
    auto modes = player.modes();
    modes = {};
    player.set_modes(modes);
    const std::vector<engine::QueueEntry> entries{entry(first.string()), entry(second.string())};
    player.replace_queue(entries);
    if (!player.play_entry(entries[0].entry_id)) {
        // No output in this environment; the queue rules are covered without
        // one elsewhere, and pretending to test an advance that cannot happen
        // would be worse than saying so.
        std::cerr << "engine player: could not start playback; skipping the advance\n";
        return;
    }

    // Sampled the way the engine samples itself. Nothing here waits for a
    // fixed duration: the fixture's length is not the contract.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{20};
    bool followed = false;
    while (std::chrono::steady_clock::now() < deadline) {
        static_cast<void>(player.advance_if_ended());
        if (player.state().entry == entries[1].entry_id) {
            followed = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{25});
    }
    require(followed, "a finished track is followed by the next one in the queue");

    // And exactly once. "Ended" persists until the next load, so an advance
    // that did not remember it had already acted would race through the queue
    // on every tick.
    for (int tick = 0; tick < 5; ++tick) {
        static_cast<void>(player.advance_if_ended());
    }
    require(player.state().entry == entries[1].entry_id, "sampling again does not advance past it");

    static_cast<void>(player.stop());
    player.replace_queue({});
}

// Offering a continuation is not the same as one being accepted, and until
// now nothing checked the difference: a refused offer looks exactly like
// gapless working right up to the moment the track ends.
void a_continuation_is_actually_armed(engine::Player& player, const std::filesystem::path& audio) {
    player.set_modes({});
    const std::vector<engine::QueueEntry> entries{entry(audio.string()), entry(audio.string())};

    // Arming has to happen while the first entry is still current, and the
    // fixture is under a second: on a loaded machine the track ends first and
    // the engine moves on, which fails this for a reason that has nothing to
    // do with gapless. Pausing is the fix, and the attempt is retried when the
    // pause lands too late -- an asynchronous pipeline cannot promise
    // otherwise, and a test that pretends it can is a flaky test.
    const auto paused_on_first = [&player, &entries] {
        for (int attempt = 0; attempt < 5; ++attempt) {
            player.replace_queue(entries);
            if (!player.play_entry(entries[0].entry_id)) {
                return false;
            }
            static_cast<void>(player.pause());
            const auto settle = std::chrono::steady_clock::now() + std::chrono::seconds{5};
            while (std::chrono::steady_clock::now() < settle) {
                const auto state = player.state();
                if (state.entry != entries[0].entry_id) {
                    break; // The track got away; set it up again.
                }
                if (state.status == "paused") {
                    return true;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds{5});
            }
        }
        return false;
    };
    if (!paused_on_first()) {
        std::cerr << "engine player: could not hold playback on the first entry; skipping the "
                     "gapless arming\n";
        player.replace_queue({});
        return;
    }

    // The engine cannot arm a continuation before it knows the format it has
    // to match, so this is sampled the way a running engine samples itself
    // rather than asserted immediately.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
    bool armed = false;
    while (std::chrono::steady_clock::now() < deadline) {
        static_cast<void>(player.advance_if_ended());
        // The snapshot, not the engine's memory: offering a continuation and
        // the audition service holding one are different facts, and only the
        // second is gapless actually working.
        if (player.state().gapless_entry == entries[1].entry_id && player.armed_continuation()) {
            armed = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }
    require(armed, "the next entry is armed to follow without a gap");

    // A seek drops the audition's queued continuation. The engine has to
    // notice and offer it again, because believing its own memory means the
    // rest of that track plays with nothing armed -- gapless silently stops
    // working for every track the user seeks in.
    require(player.seek_ms(10).has_value(), "seeking within the track succeeds");
    bool rearmed = false;
    const auto seek_deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
    while (std::chrono::steady_clock::now() < seek_deadline) {
        static_cast<void>(player.advance_if_ended());
        if (player.state().entry != entries[0].entry_id) {
            break;
        }
        if (player.state().gapless_entry == entries[1].entry_id && player.armed_continuation()) {
            rearmed = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }
    require(rearmed, "the continuation is offered again after a seek drops it");

    require(player.resume().has_value(), "resuming succeeds");

    // And the handover itself. advance_if_ended returns true only when it had
    // to start the next track the ordinary way, so a transition it never
    // reports is one the audition service made seamlessly -- which is the
    // difference between gapless and a quick restart, and the only way to tell
    // them apart without listening.
    bool started_by_hand = false;
    bool moved = false;
    const auto hand_over = std::chrono::steady_clock::now() + std::chrono::seconds{20};
    while (std::chrono::steady_clock::now() < hand_over) {
        started_by_hand = player.advance_if_ended() || started_by_hand;
        if (player.state().entry == entries[1].entry_id) {
            moved = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }
    require(moved, "the queue moves on to the second entry");
    require(!started_by_hand, "and it got there without an ordinary load -- that is the gap");

    static_cast<void>(player.stop());
    player.replace_queue({});
}

void a_selection_and_segment_survive_the_wire(engine::Player& player) {
    protocol::Dispatcher dispatcher;
    engine::register_playback_methods(dispatcher, player);

    protocol::Json one = protocol::Json::object();
    one["path"] = protocol::encode_raw_path("/music/album.flac");
    one["selection"] = protocol::Json{{"stream_index", 2}, {"subsong_index", 5}};
    one["segment"] = protocol::Json{{"start_sample", 441'000}, {"end_sample", 882'000}};
    protocol::Json entries = protocol::Json::array();
    entries.push_back(one);

    const auto replaced =
        invoke(dispatcher, "playback.replace_queue", protocol::Json{{"entries", entries}});
    require(replaced.result.has_value(), "an entry naming a segment is accepted");
    const auto held = player.queue();
    require(held.size() == 1U, "and lands in the queue");
    require(held[0].source.selection.stream_index == 2, "with its stream");
    require(held[0].source.selection.subsong_index == 5, "and its subsong");
    require(held[0].source.segment.has_value(), "and its segment");
    require(held[0].source.segment->start_sample == 441'000, "starting where it was told");
    require(held[0].source.segment->end_sample == 882'000, "and ending there");

    const auto listed = invoke(dispatcher, "playback.queue", protocol::Json::object());
    require(listed.result.has_value(), "the queue reads back");
    require(listed.result->at("entries")[0].at("segment").at("start_sample") == 441'000,
            "and reports the segment, so a second client sees the same track");

    auto compact = one;
    compact["selection"] = {{"stream_index", 0}};
    compact["segment"] = {{"start_sample", 0}};
    compact["replay_gain"] = {{"album_gain_db", 0.0}};
    const auto item = engine::list_item_from_json(compact);
    const auto queued = engine::queue_entry_from_json(compact);
    require(item && queued && item->segment && item->segment == queued->source.segment &&
                item->source_selection == queued->source.selection && item->replay_gain &&
                item->replay_gain == queued->replay_gain,
            "compact queue and list edits name the same audio");
    const auto full = engine::to_json(*queued);
    require(full.at("selection").at("stream_index") == 0 &&
                full.at("selection").at("subsong_index").is_null() &&
                full.at("segment").at("end_sample").is_null() &&
                full.at("replay_gain").at("album_gain_db") == 0.0,
            "an explicit zero survives beside absent fields");
    for (const auto* key : {"stream_index", "subsong_index"}) {
        auto wrong = one;
        wrong["selection"][key] = std::uint64_t{1} << 32;
        require(!engine::list_item_from_json(wrong) && !engine::queue_entry_from_json(wrong),
                "an oversized stream or subsong cannot wrap to zero");
    }
    auto wrong = one;
    wrong["segment"]["end_sample"] = std::numeric_limits<std::uint64_t>::max();
    for (const auto* method : {"playback.enqueue", "playback.replace_queue"}) {
        const auto refused = invoke(dispatcher, method, {{"entries", {one, wrong}}});
        require(refused.error && player.queue() == held,
                "a malformed batch leaves the queue unchanged");
    }

    player.replace_queue({});
}

// An explicit ask interrupts the list; afterwards playback returns to where
// the list was, rather than continuing from wherever the asked-for track
// happened to sit. The rules are shared with the window; what the
// engine had to learn is to record the return point at all.
void a_request_returns_to_where_the_list_was(engine::Player& player,
                                             const std::filesystem::path& audio) {
    player.set_modes({});
    const std::vector<engine::QueueEntry> entries{entry(audio.string()), entry(audio.string()),
                                                  entry(audio.string()), entry(audio.string())};
    player.replace_queue(entries);

    // Stating a whole order, which is what a client owning the up-next panel
    // does. Refusing the lot on an unknown entry matters: a half-applied order
    // leaves nothing saying which half took.
    require(player.set_requests({entries[3].entry_id}).has_value(), "an order can be stated");
    require(player.requests().size() == 1U, "and is held");
    const auto refused = player.set_requests({core::StableId::random()});
    require(!refused.has_value(), "an entry the engine does not hold is refused");
    require(player.requests().size() == 1U, "and the order it had is left alone");

    if (!player.play_entry(entries[0].entry_id)) {
        std::cerr << "engine player: could not start playback; skipping the request return\n";
        player.clear_requests();
        player.replace_queue({});
        return;
    }
    // Paused throughout: what is under test is which row is chosen, and a
    // fixture shorter than a second would otherwise advance underneath it.
    require(player.pause().has_value(), "pausing succeeds");
    require(player.state().entry == entries[0].entry_id, "the list is on its first entry");

    require(player.step(1).has_value(), "next honours the ask");
    require(player.state().entry == entries[3].entry_id, "and plays what was asked for");
    require(player.pause().has_value(), "pausing succeeds");

    require(player.step(1).has_value(), "next again leaves the request");
    require(player.state().entry == entries[1].entry_id,
            "and returns to where the list was rather than continuing past the asked-for track");
    require(player.pause().has_value(), "pausing succeeds");

    // The return point is spent: ordinary playback carries on from there.
    require(player.step(1).has_value(), "next continues");
    require(player.state().entry == entries[2].entry_id, "in list order");

    static_cast<void>(player.stop());
    player.clear_requests();
    player.replace_queue({});
}

// A track asked for from outside the list is held apart from it: the list a
// client mirrors does not grow a row, the order does not reach it, and once
// played it returns to where the list was. It was once appended to the queue,
// and every window watching the engine showed it as a new list entry.
void an_ask_from_outside_the_list_stays_out_of_it(engine::Player& player,
                                                  const std::filesystem::path& audio) {
    player.set_modes({});
    const std::vector<engine::QueueEntry> list{entry(audio.string()), entry(audio.string()),
                                               entry(audio.string())};
    player.replace_queue(list);
    const auto ask = entry(audio.string());
    player.enqueue({ask});
    require(player.set_requests({ask.entry_id}).has_value(), "an ask held apart can be requested");
    require(player.queue().size() == 3U, "and the list does not grow");
    require(player.state().queue_size == 3U, "nor does the size a client renders");

    if (!player.play_entry(list[0].entry_id)) {
        std::cerr << "engine player: could not start playback; skipping the ask\n";
        player.clear_requests();
        player.replace_queue({});
        return;
    }
    require(player.pause().has_value(), "pausing succeeds");
    require(player.step(1).has_value(), "next plays the ask");
    require(player.state().entry == ask.entry_id, "which is what plays");
    require(player.pause().has_value(), "pausing succeeds");
    require(player.queue().size() == 3U, "still outside the list");
    require(player.step(1).has_value(), "next again");
    require(player.state().entry == list[1].entry_id, "returns to where the list was");
    require(player.pause().has_value(), "pausing succeeds");
    require(!player.set_requests({ask.entry_id}).has_value(),
            "and a played ask is let go rather than kept for ever");

    static_cast<void>(player.stop());
    player.replace_queue({});
}

// Consume removes what has been played. The engine decides it, because the
// engine owns the queue -- and it reports which entry went, so a client
// mirrors the same drop onto its list instead of deducing it from a mode that
// may already have expired.
void consume_drops_what_has_been_played(engine::Player& player,
                                        const std::filesystem::path& audio) {
    audio::PlaybackModes modes;
    modes.consume = audio::ModeState::on;
    player.set_modes(modes);
    const std::vector<engine::QueueEntry> entries{entry(audio.string()), entry(audio.string()),
                                                  entry(audio.string())};
    player.replace_queue(entries);
    if (!player.play_entry(entries[0].entry_id)) {
        std::cerr << "engine player: could not start playback; skipping consume\n";
        player.set_modes({});
        player.replace_queue({});
        return;
    }
    require(player.pause().has_value(), "pausing succeeds");
    require(player.queue().size() == 3U, "nothing is dropped before anything is played");
    require(player.state().consumed.is_nil(), "and nothing is reported as dropped");

    require(player.step(1).has_value(), "next moves on");
    require(player.pause().has_value(), "pausing succeeds");
    require(player.queue().size() == 2U, "the entry that was left is dropped");
    require(player.state().consumed == entries[0].entry_id, "and is named, so a client can mirror");
    require(player.state().entry == entries[1].entry_id, "while the new one plays");
    require(player.queue()[0].entry_id == entries[1].entry_id, "the queue closes up");

    // One-shot fires once and reverts, and the mode the client sees is the
    // engine's rather than whatever it last sent.
    modes.consume = audio::ModeState::oneshot;
    player.set_modes(modes);
    require(player.step(1).has_value(), "next moves on again");
    require(player.pause().has_value(), "pausing succeeds");
    require(player.queue().size() == 1U, "the one-shot consumed its track");
    require(player.modes().consume == audio::ModeState::off, "and then reverted");

    require(player.step(1).has_value() == false, "nothing follows the last entry");
    require(player.queue().size() == 1U, "and a refused step drops nothing");

    static_cast<void>(player.stop());
    player.set_modes({});
    player.replace_queue({});
}

// Consume drops every track it finishes, however playback left it: by a
// gapless handover (two tracks of one format arm one), and at the end of the
// queue where nothing follows. Both once kept the entry -- a list played in
// consume mode was never emptied.
void consume_takes_every_finished_track(engine::Player& player,
                                        const std::filesystem::path& audio) {
    audio::PlaybackModes modes;
    modes.consume = audio::ModeState::on;
    player.set_modes(modes);
    const std::vector<engine::QueueEntry> entries{entry(audio.string()), entry(audio.string())};
    // As a dynamic rule's selection.
    player.replace_queue(entries, {}, "some-rule");
    if (!player.play_entry(entries[0].entry_id)) {
        std::cerr << "engine player: could not start playback; skipping consume to the end\n";
        player.set_modes({});
        player.replace_queue({});
        return;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{20};
    bool first_dropped = false;
    while (std::chrono::steady_clock::now() < deadline && !player.queue().empty()) {
        static_cast<void>(player.advance_if_ended());
        if (player.state().consumed == entries[0].entry_id) {
            first_dropped = true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{25});
    }
    require(first_dropped, "the track playback moved on from is consumed");
    require(player.queue().empty(), "and so is the last one, with nothing after it");
    require(player.state().consumed == entries[1].entry_id, "and is named for clients");
    require(player.state().queue_rule.empty(), "a selection played away is no rule's queue");

    static_cast<void>(player.stop());
    player.set_modes({});
    player.replace_queue({});
}

// Album shuffle: albums in a random order, tracks within an album in list
// order. The engine's queue is paths, so the release an entry belongs to
// travels with it -- a tagging decision the client has already made, and one
// the engine cannot redo from a filename.
void album_shuffle_keeps_albums_together(engine::Player& player,
                                         const std::filesystem::path& audio) {
    // Interleaved on purpose: album A track 1, album B track 1, album C track
    // 1, album A track 2 ... Laid out album by album, plain list order would
    // already play each album as a unit and this would pass with album
    // shuffle doing nothing -- which is exactly what it did when I wrote it
    // that way.
    std::vector<engine::QueueEntry> entries;
    for (int track = 0; track < 3; ++track) {
        for (int album = 0; album < 3; ++album) {
            auto made = entry(audio.string());
            made.group.album = "Album " + std::to_string(album);
            made.group.album_artist = "Artist " + std::to_string(album);
            entries.push_back(made);
        }
    }
    audio::PlaybackModes modes;
    modes.album_random = true;
    player.set_modes(modes);
    player.replace_queue(entries);
    if (!player.play_entry(entries[0].entry_id)) {
        std::cerr << "engine player: could not start playback; skipping album shuffle\n";
        player.set_modes({});
        player.replace_queue({});
        return;
    }
    require(player.pause().has_value(), "pausing succeeds");

    const auto album_of = [&entries](const core::StableId& id) {
        for (std::size_t index = 0; index < entries.size(); ++index) {
            if (entries[index].entry_id == id) {
                return static_cast<int>(index % 3);
            }
        }
        return -1;
    };
    const auto track_of = [&entries](const core::StableId& id) {
        for (std::size_t index = 0; index < entries.size(); ++index) {
            if (entries[index].entry_id == id) {
                return static_cast<int>(index / 3);
            }
        }
        return -1;
    };

    std::vector<core::StableId> played{player.state().entry};
    for (int step = 0; step < 8; ++step) {
        if (!player.step(1)) {
            break;
        }
        require(player.pause().has_value(), "pausing succeeds");
        played.push_back(player.state().entry);
    }
    require(played.size() == 9U, "every entry is reached exactly once");

    std::set<int> albums_seen;
    for (std::size_t index = 0; index < played.size(); index += 3) {
        const auto album = album_of(played[index]);
        require(album >= 0, "each played entry is one of the queued ones");
        require(albums_seen.insert(album).second, "an album is not returned to");
        for (int track = 0; track < 3; ++track) {
            require(album_of(played[index + static_cast<std::size_t>(track)]) == album,
                    "an album plays as a unit rather than interleaved with another");
            require(track_of(played[index + static_cast<std::size_t>(track)]) == track,
                    "and its tracks keep list order inside it");
        }
    }
    require(albums_seen.size() == 3U, "all three albums play");

    static_cast<void>(player.stop());
    player.set_modes({});
    player.replace_queue({});
}

// An intro and its song, in Random: one after another wherever they come, and
// for as long as the queue is this one.
void linked_tracks_play_one_after_another(const std::filesystem::path& directory) {
    auto player = engine::Player::create_without_audio();
    trackknife::testing::RecordingAudition speakers;
    require(player->set_output(&speakers).has_value(), "an output is chosen");
    std::vector<engine::QueueEntry> entries;
    for (int track = 0; track < 8; ++track) {
        entries.push_back(entry("/music/" + std::to_string(track) + ".flac"));
    }
    const auto id = [&entries](const std::size_t row) { return entries[row].entry_id; };
    player->replace_queue(entries);
    player->set_modes({.random = true});

    require(!player->link_entries({id(3)}).has_value(), "one track has none to play with");
    require(!player->link_entries({id(3), core::StableId::random()}).has_value(),
            "nor with one the queue does not hold");
    // Chosen in any order, they play in the queue's.
    require(player->link_entries({id(4), id(3)}).has_value(), "two are joined");
    require(player->links() == std::vector<std::vector<core::StableId>>{{id(3), id(4)}},
            "and said in the queue's order");

    const auto follows = [&](const core::StableId& first, const core::StableId& second) {
        require(player->play_entry(id(0)).has_value(), "the cycle starts");
        std::vector<core::StableId> played{id(0)};
        while (player->step(1)) {
            played.push_back(player->state().entry);
        }
        require(played.size() == player->queue().size(), "every track plays once");
        const auto at = std::ranges::find(played, first);
        return at != played.end() && at + 1 != played.end() && *(at + 1) == second;
    };
    for (int cycle = 0; cycle < 30; ++cycle) {
        // From nothing: a cycle begun by what played last would have that in it.
        require(player->stop().has_value(), "stopped");
        player->set_modes({.random = true});
        require(follows(id(3), id(4)), "the song follows its intro");
    }
    // Started by hand in the middle, it does not go back to the intro.
    require(player->play_entry(id(4)).has_value(), "the song by itself");
    require(player->state().entry == id(4), "plays");

    // A third joins both; moved about, they play as they stand now.
    require(player->link_entries({id(4), id(6)}).has_value(), "a third joins");
    std::swap(entries[3], entries[6]);
    player->replace_queue(entries);
    require(player->links() == std::vector<std::vector<core::StableId>>{{id(3), id(4), id(6)}},
            "the queue sent again keeps them, in its new order");
    player->unlink_entries({id(6)});
    require(player->links() == std::vector<std::vector<core::StableId>>{{id(3), id(4)}},
            "one is parted from the others");

    // Out of the queue and back, as an undone removal is.
    auto without = entries;
    without.erase(without.begin() + 4);
    require(player
                ->edit_queue({},
                             [&](auto& queue) -> core::Result<void> {
                                 queue = without;
                                 return {};
                             })
                .has_value(),
            "one is taken out");
    require(player->links().empty(), "the other is left by itself");
    require(player
                ->edit_queue({},
                             [&](auto& queue) -> core::Result<void> {
                                 queue = entries;
                                 return {};
                             })
                .has_value(),
            "and put back");
    require(player->links().size() == 1U, "they are linked again");

    {
        auto workspace = engine::Workspace::open(directory / "links.sqlite3");
        require(workspace.has_value(), "a workspace opens");
        engine::PlaybackStore store{*player, *workspace};
        store.persist();
        auto restarted = engine::Player::create_without_audio();
        engine::PlaybackStore reader{*restarted, *workspace};
        static_cast<void>(reader.restore());
        require(restarted->links() == player->links(), "a restart keeps them");
    }

    player->replace_queue({entry("/music/other.flac")});
    player->replace_queue(entries);
    require(player->links().empty(), "another queue forgets them");
}

// The queue belongs to the engine, so it survives the engine. A
// window is a view of what the engine holds, and a view cannot be what brings
// the queue back -- if it were, the first client to connect after a restart
// would be the one deciding what the engine is playing.
void a_restarted_engine_comes_back_with_its_queue(const std::filesystem::path& directory,
                                                  const std::filesystem::path& audio) {
    const auto database = directory / "restart-workspace.sqlite3";
    std::error_code ignored;
    std::filesystem::remove(database, ignored);

    std::vector<core::StableId> queued;
    core::StableId playing;
    std::int64_t left_at = 0;
    {
        auto workspace = engine::Workspace::open(database);
        require(workspace.has_value(), "the workspace opens");
        auto player = engine::Player::create();
        require(player.has_value(), "a player is created");

        std::vector<engine::QueueEntry> entries{entry(audio.string()), entry(audio.string()),
                                                entry(audio.string())};
        entries[1].group.album = "Second";
        for (const auto& made : entries) {
            queued.push_back(made.entry_id);
        }
        audio::PlaybackModes modes;
        modes.repeat = true;
        modes.consume = audio::ModeState::oneshot;
        (*player)->set_modes(modes);
        (*player)->replace_queue(entries);
        require((*player)->request(entries[2].entry_id).has_value(), "an ask is held");
        // The engine's gain setting, whatever its output does with it.
        static_cast<void>((*player)->set_replay_gain_mode(audio::ReplayGainMode::album));
        static_cast<void>((*player)->set_replay_gain_preamps(
            audio::ReplayGainPreamps{.with_gain_db = 2.5F, .without_gain_db = -4.0F}));

        engine::PlaybackStore store{**player, *workspace};
        require(!store.restore(), "an engine that has never run has nothing to restore");

        if ((*player)->play_entry(entries[1].entry_id)) {
            require((*player)->pause().has_value(), "pausing succeeds");
            // The load is asynchronous, and what is being stored includes what
            // the file looked like -- which the engine only knows once it has
            // opened it.
            const auto settle = std::chrono::steady_clock::now() + std::chrono::seconds{5};
            while (std::chrono::steady_clock::now() < settle &&
                   (*player)->state().status != "paused") {
                std::this_thread::sleep_for(std::chrono::milliseconds{5});
            }
            if ((*player)->state().status == "paused") {
                playing = entries[1].entry_id;
                left_at = (*player)->state().position_ms;
            }
        }
        store.persist();
    }

    // A new process, with nothing but the database.
    auto workspace = engine::Workspace::open(database);
    require(workspace.has_value(), "the workspace reopens");
    auto player = engine::Player::create();
    require(player.has_value(), "a player is created");
    engine::PlaybackStore store{**player, *workspace};
    require(store.restore(), "the stored queue is found");

    const auto restored = (*player)->queue();
    require(restored.size() == 3U, "the queue comes back whole");
    for (std::size_t index = 0; index < restored.size(); ++index) {
        require(restored[index].entry_id == queued[index],
                "with its identities, so a client's rows still name the same entries");
    }
    require(restored[1].group.album == "Second", "and what each entry is, tags included");
    require((*player)->modes().repeat, "the modes come back");
    require((*player)->modes().consume == audio::ModeState::oneshot,
            "including a one-shot that had not fired");
    require((*player)->requests().size() == 1U, "and the asks that had not been played");
    // Gain as it was set: an output agent connecting to the restarted engine
    // is told album, not off.
    require((*player)->state().replay_gain_mode == audio::ReplayGainMode::album,
            "the ReplayGain mode comes back");
    require((*player)->state().replay_gain_preamps ==
                audio::ReplayGainPreamps{.with_gain_db = 2.5F, .without_gain_db = -4.0F},
            "and its preamps");

    if (!playing.is_nil()) {
        // Restoring is asynchronous too: the engine has to open the file
        // again before it can be paused inside it.
        const auto settle = std::chrono::steady_clock::now() + std::chrono::seconds{5};
        while (std::chrono::steady_clock::now() < settle && (*player)->state().status != "paused") {
            std::this_thread::sleep_for(std::chrono::milliseconds{5});
        }
        const auto state = (*player)->state();
        require(state.entry == playing, "playback is anchored where it was");
        require(state.status == "paused",
                "and paused rather than playing: coming back making noise unasked is a surprise");
        require(state.position_ms >= left_at - 1'000 && state.position_ms <= left_at + 1'000,
                "at roughly where it left off");
    }

    std::filesystem::remove(database, ignored);
}

void gapless_is_offered_and_recomputed(engine::Player& player, const std::filesystem::path& audio) {
    const std::vector<engine::QueueEntry> entries{entry(audio.string()), entry(audio.string()),
                                                  entry(audio.string())};
    player.replace_queue(entries);

    // Nothing is playing, so there is nothing to follow and the engine must
    // not be left holding a continuation from an earlier queue.
    const auto idle = player.observe(1000);
    require(!idle.listened_entry.has_value(), "nothing plays, nothing is credited");

    // Observing repeatedly must not consume the order: asking what comes next
    // is a question, and a lookahead that advanced would skip a track every
    // time the engine sampled itself.
    for (std::int64_t at = 2000; at <= 5000; at += 1000) {
        static_cast<void>(player.observe(at));
    }
    const auto after = player.state();
    require(after.queue_size == 3U, "sampling leaves the queue alone");
    require(after.entry.is_nil(), "and starts nothing on its own");

    // A mode change invalidates whatever was queued under the old one.
    auto modes = player.modes();
    modes.repeat = true;
    player.set_modes(modes);
    require(player.modes().repeat, "the mode took");
    require(player.state().queue_size == 3U, "and the queue is intact");

    // With something actually playing, the lookahead runs. Asking what comes
    // next must not consume the order: if it did, every observation would
    // advance it and the engine would skip a track each time it sampled
    // itself.
    player.replace_queue(entries);
    modes.repeat = false;
    // Random, because a shuffle is where repeated sampling could plausibly
    // disturb the traversal. It does not -- PlaybackOrder holds its draw until
    // advance() commits it -- and this asserts the property rather than
    // guarding a defence: a three entry shuffle must still reach all three
    // however often the engine samples itself in between.
    modes.random = true;
    player.set_modes(modes);
    if (player.play_entry(entries[0].entry_id).has_value()) {
        require(player.state().entry == entries[0].entry_id, "the first entry is playing");
        std::set<core::StableId> visited{entries[0].entry_id};
        for (int step = 0; step < 2; ++step) {
            // Sample repeatedly between tracks, as a running engine does.
            for (std::int64_t at = 0; at < 5; ++at) {
                static_cast<void>(player.observe(10'000 + step * 10'000 + at * 1000));
            }
            const auto moved = player.step(1);
            require(moved.has_value(),
                    "a three entry shuffle must reach every entry however often it is sampled");
            visited.insert(player.state().entry);
        }
        require(visited.size() == 3U, "a shuffle must visit each entry exactly once");
        static_cast<void>(player.stop());
    } else {
        std::cerr << "engine player: no audio output; gapless lookahead not exercised\n";
    }
    modes.random = false;
    player.set_modes(modes);

    // Emptying the queue must withdraw any continuation rather than leave the
    // engine holding a track that is no longer anywhere.
    player.replace_queue({});
    require(player.state().queue_size == 0U, "the queue empties");
    static_cast<void>(player.observe(6000));
    modes.repeat = false;
    player.set_modes(modes);
}

} // namespace

using trackknife::testing::RecordingAudition;

// What the recorder stores, the store accepts: a listen names the file as it
// is now. Without its revision every listen was refused, and the engine had
// recorded none -- no play counts, no history queries, no resume.
void a_listen_is_stored(const std::filesystem::path& directory,
                        const std::filesystem::path& audio) {
    auto workspace = engine::Workspace::open(directory / "listens.sqlite3");
    require(workspace.has_value(), "the workspace opens");
    trackknife::audio::TrackSource source;
    source.raw_path = audio.string();
    const auto item = engine::listened_item(source);
    require(item.source_revision.has_value(), "the listen names the file as it is");
    require(workspace->record_local_listen(item, core::StableId::random(), 1'800'000'000'000)
                .has_value(),
            "and is stored");
    const auto key = workspace->local_listening_key(item);
    require(key.has_value(), "the track has a listening key");
}

// A sink is a device on one machine. One chosen for an agent while playing
// there was once saved as this machine's own, and after a restart this
// machine waited for a device it has never had.
void an_agents_sink_is_not_kept_as_this_machines(const std::filesystem::path& directory) {
    const auto database = directory / "sink-workspace.sqlite3";
    std::error_code ignored;
    std::filesystem::remove(database, ignored);
    {
        auto workspace = engine::Workspace::open(database);
        require(workspace.has_value(), "the workspace opens");
        auto player = engine::Player::create();
        require(player.has_value(), "a player is created");
        RecordingAudition agent;
        engine::PlaybackStore store{**player, *workspace};
        static_cast<void>(store.restore());
        require((*player)->set_output(&agent).has_value(), "the agent is chosen");
        require((*player)->set_output_target("the-agents-own-speaker").has_value(),
                "and a sink on it");
        require(agent.snapshot().output_target == "the-agents-own-speaker",
                "which the agent is told");
        require(!(*player)->local_settings()->target, "and this machine's own audio is not");
        store.persist();
        static_cast<void>((*player)->set_output((*player)->local_output()));
    }
    auto workspace = engine::Workspace::open(database);
    auto player = engine::Player::create();
    require(workspace.has_value() && player.has_value(), "a restarted engine opens");
    engine::PlaybackStore store{**player, *workspace};
    static_cast<void>(store.restore());
    require(!(*player)->local_settings()->target,
            "and plays on its own default, not on a device of the agent's");
    std::filesystem::remove(database, ignored);
}

// Played to the end of the queue, the output lets go of the file: held open, it
// could not be removed from every file system. What finished stays shown, and
// play starts it again.
void the_end_of_the_queue_lets_go_of_the_file() {
    RecordingAudition output;
    RecordingAudition other;
    auto player = engine::Player::create_without_audio();
    const auto first = entry("/music/a.flac");
    const auto last = entry("/music/b.flac");
    player->replace_queue({first, last});
    require(player->set_output(&output) && player->play_entry(last.entry_id), "the last plays");
    output.finish();
    require(!player->advance_if_ended(), "nothing follows it");
    require(output.snapshot().state == audio::LocalAuditionState::empty &&
                output.snapshot().raw_path.empty(),
            "the output holds no file");
    require(player->state().status == "stopped" && player->state().entry == last.entry_id,
            "what finished is still shown");
    require(player->seek_ms(1'000) && player->state().position_ms == 0,
            "with nothing loaded there is no place to seek");
    require(player->set_output(&other) &&
                other.snapshot().state == audio::LocalAuditionState::empty,
            "other speakers do not open it again");

    require(player->resume().has_value() && other.snapshot().raw_path == last.source.raw_path &&
                player->state().status == "playing" && player->state().entry == last.entry_id,
            "play starts it again");

    auto modes = player->modes();
    modes.consume = audio::ModeState::on;
    player->set_modes(modes);
    other.finish();
    static_cast<void>(player->advance_if_ended());
    require(player->queue().size() == 1U && player->resume().has_value() &&
                player->state().entry == first.entry_id,
            "consumed, what is left plays instead");
}

void requests_follow_the_same_entries_after_a_handover() {
    for (const bool gapless : {false, true}) {
        RecordingAudition output;
        auto player = engine::Player::create_without_audio();
        const auto first = entry("/music/a.flac");
        const auto next = entry("/music/b.flac");
        const auto ask = entry("/music/request.flac");
        player->replace_queue({first, next});
        require(player->set_output(&output) && player->play_entry(first.entry_id),
                "the first plays");
        player->enqueue({ask});
        require(player->set_requests({ask.entry_id}).has_value(), "an outside request is queued");
        const auto waiting = player->state();
        require(waiting.gapless_entry == ask.entry_id, "the request is armed");
        if (gapless) {
            output.handover_to(ask.source.raw_path);
            static_cast<void>(player->advance_if_ended());
        } else {
            require(player->step(1).has_value(), "the user advances into the request");
        }
        const auto playing = player->state();
        require(playing.entry == ask.entry_id && playing.requests == 0 &&
                    playing.requests_revision != waiting.requests_revision,
                "every client learns that the request has played");
        player->replace_queue({next, first});
        require(player->step(1) && player->state().entry == next.entry_id,
                "the return point follows its identity across a reorder");
        require(player->request(first.entry_id).has_value(), "another entry is requested");
        const auto before = player->state().requests_revision;
        player->replace_queue({next});
        require(player->requests().empty() && player->state().requests_revision != before,
                "removing a pending entry updates Up Next");
        player->append_to_queue({first});
        require(player->request(first.entry_id).has_value(),
                "an appended track is addressable again");
        const auto appended = player->state().requests_revision;
        require(player->play_entry(first.entry_id) && player->requests().empty() &&
                    player->state().requests_revision != appended,
                "playing the requested entry directly updates Up Next");
    }
}

void speaker_queues_become_playlists(const std::filesystem::path& directory) {
    using trackknife::protocol::Json;
    using Store = engine::PlaybackStore;
    auto workspace = engine::Workspace::open(directory / "speakers.sqlite3");
    require(workspace.has_value(), "the workspace opens");
    const auto put = [&](const std::string& key, const Json& value) {
        require(workspace->save_engine_state(key, value.dump(), 1).has_value(), "saved state");
    };
    const auto track = entry("/music/main.flac");
    const auto other = entry("/music/other.flac");
    const auto ask = entry("/music/request.flac");
    const auto selection = engine::Outputs::selection_key;
    const auto routes = Json{{"main", "agent:Phone"}, {"1", "local"}, {"2", "agent:Desk"}};
    put(selection, routes);
    put(Store::queue_key,
        Json{{"queue", engine::queue_json({track})}, {"entry", track.entry_id.to_string()}});
    put(Store::position_key, Json{{"entry", track.entry_id.to_string()},
                                  {"position_ms", 32000},
                                  {"revision", Json{{"device", 1}, {"inode", 2}, {"size", 3}}}});
    put(std::string{Store::queue_key} + ".1",
        Json{{"queue", engine::queue_json({other})},
             {"asks", engine::queue_json({ask})},
             {"requests", Json::array({ask.entry_id.to_string(), other.entry_id.to_string()})}});
    const auto existing = core::StableId::random();
    const auto item = engine::list_item_from_json(engine::queue_json({other}).at(0));
    require(item && workspace->save_engine_list(existing, "Keep",
                                                trackknife::persistence::EngineListKind::saved,
                                                {*item}, 0, 0),
            "shared list");
    put(std::string{Store::queue_key} + ".2",
        Json{{"queue", engine::queue_json({other})}, {"list", existing.to_string()}});

    require(Store::consolidate(*workspace).has_value(), "speaker queues consolidated");
    // Simulate interruption just before the final selection write.
    put(selection, routes);
    require(Store::consolidate(*workspace) && Store::consolidate(*workspace),
            "recovery can resume and a normal restart does nothing");
    const auto selected = workspace->load_engine_state(selection);
    require(selected && *selected == "agent:Phone", "the main speaker remains selected");
    auto player = engine::Player::create_without_audio();
    Store reader{*player, *workspace};
    require(reader.restore() && player->queue().size() == 1 &&
                player->state().entry == track.entry_id &&
                player->checkpoint().position.position_ms == 32000,
            "the main queue keeps its position");
    const auto lists = workspace->load_engine_lists();
    require(lists && lists->size() == 4, "shared playlists and resumed imports are not duplicated");
    bool active = false;
    bool recovered = false;
    bool requests = false;
    for (const auto& summary : *lists) {
        if (summary.id == existing) {
            continue;
        }
        const auto list = workspace->load_engine_list(summary.id);
        require(list && *list, "the recovered playlist opens");
        const auto& items = (**list).items;
        if (summary.id.to_string() == player->queue_playlist()) {
            active = items.size() == 1 && items.front().entry_id == track.entry_id;
        } else if (items.size() == 2) {
            requests = items.front().raw_path == ask.source.raw_path &&
                       items.back().raw_path == other.source.raw_path;
        } else {
            recovered = items.size() == 1 && items.front().entry_id == other.entry_id;
        }
    }
    require(active && recovered && requests, "playlists preserve the queue and Up Next order");
}

void saving_a_position_only_copies_a_changed_queue(const std::filesystem::path& directory) {
    auto workspace = engine::Workspace::open(directory / "positions.sqlite3");
    require(workspace.has_value(), "the workspace opens");
    RecordingAudition output;
    auto player = engine::Player::create_without_audio();
    require(player->set_output(&output).has_value(), "a speaker connects");
    engine::PlaybackStore store{*player, *workspace};
    const auto track = entry("/music/long.flac");
    player->replace_queue({track}, core::StableId::random().to_string());
    require(player->play_entry(track.entry_id).has_value(), "the track plays");
    const auto first = player->checkpoint();
    require(first.contents && first.contents->queue.size() == 1,
            "the first save includes the queue");
    store.persist();

    output.advance_to(83'000);
    const auto tick = player->checkpoint(first.revision);
    require(!tick.contents && tick.position.entry == track.entry_id &&
                tick.position.position_ms == 83'000,
            "a tick only needs the new position");
    store.persist();
    const auto where = workspace->load_engine_state(engine::PlaybackStore::position_key);
    require(where && *where &&
                trackknife::protocol::Json::parse(**where).at("position_ms") == 83'000,
            "the new position reaches the database without a queue edit");

    player->append_to_queue({entry("/music/another.flac")});
    const auto edit = player->checkpoint(first.revision);
    require(edit.contents && edit.contents->queue.size() == 2,
            "an edit needs the whole queue again");
    store.persist();
    require(player->stop().has_value(), "the user stops playback");
    store.persist();

    auto restarted = engine::Player::create_without_audio();
    engine::PlaybackStore reader{*restarted, *workspace};
    require(reader.restore() && restarted->queue().size() == 2 && restarted->state().entry.is_nil(),
            "a restart keeps the edit and leaves the stopped track unloaded");
    require(restarted->queue_list().empty(), "a private tab ID is not a shared playlist");
}

// A restart restores the queue paused where it was. An output chosen before
// the one restored to has the track -- the server's own audio still opening
// the file on a NAS when its UPnP speaker is found, or no output at all yet
// -- takes it up there, not at the beginning of the song.
void a_restored_place_survives_the_output_chosen_after_it() {
    const std::vector<engine::QueueEntry> entries{entry("/music/long.flac")};
    engine::Player::SavedQueue state;
    engine::Player::Position place;
    state.queue = entries;
    place.entry = entries[0].entry_id;
    place.position_ms = 345'000;
    place.revision = core::LocalSourceRevision{.device = 1U, .inode = 2U, .size = 3U};
    {
        auto player = engine::Player::create_without_audio();
        require(!player->restore(state, place), "with no output, nothing is restored to");
        require(player->checkpoint().position == place,
                "a save before a speaker connects retains the position and file revision");
        RecordingAudition speaker;
        require(player->set_output(&speaker).has_value(), "a speaker is chosen later");
        require(speaker.snapshot().raw_path == "/music/long.flac" &&
                    speaker.snapshot().position_sample == 345'000,
                "and takes the track up where the restart left it");
    }
    {
        auto player = engine::Player::create_without_audio();
        RecordingAudition own;
        own.defer_loads(true);
        require(player->set_output(&own).has_value(), "this machine's own audio");
        require(player->restore(state, place), "is restored to, and opens the file meanwhile");
        RecordingAudition speaker;
        require(player->set_output(&speaker).has_value(), "a speaker found meanwhile is chosen");
        require(speaker.snapshot().position_sample == 345'000 &&
                    speaker.snapshot().state == audio::LocalAuditionState::paused,
                "and takes the track up there, paused");
        require(player->set_output(&own).has_value(), "back to this machine's own audio");
        own.take_up();
        own.advance_to(400'000);
        require(player->set_output(&speaker).has_value(), "and to the speaker");
        require(speaker.snapshot().position_sample == 400'000,
                "once an output holds the track, its own place is what moves");
    }
    {
        // A seek asked while the file is still opening is where it goes.
        auto player = engine::Player::create_without_audio();
        RecordingAudition own;
        own.defer_loads(true);
        require(player->set_output(&own).has_value(), "this machine's own audio, again");
        require(player->restore(state, place), "restored to, still opening the file");
        require(player->seek_ms(400'000).has_value(), "sought meanwhile");
        require(player->checkpoint().position.position_ms == 400'000,
                "a save while opening keeps the seek");
        RecordingAudition speaker;
        require(player->set_output(&speaker).has_value(), "and a speaker chosen");
        require(speaker.snapshot().position_sample == 400'000,
                "takes the track up where it was sought, not where the restart left it");
    }
    {
        // Started again from its beginning, the restart's place is past.
        auto player = engine::Player::create_without_audio();
        RecordingAudition own;
        own.defer_loads(true);
        require(player->set_output(&own).has_value(), "this machine's own audio, once more");
        require(player->restore(state, place), "restored to, opening the file");
        require(player->stop().has_value(), "stopped");
        require(player->play_entry(entries[0].entry_id).has_value(), "and the entry played again");
        RecordingAudition speaker;
        require(player->set_output(&speaker).has_value(), "a speaker chosen while it opens");
        require(speaker.snapshot().position_sample == 0,
                "takes it up from the beginning it was started at");
    }
}

void play_reloads_a_failed_track() {
    RecordingAudition output;
    auto player = engine::Player::create_without_audio();
    const auto track = entry("/music/one.flac");
    player->replace_queue({track, entry("/music/two.flac")});
    require(player->set_output(&output) && player->play_entry(track.entry_id), "playing");
    output.advance_to(42'123);
    output.fail_playback();
    require(player->resume().has_value(), "Play reloads a failed decoder");
    const auto resumed = output.snapshot();
    require(resumed.state == audio::LocalAuditionState::playing &&
                resumed.raw_path == track.source.raw_path && resumed.position_sample == 42'123 &&
                player->state().entry == track.entry_id,
            "same entry and audible position");
}

// An output takes a volume or a seek on its own thread -- an agent over the
// network -- so the state answering the command still showed the old one,
// and a client put its slider back: a mute undone for a moment. The player
// says what it told the output until the output shows it, and every state
// is numbered, so a client holding two keeps the later.
void what_the_output_was_told_shows_until_it_catches_up() {
    auto player = engine::Player::create_without_audio();
    const std::vector<engine::QueueEntry> entries{entry("/music/one.flac")};
    player->replace_queue(entries);
    RecordingAudition output;
    require(player->set_output(&output).has_value(), "an output is chosen");
    require(player->play_entry(entries[0].entry_id).has_value(), "and plays");
    output.advance_to(50'000);

    const auto before = player->state().sequence;
    require(player->set_volume_percent(30).has_value(), "a volume is set");
    const auto told = player->state();
    require(told.sequence > before, "every state is numbered, later ones higher");
    require(output.snapshot().volume_percent == 100, "the output has not taken it yet");
    require(told.volume_percent == 30, "but the state says what it was told");
    output.catch_up();
    require(player->state().volume_percent == 30, "and then what the output has");

    require(player->seek_ms(10'000).has_value(), "a seek back");
    require(player->state().position_ms == 10'000, "shows the place asked for at once");
    output.catch_up();
    output.advance_to(10'300);
    require(player->state().position_ms == 10'300, "and the output's own once it is there");
}

void the_player_plays_on_the_output_it_is_given() {
    auto player = engine::Player::create_without_audio();
    require(player->local_output() == nullptr, "a headless player has no audio of its own");
    const std::vector<engine::QueueEntry> entries{entry("/music/one.flac"),
                                                  entry("/music/two.flac")};
    player->replace_queue(entries);
    require(!player->play_entry(entries[0].entry_id).has_value(),
            "with no output chosen, nothing plays");
    require(player->queue().size() == 2U, "and the queue is kept");

    RecordingAudition bedroom;
    require(player->set_output(&bedroom).has_value(), "an output can be chosen");
    require(player->play_entry(entries[0].entry_id).has_value(), "and then it plays");
    require(bedroom.snapshot().raw_path == "/music/one.flac", "on that output");
    require(player->set_replay_gain_mode(audio::ReplayGainMode::album).has_value(),
            "settings reach it");
    bedroom.advance_to(12'000);

    // The music moves rooms: the old output stops, the new one takes up the
    // same track at the same place, still playing, at the same gain.
    RecordingAudition kitchen;
    require(player->set_output(&kitchen).has_value(), "moving to another output succeeds");
    require(bedroom.snapshot().state == audio::LocalAuditionState::empty, "the old one stops");
    const auto moved = kitchen.snapshot();
    require(moved.raw_path == "/music/one.flac", "the new one takes up the same track");
    require(moved.position_sample == 12'000, "at the same place");
    require(moved.state == audio::LocalAuditionState::playing, "still playing");
    require(moved.replay_gain_mode == audio::ReplayGainMode::album, "at the same gain");
    require(player->state().entry == entries[0].entry_id, "and the player still names it");

    require(player->set_output(nullptr).has_value(), "choosing no output succeeds");
    require(kitchen.snapshot().state == audio::LocalAuditionState::empty, "and silences it");
    require(player->current_output() == nullptr, "with nothing chosen");
}

// A server with no speakers stopped when asked to play and said nothing,
// so a script took it for playing. The reason is in the state -- the
// current one: a load is taken up on the output's own thread, and until
// then the output still reports the last track's failure.
void a_failure_to_play_says_why() {
    auto player = engine::Player::create_without_audio();
    const std::vector<engine::QueueEntry> entries{entry("/music/one.flac"),
                                                  entry("/music/two.flac")};
    player->replace_queue(entries);
    RecordingAudition silent;
    silent.fail_loads("no speakers");
    require(player->set_output(&silent).has_value(), "an output is chosen");
    require(player->play_entry(entries[0].entry_id).has_value(), "the ask is taken");
    auto state = player->state();
    require(state.status == "stopped", "nothing plays");
    require(state.error == "no speakers", "and the state says why");

    silent.defer_loads(true);
    require(player->play_entry(entries[1].entry_id).has_value(), "asked again");
    require(player->state().error.empty(),
            "the last track's failure is not this one's while it loads");
    silent.take_up();
    require(player->state().error == "no speakers", "the same failure again is reported again");

    silent.fail_loads(std::nullopt);
    require(player->play_entry(entries[0].entry_id).has_value(), "and once more");
    require(player->state().error.empty(), "nothing stale while it loads");
    silent.take_up();
    state = player->state();
    require(state.status == "playing" && state.error.empty(), "and a load that works clears it");
    require(player->set_output(nullptr).has_value(), "choosing no output succeeds");
}

// Clearing the list that plays ends playback: nothing is left playing, or
// paused, that no queue holds and a toggle would bring back.
void clearing_the_queue_ends_what_plays() {
    auto player = engine::Player::create_without_audio();
    const std::vector<engine::QueueEntry> entries{entry("/music/one.flac"),
                                                  entry("/music/two.flac")};
    player->replace_queue(entries);
    RecordingAudition speakers;
    require(player->set_output(&speakers).has_value(), "an output is chosen");
    require(player->play_entry(entries[0].entry_id).has_value(), "it plays");
    require(player->state().status == "playing", "and says so");

    player->replace_queue({});
    const auto cleared = player->state();
    require(cleared.status == "stopped", "a cleared queue stops what played");
    require(cleared.entry.is_nil(), "and holds no entry");
    require(!player->resume().has_value() || player->state().status != "playing",
            "a toggle brings nothing back");

    // Stopped with a queue, play starts it again from its first entry.
    player->replace_queue(entries);
    require(player->play_entry(entries[1].entry_id).has_value(), "the second plays");
    require(player->stop().has_value() && player->state().status == "stopped", "and stops");
    require(player->resume().has_value(), "play after stop is taken");
    require(player->state().status == "playing" && player->state().entry == entries[0].entry_id,
            "and starts the queue from its first entry");

    // Removing the playing row from a list that goes on stops it too.
    player->replace_queue(entries);
    require(player->play_entry(entries[0].entry_id).has_value(), "it plays again");
    player->replace_queue({entries[1]});
    require(player->state().status == "stopped", "its row removed, it stops");
    require(player->set_output(nullptr).has_value(), "choosing no output succeeds");
}

// A file's gains in its `.tkmeta` sidecar play, whoever filled the row: the
// engine reads the sidecar itself, ahead of what a client sent, and not once
// the file has changed since the sidecar was written.
void a_sidecar_gain_is_the_engines_to_read(const std::filesystem::path& directory) {
    namespace metadata = trackknife::metadata;
    const auto audio = directory / "sidecar.wav";
    std::ofstream{audio, std::ios::binary} << "not really audio";
    const auto revision = core::observe_local_source_revision(audio.string());
    require(revision.has_value(), "the file is there");
    metadata::LoudnessSidecarEntry whole;
    whole.track_gain_db = -4.25;
    whole.track_peak = 0.5;
    metadata::LoudnessSidecar sidecar;
    sidecar.source_size = revision->size;
    sidecar.source_modified_seconds = revision->modification_time_seconds;
    sidecar.source_modified_nanoseconds = revision->modification_time_nanoseconds;
    sidecar.entries.push_back(whole);
    const auto text = metadata::serialize_loudness_sidecar(sidecar);
    require(text.has_value(), "a sidecar is written");
    std::ofstream{metadata::loudness_sidecar_path(audio.string()), std::ios::binary} << *text;

    auto sent = entry(audio.string());
    sent.replay_gain = trackknife::formats::ReplayGainInfo{};
    sent.replay_gain->track_gain_db = 2.0;
    auto player = engine::Player::create_without_audio();
    player->replace_queue({sent});
    RecordingAudition output;
    require(player->set_output(&output).has_value(), "an output is chosen");
    require(player->play_entry(sent.entry_id).has_value(), "it plays");
    require(output.gain() && output.gain()->track_gain_db == -4.25,
            "at the sidecar's gain, not the one sent");
    require(output.gain()->track_peak == 0.5, "with its peak");

    std::ofstream{audio, std::ios::binary | std::ios::app} << "changed";
    require(player->play_entry(sent.entry_id).has_value(), "it plays again");
    require(output.gain() && output.gain()->track_gain_db == 2.0,
            "a stale sidecar gives way to what was sent");
    require(player->set_output(nullptr).has_value(), "choosing no output succeeds");
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: engine_player_test <audio-fixture-dir>\n";
        return EXIT_FAILURE;
    }
    const std::filesystem::path fixtures{argv[1]};
    const auto directory = std::filesystem::temp_directory_path() /
                           ("trackknife-engine-player-" + core::StableId::random().to_string());
    std::filesystem::create_directory(directory);
    const auto audio = directory / "track.flac";
    if (!materialise(fixtures / "rich-metadata-flac.b64", audio)) {
        std::cerr << "engine player: could not materialise the fixture\n";
        return EXIT_FAILURE;
    }

    const auto longer = directory / "long.flac";
    if (!materialise(fixtures / "rich-metadata-long-flac.b64", longer)) {
        std::cerr << "engine player: could not materialise the long fixture\n";
        return EXIT_FAILURE;
    }

    const auto other = directory / "second.opus";
    if (!materialise(fixtures / "tagged-tone-opus.b64", other)) {
        std::cerr << "engine player: could not materialise the second fixture\n";
        return EXIT_FAILURE;
    }

    // Needs no audio device, so it runs before the check for one.
    the_player_plays_on_the_output_it_is_given();
    play_reloads_a_failed_track();
    what_the_output_was_told_shows_until_it_catches_up();
    the_end_of_the_queue_lets_go_of_the_file();
    requests_follow_the_same_entries_after_a_handover();
    speaker_queues_become_playlists(directory);
    saving_a_position_only_copies_a_changed_queue(directory);
    a_restored_place_survives_the_output_chosen_after_it();
    a_failure_to_play_says_why();
    clearing_the_queue_ends_what_plays();
    linked_tracks_play_one_after_another(directory);
    a_listen_is_stored(directory, audio);
    a_sidecar_gain_is_the_engines_to_read(directory);

    auto player = engine::Player::create();
    if (!player) {
        // No audio device in this environment. The engine cannot be built
        // without one, and saying so is more useful than a silent skip.
        std::cerr << "engine player: no audition service (" << player.error().message
                  << "); skipping\n";
        return EXIT_SUCCESS;
    }

    the_queue_is_the_engines(*player);
    an_entry_that_is_not_there_is_refused(*player);
    reordering_follows_the_entry_not_the_row(*player);
    an_entry_leaving_the_queue_drops_the_anchor(*player);
    modes_are_engine_state(*player);
    stepping_past_the_end_reports_rather_than_wrapping(*player);
    requests_outrank_the_order_but_only_forward(**player);
    listening_and_resume_are_observed_not_pushed(**player);
    gapless_is_offered_and_recomputed(**player, audio);
    a_finished_track_is_followed_by_the_next(**player, audio, other);
    a_continuation_is_actually_armed(**player, longer);
    a_selection_and_segment_survive_the_wire(**player);
    a_request_returns_to_where_the_list_was(**player, audio);
    an_ask_from_outside_the_list_stays_out_of_it(**player, audio);
    consume_drops_what_has_been_played(**player, audio);
    consume_takes_every_finished_track(**player, audio);
    album_shuffle_keeps_albums_together(**player, audio);
    a_restarted_engine_comes_back_with_its_queue(directory, audio);
    an_agents_sink_is_not_kept_as_this_machines(directory);
    the_method_surface_speaks_for_the_player(**player);
    an_explicit_replay_gain_travels_with_the_entry(**player);
    changes_are_pushed_without_asking(**player);
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
    std::cout << "engine player: 25 scenarios\n";
    return EXIT_SUCCESS;
}
