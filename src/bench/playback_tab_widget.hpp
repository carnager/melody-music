// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "bench/output_icons.hpp"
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

#include <algorithm>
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
    void setPinned(const bool pinned, const bool tab_shown) {
        pinned_ = pinned;
        setVisible(tab_shown);
    }
    // The bar shows it with its tab; not while that is pinned.
    void setVisible(const bool visible) override {
        QAbstractButton::setVisible(visible && !pinned_);
    }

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

  private:
    bool pinned_{false};
};

// Tabs as in the mockup: the current one is filled with the list's own
// ground so it reads as the top of the list below it; the others are plain
// text, quieter. The tab that is playing carries an accent dot, whichever
// tab is being browsed -- selection and playback stay independent, even
// under themes that override tab label colours.
//
// The bar owns its geometry too: a tab is as wide as what is drawn in it, and
// its close button is the bar's own, on the right -- so it looks the same
// under every style, the macOS one included. The measures are those it had
// under the style it was designed with.
class PlaybackTabBar final : public QTabBar {
  public:
    explicit PlaybackTabBar(QWidget* parent = nullptr) : QTabBar(parent) {
        // On the style the application uses: a proxy made without one would
        // wrap the desktop's default instead.
        auto* placement = new ButtonPlacement(ui::createApplicationStyle());
        placement->setParent(this);
        setStyle(placement);
    }

    // A tab marked as the one playing (its data true).
    [[nodiscard]] bool playing(int index) const { return tabData(index).toBool(); }
    // A pinned tab has no close button.
    void setPinned(int index, bool pinned) {
        static_cast<TabCloseButton*>(tabButton(index, QTabBar::RightSide))
            ->setPinned(pinned, isTabVisible(index));
    }

  protected:
    // Room either side of what a tab shows, and for its close button --
    // kept when a pinned tab hides it, so pinning does not resize the tab.
    static constexpr int lead = 12;
    static constexpr int trail = 10;
    static constexpr int close_room = 13;
    // Room around a tab's content, which is centred in it.
    static constexpr int slack = 12;
    static constexpr int dot_width = 11;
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

    [[nodiscard]] int contentWidth(int index) const {
        auto active_font = font();
        active_font.setWeight(QFont::DemiBold);
        int width = QFontMetrics{active_font}.horizontalAdvance(tabText(index));
        if (playing(index)) {
            width += dot_width;
        }
        return width;
    }
    [[nodiscard]] QSize tabSizeHint(int index) const override {
        if (!isTabVisible(index)) {
            return {0, 0};
        }
        return {lead + contentWidth(index) + slack + close_room + trail,
                fontMetrics().height() + height_padding};
    }
    void tabInserted(int index) override {
        QTabBar::tabInserted(index);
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
            option.rect = tabRect(index);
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
            const auto rect = option.rect.adjusted(lead, 3, -(trail + close_room), 0);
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
    void mousePressEvent(QMouseEvent* event) override {
        dragged_ = tabAt(event->position().toPoint());
        pressed_at_ = event->position().toPoint();
        if (dragged_ < 0) {
            event->ignore();
            return;
        }
        QTabBar::mousePressEvent(event);
    }
    // A tab dragged past the middle of its neighbour changes places with it.
    // The bar's own, as Qt would carry a picture of the style's tab along.
    void mouseMoveEvent(QMouseEvent* event) override {
        QTabBar::mouseMoveEvent(event);
        update();
        const auto position = event->position().toPoint();
        if (!event->buttons().testFlag(Qt::LeftButton) || dragged_ < 0 ||
            (position - pressed_at_).manhattanLength() < QApplication::startDragDistance()) {
            return;
        }
        for (const int step : {-1, 1}) {
            for (auto next = dragged_ + step; next >= 0 && next < count(); next += step) {
                if (!isTabVisible(next)) {
                    continue;
                }
                const auto middle = tabRect(next).center().x();
                if (step > 0 ? position.x() <= middle : position.x() >= middle) {
                    break;
                }
                moveTab(dragged_, next);
                dragged_ = next;
            }
        }
    }
    void mouseReleaseEvent(QMouseEvent* event) override {
        dragged_ = -1;
        QTabBar::mouseReleaseEvent(event);
    }

  private:
    int dragged_{-1};
    QPoint pressed_at_;
};

// The tabs shown together: those of one engine.
struct TabGroup {
    QString key;
    QString name;
    bool here{false}; // This computer's.
    bool playing{false};
};

// One engine in the switch before the tabs: its symbol, filled when its tabs
// are the ones shown, with the playing tab's dot when that is not among them.
class TabGroupButton final : public QAbstractButton {
  public:
    TabGroupButton(const QString& key, QWidget* parent) : QAbstractButton(parent), key_(key) {
        setCheckable(true);
        setFocusPolicy(Qt::TabFocus);
    }
    [[nodiscard]] const QString& key() const { return key_; }
    void show(const TabGroup& group, const bool shown) {
        here_ = group.here;
        dotted_ = group.playing && !shown;
        setChecked(shown);
        const auto name = group.playing ? tr("%1 (playing)").arg(group.name) : group.name;
        setToolTip(name);
        setAccessibleName(name);
        draw();
    }
    [[nodiscard]] QSize sizeHint() const override { return {36, 36}; }

