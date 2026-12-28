// SPDX-License-Identifier: GPL-3.0-only

// The remote engines beside this computer's, as this window shows
// them. The workspace connects them and follows them; here each one's
// library sits beside this computer's in the source switch.

#include "bench/bench_main_window.hpp"
#include "bench/bench_main_window_helpers.hpp"
#include "bench/catalogue_source.hpp"
#include "bench/dynamic_playlist_dialog.hpp"
#include "bench/engine_list_sync.hpp"
#include "bench/engine_playback.hpp"
#include "bench/local_library_panel.hpp"
#include "bench/remote_engines.hpp"
#include "bench/search_dialog.hpp"
#include "bench/settings_dialog.hpp"
#include "uicommon/queue_table_view.hpp"
#include "workspace/workspace.hpp"

#include <QComboBox>
#include <QSettings>
#include <QStackedWidget>
#include <QStatusBar>
#include <QTabBar>
#include <QTableView>

namespace trackknife::bench {

// An engine elsewhere took the id it gave. Its library and its
// source tab follow; with its lists, so do their views, and dialogs that
// offer the libraries by key are made again when next opened.
void BenchMainWindow::engineRekeyed(EngineLink& engine, const EngineKey& from,
                                    const bool lists_follow) {
    const auto to = engine.key;
    if (engine.library != nullptr) {
        engine.library->setEngine(to);
    }
    for (int index = 0; local_source_tabs_ != nullptr && index < local_source_tabs_->count();
         ++index) {
        if (local_source_tabs_->tabData(index).toString() == from.text()) {
            local_source_tabs_->setTabData(index, to.text());
        }
    }
    if (!lists_follow) {
        return;
    }
    for (auto& tab : workspace_->list_tabs_) {
        if (EngineKey::of(tab->document) == to) {
            markViewEngine(tab->view, to);
        }
    }
    if (auto* dialog = findChild<DynamicPlaylistDialog*>()) {
        dialog->close();
    }
    if (search_dialog_ != nullptr) {
        search_dialog_->close();
    }
}

LocalLibraryPanel* BenchMainWindow::libraryOf(const EngineKey& key) const {
    const auto* engine = workspace_->link(key);
    return engine != nullptr ? engine->library : nullptr;
}

void BenchMainWindow::enginesSynced() {
    keepTabGroupsTogether();
    refreshListsPanel();
}

// An engine elsewhere let go of: dialogs that offer the libraries by engine
// are made again when next opened, and its source tab and library go.
void BenchMainWindow::engineRemoving(EngineLink& engine) {
    if (auto* dialog = findChild<DynamicPlaylistDialog*>()) {
        dialog->close();
    }
    if (search_dialog_ != nullptr) {
        search_dialog_->close();
    }
    for (int index = 0; local_source_tabs_ != nullptr && index < local_source_tabs_->count();
         ++index) {
        if (local_source_tabs_->tabData(index).toString() == engine.key.text()) {
            local_source_tabs_->removeTab(index);
            if (index < playlists_tab_) {
                --playlists_tab_;
            }
            break;
        }
    }
    if (engine.library != nullptr) {
        disconnect(engine.library, nullptr, this, nullptr);
        source_stack_->removeWidget(engine.library);
        delete engine.library;
        engine.library = nullptr;
    }
}

void BenchMainWindow::engineRemoved() {
    selectPreferredSource();
    refreshActiveContext();
}

void BenchMainWindow::refreshTabsOf(const EngineKey& engine) {
    for (auto& tab : workspace_->list_tabs_) {
        if (EngineKey::of(tab->document) == engine) {
            refreshTabChrome(*tab);
            refreshEmptyMessage(*tab);
        }
    }
}

// Connected, the remote says what it is called: the library tab's tooltip
// names it rather than its address, and so do its lists.
void BenchMainWindow::engineAttached(EngineLink& engine) {
    for (int index = 0; local_source_tabs_ != nullptr && index < local_source_tabs_->count();
         ++index) {
        if (local_source_tabs_->tabData(index).toString() == engine.key.text()) {
            local_source_tabs_->setTabToolTip(
                index, QStringLiteral("The library on %1 · %2")
                           .arg(engine.catalogue->name(), engine.catalogue->describe()));
        }
    }
    refreshTabsOf(engine.key);
    // Its place among the engines, and its name, are known now.
    keepTabGroupsTogether();
}

// An engine elsewhere connected: its library beside this computer's.
void BenchMainWindow::engineConnected(EngineLink& engine) {
    auto* link = &engine;
    link->library = new LocalLibraryPanel(*link->catalogue, link->key, source_stack_);
    // Its Folders…: Settings › Engines, which shows the music folders of
    // the engine holding the library -- the one whose library has a tab.
    connect(link->library, &LocalLibraryPanel::manageFoldersRequested, this,
            [this] { static_cast<void>(showSettingsDialog(SettingsDialog::Page::engine)); });
    // The first engine elsewhere is after this computer's.
    const auto position = workspace_->engines_.size() - 1;
    link->library->setObjectName(position == 1
                                     ? QStringLiteral("bench-remote-library")
                                     : QStringLiteral("bench-remote-library-%1").arg(position));
    source_stack_->addWidget(link->library);
    workspace_->attachLibrary(&link->library->browser());
    workspace_->refreshRatings();
    // The library -- the only one with a tab -- named short, so
    // the sidebar shows it whole; the engine holding it, said on it.
    // Before Playlists, which stays last.
    const auto index = local_source_tabs_->insertTab(playlists_tab_, QStringLiteral("Library"));
    ++playlists_tab_;
    // The engine's key, which the tab is found and followed by.
    local_source_tabs_->setTabData(index, link->key.text());
    local_source_tabs_->setTabToolTip(
        index, QStringLiteral("The library on %1 · %2")
                   .arg(link->catalogue->name(), link->catalogue->describe()));
    // Its tabs may have been there before it, without its name.
    refreshTabsOf(link->key);
    // Now that there is a remote to show instead, or it was the one chosen.
    applyLocalLibraryVisibility();
    selectPreferredSource();

    link->library->setListTargets([this, link] { return workspace_->listTargets(link->key); });
    addLibraryPluginActions(link->library, link->key);
}

} // namespace trackknife::bench
