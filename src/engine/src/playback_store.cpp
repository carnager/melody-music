// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/engine/playback_store.hpp"

#include "trackknife/engine/list_methods.hpp"
#include "trackknife/engine/outputs.hpp"
#include "trackknife/engine/playback_methods.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace trackknife::engine {
namespace {

using protocol::Json;

[[nodiscard]] std::int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

[[nodiscard]] Json revision_to_json(const std::optional<core::LocalSourceRevision>& revision) {
    if (!revision) {
        return Json(nullptr);
    }
    Json rendered = Json::object();
    rendered["device"] = revision->device;
    rendered["inode"] = revision->inode;
    rendered["size"] = revision->size;
    rendered["modified_s"] = revision->modification_time_seconds;
    rendered["modified_ns"] = revision->modification_time_nanoseconds;
    return rendered;
}

[[nodiscard]] std::optional<core::LocalSourceRevision> revision_from_json(const Json& value) {
    if (!value.is_object()) {
        return std::nullopt;
    }
    core::LocalSourceRevision revision;
    revision.device = value.value("device", std::uint64_t{0});
    revision.inode = value.value("inode", std::uint64_t{0});
    revision.size = value.value("size", std::uint64_t{0});
    revision.modification_time_seconds = value.value("modified_s", std::int64_t{0});
    revision.modification_time_nanoseconds = value.value("modified_ns", std::int64_t{0});
    return revision;
}

[[nodiscard]] std::string output_document(const Player::Output& output) {
    Json document = Json::object();
    document["target"] = output.target ? Json(*output.target) : Json(nullptr);
    document["capacity_ms"] = output.buffer.capacity.count();
    document["start_threshold_ms"] = output.buffer.start_threshold.count();
    return document.dump();
}

using Items = std::vector<persistence::EngineListItem>;

[[nodiscard]] core::Result<void> recover_queue(Workspace& workspace, const std::string& slot,
                                               const std::string& output) {
    const bool main = slot == "main";
    const auto key = std::string{PlaybackStore::queue_key} + (main ? "" : "." + slot);
    const auto stored = workspace.load_engine_state(key);
    if (!stored) {
        return std::unexpected(stored.error());
    }
    if (!*stored) {
        return {};
    }
    auto doc = Json::parse(**stored, nullptr, false);
    if (!doc.is_object() || !doc.contains("queue") || !doc["queue"].is_array()) {
        return core::fail(core::ErrorCode::invalid_argument, "Cannot read stored queue " + key);
    }
    const auto speaker = output.starts_with("agent:") ? output.substr(6)
                         : output == "local"          ? std::string{"This computer"}
                                                      : output;

    // Record the intended ID before creating a playlist. A crash between
    // writes can then be retried without creating duplicate tabs.
    const auto save = [&](const char* field, const std::string& name,
                          const Items& items) -> core::Result<core::StableId> {
        if (!doc.contains(field)) {
            doc[field] = core::StableId::random().to_string();
            if (auto noted = workspace.save_engine_state(key, doc.dump(), now_ms()); !noted) {
                return std::unexpected(noted.error());
            }
        }
        const auto id = core::StableId::parse(doc.value(field, std::string{}));
        if (!id) {
            return std::unexpected(id.error());
        }
        const auto existing = workspace.load_engine_list(*id);
        if (!existing) {
            return std::unexpected(existing.error());
        }
        if (!*existing) {
            auto saved = workspace.save_engine_list(*id, name, persistence::EngineListKind::saved,
                                                    items, 0, now_ms());
            if (!saved) {
                return std::unexpected(saved.error());
            }
        }
        return *id;
    };

    Items tracks;
    for (const auto& value : doc["queue"]) {
        auto item = list_item_from_json(value);
        if (!item) {
            return std::unexpected(item.error());
        }
        tracks.push_back(std::move(*item));
    }
    bool shared = false;
    if (const auto id = core::StableId::parse(doc.value("list", std::string{}))) {
        const auto list = workspace.load_engine_list(*id);
        if (!list) {
            return std::unexpected(list.error());
        }
        shared =
            *list && std::ranges::equal((*list)->items, tracks, [](const auto& a, const auto& b) {
                return a.entry_id == b.entry_id && a.raw_path == b.raw_path;
            });
    }
    if (!tracks.empty() && !shared && (!main || doc.value("dynamic_rule", "").empty())) {
        const auto& album = tracks.front().album;
        const bool one_album =
            !album.empty() &&
            std::ranges::all_of(tracks, [&](const auto& track) { return track.album == album; });
        auto id = save("recovered_queue", one_album ? album : "Queue — " + speaker, tracks);
        if (!id) {
            return std::unexpected(id.error());
        }
        if (main) {
            doc["list"] = id->to_string();
            return workspace.save_engine_state(key, doc.dump(), now_ms());
        }
    }

    // The main player's Up Next and position still restore normally. Preserve
    // requests from the retired players in order, including repeated tracks.
    if (!main && doc.contains("requests") && doc["requests"].is_array()) {
        for (const auto& value : doc["asks"]) {
            auto item = list_item_from_json(value);
            if (!item) {
                return std::unexpected(item.error());
            }
            tracks.push_back(std::move(*item));
        }
        Items requests;
        for (const auto& request : doc["requests"]) {
            const auto match = std::ranges::find_if(
                tracks, [&](const auto& item) { return request == item.entry_id.to_string(); });
            if (match != tracks.end()) {
                requests.push_back(*match);
                requests.back().entry_id = core::StableId::random();
            }
        }
        if (!requests.empty()) {
            if (auto id = save("recovered_requests", "Up Next — " + speaker, requests); !id) {
                return std::unexpected(id.error());
            }
        }
    }
    return {};
}

} // namespace