  protected:
    // A click on the one shown leaves it so.
    void nextCheckState() override {}
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        if (isChecked()) {
            painter.fillRect(rect(), ui::mix(palette().color(QPalette::Window),
                                             palette().color(QPalette::Text), 0.08));
        }
        constexpr int extent = 17;
        const QRect symbol{(width() - extent) / 2, (height() - extent) / 2, extent, extent};
        (isChecked() || underMouse() ? bright_ : quiet_).paint(&painter, symbol);
        if (dotted_) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(ColorSchemes::instance().semantic().playing.value_or(
                palette().color(QPalette::Highlight)));
            painter.drawEllipse(QPointF(symbol.right() + 4.0, symbol.top() - 1.0), 3.0, 3.0);
        }
        if (hasFocus()) {
            painter.setBrush(Qt::NoBrush);
            painter.setPen(palette().color(QPalette::Highlight));
            painter.drawRect(rect().adjusted(1, 1, -2, -2));
        }
    }
    void enterEvent(QEnterEvent* event) override {
        QAbstractButton::enterEvent(event);
        update();
    }
    void leaveEvent(QEvent* event) override {
        QAbstractButton::leaveEvent(event);
        update();
    }
    void changeEvent(QEvent* event) override {
        QAbstractButton::changeEvent(event);
        if (event->type() == QEvent::PaletteChange) {
            draw();
        }
    }

  private:
    void draw() {
        const auto path = here_ ? QStringLiteral(":/melody/outputs/computer.svg")
                                : QStringLiteral(":/melody/panels/server.svg");
        auto colours = palette();
        colours.setColor(QPalette::WindowText, palette().color(QPalette::Text));
        bright_ = svgIcon(path, colours);
        // An icon's colour has no transparency; the quiet one often has.
        auto quiet = palette().color(QPalette::PlaceholderText);
        const auto strength = static_cast<qreal>(quiet.alphaF());
        quiet.setAlpha(255);
        colours.setColor(QPalette::WindowText,
                         ui::mix(palette().color(QPalette::Window), quiet, strength));
        quiet_ = svgIcon(path, colours);
        update();
    }

    QString key_;
    bool here_{false};
    bool dotted_{false};
    QIcon bright_;
    QIcon quiet_;
};

// Chooses the engine whose tabs are shown; no room with only one.
class TabGroupSwitch final : public QWidget {
  public:
    explicit TabGroupSwitch(const PlaybackTabBar& bar, QWidget* parent)
        : QWidget(parent), bar_(bar) {
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    }
    void show(std::vector<TabGroup> groups, const QString& shown) {
        if (groups.size() < 2U) {
            groups.clear();
        }
        if (!std::ranges::equal(buttons_, groups, {}, &TabGroupButton::key, &TabGroup::key)) {
            for (auto* button : buttons_) {
                button->hide();
                button->deleteLater();
            }
            buttons_.clear();
            for (const auto& group : groups) {
                auto* button = new TabGroupButton(group.key, this);
                connect(button, &QAbstractButton::clicked, this, [this, button] {
                    if (chosen) {
                        chosen(button->key());
                    }
                });
                button->QWidget::show();
                buttons_.push_back(button);
            }
            updateGeometry();
            place();
        }
        for (std::size_t index = 0; index < groups.size(); ++index) {
            buttons_[index]->show(groups[index], groups[index].key == shown);
        }
    }
    [[nodiscard]] const std::vector<TabGroupButton*>& buttons() const { return buttons_; }
    [[nodiscard]] QSize sizeHint() const override {
        return buttons_.empty() ? QSize{0, 0}
                                : QSize{static_cast<int>(buttons_.size()) * button_width + after,
                                        bar_.sizeHint().height()};
    }
    // Told of an engine clicked, by its group's key.
    std::function<void(const QString&)> chosen;

