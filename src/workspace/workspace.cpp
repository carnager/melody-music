// SPDX-License-Identifier: GPL-3.0-only

#include "workspace/workspace.hpp"
#include "trackknife/discovery/mdns.hpp"
#include "workspace/plugin_triggers.hpp"

#include "workspace/desktop_presence.hpp"
#include "workspace/file_opening.hpp"
#include "workspace/output_choices.hpp"

#include "trackknife/core/engine_state.hpp"
#include "trackknife/core/environment.hpp"
#include "trackknife/persistence/list_types.hpp"
#include "trackknife/persistence/saved_profiles.hpp"

#include "bench/bench_main_window_helpers.hpp"
#include "bench/dynamic_playlist_service.hpp"
#include "bench/engine_list_sync.hpp"
#include "bench/remote_engines.hpp"
#include "workspace/preset_service.hpp"
#include "workspace/startup.hpp"
#include "workspace/tab_store.hpp"
#include "workspace/workspace_view.hpp"

#include <QDir>
#include <QFutureWatcher>
#include <QStandardPaths>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>

namespace trackknife::bench {
namespace {

constexpr int persist_debounce_ms = 300;

} // namespace

Workspace::Workspace(QObject* parent)
    : QObject(parent), desktop_(new DesktopPresence(*this)), triggers_(new PluginTriggers(*this)),
      opening_(new FileOpening(*this)), outputs_(std::make_unique<OutputChoices>(*this)) {
    catalogue_work_.setMaxThreadCount(1);
    // This computer's engine is always the first link, connected
    // or not; remotes follow when configured.
    engines_.push_back(std::make_unique<EngineLink>());
    engines_.front()->key = EngineKey::local();
    // Up Next's rows, as every window shows them.
    connect(&covers_, &CoverLoader::loaded, this, &Workspace::coverLoaded);
    // The playback modes and ReplayGain as they were left, whichever window.
    loadLocalPlaybackModes();
}

Workspace::~Workspace() {
    // The connections before the catalogues they were made from: one waits
    // for its work in hand, which may revive its engine through them.
    for (const auto& engine : engines_) {
        delete engine->playback;
        engine->playback = nullptr;
    }
}

void Workspace::start() {
    isolateTestEngineState();
    connectLocalEngine();
    persistence_timer_ = new QTimer(this);
    persistence_timer_->setSingleShot(true);
    persistence_timer_->setInterval(persist_debounce_ms);
    connect(persistence_timer_, &QTimer::timeout, this, [this] {
        persistNow(false);
        refreshNewRatings();
    });
    tab_store_ = std::make_unique<TabStore>();
    // The window keeps its tabs itself (TabStore).
    preset_service_ =
        new PresetService(core::presets_database_path(), this, [this](const QString& error) {
            if (!error.isEmpty()) {
                view_->showMessage(QStringLiteral("List restore failed: %1").arg(error), 5'000);
            }
            restoreFromTabStore();
        });
}

void Workspace::restoreFromTabStore() {
    tab_store_->partFromPlaylists();
    auto state = TabStore::loadState();
    restored_track_view_layouts_.clear();
    for (const auto& tab : state.tabs) {
        list_sync_->restoreRevision(tab.id, tab.revision);
        if (!tab.layout.isEmpty()) {
            restored_track_view_layouts_.insert(
                QStringLiteral("local:%1").arg(QString::fromStdString(tab.id.to_string())),
                tab.layout);
        }
    }
    restored_active_ = state.active;
    auto* preparing = new QFutureWatcher<std::vector<PreparedList>>(this);
    connect(preparing, &QFutureWatcherBase::finished, this, [this, preparing] {
        preparing->deleteLater();
        restoreLists(preparing->future().takeResult());
        // A damaged cache might hold edits the engine has not yet seen.
        if (const auto unreadable = tab_store_->takeUnreadable(); !unreadable.empty()) {
            view_->showMessage(
                QStringLiteral("%1 tab(s) could not be read and open empty; the files are kept "
                               "as %2")
                    .arg(unreadable.size())
                    .arg(QStringList{unreadable.begin(), unreadable.end()}.join(
                        QStringLiteral(", "))),
                0);
        }
        restoredWorkspace({});
    });
    preparing->setFuture(
        QtConcurrent::run([store = tab_store_.get(), tabs = std::move(state.tabs)] {
            std::vector<persistence::ListDocument> documents;
            documents.reserve(tabs.size());
            for (const auto& tab : tabs) {
                auto cached = store->readRows(tab.id);
                // A missing cache opens clean until the engine answers.
                // Treating it as a local edit could erase the playlist.
                auto document = cached.value_or(persistence::ListDocument{.id = tab.id,
                                                                          .name = tab.name,
                                                                          .pinned = false,
                                                                          .dirty = false,
                                                                          .items = {},
                                                                          .engine = {}});
                // The window's own say: which engine, and how it is shown.
                document.engine = tab.engine;
                document.pinned = tab.pinned;
                document.dirty = cached.has_value() && tab.dirty;
                document.playlist = tab.playlist;
                document.playlist_revision = tab.playlist_revision;
                document.modified = tab.modified;
                document.borrowed = tab.borrowed;
                documents.push_back(std::move(document));
            }
            return prepareLists(std::move(documents));
        }));
}

void Workspace::restoredWorkspace(const QString& error) {
    // Empty until the engine says what waits: Up Next is the engine's.
    view_->refreshUpNext();
    // After the lists, because the entry the engine names is looked for in
    // them before a tab is invented for it.
    reattachToEngine();
    // The remote engines too, after the lists for the same reason
    // -- their tabs may already be among them.
    for (const auto& setting : loadRemoteEngines()) {
        connectRemoteEngine(setting);
    }
    // Nothing was open: the library's list, not this computer's.
    if (!restored_active_) {
        view_->showList(*engineTab(*link(libraryKey())));
    }
    if (!pending_open_paths_.empty()) {
        openLocalPaths(std::exchange(pending_open_paths_, {}));
    }
    view_->workspaceRestored(error.isEmpty());
}

EngineLink* Workspace::link(const EngineKey& key) const {
    const auto found = std::ranges::find(engines_, key, [](const auto& each) { return each->key; });
    return found != engines_.end() ? found->get() : nullptr;
}

EnginePlayback* Workspace::playbackOf(const EngineKey& key) const {
    const auto* engine = link(key);
    return engine != nullptr ? engine->playback : nullptr;
}

CatalogueSource* Workspace::catalogueOf(const EngineKey& key) const {
    const auto* engine = link(key);
    return engine != nullptr ? engine->catalogue.get() : nullptr;
}

ListTab* Workspace::tabForDocument(const core::StableId& document_id) {
    if (document_id.is_nil()) {
        return nullptr;
    }
    return tabForDocument(QString::fromStdString(document_id.to_string()));
}

ListTab* Workspace::tabForDocument(const QString& document_id) {
    for (const auto& tab : list_tabs_) {
        if (QString::fromStdString(tab->document.id.to_string()) == document_id) {
            return tab.get();
        }
    }
    if (detached_playback_ &&
        QString::fromStdString(detached_playback_->document.id.to_string()) == document_id) {
        return &*detached_playback_;
    }
    return nullptr;
}

void Workspace::schedulePersist() {
    if (persistence_timer_ != nullptr) {
        persistence_timer_->start();
    }
}

} // namespace trackknife::bench
