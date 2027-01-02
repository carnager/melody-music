// SPDX-License-Identifier: GPL-3.0-only

#include "bench/bench_main_window.hpp"
#include "bench/dialog_helpers.hpp"
#include "bench/engine_list_sync.hpp"
#include "bench/local_library_panel.hpp"
#include "bench/local_list_edit_bar.hpp"
#include "bench/playback_tab_widget.hpp"
#include "bench/search_dialog.hpp"
#include "bench/settings_dialog.hpp"
#include "bench/track_list_find_bar.hpp"
#include "bench/up_next_panel.hpp"
#include "uicommon/debug_log.hpp"
#include "uicommon/local_files_mime_data.hpp"
#include "workspace/file_opening.hpp"
#include "workspace/open_list_session.hpp"
#include "workspace/sources.hpp"
#include "workspace/startup.hpp"
#include "workspace/workspace.hpp"

#include "bench/bench_main_window_helpers.hpp"
#include "bench/dynamic_playlist_dialog.hpp"
#include "bench/lists_panel.hpp"
#include "bench/metadata_properties_dialog.hpp"
#include "trackknife/metadata/flac_mapping.hpp"
#include "uicommon/queue_item_delegate.hpp"
#include "uicommon/queue_table_view.hpp"
#include "uicommon/rating_stars.hpp"
#include "uicommon/track_row_roles.hpp"
#include "uicommon/track_view_layout.hpp"

#include <QAbstractItemView>
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QHeaderView>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTabBar>
#include <QTabWidget>
#include <QTableView>
#include <QTimer>
#include <QToolButton>
#include <QTreeView>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <cstddef>
#include <filesystem>
#include <map>
#include <ranges>
#include <set>
#include <string_view>
#include <utility>
#include <vector>

