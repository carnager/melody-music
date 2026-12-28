// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "uicommon/application_style.hpp"
#include "uicommon/colour_mix.hpp"
#include "workspace/color_scheme.hpp"

#include <QAbstractButton>
#include <QApplication>
#include <QCursor>
#include <QHelpEvent>
#include <QMouseEvent>
#include <QPainterPath>
#include <QPixmap>
#include <QProxyStyle>
#include <QStyleFactory>
#include <QStyleOptionTab>
#include <QStylePainter>
#include <QTabBar>
#include <QTabWidget>
#include <QToolTip>

#include <functional>
#include <utility>
#include <vector>

namespace trackknife::bench {

inline QIcon playbackSpeakerIcon(const QPalette& palette) {
    // Drawn on a 32-unit grid at 32 and 64 px, so it is sharp on a HiDPI
    // screen too.
    QIcon icon;
    for (const int size : {32, 64}) {
        QPixmap pixmap(size, size);
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.scale(size / 32.0, size / 32.0);
        const auto color = ColorSchemes::instance().semantic().playing.value_or(
            palette.color(QPalette::Highlight));
        painter.setPen(QPen(color, 2.5, Qt::SolidLine, Qt::RoundCap));
        painter.setBrush(color);
        QPainterPath speaker;
        speaker.moveTo(5, 12);
        speaker.lineTo(11, 12);
        speaker.lineTo(18, 6);
        speaker.lineTo(18, 26);
        speaker.lineTo(11, 20);
        speaker.lineTo(5, 20);
        speaker.closeSubpath();
        painter.drawPath(speaker);
        painter.setBrush(Qt::NoBrush);
        painter.drawArc(QRectF(16, 8, 10, 16), -60 * 16, 120 * 16);
        painter.drawArc(QRectF(15, 3, 16, 26), -60 * 16, 120 * 16);
        painter.end();
        icon.addPixmap(pixmap);
    }
    return icon;
}

// A tab's close button: a small cross, brighter when pointed at. Drawn here
// rather than by the style, which elsewhere boxes it, colours it or puts it
// on the other side of the tab.
class TabCloseButton final : public QAbstractButton {
  public:
    explicit TabCloseButton(QWidget* parent) : QAbstractButton(parent) {
        setFocusPolicy(Qt::NoFocus);
        setCursor(Qt::ArrowCursor);
        setToolTip(QStringLiteral("Close tab"));
        setAccessibleName(QStringLiteral("Close tab"));
        resize(sizeHint());
    }
    [[nodiscard]] QSize sizeHint() const override { return {16, 16}; }

  protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(
            QPen(palette().color(underMouse() ? QPalette::Text : QPalette::PlaceholderText), 1.8,
                 Qt::SolidLine, Qt::RoundCap));
        const auto centre = QRectF(rect()).center();
        constexpr qreal arm = 3.0;
        painter.drawLine(centre + QPointF(-arm, -arm), centre + QPointF(arm, arm));
        painter.drawLine(centre + QPointF(-arm, arm), centre + QPointF(arm, -arm));
    }
    void enterEvent(QEnterEvent* event) override {
        QAbstractButton::enterEvent(event);
        update();
    }
    void leaveEvent(QEvent* event) override {
        QAbstractButton::leaveEvent(event);
        update();
    }
};

// Tabs as in the mockup: the current one is filled with the list's own
// ground so it reads as the top of the list below it; the others are plain
// text, quieter. The tab that is playing carries an accent dot, whichever
// tab is being browsed -- selection and playback stay independent, even
// under themes that override tab label colours. Tabs whose files are not the
// library's stand together after a rule and the name of where they are.
//
// The bar owns its geometry too: a tab is as wide as what is drawn in it, and
// its close button is the bar's own, on the right -- so it looks the same
// under every style, the macOS one included. The measures are those it had
// under the style it was designed with.
class PlaybackTabBar final : public QTabBar {
  public:
    // `closable`: each tab has a close button -- the lists'; the library
    // sources beside them have none, and their data names an engine, not
    // whether the tab is playing.
    explicit PlaybackTabBar(QWidget* parent = nullptr, const bool closable = true)
        : QTabBar(parent), closable_(closable) {
        // On the style the application uses: a proxy made without one would
        // wrap the desktop's default instead.
        auto* placement = new ButtonPlacement(ui::createApplicationStyle());
        placement->setParent(this);
        setStyle(placement);
    }

