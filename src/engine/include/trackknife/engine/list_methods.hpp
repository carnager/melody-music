// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/engine/job_registry.hpp"
#include "trackknife/persistence/library_types.hpp"
#include "trackknife/persistence/list_types.hpp"
#include "trackknife/protocol/dispatch.hpp"

namespace trackknife::engine {

class LocalCatalogue;
class Outputs;
class Player;
class Workspace;

// Playlists, shared by every client, and the working lists that are the
// clients' tabs. The two are apart: `list.open` makes a tab of a playlist's
// contents, `list.store` writes a tab over a playlist or as a new one, and
// nothing done to the one reaches the other in between.
//
//   list.all                                   -> {"lists": [summary]}
//   list.get {id}                              -> summary + {"items": [item]}
//   list.save {id?, name, kind?, items, revision?} -> summary
//   list.open {id, as?, revision?}             -> list.get of the new tab +
//                                                 {"playlist": {id, revision}}
//   list.store {id, playlist?, name, revision?} -> summary of the playlist
//   list.edit {id, revision, edits, name?}     -> summary
//   list.rename {id, name, revision?}          -> summary
//   list.delete {id, revision?}                -> {"deleted": bool}
//   list.from_query {query, name, words?}      -> summary of a new saved list
//   list.describe {id, entries}                -> {revision, items: [{entry,
//                                                 library|null, missing?}]}
//   list.play {id, entry?}                     -> {"playing": entry}
//   list.relocate {moves: [{from, to}]}        -> {"changed": [id]}
//   event list.changed {id, revision?, deleted}
//
// A summary is {id, name, kind: "working"|"saved", revision, tracks,
// modified_ms}. An item is a queue entry's fields -- entry,
// path, segment, selection, duration_ms -- plus logical, title, artist and album. A write with
// `revision` is refused as a conflict when the list has moved on since; for a new list, `revision`
// 0 refuses if the id is taken.
//
// `edits` are applied in order, all or none, and the queue played
// from the list follows them: {"remove": [entry]}, {"insert": [item],
// "after": entry|null}, {"move": [entry], "after": entry|null},
// {"update": [item]}. An item also carries album_artist, date and an optional
// replay_gain {track_gain_db, track_peak, album_gain_db, album_peak}.
//
// `list.describe` gives each entry the library indexes a "library"
// description (track_description.hpp), from `catalogue`; an item's own
// title, artist and album are only for a file it does not.
void register_list_methods(protocol::Dispatcher& dispatcher, Workspace& workspace, EventSink sink,
                           Player& player, const LocalCatalogue* catalogue = nullptr,
                           Outputs* outputs = nullptr);

// Files gone from this machine for good -- sent into another engine's library
// and let go of here: out of the working lists, and of the queue played from
// one. The entry playing stays, as taking it out would stop it.
void drop_from_lists(Workspace& workspace, Player& player, const EventSink& sink,
                     const std::vector<std::string>& raw_paths);

// playback.edit_queue alone: what changes the queue in place needs only the
// player. Registered with the list methods; a dispatcher of playback alone
// can have it too.
void register_queue_edit_methods(protocol::Dispatcher& dispatcher, Player& player);

// A list item as the protocol says it, both ways, and one for an
// indexed track, named from the library -- for the playlist folder
// as for list.from_query.
// Edits omit absent fields to fit more entries in one request.
enum class ListItemForm : std::uint8_t { reply, edit };
[[nodiscard]] protocol::Json list_item_json(const persistence::EngineListItem& item,
                                            ListItemForm form = ListItemForm::reply);
[[nodiscard]] core::Result<persistence::EngineListItem>
list_item_from_json(const protocol::Json& value);
[[nodiscard]] persistence::EngineListItem
list_item_of_track(persistence::LibraryTrackSnapshot track);

// list.changed, as every change to a list is announced: `summary` null when
// it was deleted.
void announce_list_change(const EventSink& sink, const persistence::EngineListSummary* summary,
                          const core::StableId& id);

} // namespace trackknife::engine
