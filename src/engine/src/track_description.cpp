// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/engine/track_description.hpp"

#include "trackknife/engine/revision_wire.hpp"

#include <algorithm>
#include <cstdint>
#include <utility>

namespace trackknife::engine {

using protocol::Json;

Json describe_track(const persistence::LibraryTrackSnapshot& track, const TrackForm form) {
    const bool snapshot = form == TrackForm::snapshot;
    Json fields = Json::object();
    for (const auto& [name, values] : track.facts.fields) {
        auto shown = Json::array();
        for (const auto& [original, folded] : values) {
            auto text = protocol::displayable_text(original);
            if (snapshot) {
                shown.push_back(Json::array({std::move(text), protocol::displayable_text(folded)}));
            } else {
                shown.push_back(std::move(text));
            }
        }
        fields[protocol::displayable_text(name)] = std::move(shown);
    }
    // Level 32: the names the library shows when a tag is absent -- a title
    // from the file's name -- beside the tags, or an untagged track
    // described to a window has no name at all.
    Json described{{"title", protocol::displayable_text(track.facts.title)},
                   {"artist", protocol::displayable_text(track.facts.artist)},
                   {"album", protocol::displayable_text(track.facts.album)},
                   {"date", protocol::displayable_text(track.facts.date)},
                   {"duration_ms", track.facts.duration_ms},
                   {"codec", protocol::displayable_text(track.facts.codec)},
                   {"sample_rate", track.facts.sample_rate},
                   {"bits", track.facts.bits},
                   {"channels", track.facts.channels},
                   {"rating", track.facts.rating},
                   {"album_rating", track.facts.album_rating}};
    described["fields"] = std::move(fields);
    if (snapshot) {
        described["path"] = protocol::encode_raw_path(track.raw_path);
        described["search_text"] = protocol::displayable_text(track.facts.search_text);
        // Null means unavailable. Zeroes would mean never played.
        described["history"] = track.facts.history ? Json(*track.facts.history) : Json(nullptr);
        if (track.revision) {
            described["revision"] = wire::encode(*track.revision);
        }
    } else {
        described["added"] = track.facts.added;
        described["album_added"] = track.facts.album_added;
        described["revision"] =
            track.revision ? wire::describe_revision(*track.revision) : Json(nullptr);
    }
    return described;
}

namespace {

std::optional<persistence::LibraryTrackSnapshot> read_track(const Json& description,
                                                            std::string raw_path, TrackForm form) {
    if (!description.is_object()) {
        return std::nullopt;
    }
    persistence::LibraryTrackSnapshot track;
    track.raw_path = std::move(raw_path);
    if (const auto fields = description.find("fields");
        fields != description.end() && fields->is_object()) {
        for (const auto& [name, values] : fields->items()) {
            if (!values.is_array()) {
                return std::nullopt;
            }
            auto& kept = track.facts.fields[name];
            kept.reserve(values.size());
            for (const auto& value : values) {
                if (form == TrackForm::snapshot) {
                    if (!value.is_array() || value.size() != 2 || !value[0].is_string() ||
                        !value[1].is_string()) {
                        return std::nullopt;
                    }
                    kept.emplace_back(value[0].get<std::string>(), value[1].get<std::string>());
                } else if (value.is_string()) {
                    kept.emplace_back(value.get<std::string>(), std::string{});
                } else {
                    return std::nullopt;
                }
            }
        }
    }
    const auto number = [&description](const char* key, const std::int64_t fallback) {
        const auto found = description.find(key);
        return found != description.end() && found->is_number_integer() ? found->get<std::int64_t>()
                                                                        : fallback;
    };
    track.facts.duration_ms = number("duration_ms", -1);
    const auto text = [&description](const char* key) {
        const auto found = description.find(key);
        return found != description.end() && found->is_string() ? found->get<std::string>()
                                                                : std::string{};
    };
    track.facts.codec = text("codec");
    track.facts.title = text("title");
    track.facts.artist = text("artist");
    track.facts.album = text("album");
    track.facts.date = text("date");
    track.facts.sample_rate = number("sample_rate", 0);
    track.facts.bits = number("bits", 0);
    track.facts.channels = number("channels", 0);
    track.facts.rating = number("rating", -1);
    track.facts.album_rating = number("album_rating", -1);
    if (form == TrackForm::snapshot) {
        track.facts.search_text = text("search_text");
        if (const auto history = description.find("history");
            history != description.end() && !history->is_null()) {
            if (!history->is_array() || history->size() != 6U ||
                !std::ranges::all_of(*history, &Json::is_number_integer)) {
                return std::nullopt;
            }
            track.facts.history = history->get<std::array<std::int64_t, 6>>();
        }
        if (const auto revision = description.find("revision"); revision != description.end()) {
            auto read = wire::decode_revision(*revision);
            if (!read) {
                return std::nullopt;
            }
            track.revision = *read;
        }
    } else {
        track.facts.added = number("added", 0);
        track.facts.album_added = number("album_added", 0);
        track.revision = wire::described_revision(description);
    }
    return track;
}

} // namespace

std::optional<persistence::LibraryTrackSnapshot> described_track(const Json& description,
                                                                 std::string raw_path) {
    return read_track(description, std::move(raw_path), TrackForm::description);
}

std::optional<persistence::LibraryTrackSnapshot> read_snapshot(const Json& snapshot) {
    const auto path = snapshot.find("path");
    if (path == snapshot.end() || !path->is_string()) {
        return std::nullopt;
    }
    auto raw = protocol::decode_raw_path(path->get_ref<const std::string&>());
    if (!raw) {
        return std::nullopt;
    }
    return read_track(snapshot, std::move(*raw), TrackForm::snapshot);
}

} // namespace trackknife::engine