    // The group a tab is in, empty for the usual one. Neighbours of one group
    // are named once, before the first of them.
    void setGroups(std::function<QString(int)> group_of) { group_of_ = std::move(group_of); }
    // Measured again: a tab's room depends on the group of the one before it.
    void regroup() { setIconSize(iconSize()); }

  protected:
    // Room either side of what a tab shows, and for its close button --
    // kept when a pinned tab hides it, so pinning does not resize the tab.
    static constexpr int lead = 12;
    static constexpr int trail = 10;
    static constexpr int close_room = 13;
    // Room around a tab's content, which is centred in it.
    static constexpr int slack = 12;
    static constexpr int dot_width = 11;
    // Around the rule before a group, and between the group's name and its
    // first tab.
    static constexpr int rule_gap = 8;
    static constexpr int group_gap = 2;
    // The close button's centre, from the tab's right edge.
    static constexpr int close_inset = 14;
    // Above and below the text together.
    static constexpr int height_padding = 16;

    // Whatever the style, a tab's button goes where this bar says.
    class ButtonPlacement final : public QProxyStyle {
      public:
        using QProxyStyle::QProxyStyle;
        [[nodiscard]] QRect subElementRect(SubElement element, const QStyleOption* option,
                                           const QWidget* widget) const override {
            const auto* tab = qstyleoption_cast<const QStyleOptionTab*>(option);
            if (tab == nullptr ||
                (element != SE_TabBarTabRightButton && element != SE_TabBarTabLeftButton)) {
                return QProxyStyle::subElementRect(element, option, widget);
            }
            if (element == SE_TabBarTabLeftButton) {
                return {};
            }
            const auto size = tab->rightButtonSize;
            const auto& rect = tab->rect;
            return {QPoint(rect.x() + rect.width() - close_inset - size.width() / 2,
                           rect.y() + (rect.height() - size.height()) / 2),
                    size};
        }
        [[nodiscard]] int styleHint(StyleHint hint, const QStyleOption* option,
                                    const QWidget* widget,
                                    QStyleHintReturn* returned) const override {
            if (hint == SH_TabBar_CloseButtonPosition) {
                return QTabBar::RightSide;
            }
            return QProxyStyle::styleHint(hint, option, widget, returned);
        }
    };

