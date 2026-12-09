// SPDX-License-Identifier: GPL-3.0-only

#include "bench/two_line_delegate.hpp"

#include "uicommon/queue_item_delegate.hpp"

#include <QApplication>
#include <QPainter>

#include <algorithm>

namespace trackknife::bench {

void TwoLineDelegate::paint(QPainter* painter, const QStyleOptionViewItem& option,
                            const QModelIndex& index) const {
    auto item = option;
    initStyleOption(&item, index);
    const auto* widget = item.widget;
    auto* style = widget != nullptr ? widget->style() : QApplication::style();
    const auto first = item.text;
    item.text.clear();
    style->drawControl(QStyle::CE_ItemViewItem, &item, painter, widget);
    const auto area =
        style->subElementRect(QStyle::SE_ItemViewItemText, &item, widget).adjusted(3, 0, -3, 0);
    const bool selected = (item.state & QStyle::State_Selected) != 0;
    const QFontMetrics metrics{item.font};
    const auto quiet_font = ui::trackSecondLineFont(item.font);
    const QFontMetrics quiet_metrics{quiet_font};
    const auto quiet_height = ui::trackSecondLineHeight(item.font);
    const auto top = area.top() + (area.height() - metrics.height() - quiet_height) / 2;
    painter->save();
    painter->setFont(item.font);
    painter->setPen(item.palette.color(selected ? QPalette::HighlightedText : QPalette::Text));
    painter->drawText(QRect{area.left(), top, area.width(), metrics.height()},
                      Qt::AlignLeft | Qt::AlignVCenter,
                      metrics.elidedText(first, Qt::ElideRight, area.width()));
    painter->setFont(quiet_font);
    painter->setPen(
        item.palette.color(selected ? QPalette::HighlightedText : QPalette::PlaceholderText));
    painter->drawText(QRect{area.left(), top + metrics.height(), area.width(), quiet_height},
                      Qt::AlignLeft | Qt::AlignVCenter,
                      quiet_metrics.elidedText(index.data(second_line_role).toString(),
                                               Qt::ElideRight, area.width()));
    painter->restore();
}

QSize TwoLineDelegate::sizeHint(const QStyleOptionViewItem& option,
                                const QModelIndex& index) const {
    auto size = QStyledItemDelegate::sizeHint(option, index);
    const auto text = QFontMetrics{option.font}.height() + ui::trackSecondLineHeight(option.font);
    size.setHeight(std::max(text, option.decorationSize.height()) + 8);
    return size;
}

} // namespace trackknife::bench