namespace trackknife::bench {
void BenchMainWindow::initializePersistence() {
    workspace_->start();
    connect(workspace_->list_sync_, &EngineListSync::conflicted, this,
            &BenchMainWindow::settleListConflict);
    connect(workspace_->list_sync_, &EngineListSync::removedElsewhere, this,
            [this](const QString& id) {
                if (auto* tab = workspace_->tabForDocument(id); tab != nullptr) {
                    // A concurrent delete must not take unsent local work with it.
                    if (tab->document.dirty) {
                        workspace_->duplicateList(*tab);
                        statusBar()->showMessage(
                            tr("Playlist deleted elsewhere. Your edits are in a copy."), 8'000);
                    }
                    tab->document.dirty = false;
                    tab->document.pinned = false;
                    closeTabAt(tabs_->indexOf(tab->view));
                }
            });
}

int BenchMainWindow::currentRow(const ListTab& tab) {
    return tab.view != nullptr && tab.view->currentIndex().isValid()
               ? tab.view->currentIndex().row()
               : -1;
}

void BenchMainWindow::workspaceRestored(const bool restored) {
    applyLocalLibraryVisibility();
    if (restored) {
        localEngine().library =
            new LocalLibraryPanel(*localCatalogue(), EngineKey::local(), source_stack_);
        connect(localLibrary(), &LocalLibraryPanel::manageFoldersRequested, this,
                [this] { showSettingsDialog(SettingsDialog::Page::engine); });
        source_stack_->addWidget(localLibrary());
        workspace_->attachLibrary(&localLibrary()->browser());
        // An engine not answering when the window opened -- the network not
        // up yet, or the engine restarting for an update -- is asked again
        // when it connects, without a Refresh, which would scan.
        if (localPlayback() != nullptr) {
            connect(localPlayback(), &EnginePlayback::connected, &localLibrary()->browser(),
                    &LibraryBrowser::engineConnected);
        }
        // "Add to list": this computer's lists, in tab order.
        localLibrary()->setListTargets(
            [this] { return workspace_->listTargets(EngineKey::local()); });
        addLibraryPluginActions(localLibrary(), EngineKey::local());
        // Restored rows carry their identity hashes; load stored values
        // once the rating store is reachable.
        workspace_->refreshRatings();
        refreshActiveContext();
    }
}

void BenchMainWindow::backupWorkspace() {
    if (workspace_->preset_service_ == nullptr) {
        return;
    }
    auto* dialog = new QFileDialog(this, tr("Back up Melody workspace"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setAcceptMode(QFileDialog::AcceptSave);
    dialog->setFileMode(QFileDialog::AnyFile);
    dialog->setDefaultSuffix(QStringLiteral("sqlite"));
    dialog->setNameFilter(tr("Melody workspace backup (*.sqlite)"));
    dialog->setOption(QFileDialog::DontConfirmOverwrite);
    dialog->selectFile(QStringLiteral("melody-workspace.sqlite"));
    connect(dialog, &QFileDialog::fileSelected, this,
            [this](const QString& path) { workspace_->backupWorkspace(path); });
    dialog->open();
}

void BenchMainWindow::scheduleWorkspaceRestore() {
    const auto path =
        QFileDialog::getOpenFileName(this, tr("Restore Melody workspace"), {},
                                     tr("Melody workspace backup (*.sqlite);;All files (*)"));
    if (!path.isEmpty()) {
        chooseWorkspaceRestore(path);
    }
}

void BenchMainWindow::chooseWorkspaceRestore(const QString& path) {
    const auto found = workspaceBackupParts(path);
    auto* dialog = new QDialog(this);
    dialog->setObjectName(QStringLiteral("bench-restore-workspace"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("Restore workspace"));
    auto* layout = new QVBoxLayout(dialog);
    auto* from = new QLabel(tr("From %1").arg(QDir::toNativeSeparators(path)), dialog);
    from->setWordWrap(true);
    layout->addWidget(from);
    const auto addPart = [&](const QString& name, const QString& text, const QString& holds,
                             bool there) {
        auto* box = new QCheckBox(text, dialog);
        box->setObjectName(name);
        box->setChecked(there);
        box->setEnabled(there);
        layout->addWidget(box);
        auto* detail = new QLabel(there ? holds : tr("Not in this backup"), dialog);
        detail->setWordWrap(true);
        detail->setEnabled(false);
        detail->setContentsMargins(24, 0, 0, 6);
        layout->addWidget(detail);
        return box;
    };
    auto* presets =
        addPart(QStringLiteral("restore-presets"), tr("Presets and tagging scripts"),
                tr("Tagging scripts, naming layouts, encoder and view presets"), found.presets);
    auto* settings =
        addPart(QStringLiteral("restore-settings"), tr("Settings"),
                tr("Everything set in Settings, the window and its panels"), found.settings);
    auto* tabs = addPart(QStringLiteral("restore-tabs"), tr("Open tabs"),
                         tr("Which tabs are open, and what is in them"), found.tabs);
    auto* note = new QLabel(tr("Melody closes now and restores at its next start. What is "
                               "replaced is kept beside it. The engine's library, lists and "
                               "history are not touched."),
                            dialog);
    note->setWordWrap(true);
    layout->addWidget(note);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, dialog);
    auto* restore =
        buttons->addButton(tr("Close Melody and restore"), QDialogButtonBox::AcceptRole);
    restore->setObjectName(QStringLiteral("restore-apply"));
    layout->addWidget(buttons);
    const auto anyChosen = [presets, settings, tabs] {
        return presets->isChecked() || settings->isChecked() || tabs->isChecked();
    };
    for (auto* box : {presets, settings, tabs}) {
        connect(box, &QCheckBox::toggled, restore,
                [restore, anyChosen] { restore->setEnabled(anyChosen()); });
    }
    restore->setEnabled(anyChosen());
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, dialog,
            [this, dialog, path, presets, settings, tabs] {
                trackknife::bench::scheduleWorkspaceRestore({.from = path,
                                                             .presets = presets->isChecked(),
                                                             .settings = settings->isChecked(),
                                                             .tabs = tabs->isChecked()});
                dialog->accept();
                close();
            });
    dialog->open();
}

int BenchMainWindow::engineRank(const QWidget* view) const {
    // The library's tabs first -- the usual ones -- then the
    // others' in the order the engines are, this computer's among them.
    const auto engine = engineOfView(view);
    if (workspace_->holdsLibrary(engine)) {
        return 0;
    }
    for (std::size_t index = 0; index < workspace_->engines_.size(); ++index) {
        if (workspace_->engines_[index]->key == engine) {
            return static_cast<int>(index) + 1;
        }
    }
    return static_cast<int>(workspace_->engines_.size()) + 1;
}

void BenchMainWindow::keepTabGroupsTogether() {
    if (regrouping_tabs_) {
        return;
    }
    regrouping_tabs_ = true;
    // Each engine's tabs together -- the library's
    // first -- and within each group as they were left.
    int next = 0;
    for (int rank = 0; rank <= static_cast<int>(workspace_->engines_.size()) + 1; ++rank) {
        for (int index = next; index < tabs_->count(); ++index) {
            if (engineRank(tabs_->widget(index)) == rank) {
                if (index != next) {
                    tabs_->tabBar()->moveTab(index, next);
                }
                ++next;
            }
        }
    }
    regrouping_tabs_ = false;
    static_cast<PlaybackTabWidget*>(tabs_)->regroup();
}

void BenchMainWindow::showOpenListDialog() {
    if (auto* existing = findChild<QDialog*>(QStringLiteral("bench-open-list"))) {
        existing->raise();
        existing->activateWindow();
        return;
    }
    auto* dialog = new QDialog(this);
    dialog->setObjectName(QStringLiteral("bench-open-list"));
    dialog->setWindowTitle(QStringLiteral("Open list"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    auto* session = new OpenListSession(*workspace_, dialog);
    auto* layout = new QVBoxLayout(dialog);
    auto* tree = new QTreeWidget(dialog);
    tree->setObjectName(QStringLiteral("bench-open-list-tree"));
    tree->setHeaderLabels({QStringLiteral("List"), QStringLiteral("Tracks")});
    tree->setRootIsDecorated(true);
    tree->header()->setStretchLastSection(false);
    tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    layout->addWidget(tree);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Open | QDialogButtonBox::Cancel, dialog);
    layout->addWidget(buttons);
    dialog->resize(480, 420);
    const auto open = [tree, session] {
        auto* item = tree->currentItem();
        if (item == nullptr || item->parent() == nullptr) {
            return;
        }
        session->open(tree->indexOfTopLevelItem(item->parent()),
                      item->parent()->indexOfChild(item));
    };
    connect(buttons, &QDialogButtonBox::accepted, dialog, open);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(tree, &QTreeWidget::itemActivated, dialog, open);
    connect(session, &OpenListSession::opened, dialog, &QDialog::accept);
    const auto fill = [tree, session] {
        tree->clear();
        for (const auto& group : session->groups()) {
            auto* parent = new QTreeWidgetItem(tree, {group.name});
            parent->setFlags(Qt::ItemIsEnabled);
            for (const auto& list : group.lists) {
                new QTreeWidgetItem(parent, {list.label, QString::number(list.tracks)});
            }
            if (!group.note.isEmpty()) {
                auto* none = new QTreeWidgetItem(parent, {group.note});
                none->setFlags(Qt::NoItemFlags);
            }
            parent->setExpanded(true);
        }
    };
    connect(session, &OpenListSession::changed, dialog, fill);
    fill();
    dialog->open();
}

void BenchMainWindow::settleListConflict(const QString& id) {
    auto* tab = workspace_->tabForDocument(id);
    if (tab == nullptr || workspace_->list_sync_ == nullptr) {
        return;
    }
    auto* question = new QMessageBox(
        QMessageBox::Question, QStringLiteral("List changed elsewhere"),
        QStringLiteral(
            "Someone else edited “%1” while you were working. Which version do you want to keep?")
            .arg(displayText(tab->document.name)),
        QMessageBox::NoButton, this);
    question->setObjectName(QStringLiteral("bench-list-conflict"));
    question->setAttribute(Qt::WA_DeleteOnClose);
    question->setOption(QMessageBox::Option::DontUseNativeDialog);
    auto* theirs = question->addButton(QStringLiteral("Reload theirs"), QMessageBox::RejectRole);
    theirs->setObjectName(QStringLiteral("bench-list-conflict-theirs"));
    auto* mine = question->addButton(QStringLiteral("Keep mine"), QMessageBox::AcceptRole);
    mine->setObjectName(QStringLiteral("bench-list-conflict-mine"));
    auto* copy =
        question->addButton(QStringLiteral("Save mine as a copy"), QMessageBox::ActionRole);
    copy->setObjectName(QStringLiteral("bench-list-conflict-copy"));
    question->setDefaultButton(copy);
    connect(question, &QMessageBox::buttonClicked, this,
            [this, id, theirs, mine](QAbstractButton* clicked) {
                auto* conflicting = workspace_->tabForDocument(id);
                if (conflicting == nullptr || workspace_->list_sync_ == nullptr) {
                    return;
                }
                if (clicked == mine) {
                    workspace_->list_sync_->keepMine(id);
                    return;
                }
                if (clicked != theirs) {
                    // Mine as a list of its own, beside theirs.
                    auto copied = conflicting->document;
                    copied.id = core::StableId::random();
                    copied.name = utf8Bytes(
                        QStringLiteral("%1 (mine)").arg(displayText(conflicting->document.name)));
                    copied.playlist = {};
                    copied.borrowed = false;
                    copied.dirty = true;
                    copied.pinned = false;
                    copied.items.clear();
                    auto* mine_tab = workspace_->addList(std::move(copied), false);
                    auto rows = conflicting->model->rows();
                    for (auto& row : rows) {
                        row.entry_id = core::StableId::random();
                    }
                    mine_tab->model->replaceRows(std::move(rows));
                    workspace_->syncArtwork(*mine_tab);
                    workspace_->schedulePersist();
                }
                workspace_->list_sync_->takeTheirs(id);
            });
    question->open();
}

void BenchMainWindow::listAdded(ListTab& added, const bool select) {
    const auto id = QString::fromStdString(added.document.id.to_string());
    auto* model = added.model;
    const auto& document = added.document;

    auto* view = new ui::QueueTableView(tabs_);
    view->setObjectName(QStringLiteral("bench-list-%1").arg(id.left(8)));
    markViewEngine(view, EngineKey::of(document));
    view->setEmptyMessage(workspace_->emptyListTitle(EngineKey::of(document)),
                          workspace_->emptyListHint(EngineKey::of(document)));
    if (!added.notice.isEmpty()) {
        view->setEmptyMessage(added.notice, {});
    }
    view->setModel(model);
    connect(
        model, &LocalListModel::historyRowsRestored, view, [view, model](const QList<int>& rows) {
            QItemSelection selection;
            for (const auto row : rows)
                selection.select(model->index(row, 0), model->index(row, model->columnCount() - 1));
            view->selectionModel()->select(selection, QItemSelectionModel::ClearAndSelect);
            if (!rows.empty())
                view->selectionModel()->setCurrentIndex(model->index(rows.front(), 0),
                                                        QItemSelectionModel::NoUpdate);
        });
    const auto rows_changed = [this] {
        refreshListHistoryActions();
        refreshSelectionStatus();
    };
    connect(model, &QAbstractItemModel::rowsInserted, this, rows_changed);
    connect(model, &QAbstractItemModel::rowsRemoved, this, rows_changed);
    connect(model, &QAbstractItemModel::modelReset, this, rows_changed);
    view->addAction(undo_list_action_);
    view->addAction(redo_list_action_);
    connect(model, &LocalListModel::historyChanged, this,
            &BenchMainWindow::refreshListHistoryActions);
    connect(model, &LocalListModel::historyDiscarded, this,
            [this](const QString& reason) { statusBar()->showMessage(reason, 5'000); });
    connect(view->selectionModel(), &QItemSelectionModel::selectionChanged, this,
            [this] { refreshSelectionStatus(); });
    connect(model, &QAbstractItemModel::dataChanged, this, [this](const QModelIndex& first) {
        if (first.column() < local_play_count_column)
            refreshSelectionStatus();
    });
    view->setAlternatingRowColors(true);
    view->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    view->verticalHeader()->setDefaultSectionSize(22);
    view->verticalHeader()->setMinimumSectionSize(18);
    view->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    view->horizontalHeader()->setSectionsMovable(true);
    view->horizontalHeader()->setHighlightSections(false);
    view->horizontalHeader()->setStretchLastSection(false);
    view->horizontalHeader()->setMinimumSectionSize(24);
    view->horizontalHeader()->setMaximumSectionSize(4'096);
    view->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    view->horizontalHeader()->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(view->horizontalHeader(), &QWidget::customContextMenuRequested, this,
            [this, view](const QPoint& position) { showTrackViewHeaderMenu(view, position); });
    view->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(view, &QWidget::customContextMenuRequested, this,
            [this, view](const QPoint& position) { showTrackContextMenu(view, position); });
    view->setDragEnabled(true);
    view->setAcceptDrops(true);
    view->setDropIndicatorShown(true);
    view->setDragDropOverwriteMode(false);
    view->setDragDropMode(QAbstractItemView::DragDrop);
    view->setDefaultDropAction(Qt::MoveAction);
    const auto play = [this, id](const QModelIndex& index) {
        if (auto* tab = workspace_->tabForDocument(id); tab && index.isValid()) {
            workspace_->playRow(*tab, index.row());
        }
    };
    view->setActivateCallback(play);
    connect(view, &QTableView::doubleClicked, this, play);
    view->setReorderCallback([this, view](const int insertion_row) {
        if (auto* tab = tabForView(view)) {
            tab->model->reorderRows(ui::selectedTrackRows(*view), insertion_row);
            workspace_->markTabDirty(*tab);
        }
    });
    view->setExternalDropCallback([this, id](QAbstractItemView* source, const int insertion_row,
                                             const Qt::DropAction action) {
        auto* table = qobject_cast<QTableView*>(source);
        return table && transferRows(table, ui::selectedTrackRows(*table), id,
                                     action == Qt::MoveAction, insertion_row);
    });
    view->setLocalFilesDropCallback(
        [this, id, model](const ui::LocalFilesMimeData& files, int insertion_row) {
            if (workspace_->opening_->running() || !workspace_->tabForDocument(id)) {
                return false;
            }
            // Keep the insertion point while the library resolves the selection.
            const QPersistentModelIndex anchor{model->index(insertion_row, 0)};
            files.resolve([owner = QPointer{workspace_.get()}, id, insertion_row, anchor,
                           anchored = anchor.isValid(),
                           engine = files.engine()](std::vector<std::string> paths) {
                if (owner && (!anchored || anchor.isValid())) {
                    owner->addDroppedPaths(id, engine, std::move(paths),
                                           anchored ? anchor.row() : insertion_row);
                }
            });
            return true;
        });
    view->setLocalUrlDropCallback([this, id](const QList<QUrl>& urls, const int insertion_row) {
        auto paths = localFilePaths(urls);
        if (paths.empty() || workspace_->opening_->running() || !workspace_->tabForDocument(id)) {
            return false;
        }
        workspace_->addDroppedPaths(id, EngineKey::local(), std::move(paths), insertion_row);
        return true;
    });

    // At the end of its engine's group.
    int insert_at = tabs_->count();
    const auto rank = engineRank(view);
    for (int other = 0; other < tabs_->count(); ++other) {
        if (engineRank(tabs_->widget(other)) > rank) {
            insert_at = other;
            break;
        }
    }
    const auto index = tabs_->insertTab(insert_at, view, displayText(document.name));
    added.view = view;
    auto* raw_tab = &added;
    const auto layout = workspace_->restoredTrackViewLayout(*raw_tab);
    applyTrackViewLayout(*raw_tab, layout);
    connect(view->horizontalHeader(), &QHeaderView::sectionMoved, this,
            [this, id](const int, const int, const int) {
                if (applying_track_view_layout_) {
                    return;
                }
                auto* moved_tab = workspace_->tabForDocument(id);
                if (moved_tab == nullptr) {
                    return;
                }
                arrangeTab(*moved_tab, captureTrackViewLayout(*moved_tab));
            });
    connect(view->horizontalHeader(), &QHeaderView::sectionResized, this,
            [this, id](const int, const int, const int) {
                if (applying_track_view_layout_) {
                    return;
                }
                auto* resized_tab = workspace_->tabForDocument(id);
                if (resized_tab == nullptr) {
                    return;
                }
                resized_tab->view_layout = captureTrackViewLayout(*resized_tab);
                resized_tab->view_layout_persistence_protected = false;
                resized_tab->preserved_view_layout.clear();
                workspace_->schedulePersist();
            });
    // A group folded or unfolded is kept with the tab.
    static_cast<ui::QueueTableView*>(view)->setCollapseCallback([this, id] {
        if (auto* folded_tab = workspace_->tabForDocument(id)) {
            folded_tab->view_layout = captureTrackViewLayout(*folded_tab);
            folded_tab->view_layout_persistence_protected = false;
            folded_tab->preserved_view_layout.clear();
            workspace_->schedulePersist();
        }
    });
    // A column's header sorts the list by it; an expression
    // grouping's groups, once known, are drawn.
    view->horizontalHeader()->setSectionsClickable(true);
    connect(view->horizontalHeader(), &QHeaderView::sectionClicked, this,
            [this, view](const int logical) { sortListByColumn(view, logical); });
    // A view reading listening history has it fetched from the
    // list's engine.
    connect(raw_tab->model, &LocalListModel::factsWanted, this, [this, id] {
        if (auto* wanting = workspace_->tabForDocument(id)) {
            workspace_->loadListFacts(*wanting);
        }
    });
    connect(raw_tab->model, &LocalListModel::expressionGroupsChanged, this, [this, id] {
        // Not while a view is being applied: it is what said so.
        if (applying_track_view_layout_) {
            return;
        }
        if (auto* grouped_tab = workspace_->tabForDocument(id)) {
            applyTrackViewLayout(*grouped_tab, grouped_tab->view_layout);
        }
    });
    refreshTabChrome(*raw_tab);
    if (select) {
        tabs_->setCurrentIndex(index);
        view->setFocus(Qt::ShortcutFocusReason);
    }
    refreshTabActions();
    refreshSelectionStatus();
}

void BenchMainWindow::openSearchDialog() {
    // The library, on the engine holding it, whichever tab it is
    // opened from. One open on a library since moved is made anew.
    const auto library = workspace_->libraryKey();
    const auto* catalogues = workspace_->catalogueOf(library);
    if (catalogues == nullptr) {
        showMessage(QStringLiteral("The library's engine is not connected"), 4'000);
        return;
    }
    if (search_dialog_ != nullptr && search_dialog_->libraryEngine() != library) {
        search_dialog_->close();
        search_dialog_ = nullptr;
    }
    if (search_dialog_ != nullptr) {
        search_dialog_->show();
        search_dialog_->raise();
        search_dialog_->activateWindow();
        search_dialog_->focusInput();
        return;
    }
    // Database scope reads the library; tab scope snapshots the
    // current tab's rows, which their engine filled.
    search_dialog_ = new SearchDialog(
        *catalogues, *workspace_->preset_service_, library,
        [this]() -> std::optional<SearchDialog::TabSnapshot> {
            auto* tab = currentListTab();
            if (tab == nullptr) {
                return std::nullopt;
            }
            const auto engine = EngineKey::of(tab->document);
            auto* source = workspace_->catalogueOf(engine);
            return SearchDialog::TabSnapshot{.title = QString::fromUtf8(tab->document.name),
                                             .rows = tab->model->rows(),
                                             .engine = engine,
                                             .catalogue = source != nullptr ? source->openDeferred()
                                                                            : nullptr};
        },
        this);
    search_dialog_->setAttribute(Qt::WA_DeleteOnClose);
    const auto watch_tab = [this, dialog = search_dialog_] {
        if (!dialog)
            return;
        auto* view = qobject_cast<QTableView*>(tabs_->currentWidget());
        dialog->watchCurrentModel(view ? view->model() : nullptr);
    };
    connect(tabs_, &QTabWidget::currentChanged, search_dialog_, watch_tab);
    watch_tab();
    connect(search_dialog_, &SearchDialog::rowsRequested, this,
            [this](const QString& name, std::vector<LocalTrackRow> rows,
                   const LocalLibraryAction action, const EngineKey& engine,
                   const QString& list_view) {
                workspace_->placeFoundRows(name, std::move(rows), action, engine, list_view);
            });
    search_dialog_->show();
    search_dialog_->focusInput();
}

ListTab* BenchMainWindow::currentList() { return currentListTab(); }

void BenchMainWindow::removeListView(ListTab& tab) {
    tabs_->removeTab(tabs_->indexOf(tab.view));
    tab.view->deleteLater();
}

void BenchMainWindow::showList(ListTab& tab) {
    if (tab.view != nullptr) {
        tabs_->setCurrentWidget(tab.view);
    }
}

std::vector<ListTab*> BenchMainWindow::listsInOrder() {
    QHash<QWidget*, ListTab*> by_view;
    for (const auto& tab : workspace_->list_tabs_) {
        by_view.insert(tab->view, tab.get());
    }
    std::vector<ListTab*> lists;
    for (int index = 0; index < tabs_->count(); ++index) {
        if (auto* tab = by_view.value(tabs_->widget(index))) {
            lists.push_back(tab);
        }
    }
    return lists;
}

QObject* BenchMainWindow::modelParent() { return tabs_; }

ListTab* BenchMainWindow::tabForView(const QTableView* view) const {
    if (view) {
        for (const auto& tab : workspace_->list_tabs_) {
            if (tab->view == view) {
                return tab.get();
            }
        }
    }
    return nullptr;
}

ListTab* BenchMainWindow::currentListTab() {
    return tabForView(qobject_cast<QTableView*>(tabs_->currentWidget()));
}

void BenchMainWindow::refreshActiveContext() {
    if (source_stack_ != nullptr && local_source_tabs_ != nullptr) {
        const auto index = local_source_tabs_->currentIndex();
        // A sidebar tab of another engine's library carries that engine's key.
        const auto shown = local_source_tabs_->tabData(index).toString();
        auto* other_library = shown.isEmpty() ? nullptr : libraryOf(EngineKey::fromText(shown));
        auto* source = other_library != nullptr  ? static_cast<QWidget*>(other_library)
                       : index == playlists_tab_ ? playlists_panel_
                       : index == 0 && localLibrary() != nullptr
                           ? static_cast<QWidget*>(localLibrary())
                           : static_cast<QWidget*>(library_missing_);
        const bool arriving = source_stack_->currentWidget() != source;
        source_stack_->setCurrentWidget(source);
        // The library's playlists, asked for when they come into
        // sight or the library moved; changes come on their own.
        if (source == playlists_panel_ &&
            (arriving || !(playlists_engine_ == workspace_->libraryKey()))) {
            playlists_engine_ = workspace_->libraryKey();
            fetchEngineLists();
            refreshListsPanel();
        }
    }
    if (device_menu_ != nullptr && device_menu_->isEmpty()) {
        rebuildDeviceMenu();
    }
    refreshLocalPlaybackControls();
    if (seek_ != nullptr) {
        refreshTransport();
    }
}

// Found in the library of the engine the tab plays on: a remote tab's file
// is in the remote's library, which also shows it.
bool BenchMainWindow::canLocate(const EngineKey& engine) const {
    return libraryOf(engine) != nullptr && (!engine.isLocal() || localLibraryShown());
}

void BenchMainWindow::locateInLibrary(const EngineKey& engine, std::string raw_path,
                                      const bool album) {
    if (!canLocate(engine)) {
        return;
    }
    // The sidebar's tab for that engine's library.
    int source = 1;
    for (int index = 0; !engine.isLocal() && index < local_source_tabs_->count(); ++index) {
        if (local_source_tabs_->tabData(index).toString() == engine.text()) {
            source = index;
        }
    }
    local_source_tabs_->setCurrentIndex(source);
    refreshActiveContext();
    libraryOf(engine)->locatePath(std::move(raw_path), album);
}

// The menu bar's Locate, and so the command palette's: the open list's
// current track, or the first one chosen.
void BenchMainWindow::locateCurrentRow(const bool album) {
    auto* tab = currentListTab();
    if (tab == nullptr || tab->view->selectionModel() == nullptr) {
        return;
    }
    auto row = tab->view->currentIndex().row();
    if (const auto chosen = tab->view->selectionModel()->selectedRows();
        !tab->view->currentIndex().isValid() && !chosen.isEmpty()) {
        row = chosen.front().row();
    }
    if (row < 0 || row >= tab->model->rowCount()) {
        return;
    }
    locateInLibrary(EngineKey::of(tab->document),
                    tab->model->rows()[static_cast<std::size_t>(row)].raw_path, album);
}

bool BenchMainWindow::transferRows(QTableView* source, std::vector<int> rows,
                                   const QString& target_id, const bool move,
                                   const int insertion_row) {
    if (source == nullptr) {
        return false;
    }
    auto* source_tab = tabForView(source);
    auto* source_model = qobject_cast<LocalListModel*>(source->model());
    return workspace_->transferRows(source_tab, source_model, engineOfView(source),
                                    source->property("definition-owned").toBool(), std::move(rows),
                                    target_id, move, insertion_row);
}

bool BenchMainWindow::transferRowsToNewTab(QTableView* source, std::vector<int> rows,
                                           const bool move, const QString& name) {
    if (!source) {
        return false;
    }
    const bool dynamic = source->property("definition-owned").toBool();
    auto* destination = workspace_->transferRowsToNewList(
        dynamic ? nullptr : tabForView(source), qobject_cast<LocalListModel*>(source->model()),
        engineOfView(source), dynamic, std::move(rows), move, name);
    if (destination != nullptr) {
        tabs_->setCurrentWidget(destination->view);
    }
    return destination != nullptr;
}

bool BenchMainWindow::localLibraryShown() const { return bench::localLibraryShown(); }

void BenchMainWindow::applyLocalLibraryVisibility() {
    if (local_source_tabs_ == nullptr) {
        return;
    }
    constexpr int library_tab = 0;
    // Noted first: hiding the current tab moves the bar to another.
    const auto current = local_source_tabs_->currentIndex();
    const bool shown = localLibraryShown();
    local_source_tabs_->setTabVisible(library_tab, shown);
    // One library -- of the engines elsewhere, only the one that
    // holds it has a library tab.
    const auto library = libraryEngine();
    for (int index = 0; index < local_source_tabs_->count(); ++index) {
        const auto key = local_source_tabs_->tabData(index).toString();
        if (key.isEmpty()) {
            continue;
        }
        const auto* engine = workspace_->link(EngineKey::fromText(key));
        local_source_tabs_->setTabVisible(index,
                                          engine != nullptr && engine->setting.address == library);
    }
    if (!local_source_tabs_->isTabVisible(current)) {
        selectPreferredSource();
    }
}

void BenchMainWindow::selectPreferredSource() {
    if (local_source_tabs_ == nullptr) {
        return;
    }
    // The library -- this computer's, or the remote's when this computer's
    // is hidden or the remote's was chosen -- unless Playlists was.
    const auto wanted = preferredSource();
    // A library tab of another engine carries that engine's key.
    int remote = -1;
    for (int index = 0; index < local_source_tabs_->count(); ++index) {
        if (!local_source_tabs_->tabData(index).toString().isEmpty() &&
            local_source_tabs_->isTabVisible(index)) {
            remote = index;
        }
    }
    const bool local = localLibraryShown();
    int target = 0;
    if (wanted == QStringLiteral("playlists")) {
        target = playlists_tab_;
    } else if (wanted == QStringLiteral("remote") || !local) {
        target = remote >= 0 ? remote : local ? 0 : playlists_tab_;
    }
    local_source_tabs_->setCurrentIndex(target);
}

void BenchMainWindow::focusLibrarySearch() {
    if (source_stack_ == nullptr || local_source_tabs_ == nullptr) {
        return;
    }
    // On Playlists, which has no search: the library's tab -- the visible
    // one before Playlists.
    for (int index = 0; index < local_source_tabs_->count() &&
                        qobject_cast<LocalLibraryPanel*>(source_stack_->currentWidget()) == nullptr;
         ++index) {
        if (index != playlists_tab_ && local_source_tabs_->isTabVisible(index)) {
            local_source_tabs_->setCurrentIndex(index);
        }
    }
    if (auto* panel = qobject_cast<LocalLibraryPanel*>(source_stack_->currentWidget())) {
        panel->focusSearch();
    }
}

void BenchMainWindow::quitAndStopEngine() {
    // Closing the window leaves the music playing; quitting stops it. After
    // the close, so a close that was cancelled leaves it running.
    if (!close()) {
        return;
    }
    // Nothing may start it again. The event loop runs on after this until
    // the process ends, and an engine connection's reconnect timer revives
    // an engine that stopped: it did, and quitting left it running.
    workspace_->retireEngines();
    // Rather than waiting for the last window to be seen closing: a window
    // still open elsewhere -- a tag editor, say -- kept the process, and
    // with it anything that might start an engine.
    QCoreApplication::quit();
}

void BenchMainWindow::refreshEmptyMessage(ListTab& tab) {
    auto* view = dynamic_cast<ui::QueueTableView*>(tab.view);
    if (view == nullptr) {
        return;
    }
    if (!tab.notice.isEmpty()) {
        view->setEmptyMessage(tab.notice, {});
    } else {
        view->setEmptyMessage(workspace_->emptyListTitle(EngineKey::of(tab.document)),
                              workspace_->emptyListHint(EngineKey::of(tab.document)));
    }
}

void BenchMainWindow::refreshTabChrome(ListTab& tab) {
    const auto index = tabs_->indexOf(tab.view);
    if (index < 0) {
        return;
    }
    refreshListsPanel();
    const auto chrome = workspace_->tabChrome(tab);
    tab.view->setProperty("bench-playback-active", chrome.playing);
    tabs_->tabBar()->setTabTextColor(index, QColor{});
    tabs_->tabBar()->setTabData(index, chrome.playing);
    tabs_->setTabText(index, chrome.text);
    tabs_->setTabToolTip(index, chrome.tooltip);
    tab.view->setAccessibleName(chrome.accessible_name);
    auto* tabs = static_cast<PlaybackTabWidget*>(tabs_);
    tabs->bar().setPinned(index, tab.document.pinned);
    const auto engine = EngineKey::of(tab.document);
    tabs->setGroup(
        tab.view,
        {.key = engine.text(), .name = workspace_->tabGroup(engine), .here = engine.isLocal()});
}

void BenchMainWindow::refreshTabActions() {
    refreshListHistoryActions();
    const auto* tab = currentListTab();
    const bool available = tab != nullptr;
    if (export_playlist_action_)
        export_playlist_action_->setEnabled(available);
    if (list_edit_bar_)
        list_edit_bar_->setView(available ? tab->view : nullptr);
    if (list_find_bar_ != nullptr) {
        auto* find_view = available ? tab->view : nullptr;
        list_find_bar_->setView(find_view);
        find_list_action_->setEnabled(find_view != nullptr);
        find_next_action_->setEnabled(find_view != nullptr);
        find_previous_action_->setEnabled(find_view != nullptr);
    }
    for (auto* action : {duplicate_tab_action_, pin_tab_action_, save_tab_action_,
                         save_tab_as_action_, rename_tab_action_}) {
        if (action != nullptr) {
            action->setEnabled(available);
        }
    }
    if (pin_tab_action_ != nullptr) {
        const QSignalBlocker blocker{pin_tab_action_};
        pin_tab_action_->setChecked(available && tab->document.pinned);
    }
    if (close_tab_action_ != nullptr) {
        const auto properties_tab =
            qobject_cast<MetadataPropertiesDialog*>(tabs_->currentWidget()) != nullptr;
        close_tab_action_->setEnabled(properties_tab || (available && !tab->document.pinned));
    }
}

// Closing returns you to the tab you were on before this one, not to
// whichever tab happens to sit next to it — the neighbour is rarely where
// you came from.
void BenchMainWindow::rememberTabVisit(QWidget* tab) {
    if (tab == nullptr) {
        return;
    }
    tab_visit_history_.removeIf(
        [tab](const QPointer<QWidget>& seen) { return seen == nullptr || seen == tab; });
    tab_visit_history_.push_front(tab);
    constexpr qsizetype remembered_tabs = 32;
    while (tab_visit_history_.size() > remembered_tabs) {
        tab_visit_history_.pop_back();
    }
}

// The tab of an engine visited last, or its first: what switching to the engine
// shows, and what closing `except` falls back to. Removing a tab makes Qt select
// a neighbour, which pushes that neighbour onto the history — so the answer is
// computed first, before the close runs.
QWidget* BenchMainWindow::lastVisitedTab(const EngineKey& engine, const QWidget* except) const {
    const auto fits = [&](const QWidget* tab) {
        return tab != nullptr && tab != except && tabs_->indexOf(tab) >= 0 &&
               engineOfView(tab) == engine;
    };
    for (const auto& candidate : tab_visit_history_) {
        if (fits(candidate)) {
            return candidate;
        }
    }
    for (int index = 0; index < tabs_->count(); ++index) {
        if (fits(tabs_->widget(index))) {
            return tabs_->widget(index);
        }
    }
    return nullptr;
}

void BenchMainWindow::closeTabAsked(const int index) {
    auto* view = qobject_cast<QTableView*>(tabs_->widget(index));
    const auto* tab = tabForView(view);
    if (tab == nullptr || tab->document.pinned || !workspace_->playsFrom(*tab)) {
        closeTabAt(index, true);
        return;
    }
    confirmDialog(
        this, tr("Close tab"),
        tr("Stop playback and close “%1”?").arg(displayText(tab->document.name)),
        tr("Stop and close"),
        [this, closing = QPointer{view}] {
            if (closing != nullptr) {
                closeTabAt(tabs_->indexOf(closing), true);
            }
        },
        QMessageBox::Question, {}, QStringLiteral("bench-close-playing"), QMessageBox::Yes,
        QMessageBox::Cancel);
}

void BenchMainWindow::closeTabAt(const int index, const bool end_queue) {
    // The tab being closed may not be the current one, and the close path
    // runs asynchronously for some kinds, so the restore happens after.
    auto* closing = tabs_->widget(index);
    const QPointer<QWidget> guard{closing};
    // An engine's last list is replaced by an empty one, which is shown then.
    const auto* closing_list = tabForView(qobject_cast<QTableView*>(closing));
    const bool replaced = closing_list != nullptr && workspace_->isLastOfEngine(*closing_list);
    if (closing == tabs_->currentWidget() && !replaced) {
        const QPointer<QWidget> restore{lastVisitedTab(engineOfView(closing), closing)};
        // Some close paths ask for confirmation or finish asynchronously, so
        // the restore only applies once the tab is actually gone.
        QTimer::singleShot(0, this, [this, guard, restore] {
            const auto closed = guard == nullptr || tabs_->indexOf(guard) < 0;
            if (closed && restore != nullptr && tabs_->indexOf(restore) >= 0) {
                tabs_->setCurrentWidget(restore);
            }
        });
    }
    if (auto* properties = qobject_cast<MetadataPropertiesDialog*>(tabs_->widget(index))) {
        properties->close();
        return;
    }
    auto* view = qobject_cast<QTableView*>(tabs_->widget(index));
    if (view == nullptr) {
        return;
    }
    auto* tab = tabForView(view);
    if (tab == nullptr || tab->document.pinned) {
        statusBar()->showMessage(QStringLiteral("Unpin this list before closing it"), 3'000);
        return;
    }
    auto finish_close = [this, end_queue, view_guard = QPointer<QTableView>{view}] {
        if (view_guard.isNull()) {
            return;
        }
        const auto current_index = tabs_->indexOf(view_guard.data());
        if (current_index < 0) {
            return;
        }
        auto* current_tab = tabForView(view_guard);
        if (current_tab == nullptr || current_tab->document.pinned) {
            return;
        }
        if (end_queue) {
            workspace_->endQueueOf(*current_tab);
        }
        workspace_->closeList(*current_tab);
        refreshTabActions();
    };
    finish_close();
}

void BenchMainWindow::closeCurrentTab() { closeTabAsked(tabs_->currentIndex()); }

void BenchMainWindow::createList() { createListOn(workspace_->libraryKey()); }

void BenchMainWindow::createListOn(const EngineKey& engine) {
    promptTextDialog(this, QStringLiteral("New list"), QStringLiteral("Name:"), QString{},
                     [this, engine](const QString& name) { workspace_->createList(name, engine); });
}

void BenchMainWindow::duplicateCurrentTab() {
    auto* tab = currentListTab();
    if (tab == nullptr) {
        return;
    }
    if (auto* duplicated = workspace_->duplicateList(*tab); duplicated != nullptr) {
        applyTrackViewLayout(*duplicated, duplicated->view_layout);
    }
}

void BenchMainWindow::toggleCurrentTabPinned() {
    if (auto* tab = currentListTab(); tab != nullptr) {
        workspace_->togglePinned(*tab);
        refreshTabActions();
    }
}

void BenchMainWindow::saveCurrentList() {
    auto* tab = currentListTab();
    if (tab == nullptr) {
        return;
    }
    if (tab->document.playlist.is_nil()) {
        saveCurrentListAs();
        return;
    }
    savePlaylist(document_text(tab->document.id), tab->document.playlist,
                 displayText(tab->document.name), tab->document.playlist_revision);
}

void BenchMainWindow::saveCurrentListAs() {
    auto* tab = currentListTab();
    if (tab == nullptr) {
        return;
    }
    promptTextDialog(
        this, tr("Save as a playlist"), tr("Name:"), displayText(tab->document.name),
        [this, id = document_text(tab->document.id)](const QString& given) {
            auto* target = workspace_->tabForDocument(id);
            const auto name = given.trimmed();
            auto* engine = target != nullptr
                               ? workspace_->playbackOf(EngineKey::of(target->document))
                               : nullptr;
            if (engine == nullptr || name.isEmpty()) {
                return;
            }
            // Under a name that is taken it is that playlist again: asked.
            const QPointer window{this};
            engine->request(
                QStringLiteral("list.all"), protocol::Json::object(),
                [window, id, name](const core::Result<protocol::Json>& answer) {
                    if (!window) {
                        return;
                    }
                    const auto lists = answer ? answer->value("lists", protocol::Json::array())
                                              : protocol::Json::array();
                    const auto taken = std::ranges::find_if(lists, [&name](const auto& list) {
                        return list.value("kind", std::string{}) == "saved" &&
                               QString::fromStdString(list.value("name", std::string{})) == name;
                    });
                    if (taken == lists.end()) {
                        window->savePlaylist(id, {}, name, std::nullopt);
                        return;
                    }
                    const auto playlist = core::StableId::parse(taken->value("id", std::string{}));
                    if (playlist) {
                        window->askOverwrite(id, *playlist, name,
                                             tr("There is a playlist “%1” already.").arg(name));
                    }
                });
        });
}

void BenchMainWindow::askOverwrite(const QString& tab_id, const core::StableId& playlist,
                                   const QString& name, const QString& why) {
    confirmDialog(
        this, tr("Overwrite playlist"), why, tr("Overwrite"),
        [this, tab_id, playlist, name] { savePlaylist(tab_id, playlist, name, std::nullopt); },
        QMessageBox::Question, tr("Overwrite it with this tab?"),
        QStringLiteral("bench-overwrite-playlist"), QMessageBox::Yes, QMessageBox::Cancel);
}

void BenchMainWindow::savePlaylist(const QString& tab_id, const core::StableId& playlist,
                                   const QString& name,
                                   const std::optional<std::uint64_t> revision) {
    auto* tab = workspace_->tabForDocument(tab_id);
    if (tab == nullptr) {
        return;
    }
    const QPointer window{this};
    workspace_->savePlaylist(
        *tab, playlist, name, revision,
        [window, tab_id, playlist, name](const std::optional<core::Error>& error) {
            if (!window) {
                return;
            }
            if (!error) {
                window->statusBar()->showMessage(tr("Saved the playlist “%1”").arg(name), 4'000);
            } else if (error->code == core::ErrorCode::conflict) {
                window->askOverwrite(
                    tab_id, playlist, name,
                    tr("“%1” was changed elsewhere since this tab was opened.").arg(name));
            } else {
                window->statusBar()->showMessage(
                    tr("Could not save “%1”: %2").arg(name, QString::fromStdString(error->message)),
                    8'000);
            }
        });
}

void BenchMainWindow::renameCurrentList() {
    auto* tab = currentListTab();
    if (tab == nullptr) {
        return;
    }
    const auto doc_id = QString::fromStdString(tab->document.id.to_string());
    promptTextDialog(this, QStringLiteral("Rename list"), QStringLiteral("Name:"),
                     displayText(tab->document.name), [this, doc_id](const QString& name) {
                         if (auto* target = workspace_->tabForDocument(doc_id); target != nullptr) {
                             workspace_->renameList(*target, name);
                         }
                     });
}

void BenchMainWindow::showTabContextMenu(const QPoint& position) {
    const auto index = tabs_->tabBar()->tabAt(position);
    if (index < 0) {
        return;
    }
    tabs_->setCurrentIndex(index);
    refreshTabActions();
    fillContinueMenu();
    tab_context_menu_->popup(tabs_->tabBar()->mapToGlobal(position));
}

void BenchMainWindow::fillContinueMenu() {
    if (continue_menu_ == nullptr) {
        return;
    }
    continue_menu_->clear();
    const auto* tab = currentListTab();
    continue_menu_->setEnabled(tab != nullptr);
    if (tab == nullptr) {
        return;
    }
    const auto id = QString::fromStdString(tab->document.id.to_string());
    const auto current = workspace_->continuationOf(*tab);
    auto* group = new QActionGroup(continue_menu_);
    const auto choose = [this, id](const QString& rule_id) {
        if (auto* chosen = workspace_->tabForDocument(id); chosen != nullptr) {
            workspace_->setContinuation(*chosen, rule_id);
        }
    };
    auto* nothing = continue_menu_->addAction(tr("Nothing — the list ends"));
    nothing->setObjectName(QStringLiteral("continue-nothing"));
    nothing->setCheckable(true);
    nothing->setChecked(!current);
    group->addAction(nothing);
    connect(nothing, &QAction::triggered, this, [choose] { choose({}); });
    const auto choices = workspace_->continuationChoices(*tab);
    if (!choices.empty()) {
        continue_menu_->addSeparator();
    }
    bool listed = !current;
    for (std::size_t index = 0U; index < choices.size(); ++index) {
        const auto& choice = choices[index];
        // The rules that ship, then those saved here.
        if (index > 0U && choices[index - 1U].shipped && !choice.shipped) {
            continue_menu_->addSeparator();
        }
        auto* action = continue_menu_->addAction(choice.name.isEmpty() ? tr("Unnamed auto queue")
                                                                       : choice.name);
        action->setObjectName(QStringLiteral("continue-rule-") + choice.rule_id);
        action->setCheckable(true);
        action->setChecked(current && current->rule_id == choice.rule_id);
        listed = listed || action->isChecked();
        group->addAction(action);
        connect(action, &QAction::triggered, this,
                [choose, rule = choice.rule_id] { choose(rule); });
    }
    // Chosen elsewhere, from a rule this window does not have: shown, kept.
    if (!listed) {
        auto* other = continue_menu_->addAction(current->name);
        other->setCheckable(true);
        other->setChecked(true);
        other->setEnabled(false);
        group->addAction(other);
    }
    if (choices.empty()) {
        auto* none = continue_menu_->addAction(
            tr("Save a library rule in File → Auto queues to continue a list with it"));
        none->setEnabled(false);
    }
}

void BenchMainWindow::showTrackContextMenu(QTableView* view, const QPoint& position) {
    if (view == nullptr || view->selectionModel() == nullptr || track_context_menu_ == nullptr) {
        return;
    }
    const auto target = view->indexAt(position);
    if (!target.isValid()) {
        return;
    }
    auto* source_tab = tabForView(view);
    if (source_tab == nullptr) {
        return;
    }
    tabs_->setCurrentWidget(view);

    const auto* grouped_delegate = qobject_cast<const ui::QueueItemDelegate*>(view->itemDelegate());
    const auto relative_y = position.y() - view->visualRect(target).top();
    if (grouped_delegate != nullptr && grouped_delegate->isAlbumHeaderHit(target, relative_y)) {
        const auto [first, last] = grouped_delegate->albumRowRange(target);
        const QItemSelection album{view->model()->index(first, 0),
                                   view->model()->index(last, view->model()->columnCount() - 1)};
        view->selectionModel()->select(album, QItemSelectionModel::ClearAndSelect |
                                                  QItemSelectionModel::Rows);
        view->selectionModel()->setCurrentIndex(view->model()->index(first, local_title_column),
                                                QItemSelectionModel::NoUpdate);
    } else {
        if (!view->selectionModel()->isRowSelected(target.row(), target.parent())) {
            view->selectionModel()->select(target, QItemSelectionModel::ClearAndSelect |
                                                       QItemSelectionModel::Rows);
        }
        view->selectionModel()->setCurrentIndex(target, QItemSelectionModel::NoUpdate);
    }
    refreshSelectionStatus();

    play_selected_action_->setEnabled(view->currentIndex().isValid());
    remove_selected_action_->setEnabled(!view->selectionModel()->selectedRows().isEmpty());
    refreshListHistoryActions();
    fillTrackMenu(*track_context_menu_, *source_tab);
    track_context_menu_->popup(view->viewport()->mapToGlobal(position));
}

void BenchMainWindow::fillTrackMenu(QMenu& menu, const ListTab& tab) {
    menu.clear();
    // Its submenus from before, which clear() leaves.
    qDeleteAll(menu.findChildren<QMenu*>(Qt::FindDirectChildrenOnly));
    std::map<TrackMenuGroup, QMenu*> submenus;
    const auto submenu = [&](const TrackMenuGroup group) {
        auto*& made = submenus[group];
        if (made == nullptr) {
            made = menu.addMenu(trackMenuGroupLabel(group));
        }
        return made;
    };
    int section = 0;
    for (const auto& entry : track_menu_entries) {
        if (std::exchange(section, entry.section) != entry.section) {
            menu.addSeparator();
        }
        if (entry.item == TrackMenuItem::plugin_actions) {
            addTrackPluginActions(menu, [&] { return submenu(entry.group); }, tab);
            continue;
        }
        const auto place = entry.place();
        if (place == TrackMenuPlace::hidden) {
            continue;
        }
        const bool inside = place == TrackMenuPlace::submenu && entry.group != TrackMenuGroup::none;
        addTrackMenuEntry(inside ? *submenu(entry.group) : menu, entry.item,
                          inside ? entry.submenuLabel() : entry.label(), tab);
    }
    for (const auto& [group, made] : submenus) {
        made->menuAction()->setVisible(!made->isEmpty());
    }
}

void BenchMainWindow::addTrackMenuEntry(QMenu& menu, const TrackMenuItem item, const QString& label,
                                        const ListTab& tab) {
    switch (item) {
    case TrackMenuItem::play:
        menu.addAction(play_selected_action_);
        return;
    case TrackMenuItem::play_next:
    case TrackMenuItem::up_next:
        addUpNextAction(&menu, tab.view, item == TrackMenuItem::play_next);
        return;
    case TrackMenuItem::link:
        addLinkAction(&menu, tab.view);
        return;
    case TrackMenuItem::edit_tags:
        menu.addAction(properties_action_);
        return;
    case TrackMenuItem::identify:
        menu.addAction(identify_action_);
        return;
    case TrackMenuItem::replaygain:
        menu.addAction(replaygain_action_);
        return;
    case TrackMenuItem::convert:
        menu.addAction(convert_action_);
        return;
    case TrackMenuItem::rate:
    case TrackMenuItem::rate_album:
        addRateMenu(&menu, tab.view, item == TrackMenuItem::rate_album, label);
        return;
    case TrackMenuItem::locate_artist:
    case TrackMenuItem::locate_album:
        addLocateAction(menu, tab, item == TrackMenuItem::locate_album, label);
        return;
    case TrackMenuItem::copy:
    case TrackMenuItem::move:
        addTransferMenu(menu, tab, item == TrackMenuItem::move, label);
        return;
    case TrackMenuItem::lastfm:
        addLastFmActions(&menu, tab.view);
        return;
    case TrackMenuItem::remove:
        menu.addAction(remove_selected_action_);
        return;
    case TrackMenuItem::sort:
        menu.addMenu(sort_list_menu_);
        return;
    case TrackMenuItem::reverse:
        menu.addAction(reverse_list_action_);
        return;
    case TrackMenuItem::shuffle_albums:
        menu.addAction(shuffle_albums_action_);
        return;
    case TrackMenuItem::deduplicate:
        menu.addAction(deduplicate_list_action_);
        return;
    case TrackMenuItem::undo:
        menu.addAction(undo_list_action_);
        return;
    case TrackMenuItem::redo:
        menu.addAction(redo_list_action_);
        return;
    case TrackMenuItem::plugin_actions:
        return; // More than one entry: addTrackPluginActions.
    }
}

void BenchMainWindow::addLocateAction(QMenu& menu, const ListTab& tab, const bool album,
                                      const QString& label) {
    const auto current = tab.view->currentIndex();
    if (!current.isValid()) {
        return;
    }
    const auto engine = EngineKey::of(tab.document);
    auto* locate = menu.addAction(label);
    locate->setObjectName(album ? QStringLiteral("action-local-locate-album")
                                : QStringLiteral("action-local-locate-artist"));
    locate->setEnabled(canLocate(engine));
    connect(locate, &QAction::triggered, this,
            [this, engine, path = tab.model->rawPath(current.row()), album] {
                locateInLibrary(engine, path, album);
            });
}

// The other lists, and a new one, to copy or move the chosen tracks to.
void BenchMainWindow::addTransferMenu(QMenu& menu, const ListTab& tab, const bool move,
                                      const QString& label) {
    auto* view = tab.view;
    auto* lists = menu.addMenu(label);
    lists->setObjectName(move ? QStringLiteral("bench-track-move-menu")
                              : QStringLiteral("bench-track-copy-menu"));
    auto* create = lists->addAction(tr("New tab…"));
    create->setObjectName(move ? QStringLiteral("action-move-to-new-tab")
                               : QStringLiteral("action-copy-to-new-tab"));
    connect(create, &QAction::triggered, this, [this, view, move] {
        auto selected_rows = ui::persistentTrackSelection(*view);
        promptTextDialog(this, tr("New tab"), tr("Name:"), tr("Selection"),
                         [this, view_guard = QPointer<QTableView>{view}, move,
                          selected_rows = std::move(selected_rows)](const QString& value) {
                             const auto name = value.trimmed();
                             if (view_guard.isNull() || name.isEmpty())
                                 return;
                             transferRowsToNewTab(view_guard.data(),
                                                  ui::currentTrackRows(selected_rows), move, name);
                         });
    });
    lists->addSeparator();
    addListChoices(*lists, view, move);
}

void BenchMainWindow::addListChoices(QMenu& menu, QTableView* source, const bool move) {
    const auto engine = engineOfView(source);
    for (const auto& destination : workspace_->list_tabs_) {
        // A list holds its engine's files only.
        if (destination->view == source || EngineKey::of(destination->document) != engine) {
            continue;
        }
        auto* choice = menu.addAction(displayText(destination->document.name));
        connect(choice, &QAction::triggered, source,
                [this, source, move,
                 id = QString::fromStdString(destination->document.id.to_string())] {
                    transferSelectedRows(source, id, move);
                });
    }
}

// Dynamic results from an engine's library show a rating it stored, and
// rules on ratings look again.
void BenchMainWindow::engineRatingsChanged(const EngineKey& engine,
                                           const QHash<QString, unsigned>& ratings) {
    // What plays, rated here or anywhere else.
    if (engine == header_rating_engine_ && ratings.contains(header_rating_hash_)) {
        now_playing_rating_->setRating(ratings.value(header_rating_hash_));
    }
    if (auto* dialog = findChild<DynamicPlaylistDialog*>(); dialog && dialog->engine() == engine) {
        if (auto* results = qobject_cast<LocalListModel*>(dialog->view()->model())) {
            results->applyRatings(ratings);
        }
        dialog->libraryChanged();
    }
}

void BenchMainWindow::addRateMenu(QMenu* menu, QTableView* view, const bool album,
                                  const QString& label) {
    auto* model = view ? qobject_cast<LocalListModel*>(view->model()) : nullptr;
    if (!menu || !model || !view->selectionModel()) {
        return;
    }
    QStringList hashes;
    std::set<unsigned> ratings;
    for (const int index : ui::selectedTrackRows(*view)) {
        const auto& row = model->rows().at(static_cast<std::size_t>(index));
        // Not identified yet: nothing to rate it by.
        if (row.rating_hash.empty()) {
            continue;
        }
        if (const auto& hash = album ? row.album_rating_hash : row.rating_hash; !hash.empty()) {
            hashes.push_back(QString::fromStdString(hash));
        }
        ratings.insert(album ? row.album_rating : row.rating);
    }
    if (ratings.empty()) {
        return;
    }
    hashes.removeDuplicates();
    const auto engine = engineOfView(view);
    auto* submenu = menu->addMenu(label);
    const auto key = album ? QStringLiteral("album-rate") : QStringLiteral("rate");
    submenu->setObjectName(QStringLiteral("bench-local-%1-menu").arg(key));
    submenu->setEnabled(workspace_->canRate(engine) && !hashes.isEmpty());
    auto* group = new QActionGroup(submenu);
    group->setExclusionPolicy(QActionGroup::ExclusionPolicy::ExclusiveOptional);
    for (unsigned rating = 0U; rating <= 10U; rating += 2U) {
        auto* choice = ui::addRatingChoice(submenu, rating);
        group->addAction(choice);
        choice->setObjectName(QStringLiteral("action-local-%1-%2").arg(key).arg(rating));
        // None is marked where the chosen differ.
        choice->setChecked(ratings.size() == 1U && ratings.contains(rating));
        connect(choice, &QAction::triggered, this, [this, engine, hashes, album, rating] {
            workspace_->rate(engine, hashes, album, rating);
        });
    }
}

void BenchMainWindow::playCurrentRow() {
    auto* tab = currentListTab();
    if (tab != nullptr && tab->view->currentIndex().isValid()) {
        workspace_->playRow(*tab, tab->view->currentIndex().row());
    }
}

void BenchMainWindow::refreshListHistoryActions() {
    if (undo_list_action_ == nullptr || redo_list_action_ == nullptr)
        return;
    const auto* tab = currentListTab();
    const auto* model = tab == nullptr ? nullptr : tab->model;
    if (shuffle_albums_action_) {
        shuffle_albums_action_->setEnabled(model != nullptr && model->rowCount() > 1);
    }
    if (sort_list_menu_) {
        const auto editable = model != nullptr && model->rowCount() > 1;
        sort_list_menu_->setEnabled(editable);
        reverse_list_action_->setEnabled(editable);
        deduplicate_list_action_->setEnabled(editable);
    }
    const auto texts = workspace_->historyTexts(tab);
    undo_list_action_->setEnabled(texts.can_undo);
    redo_list_action_->setEnabled(texts.can_redo);
    undo_list_action_->setText(texts.undo);
    redo_list_action_->setText(texts.redo);
}

void BenchMainWindow::replayListEdit(const bool undo) {
    if (workspace_->replayListEdit(currentListTab(), undo)) {
        refreshSelectionStatus();
    }
    refreshListHistoryActions();
}

void BenchMainWindow::removeSelectedRows() {
    // What is chosen where the keyboard is: Up Next's tracks while its list
    // has it, else the list's rows.
    if (up_next_ != nullptr && up_next_->view()->hasFocus()) {
        up_next_->editSelection(audio::RequestEdit::remove);
        return;
    }
    auto* tab = currentListTab();
    if (tab == nullptr || tab->view->selectionModel() == nullptr) {
        return;
    }
    std::vector<int> rows;
    const auto selection = tab->view->selectionModel()->selectedRows();
    rows.reserve(static_cast<std::size_t>(selection.size()));
    for (const auto& index : selection) {
        rows.push_back(index.row());
    }
    workspace_->removeRows(*tab, std::move(rows));
}

void BenchMainWindow::transferSelectedRows(QTableView* source, const QString& target_id,
                                           const bool move) {
    if (source == nullptr || source->selectionModel() == nullptr) {
        return;
    }
    auto rows = ui::selectedTrackRows(*source);
    if (!rows.empty()) {
        transferRows(source, std::move(rows), target_id, move, -1);
    }
}

} // namespace trackknife::bench
