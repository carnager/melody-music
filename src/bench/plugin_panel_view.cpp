// SPDX-License-Identifier: GPL-3.0-only

#include "bench/plugin_panel_view.hpp"
#include "bench/output_icons.hpp"
#include "bench/panel_image_cache.hpp"
#include "bench/panel_loading_bar.hpp"
#include "uicommon/colour_mix.hpp"
#include "workspace/color_scheme.hpp"

#include <QAbstractButton>
#include <QClipboard>
#include <QDesktopServices>
#include <QEvent>
#include <QFrame>
#include <QGraphicsOpacityEffect>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QUrlQuery>
#include <QVBoxLayout>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace trackknife::bench {
namespace {

// A paragraph longer than this is folded, a More beneath it.
constexpr int folded_lines = 6;

[[nodiscard]] QLabel* partLabel(const QString& text, QWidget* parent) {
    auto* label = new QLabel(parent);
    // Always rich: every text is escaped, or a link. Left to guess, a
    // paragraph without a tag was shown as plain -- its &quot; as typed.
    label->setTextFormat(Qt::RichText);
    label->setText(text);
    label->setObjectName(QStringLiteral("bench-plugin-panel-part"));
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextBrowserInteraction);
    label->setOpenExternalLinks(true);
    return label;
}

[[nodiscard]] QString linked(const QString& text, const QString& url) {
    return url.isEmpty() ? text.toHtmlEscaped()
                         : QStringLiteral("<a href=\"%1\">%2</a>")
                               .arg(url.toHtmlEscaped(), text.toHtmlEscaped());
}

// A thin horizontal rule painted from the current palette so theme switches apply at once.
class SectionRule final : public QWidget {
  public:
    explicit SectionRule(QWidget* parent) : QWidget(parent) { setFixedHeight(1); }

  protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter{this};
        painter.fillRect(rect(), ui::mix(palette().color(QPalette::Base),
                                         palette().color(QPalette::Text), 0.14));
    }
};

// A status indicator dot painted from the current palette.
class StatusDot final : public QWidget {
  public:
    StatusDot(const int extent, const bool live, QWidget* parent) : QWidget(parent), live_(live) {
        setFixedSize(extent, extent);
    }

  protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter{this};
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        const auto colour =
            live_ ? palette().color(QPalette::Highlight)
                  : ui::mix(palette().color(QPalette::Base), palette().color(QPalette::Text), 0.35);
        painter.setBrush(colour);
        painter.drawEllipse(QRectF{rect()}.adjusted(0.5, 0.5, -0.5, -0.5));
    }

  private:
    bool live_{false};
};

// A status line ("Bold · muted detail") whose detail tint refreshes on palette changes.
class StatusTextLabel final : public QLabel {
  public:
    StatusTextLabel(QString text, QString detail, QWidget* parent)
        : QLabel(parent), text_(std::move(text)), detail_(std::move(detail)) {
        setObjectName(QStringLiteral("bench-plugin-panel-status-text"));
        setTextFormat(Qt::RichText);
        setWordWrap(true);
        refreshText();
    }

  protected:
    void changeEvent(QEvent* event) override {
        QLabel::changeEvent(event);
        if (event->type() == QEvent::PaletteChange ||
            event->type() == QEvent::ApplicationPaletteChange) {
            refreshText();
        }
    }

  private:
    void refreshText() {
        setText(QStringLiteral("<span style=\"font-weight: 600\">%1</span>")
                    .arg(text_.toHtmlEscaped()) +
                (detail_.isEmpty() ? QString{}
                                   : QStringLiteral(" <span style=\"color: %1\">· %2</span>")
                                         .arg(palette().color(QPalette::PlaceholderText).name(),
                                              detail_.toHtmlEscaped())));
    }

    QString text_;
    QString detail_;
};

// An image as wide as the panel -- no wider than it is -- its corners
// rounded, a link on it.
class FittedImage final : public QWidget {
  public:
    FittedImage(QString url, QWidget* caption, QWidget* parent)
        : QWidget(parent), url_(std::move(url)), caption_(caption) {
        setObjectName(QStringLiteral("bench-plugin-panel-image"));
        QSizePolicy policy{QSizePolicy::Preferred, QSizePolicy::Preferred};
        policy.setHeightForWidth(true);
        setSizePolicy(policy);
        setToolTip(url_);
        if (!url_.isEmpty()) {
            setCursor(Qt::PointingHandCursor);
        }
        hide();
        if (caption_ != nullptr) {
            caption_->hide();
        }
    }
    void load(const QStringList& sources, QPushButton* missing) {
        delete request_;
        request_ = new QObject(this);
        PanelImageCache::instance().request(sources, QSize{1200, 1200}, false, request_,
                                            [this, missing](const QImage& image) {
                                                setImage(image);
                                                if (missing != nullptr) {
                                                    missing->setVisible(image.isNull());
                                                }
                                            });
    }
    void setImage(const QImage& image) {
        image_ = image;
        const bool ok = !image_.isNull();
        setVisible(ok);
        if (caption_ != nullptr) {
            caption_->setVisible(ok);
        }
        if (ok) {
            updateGeometry();
            update();
        }
    }
    [[nodiscard]] bool hasHeightForWidth() const override { return true; }
    [[nodiscard]] int heightForWidth(const int width) const override {
        if (image_.width() <= 0) {
            return 0;
        }
        constexpr int max_image_height = 240;
        const auto shown = std::min(width, image_.width());
        const auto natural = shown * image_.height() / image_.width();
        return std::min(natural, max_image_height);
    }
    [[nodiscard]] QSize sizeHint() const override {
        return image_.isNull() ? QSize{0, 0}
                               : QSize{image_.width(), heightForWidth(image_.width())};
    }

  protected:
    void paintEvent(QPaintEvent*) override {
        if (image_.isNull()) {
            return;
        }
        const auto w = std::min(this->width(), image_.width());
        const auto h = heightForWidth(w);
        const QRectF area{0, 0, static_cast<double>(w), static_cast<double>(h)};
        QPainter painter{this};
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        QPainterPath rounded;
        rounded.addRoundedRect(area.adjusted(0.5, 0.5, -0.5, -0.5), 7, 7);
        painter.setClipPath(rounded);
        // Tall portrait photos crop slightly top-weighted so faces stay framed.
        const double target_aspect = h > 0 ? static_cast<double>(w) / static_cast<double>(h) : 1.0;
        const double image_aspect = image_.height() > 0 ? static_cast<double>(image_.width()) /
                                                              static_cast<double>(image_.height())
                                                        : 1.0;
        QRectF source{image_.rect()};
        if (image_aspect < target_aspect - 0.02) {
            const double crop_h = image_.width() / target_aspect;
            const double top = (image_.height() - crop_h) * 0.22;
            source = QRectF{0.0, std::max(0.0, top), static_cast<double>(image_.width()), crop_h};
        }
        painter.drawImage(area, image_, source);
        painter.setClipping(false);
        painter.setPen(QPen{
            ui::mix(palette().color(QPalette::Window), palette().color(QPalette::WindowText), 0.14),
            1.0});
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(area.adjusted(0.5, 0.5, -0.5, -0.5), 7, 7);
    }
    void mouseReleaseEvent(QMouseEvent* event) override {
        if (!url_.isEmpty() && event->button() == Qt::LeftButton) {
            QDesktopServices::openUrl(QUrl{url_});
        }
    }

