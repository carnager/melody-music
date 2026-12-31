// SPDX-License-Identifier: GPL-3.0-only

#include "bench/bench_main_window.hpp"
#include "bench/animated_panel_dock.hpp"
#include "bench/bench_main_window_helpers.hpp"
#include "bench/playback_tab_widget.hpp"
#include "uicommon/local_files_mime_data.hpp"
#include "uicommon/queue_table_view.hpp"
#include "workspace/file_opening.hpp"
#include "workspace/workspace.hpp"

#include "bench/local_list_edit_bar.hpp"
#include "bench/playlist_transfer_bar.hpp"

#include "bench/local_library_panel.hpp"
#include "bench/metadata_properties_dialog.hpp"
#include "trackknife/audio/local_audition.hpp"

#include <QCloseEvent>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QItemSelectionModel>
#include <QMetaObject>
#include <QMimeData>
#include <QMouseEvent>
#include <QPointer>
#include <QScopedValueRollback>
#include <QSettings>
#include <QShowEvent>
#include <QSplitter>
#include <QTabBar>
#include <QTabWidget>
#include <QTableView>

#include <QTimer>
#include <QToolButton>

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#if defined(MELODY_THREAD_SANITIZER)
extern "C" void __tsan_acquire(void* address);
#endif

namespace trackknife::bench {

void BenchMainWindow::stopBackgroundWork() {
    if (playlist_transfer_bar_)
        playlist_transfer_bar_->stop();
    if (list_edit_bar_ != nullptr) {
        list_edit_bar_->cancel();
    }
    if (localLibrary() != nullptr) {
        localLibrary()->stop();
    }
    workspace_->work_cancellation_.request_cancellation();
    workspace_->covers_.stop();
    workspace_->opening_->finishNow();
    if (transport_timer_ != nullptr) {
        transport_timer_->stop();
    }
    // The plugin panels' runs stopped while their panels are still there:
    // one ending as the window goes would answer into a panel -- a window
    // of its own -- already deleted.
    for (auto& slot : plugin_panels_) {
        auto* run = slot->run.data();
        slot->run = nullptr;
        delete run;
    }
}

// Whatever changed the palette -- a scheme chosen, the desktop's theme
// arriving or turning dark after the window was built -- what is mixed from
// it is mixed again; the scheme's own signal alone missed the desktop's.
void BenchMainWindow::changeEvent(QEvent* event) {
    QMainWindow::changeEvent(event);
    if (event->type() == QEvent::PaletteChange) {
        styleHeader();
        if (local_replaygain_button_ != nullptr) {
            styleStatusBar();
        }
        // Icons painted here rather than taken from the theme are painted
        // again in the palette's colours: the mode buttons, and the one-shot
        // dot drawn onto them. Painted once, they kept the light palette's
        // dark strokes on the dark ground.
        if (local_album_random_action_ != nullptr) {
            paintModeIcons();
            refreshLocalPlaybackControls();
        }
        paintPanelIcons();
    }
}

void BenchMainWindow::showEvent(QShowEvent* event) {
    if (!initial_panels_restored_) {
        initial_panels_restored_ = true;
        {
            const QScopedValueRollback restore{restoring_panels_, true};
            QMainWindow::showEvent(event);
            tabOpenSidePanels();
        }
        refreshLyrics(plugin_panel_state_);
        refreshPluginPanels(plugin_panel_state_);
        QTimer::singleShot(0, this, &BenchMainWindow::tabOpenSidePanels);
        return;
    }
    QMainWindow::showEvent(event);
}

void BenchMainWindow::closeEvent(QCloseEvent* event) {
    std::vector<QPointer<MetadataPropertiesDialog>> properties_tabs;
    for (auto* properties : findChildren<MetadataPropertiesDialog*>())
        properties_tabs.emplace_back(properties);
    for (const auto& properties : properties_tabs) {
        if (properties != nullptr && !properties->close()) {
            event->ignore();
            return;
        }
    }
    stopBackgroundWork();
    workspace_->persistNow(true);
    event->accept();
}

bool BenchMainWindow::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() == QEvent::ZOrderChange && !restoring_panels_ && isVisible()) {
        if (auto* panel = dynamic_cast<AnimatedPanelDock*>(watched);
            panel != nullptr && !panel->isHidden()) {
            const auto area = dockWidgetArea(panel);
            AnimatedPanelDock* topmost = nullptr;
            for (auto* child : children()) {
                if (auto* other = dynamic_cast<AnimatedPanelDock*>(child);
                    other != nullptr && !other->isHidden() && dockWidgetArea(other) == area) {
                    topmost = other;
                }
            }
            if (topmost == panel) {
                QSettings{}.setValue(QStringLiteral("panels/active"), panel->settingsKey());
            }
        }
    }
    if (watched == sources_split_ && event->type() == QEvent::Resize) {
        placeSources();
        return false;
    }
    if (watched == up_next_button_ &&
        (event->type() == QEvent::DragEnter || event->type() == QEvent::DragMove ||
         event->type() == QEvent::Drop)) {
        auto* drop = static_cast<QDropEvent*>(event);
        // Out of a library: queued at the end, like a list's rows.
        if (const auto* files = dynamic_cast<const ui::LocalFilesMimeData*>(drop->mimeData());
            files != nullptr && files->property(library_entries_property).isValid()) {
            if (event->type() == QEvent::Drop && !enqueueLibraryDrop(*files, -1)) {
                drop->ignore();
                return true;
            }
            drop->setDropAction(Qt::CopyAction);
            drop->accept();
            return true;
        }
        auto* source = qobject_cast<QTableView*>(drop->source());
        if (!source || qobject_cast<LocalListModel*>(source->model()) == nullptr) {
            drop->ignore();
            return true;
        }
        if (event->type() == QEvent::Drop)
            enqueueUpNext(source, false);
        drop->setDropAction(Qt::CopyAction);
        drop->accept();
        return true;
    }
    // A double click on the tab bar's empty space -- in the bar or in the
    // strip of the tab widget beyond it -- makes a new list, as in a browser.
    if (tabs_ != nullptr && (watched == tabs_ || watched == tabs_->tabBar()) &&
        event->type() == QEvent::MouseButtonDblClick) {
        auto* click = static_cast<QMouseEvent*>(event);
        const auto position = watched == tabs_->tabBar()
                                  ? click->position().toPoint()
                                  : tabs_->tabBar()->mapFrom(tabs_, click->position().toPoint());
        if (click->button() == Qt::LeftButton && position.y() >= 0 &&
            position.y() < tabs_->tabBar()->height() &&
            static_cast<PlaybackTabWidget*>(tabs_)->bar().tabUnder(position) < 0) {
            // Not inside the mouse event: the name is asked in a dialog of its own.
            QMetaObject::invokeMethod(this, &BenchMainWindow::createList, Qt::QueuedConnection);
            return true;
        }
        return QMainWindow::eventFilter(watched, event);
    }
    if (tabs_ == nullptr || (watched != tabs_ && watched != tabs_->tabBar()) ||
        (event->type() != QEvent::DragEnter && event->type() != QEvent::DragMove &&
         event->type() != QEvent::Drop)) {
        return QMainWindow::eventFilter(watched, event);
    }
    auto* drop = static_cast<QDropEvent*>(event);
    const auto position = watched == tabs_->tabBar()
                              ? drop->position().toPoint()
                              : tabs_->tabBar()->mapFrom(tabs_, drop->position().toPoint());
    return handleTabTrackDrop(qobject_cast<QAbstractItemView*>(drop->source()), drop, position);
}

