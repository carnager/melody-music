// SPDX-License-Identifier: GPL-3.0-only

#include "bench/plugin_list_window.hpp"
#include "bench/dialog_helpers.hpp"
#include "uicommon/colour_mix.hpp"

#include <QClipboard>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QFrame>
#include <QGuiApplication>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>

namespace trackknife::bench {
namespace {

constexpr int detail_role = Qt::UserRole + 1;
constexpr int url_role = Qt::UserRole;

[[nodiscard]] QFont smaller(const QFont& font) {
    auto small = font;
    small.setPointSizeF(std::max(7.0, font.pointSizeF() - 1.0));
    return small;
}

class ListRule final : public QWidget {
  public:
    explicit ListRule(QWidget* parent) : QWidget(parent) { setFixedHeight(1); }

  protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter{this};
        painter.fillRect(rect(), ui::mix(palette().color(QPalette::Window),
                                         palette().color(QPalette::WindowText), 0.14));
    }
};

// A row as Up Next draws one: the text, its detail smaller beneath, and an
// arrow at the end of one with a link, which opens it.
class PluginListDelegate final : public QStyledItemDelegate {
  public:
    using QStyledItemDelegate::QStyledItemDelegate;

    [[nodiscard]] QSize sizeHint(const QStyleOptionViewItem& option,
                                 const QModelIndex& index) const override {
        auto size = QStyledItemDelegate::sizeHint(option, index);
        const QFontMetrics metrics{option.font};
        const QFontMetrics small{smaller(option.font)};
        const bool detail = !index.data(detail_role).toString().isEmpty();
        size.setHeight(metrics.height() + (detail ? small.height() + 2 : 0) + 14);
        return size;
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        const auto& palette = option.palette;
        const auto base = palette.color(QPalette::Base);
        const auto text_color = palette.color(QPalette::Text);
        painter->save();
        const bool selected = option.state.testFlag(QStyle::State_Selected);
        const bool hovered = option.state.testFlag(QStyle::State_MouseOver);
        painter->fillRect(option.rect, selected
                                           ? ui::mix(base, palette.color(QPalette::Highlight), 0.32)
                                       : hovered ? ui::mix(base, text_color, 0.06)
                                                 : base);
        if (index.row() > 0) {
            painter->setPen(ui::mix(base, text_color, 0.1));
            painter->drawLine(option.rect.left() + 10, option.rect.top(), option.rect.right() - 10,
                              option.rect.top());
        }

        const auto area = option.rect.adjusted(12, 7, -12, -7);
        const bool link = !index.data(url_role).toString().isEmpty();
        const auto arrow = link ? arrowRect(option.rect) : QRect{};
        const auto width = std::max(0, (link ? arrow.left() - 8 : area.right()) - area.left());
        const QFontMetrics metrics{option.font};
        const auto small_font = smaller(option.font);
        const QFontMetrics small{small_font};
        painter->setFont(option.font);
        painter->setPen(text_color);
        painter->drawText(QRect{area.left(), area.top(), width, metrics.height()},
                          Qt::AlignLeft | Qt::AlignVCenter,
                          metrics.elidedText(index.data().toString(), Qt::ElideRight, width));
        if (const auto detail = index.data(detail_role).toString(); !detail.isEmpty()) {
            painter->setFont(small_font);
            painter->setPen(palette.color(QPalette::PlaceholderText));
            painter->drawText(
                QRect{area.left(), area.top() + metrics.height() + 2, width, small.height()},
                Qt::AlignLeft | Qt::AlignVCenter, small.elidedText(detail, Qt::ElideRight, width));
        }
        if (link) {
            painter->setFont(option.font);
            painter->setPen(hovered || selected ? palette.color(QPalette::Highlight)
                                                : palette.color(QPalette::PlaceholderText));
            painter->drawText(arrow, Qt::AlignCenter, QStringLiteral("\u2197"));
        }
        painter->restore();
    }

    bool editorEvent(QEvent* event, QAbstractItemModel* model, const QStyleOptionViewItem& option,
                     const QModelIndex& index) override {
        if (event->type() == QEvent::MouseButtonRelease) {
            const auto* click = static_cast<QMouseEvent*>(event);
            const auto url = index.data(url_role).toString();
            if (click->button() == Qt::LeftButton && !url.isEmpty() &&
                arrowRect(option.rect).contains(click->position().toPoint())) {
                QDesktopServices::openUrl(QUrl{url});
                return true;
            }
        }
        return QStyledItemDelegate::editorEvent(event, model, option, index);
    }

