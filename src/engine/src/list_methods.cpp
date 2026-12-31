// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/engine/list_methods.hpp"
#include "trackknife/engine/outputs.hpp"

#include "trackknife/engine/local_catalogue.hpp"
#include "trackknife/engine/player.hpp"
#include "trackknife/engine/revision_wire.hpp"
#include "trackknife/engine/track_description.hpp"
#include "trackknife/engine/workspace.hpp"
#include "trackknife/output/source_wire.hpp"
#include "trackknife/persistence/list_edits.hpp"
#include "trackknife/protocol/message.hpp"
#include "trackknife/query/tkq.hpp"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace trackknife::engine {
namespace {

// Entries described in one request.
constexpr std::size_t describe_limit = 2'000U;

using protocol::Json;

[[nodiscard]] core::Error bad_params(std::string message, std::string member) {
    return core::Error{.code = core::ErrorCode::invalid_argument,
                       .message = std::move(message),
                       .context = {{.key = "member", .value = std::move(member)}}};
}

[[nodiscard]] std::int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

[[nodiscard]] core::Result<core::StableId> list_named(const Json& params, const char* key) {
    const auto found = params.find(key);
    if (found == params.end() || !found->is_string()) {
        return std::unexpected(bad_params("a list is named by its id", key));
    }
    auto parsed = core::StableId::parse(found->get<std::string>());
    if (!parsed || parsed->is_nil()) {
        return std::unexpected(bad_params("a list is named by its identity", key));
    }
    return *parsed;
}

[[nodiscard]] core::Result<core::StableId> required_id(const Json& params) {
    return list_named(params, "id");
}

[[nodiscard]] core::Result<persistence::EngineListSummary> saved_list(const Workspace& workspace,
                                                                      const core::StableId& id) {
    auto lists = workspace.load_engine_lists();
    if (!lists) {
        return std::unexpected(std::move(lists.error()));
    }
    const auto found = std::ranges::find(*lists, id, &persistence::EngineListSummary::id);
    if (found == lists->end() || found->kind != persistence::EngineListKind::saved) {
        return core::fail(core::ErrorCode::not_found, "there is no such playlist",
                          {{.key = "id", .value = id.to_string()}});
    }
    return *found;
}

[[nodiscard]] core::Result<std::optional<std::uint64_t>> optional_revision(const Json& params) {
    const auto found = params.find("revision");
    if (found == params.end() || found->is_null()) {
        return std::optional<std::uint64_t>{};
    }
    if (!found->is_number_unsigned()) {
        return std::unexpected(bad_params("revision must be a whole number", "revision"));
    }
    return std::optional{found->get<std::uint64_t>()};
}

[[nodiscard]] core::Result<std::string> required_name(const Json& params) {
    const auto found = params.find("name");
    if (found == params.end() || !found->is_string()) {
        return std::unexpected(bad_params("a list needs a name", "name"));
    }
    return found->get<std::string>();
}

[[nodiscard]] Json summary_json(const persistence::EngineListSummary& summary) {
    return Json{{"id", summary.id.to_string()},
                {"name", protocol::displayable_text(summary.name)},
                {"kind", summary.kind == persistence::EngineListKind::saved ? "saved" : "working"},
                {"revision", summary.revision},
                {"tracks", summary.tracks},
                {"modified_ms", summary.modified_ms}};
}

// Text a list item may hold, cut at a character's start; the library keeps
// the whole of it.
[[nodiscard]] std::string item_text(std::string text) {
    constexpr std::size_t most = 4'096U;
    if (text.size() > most) {
        auto end = most;
        while (end > 0U && (static_cast<unsigned char>(text[end]) & 0xC0U) == 0x80U) {
            --end;
        }
        text.resize(end);
    }
    return text;
}

} // namespace
[[nodiscard]] persistence::EngineListItem
list_item_of_track(persistence::LibraryTrackSnapshot track) {
    const auto first = [&track](const char* field) {
        const auto found = track.facts.fields.find(field);
        return found == track.facts.fields.end() || found->second.empty()
                   ? std::string{}
                   : found->second.front().first;
    };
    return persistence::EngineListItem{.entry_id = core::StableId::random(),
                                       .raw_path = std::move(track.raw_path),
                                       .logical_reference = std::nullopt,
                                       .segment = std::nullopt,
                                       .source_selection = std::nullopt,
                                       .duration_ms = track.facts.duration_ms >= 0
                                                          ? std::optional{track.facts.duration_ms}
                                                          : std::nullopt,
                                       .title = item_text(std::move(track.facts.title)),
                                       .artist = item_text(std::move(track.facts.artist)),
                                       .album = item_text(std::move(track.facts.album)),
                                       .album_artist = item_text(first("albumartist")),
                                       .date = item_text(std::move(track.facts.date)),
                                       .replay_gain = std::nullopt};
}

