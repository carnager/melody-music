// SPDX-License-Identifier: GPL-3.0-only

#include "bench/bench_main_window.hpp"
#include "bench/up_next_panel.hpp"
#include "workspace/workspace.hpp"

#include "bench/bench_main_window_helpers.hpp"
#include "bench/dialog_helpers.hpp"
#include "bench/list_layouts_dialog.hpp"
#include "bench/list_view_apply.hpp"
#include "uicommon/queue_item_delegate.hpp"
#include "uicommon/queue_table_view.hpp"
#include "uicommon/track_row_roles.hpp"
#include "uicommon/track_view_layout.hpp"
#include "workspace/list_view_definitions.hpp"
#include "workspace/preset_service.hpp"

#include <QAction>
#include <QActionGroup>
#include <QFuture>
#include <QHeaderView>
#include <QLabel>
#include <QMenu>
#include <QStatusBar>
#include <QTableView>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <unordered_map>
#include <utility>

namespace trackknife::bench {

void BenchMainWindow::applyTrackViewLayout(ListTab& tab, const ui::TrackViewLayout& layout) {
    applyTrackViewLayout(tab.view, tab.view_layout, layout);
}

ui::TrackViewLayout drawListView(QTableView* view, const lists::ListView& definition,
                                 const std::shared_ptr<const lists::CompiledListView>& compiled,
                                 const ui::TrackViewLayout& layout) {
    auto* queue_view = static_cast<ui::QueueTableView*>(view);
    auto* model = qobject_cast<LocalListModel*>(view->model());
    auto applied = Workspace::trackViewLayoutFor(definition, layout.columns, layout.arranged);
    if (model != nullptr && model->listView() != compiled.get()) {
        model->setListView(compiled);
    }
    const auto logical_of = [model](const QString& id) {
        return model != nullptr ? model->columnOf(id) : trackColumnLogical(id);
    };
    view->setProperty(ui::track_artwork_column_property, local_artwork_column);
    view->setProperty(ui::track_artist_column_property, local_artist_column);
    view->setProperty(ui::track_number_column_property, local_track_number_column);
    view->setProperty(ui::track_title_column_property, local_title_column);
    view->setProperty(ui::track_album_column_property, local_album_column);
    view->setProperty(ui::track_date_column_property, local_date_column);
    view->setProperty(ui::track_length_column_property, local_length_column);
    view->setProperty(ui::track_separate_number_property, true);
    // Grouped by an expression: drawn grouped once the groups are known.
    const auto by_expression = definition.grouping == lists::ViewGrouping::expression;
    const auto grouped = definition.grouping == lists::ViewGrouping::album ||
                         (by_expression && model != nullptr && model->expressionGroupsReady());
    // The cover column is the view's artwork, not a column of its own to
    // show or hide: covers beside a group's rows, in its header -- or, in a
    // list not grouped, each row's own.
    const auto artwork_shown = definition.artwork != lists::ViewArtwork::none;
    const auto side_artwork = grouped && definition.artwork == lists::ViewArtwork::beside;
    const auto row_covers = !grouped && artwork_shown;
    view->setProperty(ui::track_row_covers_property, row_covers);
    view->setProperty(ui::track_side_artwork_property, side_artwork);
    view->setProperty(ui::track_album_rules_property, !by_expression);
    // Albums and their headers already group the rows; stripes on top of
    // that are noise.
    view->setAlternatingRowColors(!grouped);

    // Rows of as many lines as the view says.
    const auto lines = std::clamp(definition.row_lines, 1, 3);
    view->setProperty(ui::track_row_lines_property, lines);
    auto* previous_delegate = view->itemDelegate();
    view->setItemDelegate(
        grouped ? static_cast<QAbstractItemDelegate*>(new ui::QueueItemDelegate(view))
                : static_cast<QAbstractItemDelegate*>(new ui::TrackLinesDelegate(view)));
    if (previous_delegate != nullptr && previous_delegate->parent() == view) {
        previous_delegate->deleteLater();
    }
    // Each further line as tall as the list's font needs.
    const auto row_height =
        ui::track_row_height + (lines - 1) * ui::trackSecondLineHeight(view->font());
    view->verticalHeader()->setDefaultSectionSize(row_height);
    view->verticalHeader()->setMinimumSectionSize(18);
    queue_view->setAlbumGroupingEnabled(grouped);
    queue_view->refreshRowGeometry();

    auto* header = view->horizontalHeader();
    const QSignalBlocker header_blocker{header};
    for (int visual = 0; visual < static_cast<int>(applied.columns.size()); ++visual) {
        const auto logical = logical_of(applied.columns[static_cast<std::size_t>(visual)].id);
        if (logical < 0) {
            continue;
        }
        const auto current_visual = header->visualIndex(logical);
        if (current_visual != visual) {
            header->moveSection(current_visual, visual);
        }
    }
    for (const auto& column : applied.columns) {
        const auto logical = logical_of(column.id);
        if (logical < 0) {
            continue;
        }
        const bool history_column =
            logical == local_play_count_column || logical == local_last_played_column;
        const auto shown = logical == local_artwork_column ? artwork_shown : column.visible;
        view->setColumnHidden(logical, !shown || (history_column && model == nullptr));
        view->setColumnWidth(logical, column.width);
    }
    queue_view->setAlbumArtworkColumn(side_artwork ? local_artwork_column : -1);
    QHash<int, int> preferred_widths;
    QHash<int, int> minimum_widths;
    QList<int> expanding{local_artist_column, local_title_column, local_album_column};
    for (const auto& column : applied.columns) {
        const auto logical = logical_of(column.id);
        if (logical < 0) {
            continue;
        }
        const auto spec = std::ranges::find(track_column_specs, logical, &TrackColumnSpec::logical);
        if (spec == track_column_specs.end()) {
            // An expression column: as wide as it was made, and in on the
            // spare room when it says so.
            preferred_widths.insert(logical, column.width);
            minimum_widths.insert(logical, 48);
            const auto found = std::ranges::find(definition.columns, column.id.toStdString(),
                                                 &lists::ViewColumn::id);
            if (found != definition.columns.end() && found->expands) {
                expanding.push_back(logical);
            }
            continue;
        }
        // Covers beside the rows: the cover gutter and the numbers fixed.
        // A row's own cover: as wide as the row is tall.
        const auto row_cover = row_height + 6;
        const auto fixed = row_covers && logical == local_artwork_column ? row_cover
                           : !side_artwork                               ? 0
                           : logical == local_artwork_column             ? ui::side_cover_gutter
                           : logical == local_track_number_column        ? ui::side_number_width
                                                                         : 0;
        preferred_widths.insert(logical, fixed > 0 ? fixed : column.width);
        minimum_widths.insert(logical, fixed > 0 ? fixed : spec->minimum_width);
    }
    queue_view->setAutoFillColumns(std::move(expanding), std::move(preferred_widths),
                                   std::move(minimum_widths));
    // The groups it had folded.
    queue_view->setCollapsedGroups({layout.collapsed.begin(), layout.collapsed.end()});
    applied.collapsed = layout.collapsed;
    view->viewport()->update();
    return applied;
}

void BenchMainWindow::applyTrackViewLayout(QTableView* view, ui::TrackViewLayout& state,
                                           const ui::TrackViewLayout& layout) {
    if (view == nullptr) {
        return;
    }
    // The list view the tab is drawn by; one that is gone, the
    // default.
    auto view_id = layout.view.isEmpty() ? default_list_view_id : layout.view;
    auto definition = findListView(view_id);
    auto compiled = definition ? compiledListView(view_id) : nullptr;
    if (!definition || !compiled) {
        view_id = default_list_view_id;
        definition = findListView(view_id);
        compiled = compiledListView(view_id);
    }
    applying_track_view_layout_ = true;
    state = drawListView(view, *definition, compiled, layout);
    applying_track_view_layout_ = false;
    refreshTrackViewActions();
}

ui::TrackViewLayout BenchMainWindow::captureTrackViewLayout(const ListTab& tab) const {
    return captureTrackViewLayout(tab.view, tab.view_layout);
}

ui::TrackViewLayout
BenchMainWindow::captureTrackViewLayout(const QTableView* view,
                                        const ui::TrackViewLayout& state) const {
    auto layout = state;
    layout.schema_version = ui::track_view_layout_schema_version;
    layout.columns.clear();
    if (const auto* queue_view = dynamic_cast<const ui::QueueTableView*>(view)) {
        const auto& folded = queue_view->collapsedGroups();
        layout.collapsed = QStringList{folded.begin(), folded.end()};
        layout.collapsed.sort();
    }
    const auto* model = qobject_cast<const LocalListModel*>(view->model());
    auto* header = view->horizontalHeader();
    layout.columns.reserve(static_cast<std::size_t>(header->count()));
    for (int visual = 0; visual < header->count(); ++visual) {
        const auto logical = header->logicalIndex(visual);
        const auto id = model != nullptr ? model->columnId(logical) : trackColumnId(logical);
        if (id.isEmpty()) {
            continue;
        }
        const auto saved = std::ranges::find(state.columns, id, &ui::TrackViewColumnLayout::id);
        // Qt reports zero for hidden sections. Preserve the preferred width so
        // toggling a column on does not collapse it to the minimum width.
        // Beside-the-rows covers fix the gutter and number widths; what the
        // user chose for them stays for the other presentations.
        const bool fixed =
            state.presentation == ui::TrackViewPresentation::albums_side_artwork &&
            (logical == local_artwork_column || logical == local_track_number_column);
        const auto width = (view->isColumnHidden(logical) || fixed) && saved != state.columns.end()
                               ? saved->width
                               : header->sectionSize(logical);
        layout.columns.push_back(ui::TrackViewColumnLayout{
            .id = id,
            .width = std::max(24, width),
            .visible = saved != state.columns.end() && (logical == local_play_count_column ||
                                                        logical == local_last_played_column)
                           ? saved->visible
                           : !view->isColumnHidden(logical),
        });
    }
    return layout;
}

void BenchMainWindow::chooseListView(const QString& id) {
    auto* tab = currentListTab();
    const auto definition = findListView(id);
    if (tab == nullptr || applying_track_view_layout_ || !definition) {
        return;
    }
    tab->view_layout_persistence_protected = false;
    tab->preserved_view_layout.clear();
    // The tab's widths, but a view chosen that says how wide a column starts
    // has it so.
    auto widths = tab->view_layout.columns;
    std::erase_if(widths, [&definition](const ui::TrackViewColumnLayout& column) {
        const auto found =
            std::ranges::find(definition->columns, column.id.toStdString(), &lists::ViewColumn::id);
        return found != definition->columns.end() && found->width > 0;
    });
    applyTrackViewLayout(*tab, Workspace::trackViewLayoutFor(*definition, widths));
    workspace_->schedulePersist();
}

void BenchMainWindow::arrangeTab(ListTab& tab, ui::TrackViewLayout layout) {
    tab.view_layout_persistence_protected = false;
    tab.preserved_view_layout.clear();
    layout.arranged = true;
    applyTrackViewLayout(tab, layout);
    workspace_->schedulePersist();
}

namespace {

// The view with its columns in the tab's order, shown as the tab shows them.
[[nodiscard]] lists::ListView arrangedAs(lists::ListView view, const ui::TrackViewLayout& layout) {
    std::vector<lists::ViewColumn> columns;
    columns.reserve(view.columns.size());
    for (const auto& arranged :
         Workspace::trackViewLayoutFor(view, layout.columns, layout.arranged).columns) {
        auto column =
            *std::ranges::find(view.columns, arranged.id.toStdString(), &lists::ViewColumn::id);
        column.visible = arranged.visible;
        columns.push_back(std::move(column));
    }
    view.columns = std::move(columns);
    return view;
}

} // namespace

bool BenchMainWindow::saveListLayouts(const std::vector<lists::ListView>& own) {
    if (auto saved = saveCustomListViews(own); !saved) {
        statusBar()->showMessage(QString::fromStdString(saved.error().message), 7'000);
        return false;
    }
    return true;
}

void BenchMainWindow::saveTabLayoutAs(const QString& wanted, const QString& label) {
    promptTextDialog(this, tr("Save as new layout"), label, wanted, [this](const QString& entered) {
        auto* tab = currentListTab();
        const auto from = tab != nullptr ? findListView(tab->view_layout.view) : std::nullopt;
        if (!from) {
            return;
        }
        const auto name = entered.trimmed();
        if (name.isEmpty() || listViewNameTaken(listViews(), name)) {
            saveTabLayoutAs(name, name.isEmpty() ? tr("A layout needs a name:")
                                                 : tr("There is a layout “%1” already. "
                                                      "Another name:")
                                                       .arg(name));
            return;
        }
        auto own = customListViews();
        if (!own) {
            statusBar()->showMessage(QString::fromStdString(own.error().message), 7'000);
            return;
        }
        auto made = arrangedAs(*from, captureTrackViewLayout(*tab));
        made.id = newListViewId().toStdString();
        made.name = name.toStdString();
        made.builtin = false;
        own->push_back(made);
        if (saveListLayouts(*own)) {
            applyTrackViewLayout(*tab,
                                 Workspace::trackViewLayoutFor(made, tab->view_layout.columns));
            workspace_->schedulePersist();
        }
    });
}

void BenchMainWindow::saveTabLayout() {
    auto* tab = currentListTab();
    auto own = customListViews();
    if (tab == nullptr || !own) {
        return;
    }
    const auto found =
        std::ranges::find(*own, tab->view_layout.view.toStdString(), &lists::ListView::id);
    if (found == own->end()) {
        return;
    }
    *found = arrangedAs(*found, captureTrackViewLayout(*tab));
    // Every tab of it is drawn again (ListViewCatalog::changed), this one as
    // the layout has it now.
    if (saveListLayouts(*own)) {
        workspace_->schedulePersist();
    }
}

void BenchMainWindow::redrawListViews() {
    for (auto& tab : workspace_->list_tabs_) {
        applyTrackViewLayout(*tab, tab->view_layout);
    }
}

void BenchMainWindow::setTrackColumnVisible(const QString& column_id, const bool visible) {
    auto* tab = currentListTab();
    if (tab == nullptr || applying_track_view_layout_) {
        return;
    }
    auto layout = captureTrackViewLayout(*tab);
    const auto found = std::ranges::find(layout.columns, column_id, &ui::TrackViewColumnLayout::id);
    // The last column shown stays.
    const auto shown = std::ranges::count_if(layout.columns, [](const auto& column) {
        return column.visible && column.id != QStringLiteral("artwork");
    });
    if (found == layout.columns.end() || found->visible == visible ||
        (!visible && shown == 1 && column_id != QStringLiteral("artwork"))) {
        refreshTrackViewActions();
        return;
    }
    found->visible = visible;
    arrangeTab(*tab, std::move(layout));
}

void BenchMainWindow::sortListByColumn(QTableView* view, const int logical) {
    ListTab* tab = nullptr;
    for (auto& candidate : workspace_->list_tabs_) {
        if (candidate->view == view) {
            tab = candidate.get();
        }
    }
    if (tab == nullptr || tab->model == nullptr || logical == local_artwork_column) {
        return;
    }
    const auto id = tab->model->columnId(logical);
    auto compiled = compiledListView(tab->view_layout.view);
    if (id.isEmpty() || !compiled) {
        return;
    }
    // Again, nothing else changed: the other way.
    const auto descending = tab->sorted_by == id &&
                            tab->sorted_revision == tab->model->contentRevision() &&
                            !tab->sorted_descending;
    const auto title = tab->model->headerData(logical, Qt::Horizontal, Qt::DisplayRole).toString();
    const auto label =
        descending ? tr("Sort by %1, descending").arg(title) : tr("Sort by %1").arg(title);
    const auto revision = tab->model->contentRevision();
    const auto document = tab->document.id;
    QtConcurrent::run([compiled, rows = tab->model->viewRows(), column = id.toStdString(),
                       descending]() -> core::Result<std::vector<int>> {
        std::vector<lists::ViewRow> views;
        views.reserve(rows.size());
        for (const auto& row : rows) {
            views.push_back(row.view());
        }
        auto keys = lists::list_sort_keys(*compiled, column, views);
        if (!keys) {
            return std::unexpected(std::move(keys.error()));
        }
        return lists::list_sort_order(*keys, descending);
    })
        .then(this, [this, document, id, descending, revision, label,
                     title](core::Result<std::vector<int>> order) {
            auto* sorted = workspace_->tabForDocument(document);
            if (sorted == nullptr) {
                return;
            }
            if (!order) {
                statusBar()->showMessage(order.error().code == core::ErrorCode::unsupported
                                             ? tr("%1 cannot sort a list").arg(title)
                                             : QString::fromStdString(order.error().message),
                                         5'000);
                return;
            }
            // Changed while it was sorted: not sorted from what it was.
            if (sorted->model->contentRevision() != revision) {
                statusBar()->showMessage(tr("The list changed while it was sorted; sort it again"),
                                         5'000);
                return;
            }
            sorted->model->applyPermutation(*order, label);
            sorted->sorted_by = id;
            sorted->sorted_descending = descending;
            sorted->sorted_revision = sorted->model->contentRevision();
            workspace_->markTabDirty(*sorted);
            workspace_->syncArtwork(*sorted);
            refreshSelectionStatus();
        });
}

void BenchMainWindow::copyTrackViewLayoutToAllTabs() {
    auto* source = currentListTab();
    if (source == nullptr) {
        return;
    }
    const auto layout = captureTrackViewLayout(*source);
    for (auto& tab : workspace_->list_tabs_) {
        tab->view_layout_persistence_protected = false;
        tab->preserved_view_layout.clear();
        applyTrackViewLayout(*tab, layout);
    }
    workspace_->schedulePersist();
}

void BenchMainWindow::rebuildListViewActions() {
    if (track_layout_menu_ == nullptr || track_presentation_group_ == nullptr) {
        return;
    }
    for (auto* action : track_presentation_group_->actions()) {
        delete action;
    }
    bool own = false;
    for (const auto& definition : listViews()) {
        const auto id = QString::fromStdString(definition.id);
        auto* action = new QAction(QString::fromStdString(definition.name), track_layout_menu_);
        action->setObjectName(QStringLiteral("action-list-layout-%1").arg(id));
        action->setCheckable(true);
        action->setData(id);
        track_presentation_group_->addAction(action);
        track_layout_menu_->insertAction(
            definition.builtin ? own_layouts_heading_ : track_layout_changed_heading_, action);
        own = own || !definition.builtin;
        connect(action, &QAction::triggered, this, [this, id] { chooseListView(id); });
    }
    own_layouts_heading_->setVisible(own);
    refreshTrackViewActions();
}

void BenchMainWindow::refreshTrackViewActions() {
    // Not before the whole menu is made.
    if (track_layout_new_lists_action_ == nullptr) {
        return;
    }
    auto* tab = currentListTab();
    const auto available = tab != nullptr;
    for (auto* action : {track_layout_copy_action_, track_layout_new_lists_action_}) {
        action->setEnabled(available);
    }
    for (auto* action : track_presentation_group_->actions()) {
        action->setEnabled(available);
    }
    for (auto it = track_column_actions_.cbegin(); it != track_column_actions_.cend(); ++it) {
        // The cover column follows the layout's artwork, not this menu.
        it.value()->setVisible(it.key() != QStringLiteral("artwork"));
        it.value()->setEnabled(available);
    }
    const bool changed = available && tab->view_layout.arranged;
    const auto* shipped =
        available ? lists::shipped_list_view(tab->view_layout.view.toStdString()) : nullptr;
    for (auto* action :
         {track_layout_changed_heading_, track_layout_save_as_action_, track_layout_back_action_}) {
        action->setVisible(changed);
    }
    track_layout_save_action_->setVisible(changed && shipped == nullptr);
    const bool grouped =
        available && static_cast<ui::QueueTableView*>(tab->view)->albumGroupingEnabled();
    collapse_groups_action_->setVisible(grouped);
    expand_groups_action_->setVisible(grouped);
    if (!available) {
        return;
    }
    const auto layout = captureTrackViewLayout(*tab);
    // The layout shown, checked: shipped or the user's own.
    for (auto* action : track_presentation_group_->actions()) {
        const QSignalBlocker blocker{action};
        const bool current = action->data().toString() == layout.view;
        action->setChecked(current);
        if (current && changed) {
            track_layout_changed_heading_->setText(
                tr("“%1”, changed in this tab").arg(action->text()));
        }
    }
    {
        const QSignalBlocker blocker{track_layout_new_lists_action_};
        track_layout_new_lists_action_->setChecked(layout.view == newListsViewId());
    }

    for (const auto& column : layout.columns) {
        auto* action = track_column_actions_.value(column.id, nullptr);
        if (action == nullptr) {
            continue;
        }
        const QSignalBlocker blocker{action};
        action->setChecked(column.visible);
    }
}

// The layout's own columns, after the built-in ones, as the menu opens.
void BenchMainWindow::fillExpressionColumns() {
    qDeleteAll(std::exchange(expression_column_actions_, {}));
    const auto* tab = currentListTab();
    if (tab == nullptr || tab->model == nullptr || tab->model->expressionColumnCount() == 0) {
        return;
    }
    expression_column_actions_ << track_columns_menu_->addSeparator();
    const auto layout = captureTrackViewLayout(*tab);
    for (int column = local_column_count; column < tab->model->columnCount(); ++column) {
        const auto id = tab->model->columnId(column);
        auto* action = track_columns_menu_->addAction(
            tab->model->headerData(column, Qt::Horizontal, Qt::DisplayRole).toString());
        action->setObjectName(QStringLiteral("action-track-column-%1").arg(id));
        action->setCheckable(true);
        const auto found = std::ranges::find(layout.columns, id, &ui::TrackViewColumnLayout::id);
        action->setChecked(found != layout.columns.end() && found->visible);
        connect(action, &QAction::toggled, this,
                [this, id](const bool shown) { setTrackColumnVisible(id, shown); });
        expression_column_actions_ << action;
    }
}

void BenchMainWindow::showTrackViewHeaderMenu(QTableView* view, const QPoint& position) {
    if (view == nullptr) {
        return;
    }
    tabs_->setCurrentWidget(view);
    track_layout_menu_->popup(view->horizontalHeader()->mapToGlobal(position));
}

void BenchMainWindow::manageListLayouts() {
    auto* tab = currentListTab();
    // A few of the list's rows, and their covers, to preview.
    std::vector<LocalTrackRow> sample;
    QHash<QString, QImage> covers;
    if (tab != nullptr && tab->model != nullptr) {
        const auto& rows = tab->model->rows();
        sample.assign(rows.begin(), rows.begin() + static_cast<std::ptrdiff_t>(
                                                       std::min<std::size_t>(rows.size(), 40U)));
        covers = tab->model->artworks();
    }
    QHash<QString, int> tabs;
    for (const auto& listed : workspace_->list_tabs_) {
        ++tabs[listed->view_layout.view];
    }
    auto* dialog = new ListLayoutsDialog(listViews(),
                                         tab != nullptr ? tab->view_layout.view : newListsViewId(),
                                         std::move(tabs), std::move(sample), covers, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setTabOpen(tab != nullptr);
    dialog->setDefault(newListsViewId());
    if (workspace_->preset_service_ != nullptr) {
        workspace_->preset_service_->savedSearches(
            std::nullopt, false,
            [dialog = QPointer{dialog}](const std::vector<persistence::SavedSearch>& searches,
                                        const QString&) {
                if (!dialog) {
                    return;
                }
                QHash<QString, QStringList> using_it;
                for (const auto& search : searches) {
                    using_it[QString::fromStdString(search.list_view)]
                        << QString::fromStdString(search.name);
                }
                dialog->setSearches(std::move(using_it));
            });
    }
    // The preview's play counts, from the list's engine.
    if (tab != nullptr) {
        auto* preview = dialog->previewModel();
        connect(preview, &LocalListModel::factsWanted, dialog,
                [this, preview, engine = EngineKey::of(tab->document)] {
                    workspace_->loadListFacts(*preview, engine);
                });
    }
    connect(dialog, &ListLayoutsDialog::saved, this,
            [this](const std::vector<lists::ListView>& own, const QString& default_id) {
                const auto known = [&own](const QString& id) {
                    const auto text = id.toStdString();
                    return lists::shipped_list_view(text) != nullptr ||
                           std::ranges::contains(own, text, &lists::ListView::id);
                };
                // A tab whose layout was removed looks as a new list does.
                for (auto& listed : workspace_->list_tabs_) {
                    if (!known(listed->view_layout.view)) {
                        listed->view_layout.view = default_id;
                        listed->view_layout.arranged = false;
                    }
                }
                if (saveListLayouts(own)) {
                    setNewListsViewId(default_id);
                    refreshTrackViewActions();
                }
                workspace_->schedulePersist();
            });
    connect(dialog, &ListLayoutsDialog::chosen, this, &BenchMainWindow::chooseListView);
    dialog->open();
}

// The table the tab strip is currently showing, whichever kind of list it
// holds. Selection-driven actions ask this rather than each surface.
QTableView* BenchMainWindow::activeTrackView() {
    if (auto* tab = currentListTab()) {
        return tab->view;
    }
    return nullptr;
}

// Delete and Play are menubar actions, so their enabled state has to follow
// the selection continuously — not only when a context menu happens to open.
void BenchMainWindow::refreshSelectionActions() {
    auto* view = activeTrackView();
    const auto has_selection = view != nullptr && view->selectionModel() != nullptr &&
                               !view->selectionModel()->selectedRows().isEmpty();
    // Delete also takes Up Next's chosen tracks while the keyboard is there.
    const auto up_next_selection = up_next_ && up_next_->view()->selectionModel()->hasSelection();
    if (remove_selected_action_ != nullptr) {
        remove_selected_action_->setEnabled(has_selection || up_next_selection);
    }
    if (play_selected_action_ != nullptr) {
        play_selected_action_->setEnabled(view != nullptr && view->currentIndex().isValid());
    }
}

void BenchMainWindow::refreshSelectionStatus() {
    if (tabs_) {
        auto* source = qobject_cast<QTableView*>(tabs_->currentWidget());
        const bool can_queue = source && source->selectionModel() &&
                               !source->selectionModel()->selectedRows().isEmpty() &&
                               qobject_cast<LocalListModel*>(source->model()) != nullptr;
        for (const auto& name :
             {QStringLiteral("action-queue-next"), QStringLiteral("action-queue-end")})
            if (auto* action = findChild<QAction*>(name))
                action->setEnabled(can_queue);
    }
    refreshSelectionActions();
    if (selection_status_ == nullptr) {
        return;
    }
    auto* tab = currentListTab();
    const bool viewed = tab != nullptr && tab->view->selectionModel() != nullptr;
    std::vector<int> rows;
    if (viewed) {
        for (const auto& index : tab->view->selectionModel()->selectedRows()) {
            rows.push_back(index.row());
        }
    }
    if (properties_action_ != nullptr) {
        properties_action_->setEnabled(!rows.empty());
    }
    if (convert_action_ != nullptr) {
        convert_action_->setEnabled(!rows.empty());
    }
    if (identify_action_ != nullptr) {
        identify_action_->setEnabled(viewed && tab->model->rowCount() > 0);
    }
    const bool locatable = viewed && (tab->view->currentIndex().isValid() || !rows.empty()) &&
                           canLocate(EngineKey::of(tab->document));
    for (auto* locate : {locate_artist_action_, locate_album_action_}) {
        if (locate != nullptr) {
            locate->setEnabled(locatable);
        }
    }
    const auto summary = workspace_->selectionSummary(viewed ? tab : nullptr, rows);
    selection_status_->setText(summary.text);
    selection_status_->setToolTip(summary.tooltip);
}

} // namespace trackknife::bench