bool BenchMainWindow::handleTabTrackDrop(QAbstractItemView* source, QDropEvent* drop,
                                         const QPoint& position) {
    // The QTabWidget receives drops in the unused strip beyond the bar's width.
    if (position.y() < 0 || position.y() >= tabs_->tabBar()->height()) {
        drop->ignore();
        return true;
    }
    return handleTrackDropOnTab(source, drop,
                                static_cast<PlaybackTabWidget*>(tabs_)->bar().tabUnder(position));
}

bool BenchMainWindow::handleTrackDropOnTab(QAbstractItemView* source, QDropEvent* drop,
                                           const int tab_index) {
    // Files -- from a file manager, or dragged out of a library -- rather
    // than rows of another tab.
    if (qobject_cast<QTableView*>(source) == nullptr &&
        (dynamic_cast<const ui::LocalFilesMimeData*>(drop->mimeData()) != nullptr ||
         drop->mimeData()->hasUrls())) {
        return handleTabFileDrop(drop, tab_index);
    }
    auto* source_table = qobject_cast<QTableView*>(source);
    auto* source_tab = tabForView(source_table);
    auto* target = tab_index < 0 ? nullptr : qobject_cast<QTableView*>(tabs_->widget(tab_index));
    auto* target_tab = tabForView(target);
    if (!source_table || !source_table->selectionModel()) {
        drop->ignore();
        return true;
    }
    const bool dynamic = source_table->property("definition-owned").toBool() &&
                         qobject_cast<LocalListModel*>(source_table->model());
    if ((!dynamic && !source_tab) || source_table->selectionModel()->selectedRows().isEmpty() ||
        (tab_index >= 0 && (!target_tab || source_table == target))) {
        drop->ignore();
        return true;
    }
    const auto action = dynamic || drop->modifiers().testFlag(Qt::ControlModifier) ? Qt::CopyAction
                                                                                   : Qt::MoveAction;
    if (!drop->possibleActions().testFlag(action)) {
        drop->ignore();
        return true;
    }
    if (drop->type() == QEvent::Drop) {
        auto rows = ui::selectedTrackRows(*source_table);
        const auto transferred =
            target_tab == nullptr ? transferRowsToNewTab(source_table, std::move(rows),
                                                         action == Qt::MoveAction, tr("Selection"))
                                  : transferRows(source_table, std::move(rows),
                                                 document_text(target_tab->document.id),
                                                 action == Qt::MoveAction, -1);
        if (!transferred) {
            drop->ignore();
            return true;
        }
        if (target_tab != nullptr)
            tabs_->setCurrentWidget(target);
    }
    drop->setDropAction(action);
    drop->accept();
    return true;
}