Json list_item_json(const persistence::EngineListItem& item, const ListItemForm form) {
    const bool full = form == ListItemForm::reply;
    Json rendered{{"entry", item.entry_id.to_string()},
                  {"path", protocol::encode_raw_path(item.raw_path)},
                  {"title", protocol::displayable_text(item.title)},
                  {"artist", protocol::displayable_text(item.artist)},
                  {"album", protocol::displayable_text(item.album)}};
    if (full || !item.album_artist.empty()) {
        rendered["album_artist"] = protocol::displayable_text(item.album_artist);
    }
    if (full || !item.date.empty()) {
        rendered["date"] = protocol::displayable_text(item.date);
    }
    if (item.duration_ms && (full || *item.duration_ms >= 0)) {
        rendered["duration_ms"] = *item.duration_ms;
    } else if (full) {
        rendered["duration_ms"] = nullptr;
    }
    if (item.replay_gain) {
        rendered["replay_gain"] = output::gain_json(*item.replay_gain);
    }
    for (const auto& [name, value] : item.fields) {
        rendered["fields"][name] = protocol::displayable_text(value);
    }
    if (item.logical_reference) {
        rendered["logical"] = protocol::encode_raw_path(*item.logical_reference);
    } else if (full) {
        rendered["logical"] = nullptr;
    }
    const auto missing = full ? output::MissingFields::null : output::MissingFields::omit;
    if (item.segment) {
        rendered["segment"] = output::segment_json(*item.segment, missing);
    } else if (full) {
        rendered["segment"] = nullptr;
    }
    if (item.source_selection) {
        rendered["selection"] = output::selection_json(*item.source_selection, missing);
    } else if (full) {
        rendered["selection"] = nullptr;
    }
    return rendered;
}

core::Result<persistence::EngineListItem> list_item_from_json(const Json& value) {
    if (!value.is_object()) {
        return std::unexpected(bad_params("each item must be an object", "items"));
    }
    const auto path = value.find("path");
    if (path == value.end() || !path->is_string()) {
        return std::unexpected(bad_params("each item needs an encoded path", "items"));
    }
    auto raw_path = protocol::decode_raw_path(path->get<std::string>());
    if (!raw_path) {
        return std::unexpected(bad_params("an item's path is not an encoded path", "items"));
    }
    core::StableId identity;
    if (const auto entry = value.find("entry"); entry != value.end() && !entry->is_null()) {
        if (!entry->is_string()) {
            return std::unexpected(bad_params("an item's entry is not an identity", "items"));
        }
        auto parsed = core::StableId::parse(entry->get<std::string>());
        if (!parsed || parsed->is_nil()) {
            return std::unexpected(bad_params("an item's entry is not an identity", "items"));
        }
        identity = *parsed;
    } else {
        identity = core::StableId::random();
    }
    auto fields = output::audio_fields(value);
    if (!fields) {
        return std::unexpected(std::move(fields.error()));
    }
    persistence::EngineListItem item{.entry_id = identity,
                                     .raw_path = std::move(*raw_path),
                                     .logical_reference = {},
                                     .segment = fields->segment,
                                     .source_selection = fields->selection,
                                     .duration_ms = {},
                                     .title = {},
                                     .artist = {},
                                     .album = {},
                                     .album_artist = {},
                                     .date = {},
                                     .replay_gain = fields->replay_gain};
    if (const auto logical = value.find("logical");
        logical != value.end() && logical->is_string()) {
        auto decoded = protocol::decode_raw_path(logical->get<std::string>());
        if (!decoded) {
            return std::unexpected(bad_params("an item's logical is not encoded", "items"));
        }
        item.logical_reference = std::move(*decoded);
    }
    if (const auto duration = value.find("duration_ms"); duration != value.end() &&
                                                         duration->is_number_integer() &&
                                                         duration->get<std::int64_t>() >= 0) {
        item.duration_ms = duration->get<std::int64_t>();
    }
    for (const auto& [key, text] :
         {std::pair{"title", &item.title}, std::pair{"artist", &item.artist},
          std::pair{"album", &item.album}, std::pair{"album_artist", &item.album_artist},
          std::pair{"date", &item.date}}) {
        if (const auto field = value.find(key); field != value.end()) {
            if (!field->is_string()) {
                return std::unexpected(bad_params("an item's text must be a string", "items"));
            }
            field->get_to(*text);
        }
    }
    if (const auto fields_of = value.find("fields"); fields_of != value.end()) {
        if (!fields_of->is_object()) {
            return std::unexpected(bad_params("an item's fields must be an object", "items"));
        }
        for (const auto name : persistence::listed_fields) {
            if (const auto field = fields_of->find(name); field != fields_of->end()) {
                if (!field->is_string()) {
                    return std::unexpected(bad_params("an item's text must be a string", "items"));
                }
                item.fields.emplace(name, field->get<std::string>());
            }
        }
    }
    // Library picks and player queues carry album details under group.
    // Accept that shape directly when a client starts a working playlist.
    if (const auto group = value.find("group"); group != value.end() && group->is_object()) {
        for (const auto& [key, text] : {std::pair{"artist", &item.artist},
                                        {"album", &item.album},
                                        {"album_artist", &item.album_artist},
                                        {"date", &item.date}}) {
            if (const auto field = group->find(key);
                text->empty() && field != group->end() && field->is_string()) {
                field->get_to(*text);
            }
        }
    }
    return item;
}

