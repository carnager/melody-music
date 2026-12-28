// SPDX-License-Identifier: GPL-3.0-only

#include "lists_panel.hpp"

#include "bench/themed_icon.hpp"

#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEvent>
#include <QHeaderView>
#include <QScrollBar>

#include <algorithm>
#include <utility>

namespace trackknife::bench {

namespace {

constexpr int id_role = Qt::UserRole;
constexpr int engine_role = Qt::UserRole + 1;
constexpr int heading_role = Qt::UserRole + 2;

} // namespace

ListsPanel::ListsPanel(QWidget* parent) : QTreeWidget(parent) {
    setObjectName(QStringLiteral("bench-lists-panel"));
    setAccessibleName(QStringLiteral("Lists"));
    setColumnCount(2);
    setHeaderHidden(true);
    setRootIsDecorated(false);
    setIndentation(0);
    setUniformRowHeights(false);
    // A press folds; a second one would fold it back.
    setExpandsOnDoubleClick(false);
    setAutoExpandDelay(600);
    setFrameShape(QFrame::NoFrame);
    setSelectionMode(QAbstractItemView::SingleSelection);
    setAcceptDrops(true);
    setDropIndicatorShown(true);
    setDragDropMode(QAbstractItemView::DropOnly);
    setContextMenuPolicy(Qt::CustomContextMenu);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    header()->setStretchLastSection(false);
    header()->setSectionResizeMode(0, QHeaderView::Stretch);
    header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    connect(this, &QTreeWidget::currentItemChanged, this,
            [this](QTreeWidgetItem* item, QTreeWidgetItem*) {
                if (presenting_ || item == nullptr) {
                    return;
                }
                if (!idOf(item).isEmpty()) {
                    emit listChosen(engineOf(item), idOf(item));
                }
            });
    connect(this, &QTreeWidget::itemClicked, this, [](QTreeWidgetItem* item) {
        if (isHeading(item)) {
            item->setExpanded(!item->isExpanded());
        }
    });
    connect(this, &QTreeWidget::itemExpanded, this,
            [this](QTreeWidgetItem* item) { headingFolded(item, false); });
    connect(this, &QTreeWidget::itemCollapsed, this,
            [this](QTreeWidgetItem* item) { headingFolded(item, true); });
}

void ListsPanel::present(const std::vector<Group>& groups, const QString& current_id) {
    presenting_ = true;
    const auto scrolled = verticalScrollBar()->value();
    clear();
    const auto quiet = palette().color(QPalette::PlaceholderText);
    // As high as the library's rows, so the two tabs read alike.
    const auto height = fontMetrics().height() + 12;
    const auto playlist_icon = themedIcon(u"view-media-playlist|audio-x-generic|sp:SP_FileIcon");
    const auto favourite_icon = themedIcon(u"emblem-favorite|starred|sp:SP_DialogYesButton");
    const auto playing_icon = themedIcon(u"media-playback-start|sp:SP_MediaPlay");
    QTreeWidgetItem* chosen = nullptr;
    for (const auto& group : groups) {
        auto* parent = invisibleRootItem();
        if (!group.name.isEmpty()) {
            parent = new QTreeWidgetItem(this, {group.name});
            parent->setData(0, heading_role, true);
            parent->setData(0, engine_role, group.engine.text());
            parent->setFlags(Qt::ItemIsEnabled);
            auto font = this->font();
            font.setPointSizeF(font.pointSizeF() * 0.9);
            parent->setFont(0, font);
            parent->setForeground(0, quiet);
            parent->setSizeHint(0, QSize{0, height});
            parent->setFirstColumnSpanned(true);
        }
        for (const auto& list : group.lists) {
            auto* item = new QTreeWidgetItem(
                parent, {list.name + (list.dirty ? QStringLiteral(" *") : QString{}),
                         list.tracks >= 0 ? QString::number(list.tracks) : QString{}});
            item->setData(0, id_role, list.id);
            item->setData(0, engine_role, group.engine.text());
            item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDropEnabled);
            item->setSizeHint(0, QSize{0, height});
            item->setForeground(1, quiet);
            item->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
            item->setIcon(0,
                          list.playing ? playing_icon
                          : list.name.compare(QStringLiteral("Favorites"), Qt::CaseInsensitive) == 0
                              ? favourite_icon
                              : playlist_icon);
            if (list.open || !list.saved) {
                auto font = item->font(0);
                font.setItalic(!list.saved);
                if (list.open) {
                    font.setWeight(QFont::DemiBold);
                }
                item->setFont(0, font);
            }
            item->setToolTip(
                0, QStringLiteral("%1 · %2%3%4")
                       .arg(list.saved ? tr("Saved playlist") : tr("Working playlist"),
                            list.tracks == 1
                                ? QStringLiteral("1 track")
                                : QStringLiteral("%1 tracks").arg(std::max(list.tracks, 0)),
                            list.open ? QStringLiteral(" · open") : QString{},
                            list.dirty ? QStringLiteral(" · modified") : QString{}));
            if (list.id == current_id) {
                chosen = item;
            }
        }
        if (group.lists.empty()) {
            auto* note = new QTreeWidgetItem(
                parent, {group.note.isEmpty() ? QStringLiteral("No lists") : group.note});
            note->setFlags(Qt::NoItemFlags);
            note->setFirstColumnSpanned(true);
            note->setForeground(0, quiet);
            note->setTextAlignment(0, Qt::AlignCenter);
            note->setSizeHint(0, QSize{0, height * 3});
        }
    }
    setFilter(filter_);
    // Not one folded away: making it current would unfold it.
    if (chosen != nullptr && (chosen->parent() == nullptr || chosen->parent()->isExpanded())) {
        setCurrentItem(chosen);
    }
    verticalScrollBar()->setValue(scrolled);
    presenting_ = false;
}

