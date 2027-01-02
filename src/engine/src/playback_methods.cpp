// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/engine/playback_methods.hpp"
#include "trackknife/engine/catalogue.hpp"
#include "trackknife/engine/outputs.hpp"

#include "trackknife/output/source_wire.hpp"
#include "trackknife/protocol/message.hpp"

#include <string>
#include <utility>
#include <vector>

namespace trackknife::engine {
namespace {

using protocol::Json;

// What an entry says of itself, for a file the library does not index.
[[nodiscard]] persistence::TkqRowFacts known_of(const QueueEntry& entry) {
    persistence::TkqRowFacts facts;
    facts.title = entry.title;
    facts.artist = entry.group.artist.empty() ? entry.group.album_artist : entry.group.artist;
    facts.album = entry.group.album;
    facts.date = entry.group.date;
    facts.duration_ms = entry.duration_ms.value_or(-1);
    return facts;
}

[[nodiscard]] core::Result<std::vector<std::string>>
format_queue_entries(const Catalogue* catalogue, const std::vector<QueueEntry>& queue,
                     const std::string& format) {
    std::vector<Catalogue::EntryToFormat> entries;
    entries.reserve(queue.size());
    for (const auto& entry : queue) {
        entries.push_back({.raw_path = entry.source.raw_path, .known = known_of(entry)});
    }
    if (catalogue != nullptr) {
        return catalogue->format_entries(entries, format);
    }
    return Catalogue::format_known(entries, format);
}

[[nodiscard]] core::Error bad_params(std::string message, std::string member) {
    return core::Error{.code = core::ErrorCode::invalid_argument,
                       .message = std::move(message),
                       .context = {{.key = "param", .value = std::move(member)}}};
}

[[nodiscard]] core::Result<std::vector<core::StableId>> identities_from_json(const Json& params) {
    const auto entries = params.find("entries");
    if (entries == params.end() || !entries->is_array()) {
        return std::unexpected(bad_params("an array of identities is required", "entries"));
    }
    std::vector<core::StableId> named;
    named.reserve(entries->size());
    for (const auto& value : *entries) {
        auto parsed = value.is_string() ? core::StableId::parse(value.get<std::string>())
                                        : std::unexpected(core::Error{});
        if (!parsed) {
            return std::unexpected(bad_params("each entry is an identity", "entries"));
        }
        named.push_back(*parsed);
    }
    return named;
}

[[nodiscard]] core::Result<std::vector<QueueEntry>> entries_from_json(const Json& params) {
    const auto entries = params.find("entries");
    if (entries == params.end() || !entries->is_array()) {
        return std::unexpected(bad_params("an array of entries is required", "entries"));
    }
    std::vector<QueueEntry> queue;
    queue.reserve(entries->size());
    for (const auto& value : *entries) {
        auto entry = queue_entry_from_json(value);
        if (!entry) {
            return std::unexpected(std::move(entry.error()));
        }
        queue.push_back(std::move(*entry));
    }
    return queue;
}

} // namespace

core::Result<QueueEntry> queue_entry_from_json(const Json& value) {
    if (!value.is_object()) {
        return std::unexpected(bad_params("each entry must be an object", "entries"));
    }
    const auto path = value.find("path");
    if (path == value.end() || !path->is_string()) {
        return std::unexpected(bad_params("each entry needs an encoded path", "entries"));
    }
    auto raw_path = protocol::decode_raw_path(path->get_ref<const std::string&>());
    if (!raw_path) {
        return std::unexpected(std::move(raw_path.error()));
    }
    core::StableId id;
    // An identity supplied by the client is honoured, so a client can name its
    // own entries and recognise them coming back; otherwise one is minted.
    if (const auto identity = value.find("entry"); identity != value.end()) {
        if (!identity->is_string()) {
            return std::unexpected(bad_params("an entry identity must be a string", "entries"));
        }
        auto parsed = core::StableId::parse(identity->get_ref<const std::string&>());
        if (!parsed) {
            return std::unexpected(bad_params("an entry identity must be an identity", "entries"));
        }
        id = *parsed;
    } else {
        id = core::StableId::random();
    }
    auto fields = output::audio_fields(value);
    if (!fields) {
        return std::unexpected(std::move(fields.error()));
    }
    QueueEntry entry{
        .entry_id = id,
        .source = {.raw_path = std::move(*raw_path),
                   .selection = fields->selection.value_or(formats::AudioSourceSelection{}),
                   .segment = fields->segment},
        .duration_ms = {},
        .group = {},
        .title = {},
        .replay_gain = fields->replay_gain};
    if (const auto duration = value.find("duration_ms");
        duration != value.end() && duration->is_number_integer()) {
        entry.duration_ms = duration->get<std::int64_t>();
    }
    if (const auto title = value.find("title"); title != value.end() && title->is_string()) {
        entry.title = title->get<std::string>();
    }
    if (const auto found = value.find("group"); found != value.end() && found->is_object()) {
        for (const auto& [name, text] :
             {std::pair{"album_artist", &entry.group.album_artist},
              std::pair{"artist", &entry.group.artist}, std::pair{"album", &entry.group.album},
              std::pair{"date", &entry.group.date}}) {
            if (const auto field = found->find(name); field != found->end()) {
                if (!field->is_string()) {
                    return std::unexpected(bad_params("an album group needs text", "group"));
                }
                field->get_to(*text);
            }
        }
    }
    return entry;
}

Json to_json(const QueueEntry& entry) {
    Json rendered = Json::object();
    rendered["entry"] = entry.entry_id.to_string();
    rendered["path"] = protocol::encode_raw_path(entry.source.raw_path);
    rendered["duration_ms"] = entry.duration_ms.value_or(-1);
    Json group = Json::object();
    group["album_artist"] = entry.group.album_artist;
    group["artist"] = entry.group.artist;
    group["album"] = entry.group.album;
    group["date"] = entry.group.date;
    rendered["group"] = std::move(group);
    rendered["title"] = entry.title;
    rendered["selection"] = output::selection_json(entry.source.selection);
    rendered["segment"] =
        entry.source.segment ? output::segment_json(*entry.source.segment) : Json(nullptr);
    rendered["replay_gain"] =
        entry.replay_gain ? output::gain_json(*entry.replay_gain) : Json(nullptr);
    return rendered;
}

Json queue_json(const std::vector<QueueEntry>& entries) {
    Json::array_t result;
    result.reserve(entries.size());
    for (const auto& entry : entries) {
        result.push_back(to_json(entry));
    }
    return result;
}

Json links_json(const std::vector<std::vector<core::StableId>>& groups) {
    auto rendered = Json::array();
    for (const auto& group : groups) {
        auto& entries = rendered.emplace_back(Json::array());
        for (const auto& entry : group) {
            entries.push_back(entry.to_string());
        }
    }
    return rendered;
}

std::vector<std::vector<core::StableId>> links_from_json(const Json& value) {
    std::vector<std::vector<core::StableId>> groups;
    if (!value.is_array()) {
        return groups;
    }
    for (const auto& entries : value) {
        auto& group = groups.emplace_back();
        for (const auto& entry : entries) {
            if (!entry.is_string()) {
                continue;
            }
            if (const auto parsed = core::StableId::parse(entry.get<std::string>())) {
                group.push_back(*parsed);
            }
        }
    }
    return groups;
}

Json gain_settings_json(audio::ReplayGainMode mode, audio::ReplayGainPreamps preamps) {
    return Json{{"mode", mode == audio::ReplayGainMode::track   ? "track"
                         : mode == audio::ReplayGainMode::album ? "album"
                                                                : "off"},
                {"preamp_with_gain_db", preamps.with_gain_db},
                {"preamp_without_gain_db", preamps.without_gain_db}};
}

Json to_json(const audio::PlaybackModes& modes) {
    Json rendered = Json::object();
    rendered["repeat"] = modes.repeat;
    rendered["random"] = modes.random;
    rendered["album_random"] = modes.album_random;
    rendered["single"] = static_cast<int>(modes.single);
    rendered["consume"] = static_cast<int>(modes.consume);
    return rendered;
}

audio::PlaybackModes modes_from_json(const Json& value) {
    audio::PlaybackModes modes;
    if (!value.is_object()) {
        return modes;
    }
    modes.repeat = value.value("repeat", false);
    modes.random = value.value("random", false);
    modes.album_random = value.value("album_random", false);
    modes.single = audio::mode_state_from_int(value.value("single", 0));
    modes.consume = audio::mode_state_from_int(value.value("consume", 0));
    return modes;
}

Json to_json(const Player::State& state) {
    Json rendered = Json::object();
    rendered["status"] = state.status;
    rendered["entry"] = state.entry.is_nil() ? Json(nullptr) : Json(state.entry.to_string());
    rendered["path"] = state.source.empty()
                           ? Json(nullptr)
                           : Json(protocol::encode_raw_path(state.source.raw_path));
    rendered["position_ms"] = state.position_ms;
    rendered["duration_ms"] = state.duration_ms;
    rendered["queue_size"] = state.queue_size;
    rendered["list"] = state.queue_list.empty() ? Json(nullptr) : Json(state.queue_list);
    rendered["playlist"] =
        state.queue_playlist.empty() ? Json(nullptr) : Json(state.queue_playlist);
    // The auto queue rule the queue is the selection of.
    rendered["dynamic_rule"] = state.queue_rule.empty() ? Json(nullptr) : Json(state.queue_rule);
    rendered["requests"] = state.requests;
    rendered["requests_revision"] = state.requests_revision;
    rendered["modes"] = to_json(state.modes);
    rendered["volume_percent"] = state.volume_percent;
    rendered["instance"] = state.instance;
    rendered["queue_revision"] = state.queue_revision;
    rendered["sequence"] = state.sequence;
    rendered["consumed"] =
        state.consumed.is_nil() ? Json(nullptr) : Json(state.consumed.to_string());
    rendered["gapless_entry"] =
        state.gapless_entry.is_nil() ? Json(nullptr) : Json(state.gapless_entry.to_string());
    rendered["replay_gain"] = gain_settings_json(state.replay_gain_mode, state.replay_gain_preamps);
    Json output = Json::object();
    output["target"] = state.output_target ? Json(*state.output_target) : Json(nullptr);
    output["default"] = state.default_output ? Json(*state.default_output) : Json(nullptr);
    output["available"] = state.output_available;
    auto devices = Json::array();
    for (const auto& device : state.devices) {
        devices.push_back(Json{{"name", device.name}, {"description", device.description}});
    }
    output["devices"] = std::move(devices);
    output["suspended"] = state.output_suspended;
    output["taken_by"] = state.speakers_taken_by;
    output["underruns"] = state.underruns;
    rendered["output"] = std::move(output);
    rendered["error"] = state.error.empty() ? Json(nullptr) : Json(state.error);
    rendered["buffer"] = Json{{"capacity_ms", state.buffer.capacity.count()},
                              {"start_threshold_ms", state.buffer.start_threshold.count()},
                              {"pending", state.buffer_pending}};
    return rendered;
}

void register_playback_methods(protocol::Dispatcher& dispatcher, Player& player,
                               const Catalogue* catalogue, Outputs* outputs) {
    dispatcher.on("playback.state",
                  [&player](const Json&) -> core::Result<Json> { return to_json(player.state()); });

    // With a format, each entry also as one line of text.
    const auto rendered = [catalogue](const std::vector<QueueEntry>& queue,
                                      const Json& params) -> core::Result<Json> {
        auto entries = queue_json(queue);
        const auto format = params.find("format");
        if (format == params.end()) {
            return entries;
        }
        if (!format->is_string()) {
            return std::unexpected(bad_params("a format is a string", "format"));
        }
        auto texts = format_queue_entries(catalogue, queue, format->get<std::string>());
        if (!texts) {
            return std::unexpected(std::move(texts.error()));
        }
        for (std::size_t index = 0; index < queue.size(); ++index) {
            entries[index]["text"] = protocol::displayable_text((*texts)[index]);
        }
        return entries;
    };

    dispatcher.on("playback.queue", [&player, rendered](const Json& params) -> core::Result<Json> {
        auto entries = rendered(player.queue(), params);
        if (!entries) {
            return std::unexpected(std::move(entries.error()));
        }
        // The list the queue follows, or the playlist it was loaded from.
        const auto list = player.queue_list();
        const auto playlist = player.queue_playlist();
        const auto rule = player.queue_rule();
        Json answer{{"list", list.empty() ? Json(nullptr) : Json(list)},
                    {"playlist", playlist.empty() ? Json(nullptr) : Json(playlist)},
                    {"dynamic_rule", rule.empty() ? Json(nullptr) : Json(rule)}};
        answer["entries"] = std::move(*entries);
        return answer;
    });

    dispatcher.on("playback.replace_queue", [&player](const Json& params) -> core::Result<Json> {
        auto queue = entries_from_json(params);
        if (!queue) {
            return std::unexpected(std::move(queue.error()));
        }
        // The list it follows or the playlist it is of, when the client says.
        auto list = params.value("list", std::string{});
        auto playlist = params.value("playlist", std::string{});
        for (const auto& [named, key] : {std::pair{&list, "list"}, {&playlist, "playlist"}}) {
            if (!named->empty() && !core::StableId::parse(*named)) {
                return std::unexpected(bad_params("a list is named by its identity", key));
            }
        }
        player.replace_queue(std::move(*queue), std::move(list), {}, std::move(playlist));
        return to_json(player.state());
    });

    const auto by_entry = [&player, outputs](auto action) {
        return [&player, outputs, action](const Json& params) -> core::Result<Json> {
            const auto identity = params.find("entry");
            if (identity == params.end() || !identity->is_string()) {
                return std::unexpected(bad_params("an entry identity is required", "entry"));
            }
            auto entry = core::StableId::parse(identity->get_ref<const std::string&>());
            if (!entry) {
                return std::unexpected(bad_params("entry is not an identity", "entry"));
            }
            const auto run = [&] {
                return (player.*action)(*entry).transform(
                    [&player] { return to_json(player.state()); });
            };
            return action == &Player::play_entry ? start_playback(outputs, params, run) : run();
        };
    };
    dispatcher.on("playback.play", by_entry(&Player::play_entry));
    dispatcher.on("playback.request", by_entry(&Player::request));

    dispatcher.on("playback.enqueue", [&player](const Json& params) -> core::Result<Json> {
        auto queue = entries_from_json(params);
        if (!queue) {
            return std::unexpected(std::move(queue.error()));
        }
        player.enqueue(std::move(*queue));
        return to_json(player.state());
    });

    dispatcher.on("playback.set_requests", [&player](const Json& params) -> core::Result<Json> {
        const auto wanted = identities_from_json(params);
        if (!wanted) {
            return std::unexpected(wanted.error());
        }
        auto set = player.set_requests(*wanted);
        if (!set) {
            return std::unexpected(std::move(set.error()));
        }
        return to_json(player.state());
    });

    // The asks as identities; with {details: true}, as the entries they
    // name -- what a client shows as Up Next -- with the revision
    // they are at.
    dispatcher.on("playback.requests",
                  [&player, rendered](const Json& params) -> core::Result<Json> {
                      auto entries = Json::array();
                      if (params.value("details", false) || params.contains("format")) {
                          const auto revision = player.state().requests_revision;
                          auto details = rendered(player.request_entries(), params);
                          if (!details) {
                              return std::unexpected(std::move(details.error()));
                          }
                          return Json{{"entries", std::move(*details)}, {"revision", revision}};
                      }
                      for (const auto& entry_id : player.requests()) {
                          entries.push_back(entry_id.to_string());
                      }
                      return Json{{"entries", std::move(entries)}};
                  });

    dispatcher.on("playback.clear_requests", [&player](const Json&) -> core::Result<Json> {
        player.clear_requests();
        return to_json(player.state());
    });

    // What of the queue plays together in Random.
    dispatcher.on("playback.links", [&player](const Json&) -> core::Result<Json> {
        return Json{{"groups", links_json(player.links())}};
    });
    dispatcher.on("playback.link", [&player](const Json& params) -> core::Result<Json> {
        const auto entries = identities_from_json(params);
        if (!entries) {
            return std::unexpected(entries.error());
        }
        if (auto done = player.link_entries(*entries); !done) {
            return std::unexpected(std::move(done.error()));
        }
        return to_json(player.state());
    });
    dispatcher.on("playback.unlink", [&player](const Json& params) -> core::Result<Json> {
        const auto entries = identities_from_json(params);
        if (!entries) {
            return std::unexpected(entries.error());
        }
        player.unlink_entries(*entries);
        return to_json(player.state());
    });

    const auto simple = [&player, &dispatcher](std::string method,
                                               core::Result<void> (Player::*action)()) {
        dispatcher.on(std::move(method), [&player, action](const Json&) -> core::Result<Json> {
            auto done = (player.*action)();
            if (!done) {
                return std::unexpected(std::move(done.error()));
            }
            return to_json(player.state());
        });
    };
    dispatcher.on("playback.resume", [&player, outputs](const Json& params) {
        return start_playback(outputs, params, [&player] {
            return player.resume().transform([&player] { return to_json(player.state()); });
        });
    });
    simple("playback.pause", &Player::pause);
    simple("playback.stop", &Player::stop);

    dispatcher.on("playback.seek", [&player](const Json& params) -> core::Result<Json> {
        const auto position = params.find("position_ms");
        if (position == params.end() || !position->is_number_integer()) {
            return std::unexpected(bad_params("position_ms must be an integer", "position_ms"));
        }
        auto sought = player.seek_ms(position->get<std::int64_t>());
        if (!sought) {
            return std::unexpected(std::move(sought.error()));
        }
        return to_json(player.state());
    });

    dispatcher.on("playback.set_replay_gain", [&player](const Json& params) -> core::Result<Json> {
        if (const auto value = params.find("mode"); value != params.end()) {
            if (!value->is_string()) {
                return std::unexpected(bad_params("mode must be a string", "mode"));
            }
            const auto name = value->get<std::string>();
            // "auto" is deliberately not accepted: it is a client's policy
            // about its own modes, and an engine asked to be "auto" would have
            // to know which client's shuffle to consult.
            const auto mode = name == "off"     ? audio::ReplayGainMode::off
                              : name == "track" ? audio::ReplayGainMode::track
                              : name == "album" ? audio::ReplayGainMode::album
                                                : std::optional<audio::ReplayGainMode>{};
            if (!mode) {
                return std::unexpected(bad_params("mode is off, track or album", "mode"));
            }
            auto set = player.set_replay_gain_mode(*mode);
            if (!set) {
                return std::unexpected(std::move(set.error()));
            }
        }
        // Preamps arrive together or not at all: they are one setting with two
        // halves, and the audition service takes them as a pair.
        const auto with = params.find("preamp_with_gain_db");
        const auto without = params.find("preamp_without_gain_db");
        if (with != params.end() || without != params.end()) {
            auto preamps = player.state().replay_gain_preamps;
            for (const auto& [found, slot] : {std::pair{with, &preamps.with_gain_db},
                                              std::pair{without, &preamps.without_gain_db}}) {
                if (found == params.end()) {
                    continue;
                }
                if (!found->is_number()) {
                    return std::unexpected(bad_params("a preamp must be a number", "preamp"));
                }
                *slot = found->get<float>();
            }
            auto set = player.set_replay_gain_preamps(preamps);
            if (!set) {
                return std::unexpected(std::move(set.error()));
            }
        }
        return to_json(player.state());
    });

    dispatcher.on("playback.set_volume", [&player](const Json& params) -> core::Result<Json> {
        const auto percent = params.find("percent");
        if (percent == params.end() || !percent->is_number_integer()) {
            return std::unexpected(bad_params("percent must be an integer", "percent"));
        }
        const auto value = percent->get<std::int64_t>();
        if (value < 0 || value > 100) {
            return std::unexpected(bad_params("percent must be within [0, 100]", "percent"));
        }
        auto set = player.set_volume_percent(static_cast<int>(value));
        if (!set) {
            return std::unexpected(std::move(set.error()));
        }
        return to_json(player.state());
    });

    // The engine's sink and buffer, persisted by the engine.
    dispatcher.on("playback.set_output", [&player](const Json& params) -> core::Result<Json> {
        const auto target = params.find("target");
        if (target == params.end() || !(target->is_null() || target->is_string())) {
            return std::unexpected(
                bad_params("target must be a sink name, or null for the default", "target"));
        }
        auto set = player.set_output_target(
            target->is_null() ? std::nullopt : std::optional{target->get<std::string>()});
        if (!set) {
            return std::unexpected(std::move(set.error()));
        }
        return to_json(player.state());
    });
    dispatcher.on("playback.refresh_outputs", [&player](const Json&) -> core::Result<Json> {
        auto refreshed = player.refresh_output_devices();
        if (!refreshed) {
            return std::unexpected(std::move(refreshed.error()));
        }
        return to_json(player.state());
    });
    dispatcher.on("playback.set_buffer", [&player](const Json& params) -> core::Result<Json> {
        const auto capacity = params.find("capacity_ms");
        const auto threshold = params.find("start_threshold_ms");
        if (capacity == params.end() || !capacity->is_number_integer() ||
            threshold == params.end() || !threshold->is_number_integer()) {
            return std::unexpected(
                bad_params("capacity_ms and start_threshold_ms must be integers", "capacity_ms"));
        }
        const audio::PlaybackBufferDurationConfig buffer{
            .capacity = std::chrono::milliseconds{capacity->get<std::int64_t>()},
            .start_threshold = std::chrono::milliseconds{threshold->get<std::int64_t>()},
        };
        if (!audio::valid_local_audition_buffer_config(buffer)) {
            return std::unexpected(
                bad_params("the start threshold must fit within the capacity, and both within "
                           "the supported range",
                           "capacity_ms"));
        }
        auto set = player.set_buffer_config(buffer);
        if (!set) {
            return std::unexpected(std::move(set.error()));
        }
        return to_json(player.state());
    });

    const auto step = [&player, &dispatcher](std::string method, const int direction) {
        dispatcher.on(std::move(method), [&player, direction](const Json&) -> core::Result<Json> {
            auto moved = player.step(direction);
            if (!moved) {
                return std::unexpected(std::move(moved.error()));
            }
            return to_json(player.state());
        });
    };
    step("playback.next", 1);
    step("playback.previous", -1);

    dispatcher.on("playback.set_modes", [&player](const Json& params) -> core::Result<Json> {
        auto modes = player.modes();
        // Absent members leave a mode alone, so a client can change one
        // without restating the rest and racing another client's change.
        for (const auto& [name, flag] :
             {std::pair{"repeat", &modes.repeat}, std::pair{"random", &modes.random},
              std::pair{"album_random", &modes.album_random}}) {
            if (const auto value = params.find(name); value != params.end()) {
                if (!value->is_boolean()) {
                    return std::unexpected(
                        bad_params(std::string{name} + " must be a boolean", name));
                }
                *flag = value->get<bool>();
            }
        }
        for (const auto& [name, mode] :
             {std::pair{"single", &modes.single}, std::pair{"consume", &modes.consume}}) {
            if (const auto value = params.find(name); value != params.end()) {
                if (!value->is_number_integer() || *value < 0 || *value > 2) {
                    return std::unexpected(bad_params("a tri-state mode is 0, 1 or 2", name));
                }
                *mode = audio::mode_state_from_int(value->get<int>());
            }
        }
        player.set_modes(modes);
        return to_json(player.state());
    });
}

PlaybackWatcher::PlaybackWatcher(Player& player, EventSink sink,
                                 const std::chrono::milliseconds interval)
    : player_(&player), sink_(std::move(sink)), interval_(interval) {}

void PlaybackWatcher::start() {
    worker_.start(interval_, [this, previous = Json{}]() mutable {
        // Advance before comparing states so clients hear the new track immediately.
        static_cast<void>(player_->advance_if_ended());
        if (tick_) {
            tick_();
        }
        auto current = to_json(player_->state());
        // Position is dropped before comparing: it moves continuously and
        // emitting on it would be a broadcast storm carrying nothing a
        // client could not work out for itself.
        // So is the sequence, which every state has anew.
        auto comparable = current;
        comparable.erase("position_ms");
        comparable.erase("sequence");
        if (comparable != previous) {
            previous = std::move(comparable);
            if (sink_) {
                sink_(protocol::Event{.name = "playback.changed", .data = current});
            }
        }
    });
}

} // namespace trackknife::engine