namespace {
// What the player plays for a list entry: the same identity, so a client
// that shows the list can find the entry playing in it.
[[nodiscard]] QueueEntry queue_entry(persistence::EngineListItem item) {
    return {.entry_id = item.entry_id,
            .source = {.raw_path = std::move(item.raw_path),
                       .selection = item.source_selection.value_or(formats::AudioSourceSelection{}),
                       .segment = item.segment},
            .duration_ms = item.duration_ms,
            .group = {.album_artist = std::move(item.album_artist),
                      .artist = std::move(item.artist),
                      .album = std::move(item.album),
                      .date = std::move(item.date)},
            .title = std::move(item.title),
            .replay_gain = item.replay_gain};
}

[[nodiscard]] std::vector<QueueEntry> queue_of(std::vector<persistence::EngineListItem> items) {
    std::vector<QueueEntry> queue;
    queue.reserve(items.size());
    for (auto& item : items) {
        queue.push_back(queue_entry(std::move(item)));
    }
    return queue;
}

[[nodiscard]] core::Result<core::StableId> entry_of(const Json& value) {
    if (!value.is_string()) {
        return std::unexpected(bad_params("an entry is named by its identity", "edits"));
    }
    auto parsed = core::StableId::parse(value.get<std::string>());
    if (!parsed || parsed->is_nil()) {
        return std::unexpected(bad_params("an entry is named by its identity", "edits"));
    }
    return *parsed;
}

// One edit of list.edit.
[[nodiscard]] core::Result<persistence::ListEdit> edit_from_json(const Json& value) {
    using persistence::ListEdit;
    if (!value.is_object() || value.size() < 1U) {
        return std::unexpected(bad_params("each edit is an object", "edits"));
    }
    ListEdit edit;
    const auto entries = [&edit](const Json& list) -> core::Result<void> {
        if (!list.is_array()) {
            return std::unexpected(bad_params("an edit names its entries in a list", "edits"));
        }
        for (const auto& each : list) {
            auto entry = entry_of(each);
            if (!entry) {
                return std::unexpected(std::move(entry.error()));
            }
            edit.entries.push_back(*entry);
        }
        return {};
    };
    const auto items = [&edit](const Json& list) -> core::Result<void> {
        if (!list.is_array()) {
            return std::unexpected(bad_params("an edit gives its items in a list", "edits"));
        }
        for (const auto& each : list) {
            auto item = list_item_from_json(each);
            if (!item) {
                return std::unexpected(std::move(item.error()));
            }
            if (!each.contains("entry")) {
                return std::unexpected(bad_params("an edited item names its entry", "edits"));
            }
            edit.items.push_back(std::move(*item));
        }
        return {};
    };
    core::Result<void> read;
    if (const auto found = value.find("remove"); found != value.end()) {
        edit.kind = ListEdit::Kind::remove;
        read = entries(*found);
    } else if (const auto inserted = value.find("insert"); inserted != value.end()) {
        edit.kind = ListEdit::Kind::insert;
        read = items(*inserted);
    } else if (const auto moved = value.find("move"); moved != value.end()) {
        edit.kind = ListEdit::Kind::move;
        read = entries(*moved);
    } else if (const auto updated = value.find("update"); updated != value.end()) {
        edit.kind = ListEdit::Kind::update;
        read = items(*updated);
    } else {
        return std::unexpected(bad_params("an edit is remove, insert, move or update", "edits"));
    }
    if (!read) {
        return std::unexpected(std::move(read.error()));
    }
    if (edit.kind == ListEdit::Kind::insert || edit.kind == ListEdit::Kind::move) {
        if (const auto after = value.find("after"); after != value.end() && !after->is_null()) {
            auto anchor = entry_of(*after);
            if (!anchor) {
                return std::unexpected(std::move(anchor.error()));
            }
            edit.after = *anchor;
        }
    }
    return edit;
}

} // namespace

void announce_list_change(const EventSink& sink, const persistence::EngineListSummary* summary,
                          const core::StableId& id) {
    if (!sink) {
        return;
    }
    Json data{{"id", id.to_string()}, {"deleted", summary == nullptr}};
    if (summary != nullptr) {
        data["revision"] = summary->revision;
    }
    sink(protocol::Event{.name = "list.changed", .data = std::move(data)});
}