bool ListsPanel::isHeading(const QTreeWidgetItem* item) {
    return item != nullptr && item->data(0, heading_role).toBool();
}

void ListsPanel::headingFolded(QTreeWidgetItem* heading, const bool folded) {
    heading->setIcon(0, themedIcon(folded ? u"go-next|arrow-right|sp:SP_ArrowRight"
                                          : u"go-down|arrow-down|sp:SP_ArrowDown"));
    // Unfolded for a search is not what was asked for.
    if (presenting_ || !filter_.isEmpty()) {
        return;
    }
    const auto engine = engineOf(heading).text();
    folded_.removeAll(engine);
    if (folded) {
        folded_.push_back(engine);
    }
    emit foldedChanged(folded_);
}

void ListsPanel::changeEvent(QEvent* event) {
    QTreeWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange ||
        event->type() == QEvent::ApplicationPaletteChange) {
        refreshPaletteColors();
    }
}

void ListsPanel::refreshPaletteColors() {
    const auto quiet = palette().color(QPalette::PlaceholderText);
    const auto apply = [&](QTreeWidgetItem* item, auto& self) -> void {
        if (item == nullptr) {
            return;
        }
        if (!item->text(1).isEmpty()) {
            item->setForeground(1, quiet);
        }
        if (!(item->flags() & Qt::ItemIsSelectable)) {
            item->setForeground(0, quiet);
        }
        for (int i = 0; i < item->childCount(); ++i) {
            self(item->child(i), self);
        }
    };
    for (int i = 0; i < topLevelItemCount(); ++i) {
        apply(topLevelItem(i), apply);
    }
}

void ListsPanel::setFilter(const QString& text) {
    filter_ = text.trimmed();
    for (auto* item : findItems(QStringLiteral("*"), Qt::MatchWildcard | Qt::MatchRecursive)) {
        if (!idOf(item).isEmpty()) {
            item->setHidden(!filter_.isEmpty() &&
                            !item->text(0).contains(filter_, Qt::CaseInsensitive));
        }
    }
    const bool presenting = std::exchange(presenting_, true);
    for (int index = 0; index < topLevelItemCount(); ++index) {
        auto* heading = topLevelItem(index);
        if (!isHeading(heading)) {
            continue;
        }
        bool any = false;
        for (int child = 0; child < heading->childCount(); ++child) {
            any = any || !heading->child(child)->isHidden();
        }
        const bool open = !filter_.isEmpty() || !folded_.contains(engineOf(heading).text());
        heading->setHidden(!any);
        heading->setExpanded(open);
        headingFolded(heading, !open);
    }
    presenting_ = presenting;
}

QString ListsPanel::idOf(const QTreeWidgetItem* item) {
    return item == nullptr ? QString{} : item->data(0, id_role).toString();
}

EngineKey ListsPanel::engineOf(const QTreeWidgetItem* item) {
    return item != nullptr ? EngineKey::fromText(item->data(0, engine_role).toString())
                           : EngineKey{};
}

bool ListsPanel::offer(QDropEvent* event) {
    auto* item = itemAt(event->position().toPoint());
    if (item == nullptr || idOf(item).isEmpty() || !drop_handler_ ||
        !drop_handler_(event, engineOf(item), idOf(item))) {
        event->ignore();
        return false;
    }
    return true;
}

void ListsPanel::dragEnterEvent(QDragEnterEvent* event) {
    // Taken for now: whether it lands depends on the row it is moved over.
    event->acceptProposedAction();
}

void ListsPanel::dragMoveEvent(QDragMoveEvent* event) {
    QTreeWidget::dragMoveEvent(event);
    static_cast<void>(offer(event));
}

void ListsPanel::dropEvent(QDropEvent* event) { static_cast<void>(offer(event)); }

} // namespace trackknife::bench
