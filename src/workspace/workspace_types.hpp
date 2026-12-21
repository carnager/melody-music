// SPDX-License-Identifier: GPL-3.0-only
#pragma once

// What a workspace holds, apart from the workspace: a window draws these and
// names them without needing all of Workspace.

#include "bench/catalogue_source.hpp"
#include "bench/engine_key.hpp"
#include "bench/engine_playback.hpp"
#include "bench/local_list_model.hpp"
#include "bench/remote_engines.hpp"
#include "trackknife/core/stable_id.hpp"
#include "trackknife/persistence/list_types.hpp"
#include "trackknife/protocol/message.hpp"
#include "uicommon/track_view_layout.hpp"

#include <QByteArray>
#include <QPointer>
#include <QString>

#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

class QTableView;

namespace trackknife::engine {
class RemoteFileWork;
}

namespace trackknife::bench {

class LocalLibraryPanel;
class LibraryBrowser;

struct ListTab {
    persistence::ListDocument document;
    // A temporary view of this player's queue. Empty for a user-owned list.
    std::string queue_playback;
    LocalListModel* model{nullptr};
    QTableView* view{nullptr};
    ui::TrackViewLayout view_layout;
    QByteArray preserved_view_layout;
    bool view_layout_persistence_protected{false};
    // The column a header click last sorted the list by, and
    // the list as that left it -- a click again, nothing else changed,
    // sorts it the other way.
    QString sorted_by;
    bool sorted_descending{false};
    std::uint64_t sorted_revision{0U};
    // What the last successful save wrote of this list -- its content
    // revision and header; none, not saved yet. Unchanged since, a save
    // writes its header only.
    struct Saved {
        std::uint64_t revision{0};
        std::string name;
        persistence::ListKind kind{persistence::ListKind::scratch};
        bool pinned{false};
        bool dirty{false};
        std::string engine;
        friend bool operator==(const Saved&, const Saved&) = default;
    };
    std::optional<Saved> saved;
    // Said in the middle of the list while it is empty, in place of how
    // to fill it: a kept search still being collected, or what it found
    // nothing for. Empty, the usual words.
    QString notice;
};
struct CrossTabMoveEdit {
    QString source_id;
    QString target_id;
    std::vector<LocalTrackRow> source_before;
    std::vector<LocalTrackRow> source_after;
    std::vector<LocalTrackRow> target_before;
    std::vector<LocalTrackRow> target_after;
    bool applied{true};
};
// A file moved here is followed in the engines' lists too --
// those this window has open and those it has not. Kept in Settings until
// each engine has taken it, so one that is away catches up when it is
// back.
struct PendingRelocation {
    std::string from;
    std::string to;
    // The engines told, by key.
    std::set<QString> done;
    [[nodiscard]] bool doneFor(const EngineKey& engine) const {
        return done.contains(engine.text());
    }
};
struct PendingDiscovery {
    std::vector<std::string> raw_paths;
    QString target_document_id;
    int insertion_row{-1};
    bool replace_and_play{false};
};
struct DiscoveryOutcome {
    std::vector<LocalTrackRow> rows;
    // How many of the paths could not be opened, and why none could:
    // this computer's engine not reached.
    std::size_t unopened{0};
    QString failure;
    bool cancelled{false};
    bool truncated{false};
};
struct SeenEngine {
    QString status;
    QString entry;
    std::uint64_t queue_revision{0};
};
// One engine this window reaches -- this computer's, which is
// always there, or a remote configured in Settings -- and everything the
// window keeps for it. Code that needs an engine asks for its link.
struct EngineLink {
    EngineKey key;
    // How Settings name it; empty for this computer's.
    RemoteEngineSetting setting;
    // The password it was connected with. An empty one in `setting`
    // means this computer's, which Settings may have changed since.
    QString password;
    std::unique_ptr<CatalogueSource> catalogue;
    EnginePlayback* playback{nullptr};
    LocalLibraryPanel* library{nullptr};
    // Its library as a window browses it, once one does.
    QPointer<LibraryBrowser> browser;
    // What it was last seen doing, to tell a start elsewhere.
    SeenEngine seen;
    QHash<QString, QStringList> speakers_by_list;
    // A move is being told to it.
    bool relocating{false};
    // Its last list.all, for the lists pane; empty, not known.
    std::optional<std::vector<protocol::Json>> lists;
    QString lists_error;
    // The file tools' reads, scans and writes through it, and
    // whether it does them -- asked each time it connects, off this
    // thread. Until it has said so, the tools do the work themselves.
    std::shared_ptr<engine::RemoteFileWork> file_work;
    bool does_file_work{false};
    // Its outbox (files.outbox), as it said when it connected.
    std::optional<std::string> outbox;
    // Its ratings as last heard -- answered, or told of -- by
    // hash, so a list's new rows are asked for and the rest are not
    // asked again; and the hashes asked for and not yet answered.
    LocalListModel::RatingsByHash ratings;
    std::unordered_set<std::string> ratings_asked;
};
// File work engines could neither finish nor roll back after a
// crash, as each reports it -- shown with this window's own, once.
struct EngineInterruption {
    core::StableId id;
    std::string raw_path;
    QString detail;
    bool move{false};
};

// Read engine settings and recovery reports off the UI thread.
void configureTaggerLookups(engine::RemoteFileWork& work, bool include_cleared = false);
[[nodiscard]] std::vector<EngineInterruption> interruptedFiles(const protocol::Json& answer);

// How a playback mode's button reads.
struct ModeText {
    QString text;
    QString tooltip;
    bool checked{false};
    bool oneshot{false};
};

} // namespace trackknife::bench