  private:
    QObject* request_{nullptr};
    QImage image_;
    QString url_;
    QPointer<QWidget> caption_;
};

// Its items side by side, a line for as many as fit -- links in a row.
class FlowLayout final : public QLayout {
  public:
    explicit FlowLayout(QWidget* parent) : QLayout(parent) { setContentsMargins(0, 0, 0, 0); }
    FlowLayout(const FlowLayout&) = delete;
    FlowLayout& operator=(const FlowLayout&) = delete;
    ~FlowLayout() override {
        while (auto* item = takeAt(0)) {
            delete item;
        }
    }
    void addItem(QLayoutItem* item) override { items_.push_back(item); }
    [[nodiscard]] int count() const override { return static_cast<int>(items_.size()); }
    [[nodiscard]] QLayoutItem* itemAt(const int index) const override {
        return index >= 0 && index < count() ? items_[static_cast<std::size_t>(index)] : nullptr;
    }
    QLayoutItem* takeAt(const int index) override {
        if (index < 0 || index >= count()) {
            return nullptr;
        }
        auto* item = items_[static_cast<std::size_t>(index)];
        items_.erase(items_.begin() + index);
        return item;
    }
    [[nodiscard]] Qt::Orientations expandingDirections() const override { return {}; }
    [[nodiscard]] bool hasHeightForWidth() const override { return true; }
    [[nodiscard]] int heightForWidth(const int width) const override {
        return arrange(QRect{0, 0, width, 0}, false);
    }
    void setGeometry(const QRect& rect) override {
        QLayout::setGeometry(rect);
        static_cast<void>(arrange(rect, true));
    }
    [[nodiscard]] QSize sizeHint() const override { return minimumSize(); }
    [[nodiscard]] QSize minimumSize() const override {
        QSize size;
        for (const auto* item : items_) {
            size = size.expandedTo(item->minimumSize());
        }
        return size;
    }

  private:
    int arrange(const QRect& rect, const bool place) const {
        constexpr int gap = 6;
        int x = rect.x();
        int y = rect.y();
        int line = 0;
        for (auto* item : items_) {
            auto hint = item->sizeHint();
            // Wider than the line there is: as wide as it.
            hint.setWidth(
                std::min(hint.width(), std::max(rect.width(), item->minimumSize().width())));
            if (x > rect.x() && x + hint.width() > rect.right() + 1) {
                x = rect.x();
                y += line + gap;
                line = 0;
            }
            if (place) {
                item->setGeometry(QRect{QPoint{x, y}, hint});
            }
            x += hint.width() + gap;
            line = std::max(line, hint.height());
        }
        return y + line - rect.y();
    }
    std::vector<QLayoutItem*> items_;
};

[[nodiscard]] QFont smaller(QFont font) {
    font.setPointSizeF(std::max(7.0, font.pointSizeF() - 1.0));
    return font;
}

[[nodiscard]] QLabel* plainLabel(const QString& text, QWidget* parent) {
    auto* label = new QLabel(text, parent);
    label->setTextFormat(Qt::PlainText);
    return label;
}

// A small round thing, painted: a status's dot, a person's initial.
class Dot final : public QWidget {
  public:
    Dot(const int extent, QColor colour, QString letter, QWidget* parent)
        : QWidget(parent), colour_(colour), letter_(std::move(letter)) {
        setFixedSize(extent, extent);
    }

  protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter{this};
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(colour_);
        painter.drawEllipse(QRectF{rect()}.adjusted(0.5, 0.5, -0.5, -0.5));
        if (!letter_.isEmpty()) {
            auto font = this->font();
            font.setWeight(QFont::DemiBold);
            font.setPixelSize(std::max(7, height() * 11 / 20));
            painter.setFont(font);
            painter.setPen(Qt::white);
            painter.drawText(rect(), Qt::AlignCenter, letter_);
        }
    }

  private:
    QColor colour_;
    QString letter_;
};

// A person's colour, from the name: the same as the listening room's web
// page gives it (together/web/room.html, colour()).
[[nodiscard]] QColor personColour(const QString& name) {
    std::uint32_t hash = 0;
    for (const auto code : name.toUcs4()) {
        hash = hash * 31U + code;
    }
    return QColor::fromHslF(static_cast<float>(hash % 360U) / 360.0F, 0.55F, 0.48F);
}

// A person, as a chip: a coloured initial and the name.
class PersonChip final : public QWidget {
  public:
    PersonChip(const QString& name, QWidget* parent) : QWidget(parent) {
        setObjectName(QStringLiteral("bench-plugin-panel-person"));
        setToolTip(name);
        auto* layout = new QHBoxLayout(this);
        layout->setContentsMargins(3, 3, 10, 3);
        layout->setSpacing(6);
        const auto extent = fontMetrics().height() + 2;
        layout->addWidget(new Dot(extent, personColour(name), name.left(1).toUpper(), this));
        auto* label = plainLabel(name, this);
        label->setFont(smaller(font()));
        layout->addWidget(label);
    }

  protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter{this};
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(
            ui::mix(palette().color(QPalette::Base), palette().color(QPalette::Text), 0.08));
        const QRectF area{rect()};
        painter.drawRoundedRect(area, area.height() / 2, area.height() / 2);
    }
};

// A toggle as a switch -- the accent when it is on.
class PanelSwitch final : public QAbstractButton {
  public:
    explicit PanelSwitch(QWidget* parent) : QAbstractButton(parent) {
        setCheckable(true);
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::TabFocus);
    }
    [[nodiscard]] QSize sizeHint() const override {
        const auto height = fontMetrics().height() + 4;
        return {height * 9 / 5, height};
    }

  protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter{this};
        painter.setRenderHint(QPainter::Antialiasing);
        const auto& colours = palette();
        const QRectF track = QRectF{rect()}.adjusted(0.5, 0.5, -0.5, -0.5);
        const auto radius = track.height() / 2;
        const auto off =
            ui::mix(colours.color(QPalette::Window), colours.color(QPalette::WindowText), 0.28);
        auto fill = isChecked() ? colours.color(QPalette::Highlight) : off;
        if (underMouse()) {
            fill = fill.lighter(108);
        }
        if (!isEnabled()) {
            fill.setAlphaF(0.5);
        }
        painter.setPen(Qt::NoPen);
        painter.setBrush(fill);
        painter.drawRoundedRect(track, radius, radius);
        const auto knob = track.height() - 4;
        const auto x = isChecked() ? track.right() - 2 - knob : track.left() + 2;
        painter.setBrush(Qt::white);
        painter.drawEllipse(QRectF{x, track.top() + 2, knob, knob});
        if (hasFocus()) {
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen{colours.color(QPalette::Highlight), 1.5});
            painter.drawRoundedRect(track.adjusted(-1, -1, 1, 1), radius + 1, radius + 1);
        }
    }
};