    // A list tab marked as the one playing (its data true).
    [[nodiscard]] bool playing(int index) const {
        return closable_ && tabData(index).typeId() == QMetaType::Bool && tabData(index).toBool();
    }
    [[nodiscard]] int contentWidth(int index) const {
        auto active_font = font();
        active_font.setWeight(QFont::DemiBold);
        int width = QFontMetrics{active_font}.horizontalAdvance(tabText(index));
        if (playing(index)) {
            width += dot_width;
        }
        return width;
    }
    [[nodiscard]] int shownBefore(int index) const {
        do {
            --index;
        } while (index >= 0 && !isTabVisible(index));
        return index;
    }
    // The name a tab's group is given before it; empty but for the first.
    [[nodiscard]] QString heading(int index) const {
        const auto group = group_of_ ? group_of_(index) : QString{};
        const auto before = shownBefore(index);
        return before >= 0 && group_of_ && group_of_(before) == group ? QString{} : group;
    }
    [[nodiscard]] QFont headingFont() const {
        auto small = font();
        small.setPointSizeF(small.pointSizeF() * 0.85);
        return small;
    }
    [[nodiscard]] int headingWidth(int index) const {
        const auto text = heading(index);
        return text.isEmpty()
                   ? 0
                   : 2 * rule_gap + QFontMetrics{headingFont()}.horizontalAdvance(text) + group_gap;
    }
    [[nodiscard]] QSize tabSizeHint(int index) const override {
        if (!isTabVisible(index)) {
            return {0, 0};
        }
        return {headingWidth(index) + lead + contentWidth(index) + slack +
                    (closable_ ? close_room : 0) + trail,
                fontMetrics().height() + height_padding};
    }
    void tabInserted(int index) override {
        QTabBar::tabInserted(index);
        if (!closable_) {
            return;
        }
        auto* close = new TabCloseButton(this);
        connect(close, &QAbstractButton::clicked, this, [this, close] {
            for (int each = 0; each < count(); ++each) {
                if (tabButton(each, QTabBar::RightSide) == close) {
                    emit tabCloseRequested(each);
                    return;
                }
            }
        });
        setTabButton(index, QTabBar::RightSide, close);
    }
    void paintEvent(QPaintEvent*) override {
        QStylePainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const auto hovered = tabAt(mapFromGlobal(QCursor::pos()));
        const auto draw = [this, &painter, hovered](int index) {
            QStyleOptionTab option;
            initStyleOption(&option, index);
            const bool current = index == currentIndex();
            const bool is_hovered = index == hovered;
            if (const auto group = heading(index); !group.isEmpty()) {
                const auto whole = option.rect;
                option.rect.setLeft(whole.left() + headingWidth(index));
                painter.save();
                if (shownBefore(index) >= 0) {
                    painter.fillRect(QRect(whole.left() + rule_gap / 2, whole.top() + 10, 1,
                                           whole.height() - 17),
                                     ui::mix(palette().color(QPalette::Window),
                                             palette().color(QPalette::Text), 0.22));
                }
                painter.setFont(headingFont());
                painter.setPen(ui::mix(palette().color(QPalette::Window),
                                       palette().color(QPalette::PlaceholderText), 0.75));
                painter.drawText(QRect(whole.left() + 2 * rule_gap, whole.top() + 3,
                                       option.rect.left() - whole.left() - 2 * rule_gap,
                                       whole.height() - 3),
                                 Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, group);
                painter.restore();
            }
            const auto tab = option.rect.adjusted(1, 3, -1, 0);
            if (current || is_hovered) {
                QPainterPath shape;
                shape.addRoundedRect(QRectF(tab).adjusted(0, 0, 0, 6), 5, 5);
                painter.save();
                painter.setClipRect(tab);
                const auto base = palette().color(QPalette::Base);
                const auto text_colour = palette().color(QPalette::Text);
                auto fill = current ? ui::mix(base, text_colour, 0.04) : base;
                if (!current) {
                    fill.setAlpha(110);
                }
                painter.fillPath(shape, fill);
                if (current) {
                    auto edge = text_colour;
                    edge.setAlpha(24);
                    painter.setPen(QPen{edge, 1.0});
                    painter.drawPath(shape.translated(0.5, 0.5));
                    // Accent underline matching the side dock tabs so the active
                    // list tab stands out at a glance.
                    const QRectF underline{tab.left() + 8.0, tab.bottom() - 1.5,
                                           std::max(0.0, tab.width() - 16.0), 2.0};
                    painter.setPen(Qt::NoPen);
                    painter.setBrush(palette().color(QPalette::Active, QPalette::Highlight));
                    painter.drawRoundedRect(underline, 1.0, 1.0);
                }
                painter.restore();
            }
            const auto rect =
                option.rect.adjusted(lead, 3, -(trail + (closable_ ? close_room : 0)), 0);
            const bool marked = playing(index);
            const auto dot = marked ? dot_width : 0;
            auto label_font = font();
            if (current) {
                label_font.setWeight(QFont::DemiBold);
            }
            const QFontMetrics metrics{label_font};
            // The tab's own text, cut only when the bar is too narrow for every
            // tab: the option's is cut to the room the style would give it, and
            // this is measured as tabSizeHint measures.
            const auto room = qMax(0, rect.width() - dot);
            const auto text = metrics.horizontalAdvance(tabText(index)) <= room
                                  ? tabText(index)
                                  : metrics.elidedText(tabText(index), Qt::ElideRight, room);
            const auto width = metrics.horizontalAdvance(text) + dot;
            auto x = rect.left() + qMax(0, (rect.width() - width) / 2);
            if (marked) {
                painter.save();
                painter.setPen(Qt::NoPen);
                painter.setBrush(ColorSchemes::instance().semantic().playing.value_or(
                    palette().color(QPalette::Highlight)));
                painter.drawEllipse(QPointF(x + 3.5, rect.center().y() + 1), 3.5, 3.5);
                painter.restore();
                x += dot;
            }
            painter.save();
            painter.setFont(label_font);
            const auto colour = current      ? palette().color(QPalette::Text)
                                : is_hovered ? ui::mix(palette().color(QPalette::PlaceholderText),
                                                       palette().color(QPalette::Text), 0.35)
                                             : palette().color(QPalette::PlaceholderText);
            painter.setPen(colour);
            painter.drawText(QRect(x, rect.top(), qMax(0, rect.right() - x + 1), rect.height()),
                             Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, text);
            painter.restore();
        };
        for (int index = 0; index < count(); ++index)
            if (index != currentIndex() && isTabVisible(index))
                draw(index);
        if (currentIndex() >= 0 && isTabVisible(currentIndex()))
            draw(currentIndex());
    }
    void enterEvent(QEnterEvent* event) override {
        QTabBar::enterEvent(event);
        update();
    }
    void leaveEvent(QEvent* event) override {
        QTabBar::leaveEvent(event);
        update();
    }
    void mouseMoveEvent(QMouseEvent* event) override {
        QTabBar::mouseMoveEvent(event);
        update();
    }