void register_queue_edit_methods(protocol::Dispatcher& dispatcher, Player& player) {
    // The queue changed in place, with list.edit's edits -- how a
    // tab kept in a client sends a long list in parts, and its edits after.
    // An edit naming an entry the queue no longer holds -- consumed while it
    // was on its way -- leaves that entry out rather than refusing the rest;
    // an insert placed after one is placed at the end.
    dispatcher.on("playback.edit_queue", [&player](const Json& params) -> core::Result<Json> {
        const auto list = params.value("list", std::string{});
        const auto asked = params.find("edits");
        if (asked == params.end() || !asked->is_array()) {
            return std::unexpected(bad_params("edits must be a list", "edits"));
        }
        std::vector<persistence::ListEdit> edits;
        edits.reserve(asked->size());
        for (const auto& value : *asked) {
            auto parsed = edit_from_json(value);
            if (!parsed) {
                return std::unexpected(std::move(parsed.error()));
            }
            edits.push_back(std::move(*parsed));
        }
        auto edited =
            player.edit_queue(list, [&edits](std::vector<QueueEntry>& queue) -> core::Result<void> {
                std::set<core::StableId> held;
                for (const auto& entry : queue) {
                    held.insert(entry.entry_id);
                }
                std::optional<core::StableId> last =
                    queue.empty() ? std::nullopt : std::optional{queue.back().entry_id};
                for (auto& edit : edits) {
                    std::erase_if(edit.entries, [&held](const core::StableId& entry) {
                        return !held.contains(entry);
                    });
                    if (edit.kind == persistence::ListEdit::Kind::update) {
                        std::erase_if(edit.items, [&held](const persistence::EngineListItem& item) {
                            return !held.contains(item.entry_id);
                        });
                    }
                    if (edit.after && !held.contains(*edit.after)) {
                        edit.after = last;
                    }
                    if (edit.kind == persistence::ListEdit::Kind::insert) {
                        for (const auto& item : edit.items) {
                            held.insert(item.entry_id);
                            last = item.entry_id;
                        }
                    } else if (edit.kind == persistence::ListEdit::Kind::remove) {
                        for (const auto& entry : edit.entries) {
                            held.erase(entry);
                        }
                    }
                }
                return persistence::apply_list_edits(
                    queue, edits, [](const QueueEntry& entry) { return entry.entry_id; },
                    queue_entry);
            });
        if (!edited) {
            return std::unexpected(std::move(edited.error()));
        }
        if (!*edited) {
            return core::fail(core::ErrorCode::conflict, "the queue plays another list");
        }
        return Json{{"queue_revision", player.state().queue_revision}};
    });
}

void drop_from_lists(Workspace& workspace, Player& player, const EventSink& sink,
                     const std::vector<std::string>& raw_paths) {
    const auto dropped =
        workspace.drop_engine_list_paths(raw_paths, player.state().entry, now_ms());
    if (!dropped) {
        std::cerr << "melodyd: lists still name files that were sent away: "
                  << dropped.error().message << "\n";
        return;
    }
    for (const auto& summary : *dropped) {
        if (player.queue_list() == summary.id.to_string()) {
            if (auto list = workspace.load_engine_list(summary.id); list && *list) {
                player.follow_list(summary.id.to_string(), queue_of(std::move((*list)->items)), {});
            }
        }
        announce_list_change(sink, &summary, summary.id);
    }
}

