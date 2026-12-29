// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "bench/engine_key.hpp"

#include "bench/local_list_model.hpp"
#include "trackknife/core/cancellation.hpp"
#include "trackknife/core/result.hpp"
#include "trackknife/formats/cue_sheet.hpp"
#include "trackknife/persistence/library_types.hpp"

#include <QIcon>
#include <QObject>
#include <QPalette>
#include <QString>
#include <QStringList>

#include <array>
#include <optional>
#include <string>

namespace trackknife::engine {
class Catalogue;
}

namespace trackknife::bench {

// The playback mode buttons' icons, drawn here in one line style rather than
// taken from the icon theme: a theme -- or macOS, which has none and maps
// only some names to its own symbols -- gave each button a different style,
// and "repeat one" and "clear list" fell back to the same reload arrow.
enum class ModeGlyph { repeat, random, single, album_random, consume };
[[nodiscard]] QIcon modeIcon(ModeGlyph glyph, const QPalette& palette);

// The engine whose files a track view lists, as its maker marked
// it; a view nobody marked lists this computer's.
[[nodiscard]] inline EngineKey engineOfView(const QObject* view) {
    const auto text = view != nullptr ? view->property("bench-engine").toString() : QString{};
    return text.isEmpty() ? EngineKey::local() : EngineKey::fromText(text);
}
inline void markViewEngine(QObject* view, const EngineKey& engine) {
    view->setProperty("bench-engine", engine.text());
}

struct TrackColumnSpec {
    int logical;
    const char* id;
    const char* label;
    int default_width;
    int minimum_width;
};

// What a new list is called until someone names it -- the one a window opens
// with, or starts again with after its last tab closes. Not "Local Queue":
// the queue is Up Next, and "local" was the MPD era's word for this computer.
inline constexpr auto untitled_list_name = "Untitled";

// The commands the shortcut editor lets a key be given to whether or not
// they have one by default. Device names, rating values, column names and
// transient context-menu choices are parameters, not commands. The command
// palette offers more: every menu entry.
inline constexpr std::array workspace_command_ids{
    "action-open-files",        "action-open-folder",
    "action-open-list",         "action-new-list",
    "action-import-m3u8",       "action-export-m3u8",
    "action-dynamic-playlists", "action-settings",
    "action-search-dialog",     "action-focus-library-search",
    "action-quick-album",       "action-quick-track",
    "action-find-in-list",      "action-jump-to-playing",
    "action-follow-playback",   "action-show-up-next",
    "action-play-pause",        "action-stop",
    "action-next-track",        "action-previous-track",
    "action-save-list",         "action-rename-tab",
    "action-duplicate-tab",     "action-close-tab",
    "action-track-properties",  "action-replaygain-dialog",
    "action-convert-files",     "action-reverse-list",
    "action-shuffle-albums",    "action-local-album-random",
    "action-deduplicate-list",  "action-backup-workspace",
    "action-restore-workspace"};

inline constexpr std::array<TrackColumnSpec, local_column_count> track_column_specs{{
    {local_artwork_column, "artwork", "Artwork", 110, 72},
    {local_artist_column, "artist", "Artist", 150, 72},
    {local_track_number_column, "track-number", "Track number", 46, 36},
    {local_title_column, "title", "Title", 220, 96},
    {local_album_column, "album", "Album", 160, 72},
    {local_date_column, "date", "Date", 64, 52},
    {local_length_column, "length", "Length", 68, 56},
    {local_rating_column, "rating", "Rating", 84, 56},
    {local_play_count_column, "play-count", "Play count", 88, 60},
    {local_last_played_column, "last-played", "Last played", 170, 100},
}};

[[nodiscard]] QString trackColumnId(int logical);
[[nodiscard]] int trackColumnLogical(const QString& id);
[[nodiscard]] QStringList trackColumnIds();
[[nodiscard]] QString displayText(const std::string& utf8);
[[nodiscard]] std::string utf8Bytes(const QString& text);
void remove_shadowed_probed_metadata(metadata::MetadataDocument& document);
[[nodiscard]] LocalTrackRow cached_library_row(persistence::LibraryTrackSnapshot snapshot);

// Resolve a list of paths in one catalogue request on the calling worker.
[[nodiscard]] core::Result<std::vector<LocalTrackRow>>
cached_library_rows(const engine::Catalogue& catalogue, const std::vector<std::string>& paths,
                    const core::CancellationToken& cancellation = {});

// The files' codec, rate, depth and channels, one each in order, as a list's
// rows hold them; for rows that came without.
[[nodiscard]] core::Result<std::vector<std::optional<LocalTrackTechnicals>>>
list_technicals(const engine::Catalogue& catalogue, const std::vector<std::string>& paths,
                const core::CancellationToken& cancellation = {});

// The stable CUE logical identity, as formats writes it.

using formats::CueLogicalReferenceParts;
using formats::parse_cue_logical_reference;

} // namespace trackknife::bench