core::Result<void> PlaybackStore::consolidate(Workspace& workspace) {
    const auto stored = workspace.load_engine_state(Outputs::selection_key);
    if (!stored) {
        return std::unexpected(stored.error());
    }
    if (!*stored || !(**stored).starts_with('{')) {
        return {};
    }
    const auto routes = Json::parse(**stored, nullptr, false);
    if (!routes.is_object()) {
        return core::fail(core::ErrorCode::invalid_argument,
                          "Cannot read stored speaker assignments");
    }
    for (const auto& [slot, output] : routes.items()) {
        if (output.is_string()) {
            if (auto result = recover_queue(workspace, slot, output.get<std::string>()); !result) {
                return result;
            }
        }
    }
    return workspace.save_engine_state(Outputs::selection_key, routes.value("main", ""), now_ms());
}

PlaybackStore::PlaybackStore(Player& player, Workspace& workspace,
                             const std::chrono::milliseconds interval)
    : player_(&player), workspace_(&workspace), interval_(interval) {}

PlaybackStore::~PlaybackStore() {
    // Stopping joins the writer; a destructor has nowhere to send a failure
    // to join, and the process is going either way.
    try {
        stop();
    } catch (...) { // NOLINT(bugprone-empty-catch)
    }
}

bool PlaybackStore::restore() {
    if (auto output = workspace_->load_engine_state(output_key); output && *output) {
        const auto document = Json::parse(**output, nullptr, false);
        if (!document.is_discarded() && document.is_object()) {
            Player::Output settings;
            if (const auto target = document.find("target");
                target != document.end() && target->is_string()) {
                settings.target = target->get<std::string>();
            }
            settings.buffer = audio::PlaybackBufferDurationConfig{
                .capacity = std::chrono::milliseconds{document.value("capacity_ms", 0)},
                .start_threshold =
                    std::chrono::milliseconds{document.value("start_threshold_ms", 0)},
            };
            player_->restore_local_settings(settings);
        }
    }
    if (const auto settings = player_->local_settings()) {
        written_output_ = output_document(*settings);
    }

    auto stored = workspace_->load_engine_state(queue_key);
    if (!stored || !*stored) {
        return false;
    }
    const auto document = Json::parse(**stored, nullptr, false);
    if (document.is_discarded() || !document.is_object()) {
        // Unreadable is treated as absent. A queue this engine cannot parse is
        // not worth refusing to start over.
        return false;
    }

    const auto entries = [&document](const char* key) {
        std::vector<QueueEntry> result;
        if (const auto list = document.find(key); list != document.end() && list->is_array()) {
            result.reserve(list->size());
            for (const auto& value : *list) {
                // One unreadable entry does not cost the whole queue.
                if (auto entry = queue_entry_from_json(value)) {
                    result.push_back(std::move(*entry));
                }
            }
        }
        return result;
    };
    Player::SavedQueue state;
    state.queue = entries("queue");
    state.asks = entries("asks");
    if (state.queue.empty() && state.asks.empty()) {
        return false;
    }
    const auto text = [&document](const char* key) {
        const auto value = document.find(key);
        return value != document.end() && value->is_string() ? value->get<std::string>()
                                                             : std::string{};
    };
    // Only a tab's list on the engine is followed, whatever a client named.
    const auto lists = workspace_->load_engine_lists();
    const auto held = [&](const std::string& id, const persistence::EngineListKind kind) {
        return lists && std::ranges::any_of(*lists, [&](const auto& list) {
                   return list.kind == kind && list.id.to_string() == id;
               });
    };
    for (const auto* key : {"list", "playlist"}) {
        if (auto id = text(key); held(id, persistence::EngineListKind::working)) {
            state.queue_list = std::move(id);
        } else if (held(id, persistence::EngineListKind::saved)) {
            state.queue_playlist = std::move(id);
        }
    }
    state.queue_rule = text("dynamic_rule");
    Player::Position place;
    place.entry = core::StableId::parse(text("entry")).value_or(core::StableId{});
    state.request_return = core::StableId::parse(text("request_return")).value_or(core::StableId{});
    state.playing_request = document.value("playing_request", false);
    if (const auto asks = document.find("requests"); asks != document.end() && asks->is_array()) {
        for (const auto& value : *asks) {
            if (!value.is_string()) {
                continue;
            }
            if (auto parsed = core::StableId::parse(value.get<std::string>())) {
                state.requests.push_back(*parsed);
            }
        }
    }
    if (const auto groups = document.find("links"); groups != document.end()) {
        state.links = links_from_json(*groups);
    }
    if (const auto modes = document.find("modes"); modes != document.end()) {
        state.modes = modes_from_json(*modes);
    }
    // Absent from an engine that kept no gain setting: off, as it was.
    if (const auto gain = document.find("replay_gain");
        gain != document.end() && gain->is_object()) {
        const auto mode = gain->value("mode", std::string{"off"});
        state.replay_gain_mode = mode == "album"   ? audio::ReplayGainMode::album
                                 : mode == "track" ? audio::ReplayGainMode::track
                                                   : audio::ReplayGainMode::off;
        const audio::ReplayGainPreamps preamps{
            .with_gain_db = gain->value("preamp_with_gain_db", 0.0F),
            .without_gain_db = gain->value("preamp_without_gain_db", 0.0F)};
        // A value this engine would refuse is left at none.
        if (std::isfinite(preamps.with_gain_db) && std::isfinite(preamps.without_gain_db) &&
            std::abs(preamps.with_gain_db) <= audio::maximum_replay_gain_preamp_db &&
            std::abs(preamps.without_gain_db) <= audio::maximum_replay_gain_preamp_db) {
            state.replay_gain_preamps = preamps;
        }
    }

    // The position is a separate record because it is written far more often.
    // Its absence just means the queue comes back with nothing loaded.
    if (auto position = workspace_->load_engine_state(position_key); position && *position) {
        const auto where = Json::parse(**position, nullptr, false);
        if (!where.is_discarded() && where.is_object()) {
            // Only trust a position recorded against the entry that is still
            // anchored: otherwise it belongs to a track the engine has since
            // moved on from, and resuming would seek the wrong one.
            const auto recorded = where.value("entry", std::string{});
            if (!place.entry.is_nil() && recorded == place.entry.to_string()) {
                place.position_ms = where.value("position_ms", std::int64_t{0});
                if (const auto revision = where.find("revision"); revision != where.end()) {
                    place.revision = revision_from_json(*revision);
                }
            }
        }
    }

    static_cast<void>(player_->restore(std::move(state), place));
    written_revision_ = player_->revision();
    return true;
}