  private:
    [[nodiscard]] static QRect arrowRect(const QRect& row) {
        constexpr int extent = 28;
        return QRect{row.right() - 8 - extent, row.center().y() - extent / 2, extent, extent};
    }
};

} // namespace

PluginListWindow::PluginListWindow(const QString& plugin, const PluginList& list, QWidget* parent)
    : QDialog(parent), list_(list) {
    setObjectName(QStringLiteral("bench-plugin-list"));
    setWindowTitle(plugin);
    setModal(false);
    rememberDialogGeometry(this, QStringLiteral("dialogs/plugin-list"), {520, 440});
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(14, 14, 14, 12);
    layout->setSpacing(10);

    const bool has_links =
        std::ranges::any_of(list.items, [](const auto& item) { return !item.url.isEmpty(); });
    const auto count_text = list.items.size() == 1U
                                ? QStringLiteral("1 item")
                                : QStringLiteral("%1 items").arg(list.items.size());
    const auto subtitle =
        has_links ? count_text + QStringLiteral(" · Double-click a row or click ↗ to open")
                  : count_text;
    auto* header = makeDialogHeader(list.title.isEmpty() ? plugin : list.title, subtitle, this);
    if (auto* title = header->findChild<QLabel*>(); title != nullptr) {
        title->setObjectName(QStringLiteral("bench-plugin-list-title"));
    }
    layout->addWidget(header);

    QLineEdit* filter = nullptr;
    if (list.items.size() >= 8U) {
        filter = new QLineEdit(this);
        filter->setObjectName(QStringLiteral("bench-plugin-list-filter"));
        filter->setPlaceholderText(QStringLiteral("Filter items…"));
        filter->setClearButtonEnabled(true);
        layout->addWidget(filter);
    }

    layout->addWidget(new ListRule(this));
    rows_ = new QListWidget(this);
    rows_->setObjectName(QStringLiteral("bench-plugin-list-rows"));
    rows_->setFrameShape(QFrame::NoFrame);
    rows_->setItemDelegate(new PluginListDelegate(rows_));
    rows_->setMouseTracking(true);
    rows_->setUniformItemSizes(false);
    rows_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    for (const auto& item : list.items) {
        auto* row = new QListWidgetItem(item.text, rows_);
        row->setData(detail_role, item.detail);
        if (!item.url.isEmpty()) {
            row->setToolTip(item.url);
            row->setData(url_role, item.url);
        }
    }
    if (list.items.empty()) {
        rows_->addItem(QStringLiteral("Nothing"));
        rows_->item(0)->setFlags(Qt::NoItemFlags);
    }
    if (filter != nullptr) {
        connect(filter, &QLineEdit::textChanged, this, [this](const QString& needle) {
            const auto trimmed = needle.trimmed();
            for (int row = 0; row < rows_->count(); ++row) {
                auto* item = rows_->item(row);
                const bool match =
                    trimmed.isEmpty() || item->text().contains(trimmed, Qt::CaseInsensitive) ||
                    item->data(detail_role).toString().contains(trimmed, Qt::CaseInsensitive);
                item->setHidden(!match);
            }
        });
    }
    connect(rows_, &QListWidget::itemActivated, this, [](QListWidgetItem* row) {
        if (const auto url = row->data(url_role).toString(); !url.isEmpty()) {
            QDesktopServices::openUrl(QUrl{url});
        }
    });
    layout->addWidget(rows_, 1);
    layout->addWidget(new ListRule(this));

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    auto* copy = buttons->addButton(QStringLiteral("Copy"), QDialogButtonBox::ActionRole);
    copy->setObjectName(QStringLiteral("bench-plugin-list-copy"));
    connect(copy, &QPushButton::clicked, this, [this, copy] {
        QGuiApplication::clipboard()->setText(text());
        copy->setText(QStringLiteral("Copied"));
        QTimer::singleShot(1'500, copy, [copy] { copy->setText(QStringLiteral("Copy")); });
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::close);
    layout->addWidget(buttons);
    disableAutoDefault(this);
}

QString PluginListWindow::text() const {
    QStringList lines;
    if (!list_.title.isEmpty()) {
        lines << list_.title;
    }
    for (const auto& item : list_.items) {
        lines << (item.detail.isEmpty() ? item.text
                                        : QStringLiteral("%1 -- %2").arg(item.text, item.detail));
    }
    return lines.join(QLatin1Char('\n'));
}

} // namespace trackknife::bench