  protected:
    void resizeEvent(QResizeEvent*) override { place(); }
    void paintEvent(QPaintEvent*) override {
        if (!buttons_.empty()) {
            QPainter painter(this);
            painter.fillRect(
                QRect{static_cast<int>(buttons_.size()) * button_width, 0, 1, height()},
                ui::mix(palette().color(QPalette::Window), palette().color(QPalette::Text), 0.15));
        }
    }

  private:
    static constexpr int button_width = 36;
    // The line after the buttons and the room before the first tab.
    static constexpr int after = 5;
    void place() {
        for (std::size_t index = 0; index < buttons_.size(); ++index) {
            buttons_[index]->setGeometry(static_cast<int>(index) * button_width, 0, button_width,
                                         height());
        }
    }
    const PlaybackTabBar& bar_;
    std::vector<TabGroupButton*> buttons_;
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
        setTabBar(bar);
        switch_ = new TabGroupSwitch(*bar, this);
        switch_->setObjectName(QStringLiteral("bench-tabs-engines"));
        setCornerWidget(switch_, Qt::TopLeftCorner);
        connect(this, &QTabWidget::currentChanged, this, [this] { regroup(); });
        // The bar's own close buttons ask it; QTabWidget passes that on only
        // while it is set closable -- which would give each tab the style's
        // button as well -- so the request is passed on here.
        connect(tabBar(), &QTabBar::tabCloseRequested, this, &QTabWidget::tabCloseRequested);
    }
    // The group a page's tab is in; neighbours are of one group.
    void setGroup(QWidget* page, const TabGroup& group) {
        page->setProperty(group_key, group.key);
        page->setProperty(group_name, group.name);
        page->setProperty(group_here, group.here);
        regroup();
    }
    // Only the tabs beside the current one's are shown, and the switch says
    // whose they are.
    void regroup() {
        const auto shown = keyOf(currentIndex());
        // First: Qt goes to another tab made visible while the current is not.
        if (currentIndex() >= 0 && !isTabVisible(currentIndex())) {
            setTabVisible(currentIndex(), true);
        }
        std::vector<TabGroup> groups;
        for (int index = 0; index < count(); ++index) {
            const auto key = keyOf(index);
            if (isTabVisible(index) != (key == shown)) {
                setTabVisible(index, key == shown);
            }
            if (groups.empty() || groups.back().key != key) {
                groups.push_back({.key = key,
                                  .name = widget(index)->property(group_name).toString(),
                                  .here = widget(index)->property(group_here).toBool()});
            }
            groups.back().playing = groups.back().playing || bar().playing(index);
        }
        switch_->show(std::move(groups), shown);
    }
    [[nodiscard]] TabGroupSwitch& groupSwitch() const { return *switch_; }
    [[nodiscard]] PlaybackTabBar& bar() const { return *static_cast<PlaybackTabBar*>(tabBar()); }
    // Told of every tab added or removed.
    std::function<void()> tabs_changed;

  protected:
    // In document mode only a line under the corners, which the bar has not.
    void paintEvent(QPaintEvent*) override {}
    void tabInserted(int index) override {
        QTabWidget::tabInserted(index);
        if (tabs_changed) {
            tabs_changed();
        }
    }
    void tabRemoved(int index) override {
        QTabWidget::tabRemoved(index);
        regroup();
        if (tabs_changed) {
            tabs_changed();
        }
    }

  private:
    [[nodiscard]] QString keyOf(int index) const {
        const auto* page = widget(index);
        return page != nullptr ? page->property(group_key).toString() : QString{};
    }
    static constexpr auto group_key = "bench-tab-group";
    static constexpr auto group_name = "bench-tab-group-name";
    static constexpr auto group_here = "bench-tab-group-here";
    TabGroupSwitch* switch_{nullptr};
};
} // namespace trackknife::bench
