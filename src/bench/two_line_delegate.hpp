// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include <QStyledItemDelegate>

namespace trackknife::bench {

// The quieter line beneath an item's text.
inline constexpr int second_line_role = Qt::UserRole + 1;

// Two lines to a row: the item's text, and beneath it, smaller and quieter,
// its second line -- each cut short on its own, as the track lists draw a
// second line. A row with an icon is at least as tall as the icon.
class TwoLineDelegate final : public QStyledItemDelegate {
  public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override;
    [[nodiscard]] QSize sizeHint(const QStyleOptionViewItem& option,
                                 const QModelIndex& index) const override;
};

} // namespace trackknife::bench
