// SPDX-License-Identifier: GPL-3.0-only
#include "bench/up_next_panel.hpp"

#include "bench/dialog_helpers.hpp"
#include "bench/trackknife_style.hpp"
#include "uicommon/queue_table_view.hpp"
#include "workspace/workspace.hpp"

#include <QLabel>
#include <QMenu>
#include <QSet>
#include <QToolBar>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace trackknife::bench {

using audio::RequestEdit;

UpNextPanel::UpNextPanel(Workspace& workspace, QAction* toggle, QWidget* parent)
    : QWidget(parent), workspace_(workspace), model_(new LocalListModel(this)),
      view_(new ui::QueueTableView(this)) {
    setObjectName(QStringLiteral("bench-up-next"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    // A bar: what this is, and whose, with how many wait.
    auto* heading = new QHBoxLayout;
    heading->setContentsMargins(12, 5, 6, 5);
    heading->setSpacing(10);
    auto* title = new QLabel(QStringLiteral("Up Next"), this);
    auto font = title->font();
    font.setWeight(QFont::DemiBold);
    title->setFont(font);
    heading->addWidget(title);
    status_ = new QLabel(this);
    status_->setObjectName(QStringLiteral("up-next-status"));
    status_->setForegroundRole(QPalette::PlaceholderText);
    heading->addWidget(status_, 1);
    auto* close = new QToolButton(this);
    close->setObjectName(QStringLiteral("up-next-close"));
    close->setAutoRaise(true);
    close->setIcon(QIcon::fromTheme(QStringLiteral("window-close")));
    close->setToolTip(QStringLiteral("Close Up Next"));
    close->setAccessibleName(close->toolTip());
    connect(close, &QToolButton::clicked, toggle, [toggle] { toggle->setChecked(false); });
    heading->addWidget(close);
    layout->addLayout(heading);
    layout->addWidget(makeHairlineRule(this));
    view_->setObjectName(QStringLiteral("up-next-tracks"));
    view_->setModel(model_);
    view_->setEmptyMessage(tr("Nothing waiting"),
                           tr("Drag tracks here from a list or the library."));
    view_->setDragDropMode(QAbstractItemView::DragDrop);
    view_->setDragEnabled(true);
    view_->setAcceptDrops(true);
    view_->setDropIndicatorShown(true);
    view_->setDragDropOverwriteMode(false);
    view_->setDefaultDropAction(Qt::MoveAction);
    view_->setReorderCallback([this](const QVariantList&, int destination) {
        editSelection(RequestEdit::drop, destination);
    });
    const auto playRequest = [this](const QModelIndex& index) {
        if (index.isValid() && revision_ == workspace_.playback_.requests.revision())
            workspace_.playUpNextRow(index.row());
    };
    view_->setActivateCallback(playRequest);
    layout->addWidget(view_, 1);
    // Footer: the edits on the left, the way back to the list on the right,
    // under a hairline.
    auto* footer = new RuledFrame(this);
    footer->setObjectName(QStringLiteral("up-next-footer"));
    auto* footer_layout = new QHBoxLayout(footer);
    footer_layout->setContentsMargins(4, 4, 8, 4);
    footer_layout->setSpacing(4);
    toolbar_ = new QToolBar(footer);
    toolbar_->setObjectName(QStringLiteral("up-next-toolbar"));
    toolbar_->setIconSize(QSize(16, 16));
    toolbar_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    auto button = [&](const QString& text, const QString& icon, auto callback) {
        auto* action = toolbar_->addAction(QIcon::fromTheme(icon), text);
        connect(action, &QAction::triggered, this, callback);
        return action;
    };
    remove_ = button(QStringLiteral("Remove from Up Next"), QStringLiteral("list-remove"),
                     [this] { editSelection(RequestEdit::remove); });
    remove_->setObjectName(QStringLiteral("up-next-remove"));
    move_up_ = button(QStringLiteral("Move up"), QStringLiteral("go-up"),
                      [this] { editSelection(RequestEdit::move_up); });
    move_up_->setObjectName(QStringLiteral("up-next-move-up"));
    move_down_ = button(QStringLiteral("Move down"), QStringLiteral("go-down"),
                        [this] { editSelection(RequestEdit::move_down); });
    move_down_->setObjectName(QStringLiteral("up-next-move-down"));
    toolbar_->addSeparator();
    clear_ = button(QStringLiteral("Clear pending tracks"), QStringLiteral("edit-clear"),
                    [this] { workspace_.clearUpNext(); });
    clear_->setObjectName(QStringLiteral("up-next-clear"));
    undo_ = button(QStringLiteral("Undo"), QStringLiteral("edit-undo"),
                   [this] { workspace_.undoUpNext(); });
    undo_->setObjectName(QStringLiteral("up-next-undo"));
    // Its buttons always shown: the way back gives up width first.
    toolbar_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    footer_layout->addWidget(toolbar_);
    footer_layout->addStretch(1);
    resume_ = new QToolButton(footer);
    resume_->setObjectName(QStringLiteral("up-next-return"));
    resume_->setText(QStringLiteral("Back to the list"));
    resume_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    resume_->setIcon(QIcon::fromTheme(QStringLiteral("go-next")));
    resume_->setLayoutDirection(Qt::RightToLeft);
    resume_->setAutoRaise(true);
    footer_layout->addWidget(resume_);
    layout->addWidget(footer);
    connect(resume_, &QToolButton::clicked, &workspace_, &Workspace::returnToList);
    // Delete is Edit › Remove selected's, which takes Up Next's tracks while
    // the keyboard is here: a second action on the same key made Qt fire
    // neither.
    view_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(view_, &QWidget::customContextMenuRequested, this,
            [this, playRequest](const QPoint& point) {
                QMenu menu(view_);
                auto* play = menu.addAction(
                    QIcon::fromTheme(QStringLiteral("media-playback-start")), tr("Play"));
                play->setEnabled(view_->isEnabled() && view_->currentIndex().isValid());
                connect(play, &QAction::triggered, this, [this, playRequest] {
                    const auto index = view_->currentIndex();
                    if (index.isValid())
                        playRequest(index);
                });
                menu.addSeparator();
                menu.addActions(toolbar_->actions());
                menu.exec(view_->viewport()->mapToGlobal(point));
            });
    connect(view_->selectionModel(), &QItemSelectionModel::selectionChanged, this,
            &UpNextPanel::refreshSelection);
    connect(&workspace_.covers_, &CoverLoader::loaded, this,
            [this](const QString& key, const QImage& image) {
                if (image.isNull())
                    return;
                for (int row = 0; row < model_->rowCount(); ++row) {
                    if (model_->groupKey(row) == key) {
                        model_->setArtwork(key, image);
                        break;
                    }
                }
            });
}

void UpNextPanel::editSelection(RequestEdit action, int destination) {
    std::vector<bool> selected(ids_.size());
    for (const auto& index : view_->selectionModel()->selectedRows()) {
        selected[static_cast<std::size_t>(index.row())] = true;
    }
    workspace_.editUpNext(revision_, action, selected, destination);
}

void UpNextPanel::refreshSelection() {
    const auto selected = view_->selectionModel()->selectedRows();
    const auto count = model_->rowCount();
    int first = count, last = -1;
    for (const auto& index : selected) {
        first = std::min(first, index.row());
        last = std::max(last, index.row());
    }
    remove_->setEnabled(!selected.empty());
    move_up_->setEnabled(!selected.empty() && first > 0);
    move_down_->setEnabled(!selected.empty() && last + 1 < count);
}

void UpNextPanel::replaceRows() {
    auto* selection = view_->selectionModel();
    QSet<std::uint64_t> selected;
    for (const auto& index : selection->selectedRows()) {
        selected.insert(ids_[static_cast<std::size_t>(index.row())]);
    }
    const auto& requests = workspace_.playback_.requests;
    std::vector<LocalTrackRow> rows;
    rows.reserve(requests.pending().size());
    ids_.clear();
    for (const auto& entry : requests.pending()) {
        rows.push_back(entry.source);
        ids_.push_back(entry.id);
    }
    revision_ = requests.revision();
    model_->replaceRows(std::move(rows));
    QItemSelection kept;
    for (int row = 0; row < model_->rowCount(); ++row) {
        if (selected.contains(ids_[static_cast<std::size_t>(row)])) {
            const auto index = model_->index(row, local_title_column);
            kept.select(index, index);
        }
    }
    if (!kept.isEmpty()) {
        selection->select(kept, QItemSelectionModel::Select | QItemSelectionModel::Rows);
        selection->setCurrentIndex(kept.front().topLeft(), QItemSelectionModel::NoUpdate);
    }
    refreshSelection();
}

void UpNextPanel::refresh() {
    if (revision_ != workspace_.playback_.requests.revision()) {
        replaceRows();
    }
    for (int row = 0; row < model_->rowCount(); ++row) {
        const auto key = model_->groupKey(row);
        if (!model_->hasArtwork(key)) {
            const auto& track = model_->rows()[static_cast<std::size_t>(row)];
            if (auto cover = workspace_.coverFor(track, workspace_.up_next_engine_);
                !cover.isNull()) {
                model_->setArtwork(key, cover);
            }
        }
    }
    const auto heading = workspace_.upNextHeading();
    clear_->setEnabled(model_->rowCount() > 0);
    undo_->setEnabled(heading.can_undo);
    status_->setText(heading.status);
    status_->setToolTip(heading.status_tooltip);
    const auto room =
        std::max(48, width() - toolbar_->sizeHint().width() - resume_->iconSize().width() - 36);
    resume_->setText(resume_->fontMetrics().elidedText(heading.back, Qt::ElideRight, room));
    resume_->setToolTip(heading.back_tooltip);
    resume_->setEnabled(heading.back_enabled);
}

} // namespace trackknife::bench