bool BenchMainWindow::handleTabFileDrop(QDropEvent* drop, const int tab_index) {
    const auto* library = dynamic_cast<const ui::LocalFilesMimeData*>(drop->mimeData());
    std::vector<std::string> urls;
    if (library == nullptr) {
        urls = localFilePaths(drop->mimeData()->urls());
        if (urls.empty()) {
            drop->ignore();
            return true;
        }
    }
    if (drop->type() != QEvent::Drop) {
        drop->setDropAction(Qt::CopyAction);
        drop->accept();
        return true;
    }
    // Whose files they are: a library says; a file manager's are this
    // computer's.
    const auto files_engine = library != nullptr ? library->engine() : EngineKey::local();
    auto* view = tab_index < 0 ? nullptr : qobject_cast<QTableView*>(tabs_->widget(tab_index));
    auto* target = tabForView(view);
    if (target == nullptr) {
        // Empty space in the bar: a new tab for them, of their engine, named
        // after the folder when they are one.
        auto name = QStringLiteral("Dropped files");
        if (urls.size() == 1U) {
            name = QFileInfo{QFile::decodeName(QByteArray::fromStdString(urls.front()))}.fileName();
        } else if (library != nullptr) {
            name = QStringLiteral("Library selection");
        }
        target = workspace_->addScratchList(utf8Bytes(name), files_engine, true);
        workspace_->schedulePersist();
    }
    tabs_->setCurrentWidget(target->view);
    const auto id = QString::fromStdString(target->document.id.to_string());
    const QPointer<BenchMainWindow> window{this};
    const auto place = [window, id, files_engine](std::vector<std::string> paths) {
        if (window) {
            window->workspace_->addDroppedPaths(id, files_engine, std::move(paths));
        }
    };
    if (library != nullptr) {
        library->resolve(place);
    } else {
        place(std::move(urls));
    }
    drop->setDropAction(Qt::CopyAction);
    drop->accept();
    return true;
}

