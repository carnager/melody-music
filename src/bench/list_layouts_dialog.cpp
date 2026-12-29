// SPDX-License-Identifier: GPL-3.0-only

#include "bench/list_layouts_dialog.hpp"

#include "bench/dialog_helpers.hpp"
#include "bench/list_view_editor.hpp"
#include "workspace/list_view_definitions.hpp"

#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace trackknife::bench {
namespace {

constexpr int id_role = Qt::UserRole;

[[nodiscard]] QString text(const std::string& value) { return QString::fromStdString(value); }

} // namespace

ListLayoutsDialog::ListLayoutsDialog(std::vector<lists::ListView> views, const QString& current,
                                     QHash<QString, int> tabs, std::vector<LocalTrackRow> rows,
                                     const QHash<QString, QImage>& covers, QWidget* parent)
    : QDialog(parent), views_(std::move(views)), tabs_(std::move(tabs)) {
    setObjectName(QStringLiteral("bench-list-layouts"));
    setWindowTitle(tr("List layouts"));
    rememberDialogGeometry(this, QStringLiteral("dialogs/list-layouts"), {1'200, 800});
    for (const auto& view : views_) {
        saved_names_.insert(text(view.id), text(view.name));
    }

    auto* splitter = new QSplitter(this);
    splitter->setChildrenCollapsible(false);
    auto* side = new QWidget(splitter);
    list_ = new QTreeWidget(side);
    list_->setObjectName(QStringLiteral("list-layouts-list"));
    list_->setAccessibleName(tr("List layouts"));
    list_->setColumnCount(2);
    list_->setHeaderHidden(true);
    list_->setRootIsDecorated(false);
    list_->setItemsExpandable(false);
    list_->setExpandsOnDoubleClick(false);
    list_->setIndentation(12);
    list_->header()->setStretchLastSection(false);
    list_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    list_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    auto* add_new = new QPushButton(tr("New"), side);
    add_new->setObjectName(QStringLiteral("list-layouts-new"));
    auto* copy = new QPushButton(tr("Copy"), side);
    copy->setObjectName(QStringLiteral("list-layouts-copy"));
    remove_ = new QPushButton(tr("Remove"), side);
    remove_->setObjectName(QStringLiteral("list-layouts-remove"));
    make_default_ = new QPushButton(tr("Make default"), side);
    make_default_->setObjectName(QStringLiteral("list-layouts-default"));
    make_default_->setToolTip(tr("New lists start in the default layout"));
    auto* actions = new QHBoxLayout;
    actions->addWidget(add_new);
    actions->addWidget(copy);
    actions->addWidget(remove_);
    auto* side_layout = new QVBoxLayout(side);
    side_layout->setContentsMargins(0, 0, 0, 0);
    side_layout->addWidget(list_, 1);
    side_layout->addLayout(actions);
    side_layout->addWidget(make_default_);

    editor_ = new ListViewEditor(std::move(rows), covers, splitter);
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes({270, 930});

    problems_ = new QLabel(this);
    problems_->setObjectName(QStringLiteral("list-layouts-problems"));
    problems_->setWordWrap(true);
    problems_->setTextFormat(Qt::PlainText);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    save_ = buttons->button(QDialogButtonBox::Save);
    save_->setObjectName(QStringLiteral("list-layouts-save"));
    use_ = buttons->addButton(tr("Use in this tab"), QDialogButtonBox::ActionRole);
    use_->setObjectName(QStringLiteral("list-layouts-use"));
    use_->setToolTip(tr("Saves the layouts and shows the current tab in the chosen one"));

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(splitter, 1);
    layout->addWidget(problems_);
    layout->addWidget(buttons);
    disableAutoDefault(this);

    connect(list_, &QTreeWidget::currentItemChanged, this, &ListLayoutsDialog::showCurrent);
    connect(editor_, &ListViewEditor::changed, this, &ListLayoutsDialog::takeEdit);
    connect(add_new, &QPushButton::clicked, this,
            [this] { add(*lists::shipped_list_view(lists::columns_view_id), tr("New layout")); });
    connect(copy, &QPushButton::clicked, this, [this] {
        if (const auto* view = this->current()) {
            add(*view, tr("%1 (copy)").arg(text(view->name)));
        }
    });
    connect(remove_, &QPushButton::clicked, this, [this] {
        const auto* view = this->current();
        if (view == nullptr || view->builtin) {
            return;
        }
        const auto used = usedBy(*view);
        if (used.isEmpty()) {
            removeCurrent();
            return;
        }
        confirmDialog(
            this, tr("Remove layout"), tr("“%1” is used by %2.").arg(text(view->name), used),
            tr("Remove"), [this] { removeCurrent(); }, QMessageBox::Question,
            tr("They will use the default layout."), QStringLiteral("list-layouts-confirm-remove"));
    });
    connect(make_default_, &QPushButton::clicked, this, [this] {
        dirty_ = true;
        setDefault(text(shown_));
    });
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        if (save()) {
            accept();
        }
    });
    connect(use_, &QPushButton::clicked, this, [this] {
        const auto id = text(shown_);
        if (!dirty_ || save()) {
            emit chosen(id);
            accept();
        }
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    fillList();
    select(std::ranges::contains(views_, current.toStdString(), &lists::ListView::id)
               ? current.toStdString()
               : views_.front().id);
}

LocalListModel* ListLayoutsDialog::previewModel() const noexcept { return editor_->previewModel(); }

void ListLayoutsDialog::setDefault(const QString& id) {
    default_ = id.toStdString();
    for (int group = 0; group < list_->topLevelItemCount(); ++group) {
        auto* heading = list_->topLevelItem(group);
        for (int row = 0; row < heading->childCount(); ++row) {
            describe(*heading->child(row));
        }
    }
    check();
}

// What it is used for, beside its name.
void ListLayoutsDialog::describe(QTreeWidgetItem& item) const {
    const auto id = item.data(0, id_role).toString();
    QStringList uses;
    if (id.toStdString() == default_) {
        uses << tr("default");
    }
    if (const auto count = tabs_.value(id); count > 0) {
        uses << (count == 1 ? tr("1 tab") : tr("%1 tabs").arg(count));
    }
    item.setText(1, uses.join(QStringLiteral(" · ")));
}

void ListLayoutsDialog::setTabOpen(const bool open) {
    tab_open_ = open;
    check();
}

lists::ListView* ListLayoutsDialog::current() {
    const auto found = std::ranges::find(views_, shown_, &lists::ListView::id);
    return found == views_.end() ? nullptr : &*found;
}

void ListLayoutsDialog::fillList() {
    const QSignalBlocker blocker{list_};
    list_->clear();
    const auto heading = [this](const QString& name) {
        auto* item = new QTreeWidgetItem(list_, {name});
        item->setFlags(Qt::ItemIsEnabled);
        auto font = item->font(0);
        font.setBold(true);
        item->setFont(0, font);
        item->setFirstColumnSpanned(true);
        item->setExpanded(true);
        return item;
    };
    QTreeWidgetItem* shipped = heading(tr("Shipped"));
    QTreeWidgetItem* own = nullptr;
    for (const auto& view : views_) {
        if (!view.builtin && own == nullptr) {
            own = heading(tr("Yours"));
        }
        auto* item = new QTreeWidgetItem(view.builtin ? shipped : own, {text(view.name)});
        item->setData(0, id_role, text(view.id));
        item->setForeground(1, palette().color(QPalette::PlaceholderText));
        describe(*item);
    }
    list_->expandAll();
}

void ListLayoutsDialog::select(const std::string& id) {
    for (int group = 0; group < list_->topLevelItemCount(); ++group) {
        auto* heading = list_->topLevelItem(group);
        for (int row = 0; row < heading->childCount(); ++row) {
            if (heading->child(row)->data(0, id_role).toString() == text(id)) {
                list_->setCurrentItem(heading->child(row));
                return;
            }
        }
    }
}

void ListLayoutsDialog::showCurrent() {
    const auto* item = list_->currentItem();
    const auto id = item != nullptr ? item->data(0, id_role).toString().toStdString() : "";
    // A heading is no layout: the one shown stays.
    if (id.empty()) {
        return;
    }
    shown_ = id;
    if (const auto* view = current()) {
        editor_->setView(*view);
    }
    check();
}

void ListLayoutsDialog::takeEdit() {
    auto* view = current();
    if (view == nullptr || view->builtin) {
        return;
    }
    *view = editor_->view();
    dirty_ = true;
    if (auto* item = list_->currentItem();
        item != nullptr && item->data(0, id_role).toString() == text(shown_)) {
        item->setText(0, text(view->name));
    }
    check();
}

void ListLayoutsDialog::add(lists::ListView view, const QString& name) {
    view.builtin = false;
    view.id = newListViewId().toStdString();
    view.name = freeListViewName(views_, name).toStdString();
    const auto id = view.id;
    views_.push_back(std::move(view));
    dirty_ = true;
    fillList();
    select(id);
    editor_->chooseName();
}

void ListLayoutsDialog::removeCurrent() {
    const auto found = std::ranges::find(views_, shown_, &lists::ListView::id);
    if (found == views_.end() || found->builtin) {
        return;
    }
    // The next one, or the one before the last.
    if (found->id == default_) {
        default_ = default_list_view_id.toStdString();
    }
    const auto next = views_.erase(found);
    const auto id = next != views_.end() ? next->id : views_.back().id;
    dirty_ = true;
    fillList();
    select(id);
}

QString ListLayoutsDialog::usedBy(const lists::ListView& view) const {
    QStringList users;
    if (const auto count = tabs_.value(text(view.id)); count > 0) {
        users << (count == 1 ? tr("1 tab") : tr("%1 tabs").arg(count));
    }
    if (const auto searches = searches_.value(text(view.id)); !searches.isEmpty()) {
        users << (searches.size() == 1
                      ? tr("the saved search “%1”").arg(searches.front())
                      : tr("the saved searches “%1”").arg(searches.join(tr("”, “"))));
    }
    return users.join(tr(" and "));
}

QStringList ListLayoutsDialog::problems(const lists::ListView& view) const {
    if (view.builtin) {
        return {};
    }
    auto found = listViewProblems(view);
    const auto name = text(view.name);
    if (!name.isEmpty() && saved_names_.value(text(view.id)) != name &&
        listViewNameTaken(views_, name, view.id)) {
        found.prepend(tr("There is a layout “%1” already").arg(name));
    }
    return found;
}

void ListLayoutsDialog::check() {
    const auto* shown = current();
    remove_->setEnabled(shown != nullptr && !shown->builtin);
    make_default_->setEnabled(shown != nullptr && shown->id != default_);
    // What is wrong with the one shown, then with another left so.
    QStringList messages = shown != nullptr ? problems(*shown) : QStringList{};
    for (const auto& view : views_) {
        if (view.id == shown_) {
            continue;
        }
        for (const auto& problem : problems(view)) {
            messages << tr("“%1”: %2").arg(text(view.name), problem);
        }
    }
    problems_->setText(messages.join(QLatin1Char('\n')));
    problems_->setVisible(!messages.isEmpty());
    save_->setEnabled(dirty_ && messages.isEmpty());
    use_->setEnabled(tab_open_ && messages.isEmpty());
}

bool ListLayoutsDialog::save() {
    check();
    if (!problems_->text().isEmpty()) {
        return false;
    }
    std::vector<lists::ListView> own;
    std::ranges::copy_if(views_, std::back_inserter(own),
                         [](const lists::ListView& view) { return !view.builtin; });
    emit saved(own, text(default_));
    return true;
}

} // namespace trackknife::bench