  private:
    std::function<QString(int)> group_of_;
    bool closable_{true};
};

// A full-width segmented switcher backed by QTabBar: visible tabs split the
// width evenly inside a recessed rounded track. Segment geometry is computed
// directly from visible tabs so hidden per-engine tabs never leave a stale
// layout gap before the first click.
class SegmentedTabBar final : public QTabBar {
  public:
    explicit SegmentedTabBar(QWidget* parent = nullptr) : QTabBar(parent) {
        setDrawBase(false);
        setExpanding(true);
        setUsesScrollButtons(false);
        setElideMode(Qt::ElideRight);
        setMouseTracking(true);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }

    [[nodiscard]] QSize sizeHint() const override {
        const auto visible = visibleTabs();
        const int height = fontMetrics().height() + 14;
        if (visible.empty()) {
            return {0, height};
        }
        auto bold = font();
        bold.setWeight(QFont::DemiBold);
        const QFontMetrics metrics{bold};
        int widest = 0;
        for (const int index : visible) {
            widest = std::max(widest, metrics.horizontalAdvance(tabText(index)));
        }
        return {static_cast<int>(visible.size()) * std::max(56, widest + 20), height};
    }
    [[nodiscard]] QSize minimumSizeHint() const override {
        const auto visible = visibleTabs();
        return {static_cast<int>(visible.size()) * 48, fontMetrics().height() + 14};
    }

