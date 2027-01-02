// SPDX-License-Identifier: GPL-3.0-only

#include "bench/search_dialog.hpp"

#include "bench/bench_main_window_helpers.hpp"
#include "bench/dialog_helpers.hpp"
#include "uicommon/colour_mix.hpp"
#include "workspace/list_view_definitions.hpp"

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#include <algorithm>
#include <map>
#include <ranges>
#include <set>
#include <utility>

namespace trackknife::bench {
namespace {

class SearchResultDelegate final : public QStyledItemDelegate {
  public:
    using QStyledItemDelegate::QStyledItemDelegate;

    [[nodiscard]] QSize sizeHint(const QStyleOptionViewItem& option,
                                 const QModelIndex& index) const override {
        auto size = QStyledItemDelegate::sizeHint(option, index);
        size.setHeight(std::max(28, option.fontMetrics.height() + 10));
        return size;
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        const auto& palette = option.palette;
        const auto base = palette.color(QPalette::Base);
        const auto ink = palette.color(QPalette::Text);
        const auto accent = palette.color(QPalette::Highlight);
        const bool heading = !(index.flags() & Qt::ItemIsSelectable);
        const bool selected = !heading && option.state.testFlag(QStyle::State_Selected);
        const bool hovered = !heading && option.state.testFlag(QStyle::State_MouseOver);

        painter->save();
        if (selected) {
            painter->fillRect(option.rect, ui::mix(base, accent, 0.22));
            painter->fillRect(
                QRect{option.rect.left(), option.rect.top() + 3, 3, option.rect.height() - 6},
                accent);
        } else if (hovered) {
            painter->fillRect(option.rect, ui::mix(base, ink, 0.06));
        } else {
            painter->fillRect(option.rect, base);
        }

        const auto area = option.rect.adjusted(10, 0, -10, 0);
        auto font = option.font;
        if (heading) {
            font.setWeight(QFont::DemiBold);
            font.setPointSizeF(std::max(7.5, font.pointSizeF() - 0.5));
            painter->setPen(palette.color(QPalette::PlaceholderText));
        } else {
            painter->setPen(ink);
        }
        painter->setFont(font);
        const QFontMetrics metrics{font};
        painter->drawText(
            area, Qt::AlignLeft | Qt::AlignVCenter,
            metrics.elidedText(index.data().toString(), Qt::ElideRight, std::max(0, area.width())));
        painter->restore();
    }
};

} // namespace

SearchDialog::SearchDialog(const CatalogueSource& library, PresetService& preset_service,
                           EngineKey library_engine, TabAccess tab_access, QWidget* parent)
    : QDialog(parent), library_engine_(library_engine),
      session_(new SearchSession(library, preset_service, std::move(library_engine),
                                 std::move(tab_access), this)) {
    setWindowTitle(QStringLiteral("Search"));
    setObjectName(QStringLiteral("bench-search-dialog"));
    setModal(false);
    rememberDialogGeometry(this, QStringLiteral("dialogs/search"), {720, 480});

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(14, 14, 14, 12);
    layout->setSpacing(8);
    auto* top = new QHBoxLayout;
    scope_ = new QComboBox(this);
    scope_->setObjectName(QStringLiteral("bench-search-scope"));
    for (const auto& scope : session_->scopes()) {
        scope_->addItem(scope.label, scope.value);
    }
    top->addWidget(scope_);
    input_ = new QLineEdit(this);
    input_->setObjectName(QStringLiteral("bench-search-input"));
    input_->setClearButtonEnabled(true);
    input_->setPlaceholderText(QStringLiteral("Search…"));
    top->addWidget(input_, 1);
    query_mode_ = new QCheckBox(QStringLiteral("Query"), this);
    query_mode_->setObjectName(QStringLiteral("bench-search-query-mode"));
    query_mode_->setToolTip(
        QStringLiteral("Interpret the input as a tkq query, e.g. genre HAS jazz AND date "
                       "GREATER 1990. Library history: HISTORY(albumplaycount) EQUAL 0, or "
                       "HISTORY(albumdayssinceplayed) GREATER 180."));
    query_mode_->setChecked(session_->queryMode());
    top->addWidget(query_mode_);
    layout->addLayout(top);

    auto* presets = new QPushButton(QStringLiteral("Presets"), this);
    presets->setObjectName(QStringLiteral("bench-search-presets"));
    presets->setToolTip(
        QStringLiteral("Choose a starting point; adjust the query and Save as… to keep it"));
    auto* preset_menu = new QMenu(presets);
    preset_menu->setObjectName(QStringLiteral("bench-search-presets-menu"));
    presets->setMenu(preset_menu);
    connect(preset_menu, &QMenu::aboutToShow, this,
            [this, preset_menu] { populatePresets(preset_menu); });

    auto* saved = new QHBoxLayout;
    saved->setSpacing(6);
    saved->addWidget(presets);
    saved_searches_ = new QComboBox(this);
    saved_searches_->setObjectName(QStringLiteral("bench-search-saved"));
    saved_searches_->setAccessibleName(QStringLiteral("Saved searches"));
    saved_searches_->addItem(QStringLiteral("Saved searches…"));
    saved->addWidget(saved_searches_, 1);
    save_search_ = new QPushButton(QStringLiteral("Save as…"), this);
    save_search_->setObjectName(QStringLiteral("bench-search-save"));
    saved->addWidget(save_search_);

    saved_more_ = new QToolButton(this);
    saved_more_->setObjectName(QStringLiteral("bench-search-saved-more"));
    saved_more_->setText(QStringLiteral("\u22EF"));
    saved_more_->setToolTip(QStringLiteral("Manage selected saved search"));
    saved_more_->setAccessibleName(saved_more_->toolTip());
    saved_more_->setPopupMode(QToolButton::InstantPopup);
    auto* saved_menu = new QMenu(saved_more_);
    update_search_ = saved_menu->addAction(QStringLiteral("Update saved search"));
    update_search_->setObjectName(QStringLiteral("bench-search-update"));
    update_search_->setToolTip(QStringLiteral(
        "Replace the selected saved search with the current query, mode, and scope"));
    rename_search_ = saved_menu->addAction(QStringLiteral("Rename…"));
    rename_search_->setObjectName(QStringLiteral("bench-search-rename"));
    saved_menu->addSeparator();
    delete_search_ = saved_menu->addAction(QStringLiteral("Delete…"));
    delete_search_->setObjectName(QStringLiteral("bench-search-delete"));
    saved_more_->setMenu(saved_menu);
    saved->addWidget(saved_more_);
    layout->addLayout(saved);

    saved_status_ = new QLabel(session_->savedStatus(), this);
    saved_status_->setObjectName(QStringLiteral("bench-search-saved-status"));
    saved_status_->setTextFormat(Qt::PlainText);
    saved_status_->setWordWrap(true);
    saved_status_->setForegroundRole(QPalette::PlaceholderText);
    saved_status_->setVisible(!saved_status_->text().isEmpty());
    layout->addWidget(saved_status_);
    connect(saved_searches_, &QComboBox::currentIndexChanged, session_,
            &SearchSession::selectSaved);
    connect(saved_searches_, &QComboBox::activated, session_, &SearchSession::useSaved);
    connect(save_search_, &QPushButton::clicked, this, [this] {
        promptTextDialog(this, QStringLiteral("Save search"), QStringLiteral("Name:"),
                         session_->suggestedName(), [this](const QString& value) {
                             if (const auto name = value.trimmed(); !name.isEmpty()) {
                                 session_->saveAs(name);
                             }
                         });
    });
    connect(update_search_, &QAction::triggered, session_, &SearchSession::update);
    connect(rename_search_, &QAction::triggered, this, [this] {
        promptTextDialog(this, QStringLiteral("Rename search"), QStringLiteral("Name:"),
                         session_->selectedName(),
                         [this](const QString& value) { session_->rename(value.trimmed()); });
    });
    connect(delete_search_, &QAction::triggered, this, [this] {
        confirmDialog(this, QStringLiteral("Delete saved search"), session_->deleteQuestion(),
                      QStringLiteral("Delete"), [this] { session_->remove(); });
    });

    error_ = new ErrorBanner(this);
    error_->setObjectName(QStringLiteral("bench-search-error"));
    error_->hide();
    layout->addWidget(error_);

    layout->addWidget(makeHairlineRule(this));
    results_ = new QListWidget(this);
    results_->setObjectName(QStringLiteral("bench-search-results"));
    results_->setFrameShape(QFrame::NoFrame);
    results_->setMouseTracking(true);
    results_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    results_->setItemDelegate(new SearchResultDelegate(results_));
    results_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    results_->setUniformItemSizes(true);
    results_->setLayoutMode(QListView::Batched);
    results_->setContextMenuPolicy(Qt::CustomContextMenu);
    layout->addWidget(results_, 1);
    layout->addWidget(makeHairlineRule(this));

    status_ = new QLabel(this);
    status_->setObjectName(QStringLiteral("bench-search-status"));
    status_->setForegroundRole(QPalette::PlaceholderText);
    status_->setWordWrap(true);
    layout->addWidget(status_);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    if (auto* close = buttons->button(QDialogButtonBox::Close); close != nullptr) {
        close->setObjectName(QStringLiteral("bench-search-close"));
    }
    open_button_ =
        buttons->addButton(QStringLiteral("Open results in tab"), QDialogButtonBox::ActionRole);
    open_button_->setObjectName(QStringLiteral("bench-search-open-tab"));
    open_button_->setEnabled(false);
    connect(open_button_, &QPushButton::clicked, this,
            [this] { session_->openAll(LocalLibraryAction::new_list); });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::close);
    // How a new tab of the results looks; saved with the search.
    list_view_ = new QComboBox(this);
    list_view_->setObjectName(QStringLiteral("bench-search-list-view"));
    list_view_->setToolTip(
        QStringLiteral("The layout a new tab of these results opens in; kept with a saved search"));
    auto* list_view_label = new QLabel(QStringLiteral("List layout"), this);
    list_view_label->setBuddy(list_view_);
    auto* bottom = new QHBoxLayout;
    bottom->addWidget(list_view_label);
    bottom->addWidget(list_view_);
    bottom->addWidget(buttons, 1);
    layout->addLayout(bottom);
    disableAutoDefault(this);
    fillListViews();
    connect(&ListViewCatalog::instance(), &ListViewCatalog::changed, this,
            &SearchDialog::fillListViews);
    connect(list_view_, &QComboBox::activated, this,
            [this] { session_->setListView(list_view_->currentData().toString()); });

