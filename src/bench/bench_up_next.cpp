// SPDX-License-Identifier: GPL-3.0-only
#include "bench/bench_main_window.hpp"

#include "bench/bench_main_window_helpers.hpp"
#include "bench/local_library_panel.hpp"
#include "bench/up_next_delegate.hpp"
#include "bench/up_next_panel.hpp"
#include "uicommon/local_files_mime_data.hpp"
#include "uicommon/queue_table_view.hpp"
#include "workspace/workspace.hpp"
#include <QHeaderView>
#include <QMenu>
#include <QSettings>
#include <QSplitter>
#include <QTimer>
#include <QVariantAnimation>
#include <algorithm>
#include <optional>
#include <set>

namespace trackknife::bench {

void BenchMainWindow::buildUpNext() {
    const auto visible = QSettings{}.value(QStringLiteral("up-next/visible"), false).toBool();
    // Under the lists, the queue it plays from: not a side panel.
    auto* toggle = new QAction(QStringLiteral("Up Next"), this);
    toggle->setObjectName(QStringLiteral("action-show-up-next"));
    toggle->setCheckable(true);
    toggle->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+U")));
    up_next_ = new UpNextPanel(*workspace_, toggle, this);
    auto* view = up_next_->view();
    // Edit › Remove selected follows Up Next's choice too.
    connect(view->selectionModel(), &QItemSelectionModel::selectionChanged, this,
            &BenchMainWindow::refreshSelectionActions);
    auto flat = defaultTrackViewLayout(ui::TrackViewPresentation::plain_columns);
    applyTrackViewLayout(view, flat, flat);
    view->setAlbumGroupingEnabled(false);

    // A stack of tracks, not a table: one column, drawn two lines high with
    // cover, title, artist and length.
    for (int col = 0; col < view->model()->columnCount(); ++col)
        view->setColumnHidden(col, col != local_title_column);
    view->setItemDelegate(new UpNextDelegate(local_artist_column, local_length_column, view));
    view->horizontalHeader()->hide();
    view->horizontalHeader()->setSectionResizeMode(local_title_column, QHeaderView::Stretch);
    view->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    view->verticalHeader()->setDefaultSectionSize(UpNextDelegate::row_height);
    view->setAlternatingRowColors(false);
    view->setExternalDropCallback([this](QAbstractItemView* source, int position, Qt::DropAction) {
        auto* table = qobject_cast<QTableView*>(source);
        if (!table)
            return false;
        if (qobject_cast<LocalListModel*>(table->model()) == nullptr)
            return false;
        enqueueUpNext(table, false, position);
        return true;
    });
    // From the library: its entries, resolved to tagged rows by the library
    // they came from.
    view->setLocalFilesDropCallback(
        [this](const ui::LocalFilesMimeData& files, const int position) {
            return enqueueLibraryDrop(files, position);
        });
    // The lists above it, in a split whose divider is kept where left.
    auto* split = new QSplitter(Qt::Vertical, track_area_);
    split->setObjectName(QStringLiteral("bench-lists-split"));
    split->setChildrenCollapsible(false);
    const auto at = track_area_->indexOf(tabs_);
    track_area_->replaceWidget(at, split);
    split->addWidget(tabs_);
    tabs_->show();
    split->addWidget(up_next_);
    split->setStretchFactor(0, 1);
    split->setStretchFactor(1, 0);
    const auto kept_height = [] {
        return std::clamp(QSettings{}.value(QStringLiteral("up-next/height"), 220).toInt(), 120,
                          800);
    };
    const auto place = [split, kept_height] {
        const auto height = std::min(kept_height(), std::max(120, split->height() / 2));
        split->setSizes({std::max(1, split->height() - height), height});
    };
    connect(split, &QSplitter::splitterMoved, this, [this, split](const int, const int) {
        if (up_next_->isVisible()) {
            QSettings{}.setValue(QStringLiteral("up-next/height"), split->sizes().value(1));
        }
    });
    // Slid up from under the lists and back down, as the side panels slide
    // in from the side -- unless panel animations are off.
    auto* slide = new QVariantAnimation(split);
    slide->setDuration(180);
    slide->setEasingCurve(QEasingCurve::OutCubic);
    connect(slide, &QVariantAnimation::valueChanged, split, [split](const QVariant& value) {
        const auto height = std::max(1, value.toInt());
        split->setSizes({std::max(1, split->height() - height), height});
    });
    connect(slide, &QVariantAnimation::finished, this, [this, toggle] {
        up_next_->setVisible(toggle->isChecked());
        up_next_->setMinimumHeight(0);
    });
    connect(toggle, &QAction::toggled, this,
            [this, place, split, slide, kept_height](const bool shown) {
                QSettings{}.setValue(QStringLiteral("up-next/visible"), shown);
                slide->stop();
                const bool animate =
                    isVisible() &&
                    QSettings{}.value(QStringLiteral("appearance/panel-animations"), true).toBool();
                if (!animate) {
                    up_next_->setMinimumHeight(0);
                    up_next_->setVisible(shown);
                    if (shown) {
                        QTimer::singleShot(0, this, place);
                    }
                    return;
                }
                // Down to a line and back: it lets itself be that small meanwhile.
                up_next_->setMinimumHeight(1);
                auto from = up_next_->isVisible() ? split->sizes().value(1) : 1;
                if (shown && !up_next_->isVisible()) {
                    up_next_->setVisible(true);
                    split->setSizes({std::max(1, split->height() - 1), 1});
                    from = 1;
                }
                const auto to =
                    shown ? std::min(kept_height(), std::max(120, split->height() / 2)) : 1;
                slide->setStartValue(from);
                slide->setEndValue(to);
                slide->start();
            });
    up_next_->setVisible(visible);
    toggle->setChecked(visible);
    QTimer::singleShot(0, this, place);
    addAction(toggle);
}

bool BenchMainWindow::enqueueLibraryDrop(const ui::LocalFilesMimeData& files, const int position) {
    const auto carried = files.property(library_entries_property).toList();
    auto* library = libraryOf(files.engine());
    if (carried.isEmpty() || library == nullptr) {
        return false;
    }
    std::vector<persistence::LibraryEntry> entries;
    for (const auto& entry : carried) {
        entries.push_back(entry.value<persistence::LibraryEntry>());
    }
    workspace_->enqueueLibraryRequests(library->browser(), std::move(entries), position);
    return true;
}

void BenchMainWindow::refreshUpNext() {
    if (up_next_) {
        up_next_->refresh();
        setUpNextCount(up_next_->view()->model()->rowCount());
        refreshSelectionActions();
    }
}

void BenchMainWindow::addUpNextActions(QMenu* menu, QTableView* source) {
    const bool local = qobject_cast<LocalListModel*>(source->model()) != nullptr;
    for (bool prepend : {true, false}) {
        auto* action = findChild<QAction*>(prepend ? QStringLiteral("action-queue-next")
                                                   : QStringLiteral("action-queue-end"));
        if (!action)
            continue;
        auto* scoped = menu->addAction(action->text());
        scoped->setObjectName(action->objectName());
        scoped->setShortcuts(action->shortcuts());
        connect(scoped, &QAction::triggered, source,
                [this, source, prepend] { enqueueUpNext(source, prepend); });
        scoped->setEnabled(local && !source->selectionModel()->selectedRows().isEmpty());
    }
}

void BenchMainWindow::addLinkAction(QMenu* menu, QTableView* source) {
    auto* tab = tabForView(source);
    if (tab == nullptr) {
        return;
    }
    std::vector<core::StableId> entries;
    std::set<std::optional<std::size_t>> groups;
    for (const int row : ui::selectedTrackRows(*source)) {
        entries.push_back(tab->model->rows().at(static_cast<std::size_t>(row)).entry_id);
        groups.insert(tab->model->linkOfRow(row));
    }
    // All of one group already: what is left to do is part them.
    const bool apart = groups.size() == 1U && groups.begin()->has_value();
    auto* action = menu->addAction(apart ? tr("Unlink tracks") : tr("Link tracks"));
    action->setObjectName(QStringLiteral("action-link-tracks"));
    // Of the queue, which one list at a time is.
    action->setEnabled(workspace_->isQueue(*tab) && (apart || entries.size() > 1U));
    connect(action, &QAction::triggered, this,
            [this, id = QString::fromStdString(tab->document.id.to_string()),
             entries = std::move(entries), apart] {
                if (auto* target = workspace_->tabForDocument(id)) {
                    workspace_->linkTracks(*target, entries, !apart);
                }
            });
}

void BenchMainWindow::enqueueUpNext(QTableView* source, bool prepend, int position) {
    if (auto* local = qobject_cast<LocalListModel*>(source->model())) {
        std::vector<LocalTrackRow> rows;
        for (const int row : ui::selectedTrackRows(*source)) {
            rows.push_back(local->rows().at(static_cast<std::size_t>(row)));
        }
        workspace_->enqueueLocalRequests(
            std::move(rows), position >= 0 ? position : (prepend ? 0 : -1), engineOfView(source));
    }
}

} // namespace trackknife::bench