void PlaybackStore::persist() {
    const auto snapshot = player_->checkpoint(written_revision_);
    const auto& place = snapshot.position;

    if (const auto settings = player_->local_settings()) {
        if (auto output = output_document(*settings); output != written_output_) {
            if (workspace_->save_engine_state(output_key, output, now_ms())) {
                written_output_ = std::move(output);
            }
        }
    }

    if (snapshot.contents) {
        const auto& state = *snapshot.contents;
        Json document = Json::object();
        document["queue"] = queue_json(state.queue);
        document["asks"] = queue_json(state.asks);
        document["list"] = state.queue_list;
        document["playlist"] = state.queue_playlist;
        // Which dynamic rule's selection it is.
        document["dynamic_rule"] = state.queue_rule;
        document["entry"] = place.entry.is_nil() ? Json(nullptr) : Json(place.entry.to_string());
        document["request_return"] =
            state.request_return.is_nil() ? Json(nullptr) : Json(state.request_return.to_string());
        document["playing_request"] = state.playing_request;
        auto asks = Json::array();
        for (const auto& ask : state.requests) {
            asks.push_back(ask.to_string());
        }
        document["requests"] = std::move(asks);
        document["links"] = links_json(state.links);
        document["modes"] = to_json(state.modes);
        document["replay_gain"] =
            gain_settings_json(state.replay_gain_mode, state.replay_gain_preamps);
        if (workspace_->save_engine_state(queue_key, document.dump(), now_ms())) {
            written_revision_ = snapshot.revision;
        }
    }

    if (place.entry.is_nil() || place == written_position_) {
        return;
    }
    Json where{{"entry", place.entry.to_string()},
               {"position_ms", place.position_ms},
               {"revision", revision_to_json(place.revision)}};
    if (workspace_->save_engine_state(position_key, where.dump(), now_ms())) {
        written_position_ = place;
    }
}

void PlaybackStore::start() {
    worker_.start(interval_, [this] { persist(); });
}

void PlaybackStore::stop() {
    // A clean shutdown also saves the seconds since the last tick.
    if (worker_.stop()) {
        persist();
    }
}

} // namespace trackknife::engine