    connect(input_, &QLineEdit::textChanged, session_, &SearchSession::setText);
    connect(scope_, &QComboBox::currentIndexChanged, session_, &SearchSession::setScope);
    connect(query_mode_, &QCheckBox::toggled, session_, &SearchSession::setQueryMode);
    connect(session_, &SearchSession::changed, this, &SearchDialog::sync);
    connect(session_, &SearchSession::savedChanged, this, &SearchDialog::syncSaved);
    connect(session_, &SearchSession::resultsChanged, this, &SearchDialog::syncResults);
    connect(session_, &SearchSession::rowsRequested, this, &SearchDialog::rowsRequested);

    // The standard destinations, selection-scoped.
    connect(results_, &QListWidget::customContextMenuRequested, this, [this](const QPoint& point) {
        if (results_->selectedItems().isEmpty()) {
            return;
        }
        QMenu menu{this};
        menu.setObjectName(QStringLiteral("bench-search-context-menu"));
        const auto add = [this, &menu](const QString& text, const char* name,
                                       const LocalLibraryAction action) {
            auto* entry = menu.addAction(text);
            entry->setObjectName(QString::fromLatin1(name));
            connect(entry, &QAction::triggered, this, [this, action] { openSelected(action); });
        };
        add(QStringLiteral("Add to current tab"), "action-search-append",
            LocalLibraryAction::append);
        add(QStringLiteral("Insert next in current tab"), "action-search-next",
            LocalLibraryAction::next);
        add(QStringLiteral("Replace current tab"), "action-search-replace",
            LocalLibraryAction::replace);
        add(QStringLiteral("Open in new tab"), "action-search-new-tab",
            LocalLibraryAction::new_list);
        menu.exec(results_->mapToGlobal(point));
    });
    connect(results_, &QListWidget::itemActivated, this,
            [this](QListWidgetItem*) { openSelected(LocalLibraryAction::append); });
    sync();
    syncSaved();
}