// A line of words with buttons at its right -- a track's row, an item's, a
// status -- the buttons on a line of their own beneath the words, at their
// start, once the line is too narrow for both side by side: in a narrow
// panel no button is cut off out of reach. Quiet buttons beside the words
// show only under the pointer, keeping their place; beneath them, always.
class ButtonedLine : public QWidget {
  public:
    explicit ButtonedLine(QWidget* parent) : QWidget(parent) {
        beside_ = new QHBoxLayout(this);
        beside_->setContentsMargins(0, 0, 0, 0);
        beside_->setSpacing(8);
        words_ = new QVBoxLayout;
        words_->setSpacing(0);
        beside_->addLayout(words_, 1);
        buttons_ = new QWidget(this);
        layOutButtons();
        beside_->addWidget(buttons_, 0, Qt::AlignVCenter);
        buttons_->hide();
    }
    // What stands before the words: a cover, in their middle; a dot, by
    // their first line.
    void setLeading(QWidget* leading, const bool first_line = false) {
        if (first_line) {
            auto* holder = new QWidget(this);
            auto* holder_layout = new QVBoxLayout(holder);
            holder_layout->setContentsMargins(
                0, std::max(0, (fontMetrics().height() - leading->sizeHint().height()) / 2), 0, 0);
            holder_layout->addWidget(leading);
            leading = holder;
        }
        beside_->insertWidget(0, leading, 0, first_line ? Qt::AlignTop : Qt::AlignVCenter);
        leading_ = leading;
    }
    [[nodiscard]] QVBoxLayout* words() const noexcept { return words_; }
    [[nodiscard]] QHBoxLayout* line() const noexcept { return beside_; }
    void addButton(QAbstractButton* button, const bool under_pointer) {
        all_.push_back(button);
        buttons_->layout()->addWidget(button);
        buttons_->show();
        if (under_pointer) {
            // Kept in its place while hidden: the line does not shift.
            auto policy = button->sizePolicy();
            policy.setRetainSizeWhenHidden(true);
            button->setSizePolicy(policy);
            button->setVisible(beneath_);
            quiet_.push_back(button);
            setAttribute(Qt::WA_Hover);
        }
        place(width());
    }
    // As narrow as its words and its buttons beneath them allow.
    [[nodiscard]] QSize minimumSizeHint() const override {
        auto hint = QWidget::minimumSizeHint();
        if (buttons_->isHidden() || beneath_) {
            return hint;
        }
        // Beneath, they wrap: no wider than the widest of them.
        int widest = 0;
        for (const auto* button : all_) {
            widest = std::max(widest, button->minimumSizeHint().width());
        }
        hint.setWidth(
            std::max(hint.width() - buttons_->minimumSizeHint().width() - beside_->spacing(),
                     start() + widest + beside_->contentsMargins().right()));
        return hint;
    }

  protected:
    bool event(QEvent* event) override {
        if (!beneath_ &&
            (event->type() == QEvent::HoverEnter || event->type() == QEvent::HoverLeave)) {
            const bool shown = event->type() == QEvent::HoverEnter;
            for (auto* button : quiet_) {
                button->setVisible(shown);
            }
        }
        return QWidget::event(event);
    }
    void resizeEvent(QResizeEvent* event) override {
        QWidget::resizeEvent(event);
        place(event->size().width());
    }

  private:
    // Where the words start.
    [[nodiscard]] int start() const {
        return beside_->contentsMargins().left() +
               (leading_ != nullptr ? leading_->sizeHint().width() + beside_->spacing() : 0);
    }
    // Beside the words while they keep room for a dozen and more letters.
    void place(const int width) {
        if (buttons_->isHidden() || width <= 0) {
            return;
        }
        auto room = start() + fontMetrics().averageCharWidth() * 16 + beside_->spacing() +
                    beside_->contentsMargins().right();
        for (const auto* button : all_) {
            room += button->sizeHint().width() + (button == all_.front() ? 0 : button_gap);
        }
        const bool beneath = width < room;
        if (beneath == beneath_) {
            return;
        }
        beneath_ = beneath;
        setProperty("beneath", beneath);
        layOutButtons();
        if (beneath) {
            beside_->removeWidget(buttons_);
            buttons_->setContentsMargins(0, 4, 0, 0);
            words_->addWidget(buttons_);
        } else {
            words_->removeWidget(buttons_);
            buttons_->setContentsMargins(0, 0, 0, 0);
            beside_->addWidget(buttons_, 0, Qt::AlignVCenter);
        }
        for (auto* button : quiet_) {
            button->setVisible(beneath || underMouse());
        }
        updateGeometry();
    }

    // Beside the words in a row; beneath them wrapping.
    void layOutButtons() {
        delete buttons_->layout();
        if (beneath_) {
            new FlowLayout(buttons_);
        } else {
            auto* row = new QHBoxLayout(buttons_);
            row->setContentsMargins(0, 0, 0, 0);
            row->setSpacing(button_gap);
        }
        for (auto* button : all_) {
            buttons_->layout()->addWidget(button);
        }
    }

    static constexpr int button_gap = 6;
    QHBoxLayout* beside_{nullptr};
    QVBoxLayout* words_{nullptr};
    QWidget* buttons_{nullptr};
    std::vector<QAbstractButton*> all_;
    QWidget* leading_{nullptr};
    std::vector<QAbstractButton*> quiet_;
    bool beneath_{false};
};

// A track's row, as Melody's own: a small cover, the title over
// the artist, its buttons at the right -- what plays in the accent, quiet
// buttons only under the pointer.
class TrackRow final : public ButtonedLine {
  public:
    TrackRow(const PluginPanelContent::Track& part, QWidget* parent)
        : ButtonedLine(parent), playing_(part.playing), progress_(part.progress), url_(part.url),
          title_text_(part.title) {
        setObjectName(QStringLiteral("bench-plugin-panel-track"));
        setProperty("playing", playing_);
        setAttribute(Qt::WA_Hover);
        // Room at its foot for how far it has come.
        line()->setContentsMargins(7, 5, 7, progress_.has_value() ? 10 : 5);
        const auto extent = fontMetrics().height() * 2 + 2;
        if (!part.cover.isEmpty()) {
            auto* space = new QWidget(this);
            space->setFixedSize(extent, extent);
            space->setAttribute(Qt::WA_TransparentForMouseEvents);
            cover_space_ = space;
            setLeading(space);
            const auto target = QSize{extent, extent} * devicePixelRatioF();
            QStringList sources{part.cover};
            sources += part.cover_fallbacks;
            PanelImageCache::instance().request(sources, target, true, this,
                                                [this](const QImage& image) {
                                                    cover_ = image;
                                                    cover_settled_ = true;
                                                    update();
                                                });
        }
        auto* title = plainLabel(part.title, this);
        title->setObjectName(QStringLiteral("bench-plugin-panel-track-title"));
        title->setWordWrap(true);
        auto font = title->font();
        if (playing_) {
            font.setWeight(QFont::DemiBold);
            title->setForegroundRole(QPalette::Highlight);
        }
        title->setFont(font);
        words()->addWidget(title);
        QStringList under;
        for (const auto& each : {part.artist, part.detail}) {
            if (!each.isEmpty()) {
                under << each;
            }
        }
        if (!under.isEmpty()) {
            auto* below = plainLabel(under.join(QStringLiteral(" · ")), this);
            below->setObjectName(QStringLiteral("bench-plugin-panel-track-artist"));
            below->setWordWrap(true);
            below->setFont(smaller(below->font()));
            below->setForegroundRole(QPalette::PlaceholderText);
            words()->addWidget(below);
        }
        if (!url_.isEmpty()) {
            setCursor(Qt::PointingHandCursor);
            setToolTip(url_);
        }
    }

