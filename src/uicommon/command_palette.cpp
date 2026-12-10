// SPDX-License-Identifier: GPL-3.0-only

#include "uicommon/command_palette.hpp"
#include "uicommon/colour_mix.hpp"
#include "workspace/command_search.hpp"

#include <QAction>
#include <QApplication>
#include <QDialogButtonBox>
#include <QFrame>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QPainter>
#include <QPushButton>
#include <QSet>
#include <QSettings>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QVBoxLayout>
#include <QWidgetAction>

#include <algorithm>

namespace trackknife::ui {
namespace {
constexpr int shortcut_role = Qt::UserRole + 1;

class PaletteRule final : public QWidget {
  public:
    explicit PaletteRule(QWidget* parent) : QWidget(parent) { setFixedHeight(1); }

  protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter{this};
        painter.fillRect(rect(), mix(palette().color(QPalette::Window),
                                     palette().color(QPalette::WindowText), 0.14));
    }
};

class CommandDelegate final : public QStyledItemDelegate {
  public:
    using QStyledItemDelegate::QStyledItemDelegate;

    [[nodiscard]] QSize sizeHint(const QStyleOptionViewItem& option,
                                 const QModelIndex& index) const override {
        auto size = QStyledItemDelegate::sizeHint(option, index);
        size.setHeight(std::max(30, option.fontMetrics.height() + 14));
        return size;
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& supplied,
               const QModelIndex& index) const override {
        QStyleOptionViewItem option(supplied);
        initStyleOption(&option, index);
        const auto& palette = option.palette;
        const auto base = palette.color(QPalette::Base);
        const auto ink = palette.color(QPalette::Text);
        const auto accent = palette.color(QPalette::Highlight);
        const bool selected = option.state.testFlag(QStyle::State_Selected);
        const bool hovered = option.state.testFlag(QStyle::State_MouseOver);

        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        if (selected) {
            painter->fillRect(option.rect, mix(base, accent, 0.22));
            painter->fillRect(
                QRect{option.rect.left(), option.rect.top() + 4, 3, option.rect.height() - 8},
                accent);
        } else if (hovered) {
            painter->fillRect(option.rect, mix(base, ink, 0.06));
        } else {
            painter->fillRect(option.rect, base);
        }

        auto area = option.rect.adjusted(12, 0, -12, 0);
        if (!option.icon.isNull()) {
            const int icon_extent = 16;
            const QRect icon_rect{area.left(), area.center().y() - icon_extent / 2, icon_extent,
                                  icon_extent};
            option.icon.paint(painter, icon_rect);
            area.setLeft(icon_rect.right() + 8);
        }

        // Right-aligned keycap pill for the shortcut, when present.
        const auto shortcut = index.data(shortcut_role).toString();
        if (!shortcut.isEmpty()) {
            auto key_font = option.font;
            key_font.setPointSizeF(std::max(7.5, key_font.pointSizeF() - 1.0));
            const QFontMetrics key_metrics{key_font};
            const int pill_w = key_metrics.horizontalAdvance(shortcut) + 14;
            const int pill_h = std::min(area.height() - 8, key_metrics.height() + 6);
            const QRectF pill_rect{static_cast<double>(area.right() - pill_w + 1),
                                   area.center().y() - pill_h / 2.0, static_cast<double>(pill_w),
                                   static_cast<double>(pill_h)};
            painter->setPen(QPen{mix(base, ink, selected ? 0.28 : 0.18), 1.0});
            painter->setBrush(mix(base, ink, selected ? 0.12 : 0.06));
            painter->drawRoundedRect(pill_rect.adjusted(0.5, 0.5, -0.5, -0.5), 4.0, 4.0);
            painter->setFont(key_font);
            painter->setPen(selected ? ink : palette.color(QPalette::PlaceholderText));
            painter->drawText(pill_rect, Qt::AlignCenter, shortcut);
            area.setRight(static_cast<int>(pill_rect.left()) - 10);
        }

        // Split submenu breadcrumbs ("Workspace › Panels › ") from the leaf command name.
        const auto full = option.text;
        const auto sep = QStringLiteral(" › ");
        const auto split = full.lastIndexOf(sep);
        auto leaf_font = option.font;
        leaf_font.setWeight(QFont::DemiBold);
        const QFontMetrics leaf_metrics{leaf_font};

        if (split > 0) {
            const auto prefix = full.left(split + sep.size());
            const auto leaf = full.mid(split + sep.size());
            const auto prefix_max = std::max(0, area.width() / 2);
            const auto shown_prefix =
                option.fontMetrics.elidedText(prefix, Qt::ElideLeft, prefix_max);
            const int prefix_w = option.fontMetrics.horizontalAdvance(shown_prefix);
            painter->setFont(option.font);
            painter->setPen(palette.color(QPalette::PlaceholderText));
            painter->drawText(area, Qt::AlignLeft | Qt::AlignVCenter, shown_prefix);

            const auto leaf_rect = area.adjusted(prefix_w, 0, 0, 0);
            painter->setFont(leaf_font);
            painter->setPen(ink);
            painter->drawText(
                leaf_rect, Qt::AlignLeft | Qt::AlignVCenter,
                leaf_metrics.elidedText(leaf, Qt::ElideRight, std::max(0, leaf_rect.width())));
        } else {
            painter->setFont(leaf_font);
            painter->setPen(ink);
            painter->drawText(
                area, Qt::AlignLeft | Qt::AlignVCenter,
                leaf_metrics.elidedText(full, Qt::ElideRight, std::max(0, area.width())));
        }
        painter->restore();
    }
};

QString commandName(const QAction* action) {
    auto name = action->text();
    name.remove(QLatin1Char('&'));
    return name.trimmed();
}

// What the list shows: the command, under the submenus it is in -- not the
// menu bar's own menu, which only the search looks at.
QString shownName(const PaletteCommand& command) {
    auto parts = command.path.mid(1);
    parts.append(commandName(command.action));
    return parts.join(QStringLiteral(" › "));
}

void collect(const QList<QAction*>& actions, const QStringList& path,
             const QList<QPointer<QAction>>& menus, QList<PaletteCommand>& into,
             QSet<const QAction*>& seen) {
    for (auto* action : actions) {
        // Separators, and headings drawn as widgets, are not commands.
        if (action == nullptr || action->isSeparator() ||
            qobject_cast<QWidgetAction*>(action) != nullptr || seen.contains(action)) {
            continue;
        }
        seen.insert(action);
        if (const auto* menu = action->menu(); menu != nullptr) {
            auto below = menus;
            below.append(action);
            collect(menu->actions(), path + QStringList{commandName(action)}, below, into, seen);
            continue;
        }
        // The palette's own entry would only open it again.
        if (commandName(action).isEmpty() ||
            action->objectName() == QStringLiteral("action-command-palette")) {
            continue;
        }
        into.append(PaletteCommand{.action = action, .path = path, .menus = menus});
    }
}
} // namespace