void register_list_methods(protocol::Dispatcher& dispatcher, Workspace& workspace, EventSink sink,
                           Player& player, const LocalCatalogue* catalogue, Outputs* outputs) {
    // Every client hears of every change, so a list open in two places is
    // refreshed -- or, with unsaved edits, flagged -- in both.
    const auto changed = [sink](const persistence::EngineListSummary* summary,
                                const core::StableId& id) {
        announce_list_change(sink, summary, id);
    };

    dispatcher.on("list.all", [&workspace](const Json&) -> core::Result<Json> {
        auto lists = workspace.load_engine_lists();
        if (!lists) {
            return std::unexpected(std::move(lists.error()));
        }
        auto rendered = Json::array();
        for (const auto& summary : *lists) {
            rendered.push_back(summary_json(summary));
        }
        return Json{{"lists", std::move(rendered)}};
    });

    const auto rendered_list = [&workspace, catalogue](const core::StableId& list_id,
                                                       const Json& params) -> core::Result<Json> {
        const auto* id = &list_id;
        auto list = workspace.load_engine_list(*id);
        if (!list) {
            return std::unexpected(std::move(list.error()));
        }
        if (!*list) {
            return core::fail(core::ErrorCode::not_found, "there is no such list",
                              {{.key = "id", .value = id->to_string()}});
        }
        auto rendered = summary_json((*list)->summary);
        auto items = Json::array();
        for (const auto& item : (*list)->items) {
            items.push_back(list_item_json(item));
        }
        // With a format, each item also as one line of text.
        if (const auto format = params.find("format"); format != params.end()) {
            if (!format->is_string()) {
                return core::fail(core::ErrorCode::invalid_argument, "a format is a string",
                                  {{.key = "param", .value = "format"}});
            }
            std::vector<Catalogue::EntryToFormat> entries;
            entries.reserve((*list)->items.size());
            for (const auto& item : (*list)->items) {
                persistence::TkqRowFacts known;
                known.title = item.title;
                known.artist = item.artist.empty() ? item.album_artist : item.artist;
                known.album = item.album;
                known.date = item.date;
                known.duration_ms = item.duration_ms.value_or(-1);
                entries.push_back({.raw_path = item.raw_path, .known = std::move(known)});
            }
            auto texts = catalogue != nullptr
                             ? catalogue->format_entries(entries, format->get<std::string>())
                             : Catalogue::format_known(entries, format->get<std::string>());
            if (!texts) {
                return std::unexpected(std::move(texts.error()));
            }
            for (std::size_t index = 0; index < items.size(); ++index) {
                items[index]["text"] = protocol::displayable_text((*texts)[index]);
            }
        }
        rendered["items"] = std::move(items);
        return rendered;
    };
    dispatcher.on("list.get", [rendered_list](const Json& params) -> core::Result<Json> {
        auto id = required_id(params);
        if (!id) {
            return std::unexpected(std::move(id.error()));
        }
        return rendered_list(*id, params);
    });

    // A playlist's contents as a tab: a working list of its own, the playlist
    // named with the revision it was read at.
    dispatcher.on(
        "list.open",
        [&workspace, changed, &player, rendered_list](const Json& params) -> core::Result<Json> {
            auto id = required_id(params);
            if (!id) {
                return std::unexpected(std::move(id.error()));
            }
            auto tab = params.contains("as")
                           ? list_named(params, "as")
                           : core::Result<core::StableId>{core::StableId::random()};
            if (!tab) {
                return std::unexpected(std::move(tab.error()));
            }
            auto revision = optional_revision(params);
            if (!revision) {
                return std::unexpected(std::move(revision.error()));
            }
            const auto playlist = saved_list(workspace, *id);
            if (!playlist) {
                return std::unexpected(playlist.error());
            }
            auto made = workspace.copy_engine_list(*id, *tab, std::nullopt,
                                                   persistence::EngineListKind::working,
                                                   revision->value_or(0U), now_ms());
            if (!made) {
                return std::unexpected(std::move(made.error()));
            }
            if (player.queue_list() == tab->to_string()) {
                auto list = workspace.load_engine_list(*tab);
                if (list && *list) {
                    std::vector<core::StableId> entries;
                    entries.reserve((*list)->items.size());
                    for (const auto& item : (*list)->items) {
                        entries.push_back(item.entry_id);
                    }
                    player.follow_list(tab->to_string(), queue_of(std::move((*list)->items)),
                                       entries);
                }
            }
            changed(&*made, *tab);
            auto rendered = rendered_list(*tab, Json::object());
            if (rendered) {
                (*rendered)["playlist"] =
                    Json{{"id", id->to_string()}, {"revision", playlist->revision}};
            }
            return rendered;
        });

    // A tab written over a playlist, or as a new one.
    dispatcher.on("list.store", [&workspace, changed](const Json& params) -> core::Result<Json> {
        auto id = required_id(params);
        if (!id) {
            return std::unexpected(std::move(id.error()));
        }
        auto playlist = params.contains("playlist")
                            ? list_named(params, "playlist")
                            : core::Result<core::StableId>{core::StableId::random()};
        if (!playlist) {
            return std::unexpected(std::move(playlist.error()));
        }
        auto name = required_name(params);
        if (!name) {
            return std::unexpected(std::move(name.error()));
        }
        auto revision = optional_revision(params);
        if (!revision) {
            return std::unexpected(std::move(revision.error()));
        }
        auto stored = workspace.copy_engine_list(
            *id, *playlist, *name, persistence::EngineListKind::saved, *revision, now_ms());
        if (!stored) {
            return std::unexpected(std::move(stored.error()));
        }
        changed(&*stored, stored->id);
        return summary_json(*stored);
    });

    dispatcher.on(
        "list.save", [&workspace, changed, &player](const Json& params) -> core::Result<Json> {
            // Without an id it is a new list, and the engine names it.
            core::StableId id = core::StableId::random();
            if (params.contains("id")) {
                auto given = required_id(params);
                if (!given) {
                    return std::unexpected(std::move(given.error()));
                }
                id = *given;
            }
            auto name = required_name(params);
            if (!name) {
                return std::unexpected(std::move(name.error()));
            }
            auto revision = optional_revision(params);
            if (!revision) {
                return std::unexpected(std::move(revision.error()));
            }
            const auto kind = params.find("kind");
            if (kind != params.end() && *kind != "saved" && *kind != "working") {
                return std::unexpected(bad_params("kind is working or saved", "kind"));
            }
            const bool working = kind != params.end() && *kind == "working";
            // A working list starts at revision zero. Subsequent changes use
            // list.edit, so a save cannot demote an existing file-backed playlist.
            if (working) {
                if (revision->value_or(0) != 0) {
                    return std::unexpected(
                        bad_params("use list.edit to change a working list", "revision"));
                }
                *revision = 0;
            }
            const auto items = params.find("items");
            if (items == params.end() || !items->is_array()) {
                return std::unexpected(bad_params("items must be a list", "items"));
            }
            std::vector<persistence::EngineListItem> parsed;
            parsed.reserve(items->size());
            for (const auto& value : *items) {
                auto item = list_item_from_json(value);
                if (!item) {
                    return std::unexpected(std::move(item.error()));
                }
                parsed.push_back(std::move(*item));
            }
            auto saved = workspace.save_engine_list(id, *name,
                                                    working ? persistence::EngineListKind::working
                                                            : persistence::EngineListKind::saved,
                                                    parsed, *revision, now_ms());
            if (!saved) {
                return std::unexpected(std::move(saved.error()));
            }
            if (saved->revision == 1) {
                // A new playlist cannot already have a player following it.
                player.forget_queue_list(id.to_string());
            } else if (player.queue_list() == id.to_string()) {
                auto rows = queue_of(std::move(parsed));
                std::vector<core::StableId> entries;
                entries.reserve(rows.size());
                for (const auto& row : rows) {
                    entries.push_back(row.entry_id);
                }
                player.follow_list(id.to_string(), std::move(rows), entries);
            }
            changed(&*saved, saved->id);
            return summary_json(*saved);
        });

    // What changed, not the list again. The queue played from the
    // list follows it in the same request.
    dispatcher.on(
        "list.edit", [&workspace, changed, &player](const Json& params) -> core::Result<Json> {
            auto id = required_id(params);
            if (!id) {
                return std::unexpected(std::move(id.error()));
            }
            const auto revision = params.find("revision");
            if (revision == params.end() || !revision->is_number_unsigned()) {
                return std::unexpected(bad_params(
                    "an edit is made against the revision it was worked out from", "revision"));
            }
            const auto edits = params.find("edits");
            if (edits == params.end() || !edits->is_array()) {
                return std::unexpected(bad_params("edits must be a list", "edits"));
            }
            std::vector<persistence::ListEdit> parsed;
            parsed.reserve(edits->size());
            std::vector<core::StableId> fresh;
            for (const auto& value : *edits) {
                auto edit = edit_from_json(value);
                if (!edit) {
                    return std::unexpected(std::move(edit.error()));
                }
                if (edit->kind == persistence::ListEdit::Kind::insert) {
                    for (const auto& item : edit->items) {
                        fresh.push_back(item.entry_id);
                    }
                }
                parsed.push_back(std::move(*edit));
            }
            std::optional<std::string> name;
            if (params.contains("name")) {
                auto given = required_name(params);
                if (!given) {
                    return std::unexpected(std::move(given.error()));
                }
                name = std::move(*given);
            }
            // The items come back only for a queue to follow: reading a long
            // list back for every batch it is made in would cost its length each
            // time.
            const bool played = player.queue_list() == id->to_string();
            auto edited = workspace.edit_engine_list(
                *id, revision->get<std::uint64_t>(), parsed, now_ms(),
                name ? std::optional<std::string_view>{*name} : std::nullopt, played);
            if (!edited) {
                return std::unexpected(std::move(edited.error()));
            }
            if (played) {
                player.follow_list(id->to_string(), queue_of(std::move(edited->items)), fresh);
            }
            changed(&edited->summary, *id);
            return summary_json(edited->summary);
        });

    dispatcher.on("list.rename", [&workspace, changed](const Json& params) -> core::Result<Json> {
        auto id = required_id(params);
        if (!id) {
            return std::unexpected(std::move(id.error()));
        }
        auto name = required_name(params);
        if (!name) {
            return std::unexpected(std::move(name.error()));
        }
        auto revision = optional_revision(params);
        if (!revision) {
            return std::unexpected(std::move(revision.error()));
        }
        auto renamed = workspace.rename_engine_list(*id, *name, *revision, now_ms());
        if (!renamed) {
            return std::unexpected(std::move(renamed.error()));
        }
        changed(&*renamed, renamed->id);
        return summary_json(*renamed);
    });

    dispatcher.on("list.delete",
                  [&workspace, changed, &player](const Json& params) -> core::Result<Json> {
                      auto id = required_id(params);
                      if (!id) {
                          return std::unexpected(std::move(id.error()));
                      }
                      auto revision = optional_revision(params);
                      if (!revision) {
                          return std::unexpected(std::move(revision.error()));
                      }
                      auto deleted = workspace.delete_engine_list(*id, *revision);
                      if (!deleted) {
                          return std::unexpected(std::move(deleted.error()));
                      }
                      if (*deleted) {
                          player.forget_queue_list(id->to_string());
                          changed(nullptr, *id);
                      }
                      return Json{{"deleted", *deleted}};
                  });

    // What the library knows of some of a list's entries, for a
    // client that shows the list's own names first and fills in the rest a
    // part at a time.
    dispatcher.on(
        "list.describe", [&workspace, catalogue](const Json& params) -> core::Result<Json> {
            auto id = required_id(params);
            if (!id) {
                return std::unexpected(std::move(id.error()));
            }
            const auto asked = params.find("entries");
            if (asked == params.end() || !asked->is_array() || asked->size() > describe_limit) {
                return std::unexpected(
                    bad_params("entries names at most 2000 of the list's entries", "entries"));
            }
            std::vector<core::StableId> entries;
            entries.reserve(asked->size());
            for (const auto& value : *asked) {
                auto entry = value.is_string()
                                 ? core::StableId::parse(value.get<std::string>())
                                 : core::Result<core::StableId>{std::unexpected(core::Error{})};
                if (!entry) {
                    return std::unexpected(
                        bad_params("an entry is named by its identity", "entries"));
                }
                entries.push_back(*entry);
            }
            auto paths = workspace.engine_list_entry_paths(*id, entries);
            if (!paths) {
                return std::unexpected(std::move(paths.error()));
            }
            std::vector<std::string> held;
            for (const auto& path : paths->second) {
                if (path) {
                    held.push_back(*path);
                }
            }
            std::vector<std::optional<persistence::LibraryTrackSnapshot>> tracks;
            if (catalogue != nullptr && !held.empty()) {
                auto described = catalogue->described_tracks(held);
                if (!described) {
                    return std::unexpected(std::move(described.error()));
                }
                tracks = std::move(*described);
            }
            auto items = Json::array();
            std::size_t next = 0U;
            for (std::size_t index = 0; index < entries.size(); ++index) {
                Json item{{"entry", entries[index].to_string()}, {"library", nullptr}};
                if (paths->second[index]) {
                    if (next < tracks.size() && tracks[next]) {
                        item["library"] = describe_track(*tracks[next]);
                    }
                    ++next;
                } else {
                    item["missing"] = true;
                }
                items.push_back(std::move(item));
            }
            return Json{{"revision", paths->first}, {"items", std::move(items)}};
        });

    // A kept search, made here: a working list of a query's
    // matches -- a tkq-1 query, or with `words` a plain word search -- in
    // its order, so they do not travel to a client and back.
    dispatcher.on(
        "list.from_query",
        [&workspace, catalogue, changed](const Json& params) -> core::Result<Json> {
            if (catalogue == nullptr) {
                return core::fail(core::ErrorCode::unsupported, "this engine has no library");
            }
            const auto source = params.find("query");
            if (source == params.end() || !source->is_string()) {
                return std::unexpected(bad_params("a query is required", "query"));
            }
            auto name = required_name(params);
            if (!name) {
                return std::unexpected(std::move(name.error()));
            }
            auto compiled = params.value("words", false)
                                ? query::compile_tkq_word_search(source->get<std::string>())
                                : query::compile_tkq(source->get<std::string>());
            if (!compiled) {
                return std::unexpected(std::move(compiled.error()));
            }
            auto paths = catalogue->filter_paths(*compiled);
            if (!paths) {
                return std::unexpected(std::move(paths.error()));
            }
            auto tracks = catalogue->described_tracks(*paths);
            if (!tracks) {
                return std::unexpected(std::move(tracks.error()));
            }
            std::vector<persistence::EngineListItem> items;
            items.reserve(tracks->size());
            for (auto& track : *tracks) {
                if (track) {
                    items.push_back(list_item_of_track(std::move(*track)));
                }
            }
            auto made =
                workspace.save_engine_list(core::StableId::random(), *name,
                                           persistence::EngineListKind::saved, items, 0U, now_ms());
            if (!made) {
                return std::unexpected(std::move(made.error()));
            }
            changed(&*made, made->id);
            return summary_json(*made);
        });

    // What the library knows of files, by path, as list.describe
    // answers for a list's entries -- for a tab kept in a client.
    dispatcher.on("catalogue.describe", [catalogue](const Json& params) -> core::Result<Json> {
        const auto asked = params.find("paths");
        if (asked == params.end() || !asked->is_array() || asked->size() > describe_limit) {
            return std::unexpected(bad_params("paths names at most 2000 files", "paths"));
        }
        std::vector<std::string> paths;
        paths.reserve(asked->size());
        for (const auto& value : *asked) {
            auto path = value.is_string()
                            ? protocol::decode_raw_path(value.get<std::string>())
                            : core::Result<std::string>{std::unexpected(core::Error{})};
            if (!path) {
                return std::unexpected(bad_params("a path is an encoded raw path", "paths"));
            }
            paths.push_back(std::move(*path));
        }
        std::vector<std::optional<persistence::LibraryTrackSnapshot>> tracks(paths.size());
        if (catalogue != nullptr && !paths.empty()) {
            auto described = catalogue->described_tracks(paths);
            if (!described) {
                return std::unexpected(std::move(described.error()));
            }
            tracks = std::move(*described);
        }
        auto items = Json::array();
        for (std::size_t index = 0; index < paths.size(); ++index) {
            items.push_back(Json{{"path", protocol::encode_raw_path(paths[index])},
                                 {"library", index < tracks.size() && tracks[index]
                                                 ? describe_track(*tracks[index])
                                                 : Json(nullptr)}});
        }
        return Json{{"items", std::move(items)}};
    });

    // Where files a client saw at a path and revision are now,
    // by this engine's move journal: `moved` for those it moved since.
    dispatcher.on(
        "catalogue.resolve_moves", [&workspace](const Json& params) -> core::Result<Json> {
            const auto asked = params.find("items");
            if (asked == params.end() || !asked->is_array() || asked->size() > describe_limit) {
                return std::unexpected(
                    bad_params("items names at most 2000 files with their revisions", "items"));
            }
            std::vector<std::pair<std::string, core::LocalSourceRevision>> sources;
            sources.reserve(asked->size());
            for (const auto& value : *asked) {
                const auto path =
                    value.is_object() && value.contains("path") && value.at("path").is_string()
                        ? protocol::decode_raw_path(value.at("path").get<std::string>())
                        : core::Result<std::string>{std::unexpected(core::Error{})};
                const auto described =
                    value.is_object() ? wire::described_revision(value) : std::nullopt;
                if (!path || !described) {
                    return std::unexpected(
                        bad_params("each item is a path with its revision", "items"));
                }
                sources.emplace_back(*path, *described);
            }
            auto moved = workspace.resolve_local_source_moves(sources);
            if (!moved) {
                return std::unexpected(std::move(moved.error()));
            }
            auto items = Json::array();
            for (std::size_t index = 0; index < sources.size(); ++index) {
                Json item{{"path", protocol::encode_raw_path(sources[index].first)},
                          {"moved", nullptr}};
                if (const auto& now = (*moved)[index]) {
                    item["moved"] = Json{{"path", protocol::encode_raw_path(now->first)},
                                         {"revision", wire::describe_revision(now->second)}};
                }
                items.push_back(std::move(item));
            }
            return Json{{"items", std::move(items)}};
        });

    register_queue_edit_methods(dispatcher, player);

    dispatcher.on("list.relocate", [&workspace, changed](const Json& params) -> core::Result<Json> {
        const auto moves = params.find("moves");
        if (moves == params.end() || !moves->is_array()) {
            return std::unexpected(bad_params("moves must be a list", "moves"));
        }
        std::vector<std::pair<std::string, std::string>> decoded;
        decoded.reserve(moves->size());
        for (const auto& move : *moves) {
            auto from = protocol::decode_raw_path(move.value("from", std::string{}));
            auto to = protocol::decode_raw_path(move.value("to", std::string{}));
            if (!from || !to) {
                return std::unexpected(bad_params("each move needs encoded from and to", "moves"));
            }
            decoded.emplace_back(std::move(*from), std::move(*to));
        }
        auto relocated = workspace.relocate_engine_list_paths(decoded, now_ms());
        if (!relocated) {
            return std::unexpected(std::move(relocated.error()));
        }
        auto ids = Json::array();
        for (const auto& summary : *relocated) {
            changed(&summary, summary.id);
            ids.push_back(summary.id.to_string());
        }
        return Json{{"changed", std::move(ids)}};
    });

    // A client can fill an empty queue without starting playback.
    dispatcher.on(
        "list.play", [&workspace, &player, outputs](const Json& params) -> core::Result<Json> {
            auto id = required_id(params);
            if (!id) {
                return std::unexpected(std::move(id.error()));
            }
            auto list = workspace.load_engine_list(*id);
            if (!list) {
                return std::unexpected(std::move(list.error()));
            }
            if (!*list || (*list)->items.empty()) {
                return core::fail(core::ErrorCode::not_found,
                                  *list ? "the list is empty" : "there is no such list",
                                  {{.key = "id", .value = id->to_string()}});
            }
            if (params.contains("start") && !params.at("start").is_boolean()) {
                return std::unexpected(bad_params("start must be a boolean", "start"));
            }
            auto start = (*list)->items.front().entry_id;
            if (const auto entry = params.find("entry");
                entry != params.end() && entry->is_string()) {
                auto parsed = core::StableId::parse(entry->get<std::string>());
                if (!parsed) {
                    return std::unexpected(bad_params("entry is not an identity", "entry"));
                }
                start = *parsed;
            }
            if (std::ranges::none_of((*list)->items,
                                     [&](const auto& item) { return item.entry_id == start; })) {
                return core::fail(core::ErrorCode::not_found,
                                  "the selected entry is no longer in the list");
            }
            const auto load = [&]() -> core::Result<Json> {
                // The queue follows a tab's list. Of a playlist it is a copy:
                // it only knows where it came from, for what continues it.
                const bool tab = (*list)->summary.kind == persistence::EngineListKind::working;
                player.replace_queue(queue_of(std::move((*list)->items)),
                                     tab ? id->to_string() : std::string{}, {},
                                     tab ? std::string{} : id->to_string());
                if (!params.value("start", true)) {
                    return Json{{"playing", nullptr}};
                }
                if (auto played = player.play_entry(start); !played) {
                    return std::unexpected(std::move(played.error()));
                }
                return Json{{"playing", start.to_string()}};
            };
            return params.value("start", true) ? start_playback(outputs, params, load) : load();
        });
}

} // namespace trackknife::engine