  protected:
    bool event(QEvent* event) override {
        if (event->type() == QEvent::HoverEnter || event->type() == QEvent::HoverLeave) {
            update();
        }
        return ButtonedLine::event(event);
    }
    void paintEvent(QPaintEvent*) override {
        QPainter painter{this};
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        const auto ground = palette().color(QPalette::Base);
        const auto ink = palette().color(QPalette::Text);
        const bool hovered = testAttribute(Qt::WA_UnderMouse);
        if (playing_ || hovered) {
            const auto playing_accent = ColorSchemes::instance().semantic().playing.value_or(
                palette().color(QPalette::Highlight));
            painter.setPen(playing_ ? QPen{ui::mix(ground, playing_accent, 0.28), 1.0} : Qt::NoPen);
            painter.setBrush(playing_ ? ui::mix(ground, playing_accent, 0.14)
                                      : ui::mix(ground, ink, 0.06));
            painter.drawRoundedRect(QRectF{rect()}.adjusted(0.5, 0.5, -0.5, -0.5), 7, 7);
        }
        if (cover_space_ != nullptr) {
            const QRectF area{cover_space_->geometry()};
            QPainterPath rounded;
            rounded.addRoundedRect(area, 4, 4);
            if (cover_.isNull()) {
                painter.fillPath(rounded, ui::mix(ground, ink, 0.09));
                if (cover_settled_) {
                    // Strip a leading rank prefix ("12. Artist") so the
                    // fallback monogram comes from the name itself.
                    auto name = title_text_.trimmed();
                    int digits = 0;
                    while (digits < name.size() && name[digits].isDigit()) {
                        ++digits;
                    }
                    if (digits > 0 && digits + 1 < name.size() &&
                        name[digits] == QLatin1Char('.') && name[digits + 1].isSpace()) {
                        name = name.mid(digits + 2).trimmed();
                    }
                    QString initials;
                    for (const auto& word : name.split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
                        for (const auto ch : word) {
                            if (ch.isLetterOrNumber()) {
                                initials += ch.toUpper();
                                break;
                            }
                        }
                        if (initials.size() == 2) {
                            break;
                        }
                    }
                    if (initials.size() < 2) {
                        initials.clear();
                        for (const auto ch : name) {
                            if (ch.isLetterOrNumber()) {
                                initials += ch.toUpper();
                                if (initials.size() == 2) {
                                    break;
                                }
                            }
                        }
                    }
                    if (!initials.isEmpty()) {
                        auto tile_font = font();
                        tile_font.setPixelSize(
                            std::max(10, static_cast<int>(area.height() * 0.36)));
                        tile_font.setWeight(QFont::DemiBold);
                        painter.setFont(tile_font);
                        painter.setPen(palette().color(QPalette::PlaceholderText));
                        painter.drawText(area, Qt::AlignCenter, initials);
                    }
                }
            } else {
                painter.setClipPath(rounded);
                // Filled, as a cover is: cut to a square around its middle.
                const auto side = std::min(cover_.width(), cover_.height());
                const QRect middle{(cover_.width() - side) / 2, (cover_.height() - side) / 2, side,
                                   side};
                painter.drawImage(area, cover_, middle);
                painter.setClipping(false);
            }
            painter.setPen(QPen{ui::mix(ground, ink, 0.14), 1.0});
            painter.setBrush(Qt::NoBrush);
            painter.drawRoundedRect(area.adjusted(0.5, 0.5, -0.5, -0.5), 4, 4);
        }
        if (progress_.has_value()) {
            // How far it has come, a thin bar along its foot, in
            // the accent over a groove -- under the words, past the cover.
            const auto left =
                cover_space_ != nullptr ? cover_space_->geometry().right() + 9.0 : 6.0;
            const QRectF groove{left, height() - 6.0, width() - 6.0 - left, 3.0};
            painter.setPen(Qt::NoPen);
            painter.setBrush(ui::mix(ground, ink, 0.12));
            painter.drawRoundedRect(groove, 1.5, 1.5);
            if (*progress_ > 0) {
                painter.setBrush(palette().color(QPalette::Highlight));
                painter.drawRoundedRect(
                    QRectF{groove.topLeft(), QSizeF{groove.width() * *progress_ / 100.0, 3.0}}, 1.5,
                    1.5);
            }
        }
    }
    void mouseReleaseEvent(QMouseEvent* event) override {
        if (!url_.isEmpty() && event->button() == Qt::LeftButton) {
            QDesktopServices::openUrl(QUrl{url_});
        }
    }

  private:
    bool playing_{false};
    std::optional<int> progress_;
    QString url_;
    QString title_text_;
    QImage cover_;
    bool cover_settled_{false};
    QWidget* cover_space_{nullptr};
};

// A subtle rounded card around a Status line: softly accent-tinted while live.
class StatusCard final : public ButtonedLine {
  public:
    StatusCard(const bool live, QWidget* parent) : ButtonedLine(parent), live_(live) {
        setObjectName(QStringLiteral("bench-plugin-panel-status"));
        line()->setContentsMargins(10, 8, 10, 8);
        line()->setSpacing(8);
    }

  protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter{this};
        painter.setRenderHint(QPainter::Antialiasing);
        const auto ground = palette().color(QPalette::Base);
        const auto ink = palette().color(QPalette::Text);
        const auto fill = live_ ? ui::mix(ground, palette().color(QPalette::Highlight), 0.10)
                                : ui::mix(ground, ink, 0.045);
        const auto border = live_ ? ui::mix(ground, palette().color(QPalette::Highlight), 0.28)
                                  : ui::mix(ground, ink, 0.12);
        painter.setPen(QPen{border, 1.0});
        painter.setBrush(fill);
        painter.drawRoundedRect(QRectF{rect()}.adjusted(0.5, 0.5, -0.5, -0.5), 8.0, 8.0);
    }

  private:
    bool live_{false};
};

// A row's or link's pill button, painted directly from the palette so theme
// changes apply immediately and words elide cleanly in narrow panels.
class RowButton final : public QToolButton {
  public:
    RowButton(const PluginPanelContent::Role role, const bool chosen, const bool bold,
              QWidget* parent)
        : QToolButton(parent), role_(role), chosen_(chosen) {
        setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
        setAttribute(Qt::WA_Hover);
        if (bold && role_ != PluginPanelContent::Role::quiet) {
            auto f = font();
            f.setWeight(QFont::DemiBold);
            setFont(f);
        }
    }
    [[nodiscard]] QSize sizeHint() const override {
        const auto pad_x = role_ == PluginPanelContent::Role::quiet ? 6 : 10;
        constexpr int pad_y = 3;
        const auto fm = fontMetrics();
        return {fm.horizontalAdvance(text()) + pad_x * 2 + 2, fm.height() + pad_y * 2 + 2};
    }
    [[nodiscard]] QSize minimumSizeHint() const override {
        auto hint = sizeHint();
        const auto words = fontMetrics().horizontalAdvance(text());
        const auto least = std::min(words, fontMetrics().averageCharWidth() * 6);
        hint.setWidth(hint.width() - words + least);
        return hint;
    }

  protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter{this};
        painter.setRenderHint(QPainter::Antialiasing);
        const auto& colours = palette();
        const bool hovered = underMouse() && isEnabled();
        const bool pressed = isDown() && isEnabled();
        const bool quiet = role_ == PluginPanelContent::Role::quiet;
        const bool accent = role_ == PluginPanelContent::Role::primary || chosen_;
        const QRectF area = QRectF{rect()}.adjusted(0.5, 0.5, -0.5, -0.5);
        const double radius = quiet ? 10.0 : 11.0;