std::vector<std::string> BenchMainWindow::localFilePaths(const QList<QUrl>& urls) {
    std::vector<std::string> paths;
    for (const auto& url : urls) {
        if (url.isLocalFile()) {
            paths.push_back(QFile::encodeName(url.toLocalFile()).toStdString());
        }
    }
    return paths;
}

// A drop on a playlist goes into the tab opened from it, and is kept in the
// playlist once that is saved. One not open is opened first.
bool BenchMainWindow::dropOnPanelList(QDropEvent* drop, const EngineKey& engine,
                                      const QString& id) {
    auto* source = qobject_cast<QAbstractItemView*>(drop->source());
    if (auto* tab = workspace_->tabOfPlaylist(engine, id); tab != nullptr) {
        return handleTrackDropOnTab(source, drop, tabs_->indexOf(tab->view));
    }
    const auto* library = dynamic_cast<const ui::LocalFilesMimeData*>(drop->mimeData());
    auto* source_table = qobject_cast<QTableView*>(source);
    auto* source_tab = tabForView(source_table);
    const bool rows = source_tab != nullptr && source_table->selectionModel() != nullptr &&
                      !source_table->selectionModel()->selectedRows().isEmpty();
    std::vector<std::string> urls;
    if (!rows && library == nullptr) {
        urls = localFilePaths(drop->mimeData()->urls());
        if (urls.empty()) {
            drop->ignore();
            return false;
        }
    }
    // Rows of another list are copied: the list they go to is not in sight
    // to see them arrive, so nothing leaves the one that is.
    drop->setDropAction(Qt::CopyAction);
    drop->accept();
    if (drop->type() != QEvent::Drop) {
        return true;
    }
    const QPointer<BenchMainWindow> window{this};
    if (rows) {
        const auto selected = ui::persistentTrackSelection(*source_table);
        workspace_->openPlaylist(
            engine, id, [window, guarded = QPointer{source_table}, selected](const ListTab& tab) {
                if (window && guarded) {
                    window->transferRows(guarded, ui::currentTrackRows(selected),
                                         document_text(tab.document.id), false, -1);
                }
            });
        return true;
    }
    const auto files_engine = library != nullptr ? library->engine() : EngineKey::local();
    const auto place = [window, engine, id, files_engine](std::vector<std::string> paths) {
        if (!window) {
            return;
        }
        window->workspace_->openPlaylist(
            engine, id,
            [window, files_engine, paths = std::move(paths)](const ListTab& tab) mutable {
                if (window) {
                    window->workspace_->addDroppedPaths(document_text(tab.document.id),
                                                        files_engine, std::move(paths));
                }
            });
    };
    if (library != nullptr) {
        library->resolve(place);
    } else {
        place(std::move(urls));
    }
    return true;
}

void BenchMainWindow::dragEnterEvent(QDragEnterEvent* event) {
    if (event->mimeData()->hasUrls()) {
        event->acceptProposedAction();
    }
}

void BenchMainWindow::dropEvent(QDropEvent* event) {
    auto raw_paths = localFilePaths(event->mimeData()->urls());
    if (raw_paths.empty()) {
        return;
    }
    event->acceptProposedAction();
    workspace_->openLocalPaths(std::move(raw_paths));
}

EngineLink& BenchMainWindow::localEngine() const { return *workspace_->engines_.front(); }

EngineLink* BenchMainWindow::remoteEngine() const {
    for (const auto& engine : workspace_->engines_) {
        if (!engine->key.isLocal()) {
            return engine.get();
        }
    }
    return nullptr;
}

ui::TrackViewLayout
BenchMainWindow::defaultTrackViewLayout(const ui::TrackViewPresentation presentation) {
    return Workspace::defaultTrackViewLayout(presentation);
}

} // namespace trackknife::bench