void SearchDialog::focusInput() { input_->setFocus(Qt::ShortcutFocusReason); }

void SearchDialog::showEvent(QShowEvent* event) {
    QDialog::showEvent(event);
    focusInput();
    // QDialog may restore the previous focus widget after showEvent returns.
    QTimer::singleShot(0, this, &SearchDialog::focusInput);
}

SearchDialog::~SearchDialog() = default;

void SearchDialog::populatePresets(QMenu* menu) {
    // clear() removes menu actions but can retain their owned submenus.
    const auto groups = menu->findChildren<QMenu*>(QString{}, Qt::FindDirectChildrenOnly);
    for (auto* group : groups)
        delete group;
    menu->clear();
    const auto presets = SearchSession::presetGroups();
    for (const auto& group : presets) {
        auto* submenu = menu->addMenu(group.topic);
        for (const auto& preset : group.presets) {
            auto* action = submenu->addAction(preset.title);
            action->setObjectName(QStringLiteral("search-preset-%1").arg(preset.id));
            connect(action, &QAction::triggered, this,
                    [this, index = preset.index] { usePreset(index); });
        }
    }
    if (presets.empty()) {
        menu->addAction(QStringLiteral("No presets supported in this scope"))->setEnabled(false);
    }
}

void SearchDialog::usePreset(const int preset) {
    const auto input = SearchSession::presetInput(preset);
    if (input.kind == SearchSession::PresetInput::Kind::none) {
        session_->usePreset(preset, input.value);
        focusInput();
        return;
    }
    if (input.kind == SearchSession::PresetInput::Kind::integer) {
        promptIntDialog(this, input.title, input.prompt, input.value.toInt(), input.minimum,
                        input.maximum, input.step, [this, preset](const int number) {
                            session_->usePreset(preset, QString::number(number));
                            focusInput();
                        });
        return;
    }
    promptTextDialog(this, input.title, input.prompt, input.value,
                     [this, preset](const QString& value) {
                         session_->usePreset(preset, value);
                         focusInput();
                     });
}