QList<PaletteCommand> windowCommands(const QMainWindow& window) {
    QList<PaletteCommand> commands;
    QSet<const QAction*> seen;
    if (const auto* bar = window.menuBar(); bar != nullptr) {
        collect(bar->actions(), {}, {}, commands, seen);
    }
    collect(window.actions(), {}, {}, commands, seen);
    return commands;
}

CommandPalette::CommandPalette(const QList<QAction*>& actions, QWidget* parent)
    : CommandPalette(
          [&actions] {
              QList<PaletteCommand> commands;
              QSet<const QAction*> seen;
              collect(actions, {}, {}, commands, seen);
              return commands;
          }(),
          parent) {}

CommandPalette::CommandPalette(QList<PaletteCommand> commands, QWidget* parent)
    : QDialog(parent), commands_(std::move(commands)) {
    commands_.removeIf([](const PaletteCommand& command) { return !command.action; });
    std::ranges::sort(commands_, {},
                      [](const auto& command) { return shownName(command).toCaseFolded(); });
    setObjectName(QStringLiteral("command-palette"));
    setWindowTitle(tr("Commands"));
    static constexpr auto geometry_key = "dialogs/command-palette/geometry";
    if (const auto saved = QSettings{}.value(QString::fromLatin1(geometry_key)).toByteArray();
        saved.isEmpty() || !restoreGeometry(saved)) {
        resize(620, 480);
    }
    connect(this, &QDialog::finished, this,
            [this] { QSettings{}.setValue(QString::fromLatin1(geometry_key), saveGeometry()); });

    filter_ = new QLineEdit(this);
    filter_->setObjectName(QStringLiteral("command-filter"));
    filter_->setPlaceholderText(tr("Find a command by name or shortcut…"));
    filter_->setAccessibleName(tr("Command search"));
    filter_->setClearButtonEnabled(true);
    auto filter_font = filter_->font();
    filter_font.setPointSizeF(filter_font.pointSizeF() * 1.08);
    filter_->setFont(filter_font);
    filter_->installEventFilter(this);
    results_ = new QListWidget(this);
    results_->setObjectName(QStringLiteral("command-results"));
    results_->setAccessibleName(tr("Matching commands"));
    results_->setFrameShape(QFrame::NoFrame);
    results_->setMouseTracking(true);
    results_->setUniformItemSizes(true);
    results_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    results_->setItemDelegate(new CommandDelegate(results_));
    status_ = new QLabel(this);
    status_->setObjectName(QStringLiteral("command-status"));
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    status_->setForegroundRole(QPalette::PlaceholderText);
    auto* hint = new QLabel(tr("Change shortcuts in Settings → Shortcuts."), this);
    hint->setForegroundRole(QPalette::PlaceholderText);
    auto hint_font = hint->font();
    hint_font.setPointSizeF(std::max(7.5, hint_font.pointSizeF() - 1.0));
    hint->setFont(hint_font);
    status_->setFont(hint_font);
    buttons_ = new QDialogButtonBox(QDialogButtonBox::Close, this);
    run_ = buttons_->addButton(tr("Run"), QDialogButtonBox::AcceptRole);
    run_->setObjectName(QStringLiteral("command-run"));
    run_->setDefault(true);
    if (auto* close = buttons_->button(QDialogButtonBox::Close); close != nullptr) {
        close->setAutoDefault(false);
    }
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(14, 14, 14, 12);
    layout->setSpacing(8);
    layout->addWidget(filter_);
    layout->addWidget(new PaletteRule(this));
    layout->addWidget(results_, 1);
    layout->addWidget(new PaletteRule(this));
    layout->addWidget(status_);
    layout->addWidget(hint);
    layout->addWidget(buttons_);

    connect(filter_, &QLineEdit::textChanged, this, &CommandPalette::rebuild);
    connect(results_, &QListWidget::currentRowChanged, this, &CommandPalette::updateSelection);
    connect(results_, &QListWidget::itemActivated, this, [this] { runCurrent(); });
    connect(run_, &QPushButton::clicked, this, &CommandPalette::runCurrent);
    connect(buttons_, &QDialogButtonBox::rejected, this, &QDialog::reject);
    // A command, or a menu it is in, greyed out, hidden or gone changes
    // what is offered. The pointers clear themselves; indexes stay.
    QSet<const QAction*> watched;
    for (const auto& command : commands_) {
        auto watch = command.menus;
        watch.append(command.action);
        for (const auto& action : watch) {
            if (!action || watched.contains(action.data())) {
                continue;
            }
            watched.insert(action.data());
            connect(action, &QAction::changed, this, &CommandPalette::rebuild);
            connect(action, &QObject::destroyed, this, [this, pointer = action.data()] {
                for (auto& each : commands_) {
                    if (each.action == pointer) {
                        each.action.clear();
                    }
                    for (auto& menu : each.menus) {
                        if (menu == pointer) {
                            menu.clear();
                        }
                    }
                }
                rebuild();
            });
        }
    }
    rebuild();
    filter_->setFocus();
}