        QColor fill{Qt::transparent};
        QColor border{Qt::transparent};
        QColor foreground = colours.color(QPalette::WindowText);
        if (quiet) {
            foreground = hovered ? colours.color(QPalette::WindowText)
                                 : colours.color(QPalette::PlaceholderText);
            if (pressed) {
                fill = colours.color(QPalette::Mid);
            } else if (hovered) {
                fill = colours.color(QPalette::Midlight);
            }
        } else if (accent) {
            fill = colours.color(QPalette::Highlight);
            if (pressed) {
                fill = fill.darker(110);
            } else if (hovered) {
                fill = fill.lighter(108);
            }
            border = fill;
            foreground = colours.color(QPalette::HighlightedText);
        } else {
            border = colours.color(QPalette::Mid);
            if (pressed) {
                fill = colours.color(QPalette::Mid);
            } else if (hovered) {
                fill = colours.color(QPalette::Midlight);
            }
        }
        if (!isEnabled()) {
            fill.setAlphaF(fill.alphaF() * 0.5F);
            border.setAlphaF(border.alphaF() * 0.5F);
            foreground.setAlphaF(foreground.alphaF() * 0.5F);
        }

        painter.setPen(border.alpha() > 0 ? QPen{border, 1.0} : Qt::NoPen);
        painter.setBrush(fill.alpha() > 0 ? QBrush{fill} : Qt::NoBrush);
        painter.drawRoundedRect(area, radius, radius);

        const auto pad_x = quiet ? 6 : 10;
        const auto text_rect = rect().adjusted(pad_x, 0, -pad_x, 0);
        const auto shown =
            fontMetrics().elidedText(text(), Qt::ElideRight, std::max(0, text_rect.width()));
        painter.setPen(foreground);
        painter.drawText(text_rect, Qt::AlignCenter, shown);
    }

  private:
    PluginPanelContent::Role role_{PluginPanelContent::Role::normal};
    bool chosen_{false};
};

// An item's or a track's button: a pill -- primary or chosen in the accent --
// or, quiet, a bare glyph.
[[nodiscard]] QToolButton* rowButton(const PluginPanelContent::Button& each, QWidget* parent) {
    auto* button = new RowButton(each.role, each.on, true, parent);
    button->setObjectName(QStringLiteral("bench-plugin-panel-item-button"));
    button->setText(each.text);
    button->setToolTip(each.text);
    button->setCursor(Qt::PointingHandCursor);
    button->setProperty("action", each.action);
    button->setProperty("on", each.on);
    if (!each.url.isEmpty()) {
        // A page it opens, not its plugin run again.
        button->setToolTip(each.url);
        QObject::connect(button, &QToolButton::clicked, button,
                         [url = each.url] { QDesktopServices::openUrl(QUrl{url}); });
    } else if (!each.copy.isEmpty()) {
        button->setToolTip(each.copy);
        QObject::connect(
            button, &QToolButton::clicked, button, [button, text = each.text, payload = each.copy] {
                if (auto* clipboard = QGuiApplication::clipboard()) {
                    clipboard->setText(payload);
                }
                button->setText(QStringLiteral("Copied"));
                QTimer::singleShot(1500, button, [button, text] { button->setText(text); });
            });
    }
    if (each.role == PluginPanelContent::Role::quiet) {
        button->setAutoRaise(true);
        button->setProperty("role", QStringLiteral("quiet"));
    } else if (each.role == PluginPanelContent::Role::primary) {
        button->setProperty("role", QStringLiteral("primary"));
    } else {
        button->setProperty("role", QStringLiteral("normal"));
    }
    return button;
}

// A paragraph folded to a few lines when it is long, Show more / Show less beneath.
class FoldingParagraph final : public QWidget {
  public:
    FoldingParagraph(const QString& text, QWidget* parent) : QWidget(parent) {
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(4);
        text_ = partLabel(text.toHtmlEscaped(), this);
        text_->setProperty("part", QStringLiteral("paragraph"));
        layout->addWidget(text_);
        more_ = new RowButton(PluginPanelContent::Role::quiet, false, false, this);
        more_->setObjectName(QStringLiteral("bench-plugin-panel-more"));
        more_->setCursor(Qt::PointingHandCursor);
        more_->setFont(smaller(font()));
        connect(more_, &QToolButton::clicked, this, [this] {
            folded_ = !folded_;
            fold();
        });
        layout->addWidget(more_, 0, Qt::AlignLeft);
        more_->hide();
    }

  protected:
    void resizeEvent(QResizeEvent* event) override {
        QWidget::resizeEvent(event);
        fold();
    }

  private:
    void fold() {
        const auto limit = text_->fontMetrics().lineSpacing() * folded_lines;
        const bool long_one = text_->heightForWidth(width()) > limit + limit / folded_lines;
        more_->setVisible(long_one);
        more_->setText(folded_ ? QStringLiteral("Show more") : QStringLiteral("Show less"));
        text_->setMaximumHeight(long_one && folded_ ? limit : QWIDGETSIZE_MAX);
    }

    QLabel* text_{nullptr};
    QToolButton* more_{nullptr};
    bool folded_{true};
};

} // namespace

PluginPanelView::PluginPanelView(const QString& label, QWidget* parent) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    heading_ = new QWidget(this);
    heading_->setBackgroundRole(QPalette::Window);
    heading_->setAutoFillBackground(true);
    auto* heading = new QHBoxLayout(heading_);
    heading->setContentsMargins(12, 10, 6, 8);
    auto* titles = new QVBoxLayout;
    titles->setSpacing(1);
    name_ = new QLabel(label, heading_);
    name_->setObjectName(QStringLiteral("bench-plugin-panel-name"));
    name_->setWordWrap(true);
    auto font = name_->font();
    font.setWeight(QFont::DemiBold);
    font.setPointSizeF(font.pointSizeF() * 1.08);
    name_->setFont(font);
    titles->addWidget(name_);
    subject_ = new QLabel(heading_);
    subject_->setObjectName(QStringLiteral("bench-plugin-panel-subject"));
    // Wrapped, a long title does not hold the panel wide.
    subject_->setWordWrap(true);
    subject_->setForegroundRole(QPalette::PlaceholderText);
    titles->addWidget(subject_);
    heading->addLayout(titles, 1);
    auto* refresh = new QToolButton(heading_);
    refresh_ = refresh;
    refresh->setObjectName(QStringLiteral("bench-plugin-panel-refresh"));
    refresh->setAutoRaise(true);
    refresh->setIconSize(QSize{15, 15});
    refresh->setFixedSize(26, 26);
    paintRefreshIcon();
    refresh->setToolTip(QStringLiteral("Ask again"));
    refresh->setAccessibleName(refresh->toolTip());
    connect(refresh, &QToolButton::clicked, this, &PluginPanelView::refreshRequested);
    heading->addWidget(refresh, 0, Qt::AlignTop);
    layout->addWidget(heading_);
    loading_bar_ = new PanelLoadingBar(this);
    layout->addWidget(loading_bar_);

    auto* scroll = new QScrollArea(this);
    scroll_ = scroll;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setBackgroundRole(QPalette::Base);
    scroll->setAutoFillBackground(true);
    scroll->viewport()->setBackgroundRole(QPalette::Base);
    scroll->viewport()->setAutoFillBackground(true);
    // Every part shrinks to the panel's width, its words wrapping; a part
    // that cannot -- a row of a plugin's wide buttons -- is scrolled to,
    // not cut off out of reach.
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    parts_ = new QWidget(scroll);
    parts_->setObjectName(QStringLiteral("bench-plugin-panel-parts"));
    parts_->setBackgroundRole(QPalette::Base);
    parts_->setAutoFillBackground(true);
    parts_layout_ = new QVBoxLayout(parts_);
    parts_layout_->setContentsMargins(12, 10, 12, 12);
    parts_layout_->setSpacing(6);
    parts_layout_->addStretch(1);
    scroll->setWidget(parts_);
    layout->addWidget(scroll, 1);
}

