// SPDX-License-Identifier: GPL-3.0-only

#include "bench/plugin_status_button.hpp"

#include "uicommon/colour_mix.hpp"

#include <QEnterEvent>
#include <QFontMetrics>
#include <QPainter>

namespace trackknife::bench {
namespace {

constexpr int padding = 6;
constexpr int gap = 5;
constexpr int most_counted = 99;

[[nodiscard]] QFont boldOf(QFont font) {
    font.setWeight(QFont::DemiBold);
    return font;
}

} // namespace

PluginStatusButton::PluginStatusButton(QWidget* parent) : QAbstractButton(parent) {
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::NoFocus);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

void PluginStatusButton::setContent(const QString& text, const int count) {
    if (text == this->text() && count == count_) {
        return;
    }
    count_ = count;
    setText(text);
    setAccessibleName(count > 0 ? QStringLiteral("%1: %2").arg(text).arg(count) : text);
    updateGeometry();
    update();
}

QString PluginStatusButton::countText() const {
    return count_ > most_counted ? QStringLiteral("%1+").arg(most_counted)
                                 : QString::number(count_);
}

QSize PluginStatusButton::sizeHint() const {
    const QFontMetrics metrics{font()};
    int width = 2 * padding;
    if (!text().isEmpty()) {
        width += metrics.horizontalAdvance(text());
    }
    if (count_ > 0) {
        width += (text().isEmpty() ? 0 : gap) +
                 QFontMetrics{boldOf(font())}.horizontalAdvance(countText());
    }
    return {width, metrics.height() + 6};
}

void PluginStatusButton::paintEvent(QPaintEvent* /*event*/) {
    QPainter painter{this};
    painter.setRenderHint(QPainter::Antialiasing);
    const auto ground = palette().color(QPalette::Window);
    const auto ink = palette().color(QPalette::Text);
    if (hovered_ || isDown()) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(ui::mix(ground, ink, isDown() ? 0.14 : 0.08));
        painter.drawRoundedRect(rect(), 4, 4);
    }
    auto area = rect().adjusted(padding, 0, -padding, 0);
    if (!text().isEmpty()) {
        painter.setPen(hovered_ ? ink : palette().color(QPalette::PlaceholderText));
        painter.setFont(font());
        painter.drawText(area, Qt::AlignLeft | Qt::AlignVCenter, text());
        area.setLeft(area.left() + QFontMetrics{font()}.horizontalAdvance(text()) + gap);
    }
    if (count_ > 0) {
        painter.setPen(palette().color(QPalette::Highlight));
        painter.setFont(boldOf(font()));
        painter.drawText(area, Qt::AlignLeft | Qt::AlignVCenter, countText());
    }
}

void PluginStatusButton::enterEvent(QEnterEvent* event) {
    hovered_ = true;
    update();
    QAbstractButton::enterEvent(event);
}

void PluginStatusButton::leaveEvent(QEvent* event) {
    hovered_ = false;
    update();
    QAbstractButton::leaveEvent(event);
}

} // namespace trackknife::bench