void CommandPalette::rebuild() {
    const QPointer<QAction> selected = currentAction();
    results_->clear();
    int selected_row = -1;
    for (qsizetype index = 0; index < commands_.size(); ++index) {
        const auto& command = commands_[index];
        if (!available(command))
            continue;
        const auto& action = command.action;
        const auto shortcut = action->shortcut().toString(QKeySequence::NativeText);
        auto label = shownName(command);
        // The menu bar's menu is searched too: "playback output" finds the
        // speakers.
        const auto searched = command.path.join(QLatin1Char(' ')) + QLatin1Char(' ') + label;
        if (!bench::commandMatches(filter_->text(), searched, shortcut, action->objectName()))
            continue;
        if (action->isCheckable() && action->isChecked())
            label += tr(" · On");
        auto* item = new QListWidgetItem(action->icon(), label, results_);
        item->setData(Qt::UserRole, index);
        item->setData(shortcut_role, shortcut);
        item->setData(Qt::AccessibleTextRole, label + QLatin1Char(' ') + shortcut);
        item->setToolTip(action->toolTip());
        if (action == selected)
            selected_row = results_->count() - 1;
    }
    if (results_->count() > 0)
        results_->setCurrentRow(selected_row >= 0 ? selected_row : 0);
    updateSelection();
}

QAction* CommandPalette::currentAction() const {
    const auto* item = results_->currentItem();
    if (!item)
        return nullptr;
    const auto index = item->data(Qt::UserRole).toLongLong();
    return index >= 0 && index < commands_.size() ? commands_[index].action.data() : nullptr;
}

bool CommandPalette::available(const PaletteCommand& command) const {
    const auto usable = [](const QPointer<QAction>& action) {
        return action && action->isVisible() && action->isEnabled();
    };
    // A menu gone took its commands with it.
    return usable(command.action) && std::ranges::all_of(command.menus, usable);
}

void CommandPalette::updateSelection() {
    const auto* action = currentAction();
    run_->setEnabled(action && action->isEnabled() && action->isVisible());
    status_->setText(!action ? tr("No matching command")
                     : !action->isEnabled()
                         ? tr("Unavailable for the current selection or connection.")
                     : action->statusTip().isEmpty() ? tr("Press Enter to run this command.")
                                                     : action->statusTip());
}

bool CommandPalette::eventFilter(QObject* watched, QEvent* event) {
    if (watched == filter_ && event->type() == QEvent::KeyPress) {
        const auto* key = static_cast<QKeyEvent*>(event);
        if (key->key() == Qt::Key_Down || key->key() == Qt::Key_Up) {
            if (results_->count() > 0)
                results_->setCurrentRow(
                    std::clamp(results_->currentRow() + (key->key() == Qt::Key_Down ? 1 : -1), 0,
                               results_->count() - 1));
            return true;
        }
    }
    return QDialog::eventFilter(watched, event);
}

void CommandPalette::runCurrent() {
    const QPointer<QAction> action = currentAction();
    if (!action || !action->isEnabled() || !action->isVisible())
        return;
    accept();
    if (action)
        action->trigger();
}
} // namespace trackknife::ui