void PluginPanelView::changeEvent(QEvent* event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange) {
        paintRefreshIcon();
    }
}

void PluginPanelView::paintRefreshIcon() {
    if (refresh_ == nullptr) {
        return;
    }
    auto icon_palette = palette();
    icon_palette.setColor(QPalette::WindowText, palette().color(QPalette::PlaceholderText));
    const auto icon = svgIcon(QStringLiteral(":/melody/panels/refresh.svg"), icon_palette);
    refresh_->setIcon(icon.isNull() ? QIcon::fromTheme(QStringLiteral("view-refresh")) : icon);
}

void PluginPanelView::setLabel(const QString& label) { name_->setText(label); }

void PluginPanelView::setSubject(const QString& subject) {
    if (subject_->text() != subject) {
        holdPicture();
    }
    subject_->setText(subject);
    showHeading();
}

void PluginPanelView::showInWindow() {
    in_window_ = true;
    name_->hide();
    showHeading();
}

QToolButton* PluginPanelView::takeRefreshButton() {
    if (refresh_ == nullptr) {
        return nullptr;
    }
    if (auto* layout = heading_->layout(); layout != nullptr) {
        layout->removeWidget(refresh_);
    }
    auto* taken = refresh_;
    refresh_ = nullptr;
    showHeading();
    return taken;
}

void PluginPanelView::showHeading() {
    const bool has_subject = !subject_->text().isEmpty() && !subject_->isHidden();
    const bool visible = !in_window_ || has_subject || refresh_ != nullptr;
    heading_->setVisible(visible);
    if (auto* layout = heading_->layout(); layout != nullptr) {
        layout->setContentsMargins(12, in_window_ ? 8 : 10, 8, in_window_ ? 6 : 8);
    }
    parts_layout_->setContentsMargins(12, visible ? 10 : 12, 12, 12);
}

QJsonObject PluginPanelView::inputs() const {
    QJsonObject told;
    for (auto input = inputs_.cbegin(); input != inputs_.cend(); ++input) {
        told.insert(input.key(), input.value()->text());
    }
    return told;
}

void PluginPanelView::resetInputs() {
    typed_.clear();
    given_.clear();
}

void PluginPanelView::holdPicture() {
    if (holding_ || !isVisible() || size().isEmpty()) {
        return;
    }
    holding_ = true;
    // The picture taken holds a fade still running: it goes.
    auto* picture = new QLabel(this);
    picture->setPixmap(grab());
    delete held_.data();
    held_ = picture;
    picture->setAttribute(Qt::WA_TransparentForMouseEvents);
    picture->setGeometry(rect());
    picture->show();
    picture->raise();
    QTimer::singleShot(0, this, [this, picture] {
        holding_ = false;
        auto* effect = new QGraphicsOpacityEffect(picture);
        picture->setGraphicsEffect(effect);
        auto* fade = new QPropertyAnimation(effect, "opacity", picture);
        constexpr int fade_ms = 220;
        fade->setDuration(fade_ms);
        fade->setStartValue(1.0);
        fade->setEndValue(0.0);
        fade->setEasingCurve(QEasingCurve::OutCubic);
        connect(fade, &QPropertyAnimation::finished, picture, &QObject::deleteLater);
        fade->start();
    });
}

void PluginPanelView::dim(const bool dimmed) { loading_bar_->setActive(dimmed); }

void PluginPanelView::showWaiting() { dim(true); }

void PluginPanelView::clearParts() {
    inputs_.clear();
    while (parts_layout_->count() > 1) {
        auto* item = parts_layout_->takeAt(0);
        delete item->widget();
        delete item;
    }
}

void PluginPanelView::showMessage(const QString& message) {
    holdPicture();
    dim(false);
    clearParts();
    has_content_ = false;
    subject_->show();
    showHeading();
    auto* label = partLabel(message.toHtmlEscaped(), parts_);
    label->setObjectName(QStringLiteral("bench-plugin-panel-message"));
    label->setForegroundRole(QPalette::PlaceholderText);
    parts_layout_->insertWidget(0, label);
}