void SearchDialog::sync() {
    {
        const QSignalBlocker input_blocker{input_};
        const QSignalBlocker scope_blocker{scope_};
        const QSignalBlocker mode_blocker{query_mode_};
        if (input_->text() != session_->text()) {
            input_->setText(session_->text());
        }
        scope_->setCurrentIndex(session_->scope());
        query_mode_->setChecked(session_->queryMode());
    }
    error_->setText(session_->error());
    error_->setVisible(!session_->error().isEmpty());
    status_->setText(session_->status());
    open_button_->setEnabled(session_->canOpen());
    // A layout since removed opens as new lists do.
    list_view_->setCurrentIndex(std::max(0, list_view_->findData(session_->listView())));
}

void SearchDialog::fillListViews() {
    list_view_->clear();
    list_view_->addItem(QStringLiteral("As new lists"), QString{});
    bool own = false;
    for (const auto& view : listViews()) {
        // The user's own after the shipped ones.
        if (!view.builtin && !std::exchange(own, true)) {
            list_view_->insertSeparator(list_view_->count());
        }
        list_view_->addItem(displayText(view.name), QString::fromStdString(view.id));
    }
    list_view_->setCurrentIndex(std::max(0, list_view_->findData(session_->listView())));
}

void SearchDialog::syncSaved() {
    const auto names = session_->savedNames();
    const auto tips = session_->savedTooltips();
    {
        const QSignalBlocker blocker{saved_searches_};
        bool same = saved_searches_->count() == names.size();
        for (int index = 0; same && index < names.size(); ++index) {
            same = saved_searches_->itemText(index) == names.at(index) &&
                   saved_searches_->itemData(index, Qt::ToolTipRole).toString() == tips.at(index);
        }
        if (!same) {
            saved_searches_->clear();
            for (int index = 0; index < names.size(); ++index) {
                saved_searches_->addItem(names.at(index));
                if (!tips.at(index).isEmpty()) {
                    saved_searches_->setItemData(index, tips.at(index), Qt::ToolTipRole);
                }
            }
        }
        saved_searches_->setCurrentIndex(session_->savedIndex());
    }
    saved_status_->setText(session_->savedStatus());
    saved_status_->setVisible(!saved_status_->text().isEmpty());
    saved_searches_->setEnabled(session_->savedAvailable());
    save_search_->setEnabled(session_->canSave());
    update_search_->setEnabled(session_->canUpdate());
    rename_search_->setEnabled(session_->canRenameOrDelete());
    delete_search_->setEnabled(session_->canRenameOrDelete());
    saved_more_->setEnabled(session_->canUpdate() || session_->canRenameOrDelete());
}

void SearchDialog::syncResults() {
    results_->clear();
    for (const auto& result : session_->results()) {
        auto* item = new QListWidgetItem(result.label, results_);
        if (result.heading) {
            item->setFlags(Qt::NoItemFlags);
            auto font = item->font();
            font.setBold(true);
            item->setFont(font);
        }
    }
    open_button_->setEnabled(session_->canOpen());
}

void SearchDialog::openSelected(const LocalLibraryAction action) {
    std::vector<int> rows;
    for (const auto* item : results_->selectedItems()) {
        rows.push_back(results_->row(item));
    }
    session_->openRows(std::move(rows), action);
}

} // namespace trackknife::bench