  protected:
    [[nodiscard]] std::vector<int> visibleTabs() const {
        std::vector<int> visible;
        visible.reserve(static_cast<std::size_t>(std::max(0, count())));
        for (int index = 0; index < count(); ++index) {
            if (isTabVisible(index)) {
                visible.push_back(index);
            }
        }
        return visible;
    }
    [[nodiscard]] QRect segmentRect(const int index) const {
        const auto visible = visibleTabs();
        const auto n = static_cast<int>(visible.size());
        if (n <= 0 || width() <= 0 || height() <= 0) {
            return {};
        }
        for (int slot = 0; slot < n; ++slot) {
            if (visible[static_cast<std::size_t>(slot)] == index) {
                const int left = (slot * width()) / n;
                const int right = ((slot + 1) * width()) / n;
                return {left, 0, right - left, height()};
            }
        }
        return {};
    }
    [[nodiscard]] int segmentAt(const QPoint& pos) const {
        for (const int index : visibleTabs()) {
            if (segmentRect(index).contains(pos)) {
                return index;
            }
        }
        return -1;
    }
    [[nodiscard]] QSize tabSizeHint(int index) const override {
        if (!isTabVisible(index)) {
            return {0, 0};
        }
        const auto rect = segmentRect(index);
        if (!rect.isEmpty()) {
            return rect.size();
        }
        return {56, fontMetrics().height() + 14};
    }
    [[nodiscard]] QSize minimumTabSizeHint(int index) const override {
        if (!isTabVisible(index)) {
            return {0, 0};
        }
        return {48, fontMetrics().height() + 14};
    }
    bool event(QEvent* ev) override {
        if (ev->type() == QEvent::ToolTip) {
            const auto* help = static_cast<const QHelpEvent*>(ev);
            const int hit = segmentAt(help->pos());
            const auto tip = hit >= 0 ? tabToolTip(hit) : QString{};
            if (!tip.isEmpty()) {
                QToolTip::showText(help->globalPos(), tip, this, segmentRect(hit));
            } else {
                QToolTip::hideText();
            }
            return true;
        }
        return QTabBar::event(ev);
    }
    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton) {
            const int hit = segmentAt(event->position().toPoint());
            if (hit >= 0) {
                if (hit != currentIndex()) {
                    setCurrentIndex(hit);
                }
                emit tabBarClicked(hit);
                update();
                event->accept();
                return;
            }
        }
        QTabBar::mousePressEvent(event);
    }
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        const auto window = palette().color(QPalette::Window);
        const auto base = palette().color(QPalette::Base);
        const auto text_colour = palette().color(QPalette::Text);
        const bool dark = window.lightnessF() < 0.5F;
        const auto trough = dark ? ui::mix(window, base, 0.72) : ui::mix(window, text_colour, 0.07);
        auto trough_edge = text_colour;
        trough_edge.setAlpha(dark ? 22 : 18);
        const QRectF track = QRectF{rect()}.adjusted(0.5, 1.5, -0.5, -1.5);
        painter.setPen(QPen{trough_edge, 1.0});
        painter.setBrush(trough);
        painter.drawRoundedRect(track, 7.0, 7.0);

        const int hovered = underMouse() ? segmentAt(mapFromGlobal(QCursor::pos())) : -1;
        for (const int index : visibleTabs()) {
            const QRect tab = segmentRect(index);
            if (tab.isEmpty()) {
                continue;
            }
            const bool current = index == currentIndex();
            const bool is_hovered = index == hovered;
            const QRectF pill = QRectF{tab}.adjusted(3.0, 4.0, -3.0, -4.0);
            if (current) {
                const auto fill = dark ? ui::mix(window, text_colour, 0.11) : base;
                auto rim = text_colour;
                rim.setAlpha(dark ? 34 : 26);
                painter.setPen(QPen{rim, 1.0});
                painter.setBrush(fill);
                painter.drawRoundedRect(pill.adjusted(0.5, 0.5, -0.5, -0.5), 5.0, 5.0);
            } else if (is_hovered) {
                auto hover_fill = text_colour;
                hover_fill.setAlpha(dark ? 16 : 12);
                painter.setPen(Qt::NoPen);
                painter.setBrush(hover_fill);
                painter.drawRoundedRect(pill, 5.0, 5.0);
            }
            auto label_font = font();
            if (current) {
                label_font.setWeight(QFont::DemiBold);
            }
            const QFontMetrics metrics{label_font};
            const auto label_rect = pill.adjusted(6.0, 0.0, -6.0, 0.0);
            const auto label = metrics.elidedText(tabText(index), Qt::ElideRight,
                                                  static_cast<int>(label_rect.width()));
            painter.setFont(label_font);
            const auto colour = current      ? text_colour
                                : is_hovered ? ui::mix(palette().color(QPalette::PlaceholderText),
                                                       text_colour, 0.35)
                                             : palette().color(QPalette::PlaceholderText);
            painter.setPen(colour);
            painter.drawText(label_rect, Qt::AlignCenter | Qt::TextSingleLine, label);
        }
    }
    void enterEvent(QEnterEvent* event) override {
        QTabBar::enterEvent(event);
        update();
    }
    void leaveEvent(QEvent* event) override {
        QTabBar::leaveEvent(event);
        update();
    }
    void mouseMoveEvent(QMouseEvent* event) override {
        QTabBar::mouseMoveEvent(event);
        update();
    }
};

class PlaybackTabWidget final : public QTabWidget {
  public:
    explicit PlaybackTabWidget(QWidget* parent = nullptr) : QTabWidget(parent) {
        auto* bar = new PlaybackTabBar(this);
        bar->setGroups([this](const int index) {
            const auto* page = widget(index);
            return page != nullptr ? page->property(group_property).toString() : QString{};
        });
        setTabBar(bar);
        // The bar's own close buttons ask it; QTabWidget passes that on only
        // while it is set closable -- which would give each tab the style's
        // button as well -- so the request is passed on here.
        connect(tabBar(), &QTabBar::tabCloseRequested, this, &QTabWidget::tabCloseRequested);
    }
    // The group a page's tab is in (PlaybackTabBar::setGroups).
    void setGroup(QWidget* page, const QString& group) {
        if (page->property(group_property).toString() != group) {
            page->setProperty(group_property, group);
            regroup();
        }
    }
    void regroup() { static_cast<PlaybackTabBar*>(tabBar())->regroup(); }
    // Told of every tab added or removed.
    std::function<void()> tabs_changed;

  protected:
    void tabInserted(int index) override {
        QTabWidget::tabInserted(index);
        if (tabs_changed) {
            tabs_changed();
        }
    }
    void tabRemoved(int index) override {
        QTabWidget::tabRemoved(index);
        if (tabs_changed) {
            tabs_changed();
        }
    }

  private:
    static constexpr auto group_property = "bench-tab-group";
};
} // namespace trackknife::bench