void PluginPanelView::showContent(const PluginPanelContent& content, const bool keep_place) {
    const auto place = keep_place ? scroll_->verticalScrollBar()->value() : 0;
    // Remember which input had keyboard focus (and caret/selection) so periodic
    // in-place refreshes do not knock the user out of a field they are typing in.
    QString focused_key;
    int focused_cursor = 0;
    int focused_sel_start = -1;
    int focused_sel_len = 0;
    for (auto it = inputs_.cbegin(); it != inputs_.cend(); ++it) {
        if (it.value()->hasFocus()) {
            focused_key = it.key();
            focused_cursor = it.value()->cursorPosition();
            focused_sel_start = it.value()->selectionStart();
            focused_sel_len = static_cast<int>(it.value()->selectedText().size());
            break;
        }
    }
    // Asked again about the same, it changes in place: a rip's progress,
    // every few seconds, does not fade each time.
    if (!keep_place) {
        holdPicture();
    }
    dim(false);
    clearParts();
    has_content_ = true;
    int at = 0;
    const auto add = [this, &at](QWidget* widget) { parts_layout_->insertWidget(at++, widget); };
    // The answer's title as the page's, what it was asked about beneath --
    // not above as well.
    subject_->setVisible(content.title.isEmpty());
    showHeading();
    if (!content.title.isEmpty()) {
        auto* title = partLabel(content.title.toHtmlEscaped(), parts_);
        title->setObjectName(QStringLiteral("bench-plugin-panel-title"));
        auto font = title->font();
        font.setWeight(QFont::DemiBold);
        font.setPointSizeF(font.pointSizeF() * 1.45);
        title->setFont(font);
        add(title);
        if (!subject_->text().isEmpty()) {
            auto* asked = new QLabel(subject_->text(), parts_);
            asked->setObjectName(QStringLiteral("bench-plugin-panel-asked"));
            asked->setWordWrap(true);
            asked->setForegroundRole(QPalette::PlaceholderText);
            asked->setContentsMargins(0, 0, 0, 4);
            add(asked);
        }
    }
    const auto& parts = content.parts;
    // A row's button runs its plugin again -- unless it opens a page or copies text.
    const auto run_on_press = [this](QToolButton* button, const PluginPanelContent::Button& each) {
        if (each.url.isEmpty() && each.copy.isEmpty()) {
            connect(button, &QToolButton::clicked, this,
                    [this, action = each.action, value = each.value] {
                        emit actionRequested(action, value);
                    });
        }
    };
    const auto part_button = [this](const PluginPanelContent::ActionButton& pressed,
                                    QWidget* parent) {
        auto* button = new QPushButton(pressed.text, parent);
        button->setObjectName(QStringLiteral("bench-plugin-panel-button"));
        // The primary in the accent; a quiet one flat.
        button->setDefault(pressed.role == PluginPanelContent::Role::primary);
        button->setFlat(pressed.role == PluginPanelContent::Role::quiet);
        button->setProperty("role", pressed.role == PluginPanelContent::Role::quiet
                                        ? QStringLiteral("quiet")
                                        : QString{});
        button->setProperty("action", pressed.action);
        if (!pressed.url.isEmpty()) {
            button->setToolTip(pressed.url);
            connect(button, &QPushButton::clicked, button,
                    [url = pressed.url] { QDesktopServices::openUrl(QUrl{url}); });
        } else if (!pressed.copy.isEmpty()) {
            button->setToolTip(pressed.copy);
            connect(button, &QPushButton::clicked, button,
                    [button, text = pressed.text, payload = pressed.copy] {
                        if (auto* clipboard = QGuiApplication::clipboard()) {
                            clipboard->setText(payload);
                        }
                        button->setText(QStringLiteral("Copied"));
                        QTimer::singleShot(1500, button, [button, text] { button->setText(text); });
                    });
        } else {
            connect(button, &QPushButton::clicked, this,
                    [this, action = pressed.action, value = pressed.value] {
                        emit actionRequested(action, value);
                    });
        }
        return button;
    };
    for (std::size_t index = 0; index < parts.size(); ++index) {
        std::visit(
            [&](const auto& part) {
                using T = std::decay_t<decltype(part)>;
                if constexpr (std::is_same_v<T, PluginPanelContent::Heading>) {
                    // A section: quieter and smaller than the text, a rule beneath.
                    auto* section = new QWidget(parts_);
                    auto* section_layout = new QVBoxLayout(section);
                    section_layout->setContentsMargins(0, at == 0 ? 0 : 12, 0, 2);
                    section_layout->setSpacing(3);
                    // In small capitals, spaced, as a sidebar's sections.
                    auto* heading = partLabel(part.text.toHtmlEscaped(), section);
                    auto font = heading->font();
                    font.setWeight(QFont::DemiBold);
                    font.setPointSizeF(font.pointSizeF() * 0.8);
                    font.setCapitalization(QFont::AllUppercase);
                    font.setLetterSpacing(QFont::PercentageSpacing, 108);
                    heading->setFont(font);
                    heading->setForegroundRole(QPalette::PlaceholderText);
                    heading->setProperty("part", QStringLiteral("heading"));
                    section_layout->addWidget(heading);
                    section_layout->addWidget(new SectionRule(section));
                    add(section);
                } else if constexpr (std::is_same_v<T, PluginPanelContent::Paragraph>) {
                    add(new FoldingParagraph(part.text, parts_));
                } else if constexpr (std::is_same_v<T, PluginPanelContent::Input>) {
                    // A field, its label above; Enter runs its action.
                    if (!part.label.isEmpty()) {
                        auto* label = partLabel(part.label.toHtmlEscaped(), parts_);
                        label->setForegroundRole(QPalette::PlaceholderText);
                        add(label);
                    }
                    auto* edit = new QLineEdit(parts_);
                    edit->setObjectName(
                        QStringLiteral("bench-plugin-panel-input-%1").arg(part.key));
                    edit->setPlaceholderText(part.placeholder);
                    edit->setEchoMode(part.secret ? QLineEdit::Password : QLineEdit::Normal);
                    // What was typed stays, unless the plugin gives a new value.
                    const bool changed = given_.value(part.key) != part.value;
                    given_.insert(part.key, part.value);
                    if (changed) {
                        typed_.remove(part.key);
                    }
                    edit->setText(typed_.contains(part.key) ? typed_.value(part.key) : part.value);
                    connect(
                        edit, &QLineEdit::textEdited, this,
                        [this, key = part.key](const QString& text) { typed_.insert(key, text); });
                    if (!part.action.isEmpty()) {
                        connect(edit, &QLineEdit::returnPressed, this,
                                [this, action = part.action] { emit actionRequested(action, {}); });
                    }
                    inputs_.insert(part.key, edit);
                    // The buttons that follow it beside it: a search and its Search.
                    if (index + 1 < parts.size() &&
                        std::holds_alternative<PluginPanelContent::ActionButton>(
                            parts[index + 1])) {
                        auto* line = new QWidget(parts_);
                        auto* line_layout = new QHBoxLayout(line);
                        line_layout->setContentsMargins(0, 0, 0, 0);
                        line_layout->setSpacing(6);
                        edit->setParent(line);
                        line_layout->addWidget(edit, 1);
                        for (; index + 1 < parts.size(); ++index) {
                            const auto* next =
                                std::get_if<PluginPanelContent::ActionButton>(&parts[index + 1]);
                            if (next == nullptr) {
                                break;
                            }
                            line_layout->addWidget(part_button(*next, line));
                        }
                        add(line);
                    } else {
                        add(edit);
                    }
                } else if constexpr (std::is_same_v<T, PluginPanelContent::Toggle>) {
                    // Its label, and a switch at the right.
                    auto* line = new QWidget(parts_);
                    auto* line_layout = new QHBoxLayout(line);
                    line_layout->setContentsMargins(0, 2, 0, 2);
                    line_layout->setSpacing(8);
                    auto* label = plainLabel(part.label, line);
                    label->setWordWrap(true);
                    if (part.detail.isEmpty()) {
                        line_layout->addWidget(label, 1);
                    } else {
                        // What it does, smaller, beneath its name.
                        auto* lines = new QVBoxLayout;
                        lines->setSpacing(0);
                        lines->addWidget(label);
                        auto* detail = plainLabel(part.detail, line);
                        detail->setWordWrap(true);
                        detail->setFont(smaller(detail->font()));
                        detail->setForegroundRole(QPalette::PlaceholderText);
                        lines->addWidget(detail);
                        line_layout->addLayout(lines, 1);
                    }
                    auto* toggle = new PanelSwitch(line);
                    toggle->setObjectName(
                        QStringLiteral("bench-plugin-panel-toggle-%1").arg(part.key));
                    toggle->setAccessibleName(part.label);
                    toggle->setToolTip(part.label);
                    toggle->setChecked(part.on);
                    label->setBuddy(toggle);
                    connect(toggle, &QAbstractButton::toggled, this,
                            [this, key = part.key](const bool on) {
                                emit actionRequested(key, on ? QStringLiteral("on")
                                                             : QStringLiteral("off"));
                            });
                    line_layout->addWidget(toggle, 0, Qt::AlignVCenter);
                    add(line);
                } else if constexpr (std::is_same_v<T, PluginPanelContent::Status>) {
                    // A rounded status card -- softly tinted with the accent while live.
                    auto* line = new StatusCard(part.live, parts_);
                    line->setLeading(new StatusDot(8, part.live, line), true);
                    // Its words and what they are about, one text that wraps.
                    line->words()->addWidget(new StatusTextLabel(part.text, part.detail, line));
                    // Its buttons at the right, quiet ones too: there is no row to
                    // hover here.
                    for (const auto& each : part.buttons) {
                        auto* button = rowButton(each, line);
                        run_on_press(button, each);
                        line->addButton(button, false);
                    }
                    add(line);
                } else if constexpr (std::is_same_v<T, PluginPanelContent::Filters>) {
                    // Badges in a row, those on drawn as chosen.
                    auto* row = new QWidget(parts_);
                    row->setObjectName(QStringLiteral("bench-plugin-panel-filters"));
                    auto* flow = new FlowLayout(row);
                    for (const auto& each : part.buttons) {
                        auto* button = rowButton(each, row);
                        button->setObjectName(QStringLiteral("bench-plugin-panel-filter"));
                        run_on_press(button, each);
                        flow->addWidget(button);
                    }
                    add(row);
                } else if constexpr (std::is_same_v<T, PluginPanelContent::People>) {
                    auto* row = new QWidget(parts_);
                    row->setObjectName(QStringLiteral("bench-plugin-panel-people"));
                    auto* flow = new FlowLayout(row);
                    for (const auto& name : part.names) {
                        flow->addWidget(new PersonChip(name, row));
                    }
                    add(row);
                } else if constexpr (std::is_same_v<T, PluginPanelContent::Track>) {
                    auto* row = new TrackRow(part, parts_);
                    for (const auto& each : part.buttons) {
                        auto* button = rowButton(each, row);
                        run_on_press(button, each);
                        row->addButton(button, each.role == PluginPanelContent::Role::quiet);
                    }
                    add(row);
                } else if constexpr (std::is_same_v<T, PluginPanelContent::ActionButton>) {
                    // Buttons side by side, as links are; the primary one stands out.
                    auto* row = new QWidget(parts_);
                    auto* flow = new FlowLayout(row);
                    for (; index < parts.size(); ++index) {
                        const auto* next =
                            std::get_if<PluginPanelContent::ActionButton>(&parts[index]);
                        if (next == nullptr) {
                            break;
                        }
                        flow->addWidget(part_button(*next, row));
                    }
                    --index;
                    add(row);
                } else if constexpr (std::is_same_v<T, PluginPanelContent::Item>) {
                    auto* item = new QWidget(parts_);
                    auto* item_layout = new QVBoxLayout(item);
                    item_layout->setContentsMargins(0, 0, 0, 0);
                    item_layout->setSpacing(0);
                    auto* text = partLabel(linked(part.text, part.url), item);
                    text->setProperty("part", QStringLiteral("item"));
                    text->setToolTip(part.url);
                    if (!part.detail.isEmpty()) {
                        auto text_font = text->font();
                        text_font.setWeight(QFont::DemiBold);
                        text->setFont(text_font);
                    }
                    item_layout->addWidget(text);
                    if (!part.detail.isEmpty()) {
                        auto* detail = partLabel(part.detail.toHtmlEscaped(), item);
                        detail->setObjectName(QStringLiteral("bench-plugin-panel-detail"));
                        detail->setForegroundRole(QPalette::PlaceholderText);
                        auto font = detail->font();
                        font.setPointSizeF(std::max(7.0, font.pointSizeF() - 1.0));
                        detail->setFont(font);
                        item_layout->addWidget(detail);
                    }
                    if (part.buttons.empty()) {
                        add(item);
                        return;
                    }
                    // Its buttons at its right -- a vote, say -- one's own
                    // drawn as chosen.
                    auto* line = new ButtonedLine(parts_);
                    line->line()->setSpacing(6);
                    line->words()->addWidget(item);
                    for (const auto& each : part.buttons) {
                        auto* button = rowButton(each, line);
                        run_on_press(button, each);
                        line->addButton(button, false);
                    }
                    add(line);
                } else if constexpr (std::is_same_v<T, PluginPanelContent::Link>) {
                    // Links side by side: a row of small buttons, wrapping.
                    auto* row = new QWidget(parts_);
                    row->setObjectName(QStringLiteral("bench-plugin-panel-links"));
                    auto* flow = new FlowLayout(row);
                    for (; index < parts.size(); ++index) {
                        const auto* link = std::get_if<PluginPanelContent::Link>(&parts[index]);
                        if (link == nullptr) {
                            break;
                        }
                        auto* button =
                            new RowButton(PluginPanelContent::Role::normal, false, false, row);
                        button->setObjectName(QStringLiteral("bench-plugin-panel-link"));
                        button->setText(link->text);
                        button->setCursor(Qt::PointingHandCursor);
                        button->setToolTip(link->detail.isEmpty() ? link->url
                                                                  : QStringLiteral("%1 · %2").arg(
                                                                        link->detail, link->url));
                        connect(button, &QToolButton::clicked, button,
                                [url = link->url] { QDesktopServices::openUrl(QUrl{url}); });
                        flow->addWidget(button);
                    }
                    --index;
                    add(row);
                } else if constexpr (std::is_same_v<T, PluginPanelContent::Image>) {
                    QLabel* caption = nullptr;
                    if (!part.caption.isEmpty()) {
                        caption = partLabel(part.caption.toHtmlEscaped(), parts_);
                        caption->setForegroundRole(QPalette::PlaceholderText);
                    }
                    auto* picture = new FittedImage(part.url, caption, parts_);
                    add(picture);
                    if (caption != nullptr) {
                        add(caption);
                    }
                    QStringList sources{part.source};
                    sources += part.fallbacks;
                    QPushButton* missing = nullptr;
                    if (part.source.startsWith(QStringLiteral("melody://artist-image?"))) {
                        const QUrl source{part.source};
                        const auto artist = QUrlQuery{source}.queryItemValue(
                            QStringLiteral("artist"), QUrl::FullyDecoded);
                        if (!artist.isEmpty()) {
                            picture->setContextMenuPolicy(Qt::CustomContextMenu);
                            connect(picture, &QWidget::customContextMenuRequested, this,
                                    [this, picture, source](const QPoint& point) {
                                        emit artistImageMenuRequested(source,
                                                                      picture->mapToGlobal(point));
                                    });
                            missing = new QPushButton(tr("Set artist image…"), parts_);
                            missing->hide();
                            add(missing);
                            connect(missing, &QPushButton::clicked, this, [this, missing, source] {
                                emit artistImageMenuRequested(
                                    source, missing->mapToGlobal(missing->rect().bottomLeft()));
                            });
                            connect(&PanelImageCache::instance(),
                                    &PanelImageCache::artistImageChanged, picture,
                                    [picture, sources, artist, missing](const QString& name) {
                                        if (name.compare(artist, Qt::CaseInsensitive) == 0) {
                                            picture->load(sources, missing);
                                        }
                                    });
                        }
                    }
                    picture->load(sources, missing);
                }
            },
            parts[index]);
    }
    if (content.parts.empty()) {
        auto* nothing = partLabel(QStringLiteral("Nothing"), parts_);
        nothing->setForegroundRole(QPalette::PlaceholderText);
        add(nothing);
    }
    if (!focused_key.isEmpty()) {
        if (auto* restored = inputs_.value(focused_key, nullptr)) {
            if (isVisible()) {
                if (auto* parent = restored->parentWidget();
                    parent != nullptr && parent != parts_) {
                    parent->show();
                }
                restored->show();
            }
            restored->setFocus(Qt::OtherFocusReason);
            if (focused_sel_start >= 0 && focused_sel_len > 0) {
                restored->setSelection(focused_sel_start, focused_sel_len);
            } else {
                restored->setCursorPosition(
                    std::min(focused_cursor, static_cast<int>(restored->text().size())));
            }
        }
    }
    // Where it was, once the parts are laid out: now, and again once they
    // have their sizes.
    if (place > 0) {
        scroll_->verticalScrollBar()->setValue(place);
        QTimer::singleShot(0, scroll_, [scroll = scroll_, place] {
            scroll->verticalScrollBar()->setValue(place);
        });
    }
}

} // namespace trackknife::bench
