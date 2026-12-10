// SPDX-License-Identifier: GPL-3.0-only

#include "bench/lyrics_panel.hpp"

#include "bench/lyrics_look_dialog.hpp"
#include "bench/output_icons.hpp"
#include "uicommon/colour_mix.hpp"

#include <QAction>
#include <QActionGroup>
#include <QContextMenuEvent>
#include <QEvent>
#include <QFont>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLinearGradient>
#include <QListWidget>
#include <QMenu>
#include <QPainter>
#include <QPushButton>
#include <QScrollBar>
#include <QSettings>
#include <QShortcut>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QVariantAnimation>
#include <QWheelEvent>

#include <algorithm>
#include <cstdlib>

namespace trackknife::bench {
namespace {

[[nodiscard]] QString source_text(const metadata::Lyrics& lyrics) {
    const auto kind = lyrics.synced ? QStringLiteral("Synced") : QStringLiteral("Plain");
    if (lyrics.source == "sidecar") {
        return kind + QStringLiteral(" · .lrc file");
    }
    if (lyrics.source == "sylt") {
        return kind + QStringLiteral(" · ID3 SYLT");
    }
    if (lyrics.source.starts_with("plugin:")) {
        return kind +
               QStringLiteral(" · from %1").arg(QString::fromStdString(lyrics.source.substr(7)));
    }
    if (lyrics.source.starts_with("tag:")) {
        return kind +
               QStringLiteral(" · %1 tag").arg(QString::fromStdString(lyrics.source.substr(4)));
    }
    return kind;
}

// Thin animated top accent stripe shown while a lyrics provider is answering.
class LyricsLoadingBar final : public QWidget {
  public:
    explicit LyricsLoadingBar(QWidget* parent) : QWidget(parent) {
        setFixedHeight(2);
        timer_.setInterval(24);
        connect(&timer_, &QTimer::timeout, this, [this] {
            phase_ += 0.032;
            if (phase_ >= 1.0) {
                phase_ -= 1.0;
            }
            update();
        });
        hide();
    }
    void setActive(const bool active) {
        if (active_ == active) {
            return;
        }
        active_ = active;
        if (active_) {
            phase_ = 0.0;
            show();
            timer_.start();
        } else {
            timer_.stop();
            hide();
        }
    }

  protected:
    void paintEvent(QPaintEvent*) override {
        if (!active_) {
            return;
        }
        QPainter painter{this};
        const auto accent = palette().color(QPalette::Highlight);
        auto track = accent;
        track.setAlphaF(0.18F);
        painter.fillRect(rect(), track);
        const double bar_width = std::max(36.0, width() * 0.32);
        const double x = (width() + bar_width) * phase_ - bar_width;
        painter.fillRect(QRectF{x, 0.0, bar_width, static_cast<double>(height())}, accent);
    }

  private:
    QTimer timer_{this};
    bool active_{false};
    double phase_{0.0};
};

// Adds a soft rounded hover pill behind synced lyric lines to cue click-to-seek.
class LyricsLineDelegate final : public QStyledItemDelegate {
  public:
    explicit LyricsLineDelegate(const LyricsPanel* panel, QObject* parent = nullptr)
        : QStyledItemDelegate(parent), panel_(panel) {}

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        if (panel_ != nullptr && panel_->synced() &&
            option.state.testFlag(QStyle::State_MouseOver) &&
            !index.data().toString().trimmed().isEmpty()) {
            painter->save();
            painter->setRenderHint(QPainter::Antialiasing, true);
            auto hover = option.palette.color(QPalette::Highlight);
            hover.setAlphaF(0.12F);
            painter->setPen(Qt::NoPen);
            painter->setBrush(hover);
            painter->drawRoundedRect(QRectF{option.rect}.adjusted(2.0, 1.0, -2.0, -1.0), 6.0, 6.0);
            painter->restore();
        }
        QStyledItemDelegate::paint(painter, option, index);
    }

  private:
    const LyricsPanel* panel_{nullptr};
};

// The lines kept off the panel's edges, whatever a look's alignment: the
// margin is the list's own ground, as the lines are, with soft edge fades when
// scrolled on a solid ground.
class LyricsLines final : public QListWidget {
  public:
    explicit LyricsLines(QWidget* parent) : QListWidget(parent) {
        setBackgroundRole(QPalette::Base);
        setAutoFillBackground(true);
        setViewportMargins(14, 6, 14, 12);
        connect(verticalScrollBar(), &QScrollBar::valueChanged, this, [this] {
            if (edge_fade_) {
                viewport()->update();
            }
        });
    }
    void setEdgeFade(const bool enabled) {
        if (edge_fade_ != enabled) {
            edge_fade_ = enabled;
            viewport()->update();
        }
    }

  protected:
    void paintEvent(QPaintEvent* event) override {
        QListWidget::paintEvent(event);
        if (!edge_fade_ || count() == 0) {
            return;
        }
        const auto* bar = verticalScrollBar();
        if (bar == nullptr || bar->maximum() <= bar->minimum()) {
            return;
        }
        const auto ground = palette().color(QPalette::Base);
        auto clear = ground;
        clear.setAlpha(0);
        QPainter painter{viewport()};
        const int w = viewport()->width();
        const int h = viewport()->height();
        if (bar->value() > bar->minimum()) {
            const int fade = std::min(20, h / 4);
            QLinearGradient top{0.0, 0.0, 0.0, static_cast<double>(fade)};
            top.setColorAt(0.0, ground);
            top.setColorAt(1.0, clear);
            painter.fillRect(QRect{0, 0, w, fade}, top);
        }
        if (bar->value() < bar->maximum()) {
            const int fade = std::min(28, h / 4);
            QLinearGradient bottom{0.0, static_cast<double>(h - fade), 0.0, static_cast<double>(h)};
            bottom.setColorAt(0.0, clear);
            bottom.setColorAt(1.0, ground);
            painter.fillRect(QRect{0, h - fade, w, fade}, bottom);
        }
    }

  private:
    bool edge_fade_{true};
};

// Compact empty-state action button that matches the panel's current look
// (system ground in Page, translucent ink over Stage/Sleeve/Reading).
class LyricsActionButton final : public QPushButton {
  public:
    LyricsActionButton(const QString& text, const LyricsPanel* panel, QWidget* parent)
        : QPushButton(text, parent), panel_(panel) {
        setCursor(Qt::PointingHandCursor);
        setAttribute(Qt::WA_Hover, true);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setFixedHeight(30);
    }

  protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter{this};
        painter.setRenderHint(QPainter::Antialiasing, true);
        const auto& style = panel_->style();
        const bool own_ground = style.cover || style.background.isValid();
        const auto ink = own_ground ? style.sung : palette().color(QPalette::WindowText);
        auto fill = ink;
        if (isDown()) {
            fill.setAlphaF(own_ground ? 0.22F : 0.14F);
        } else if (underMouse()) {
            fill.setAlphaF(own_ground ? 0.14F : 0.08F);
        } else {
            fill.setAlphaF(own_ground ? 0.07F : 0.03F);
        }
        auto border = hasFocus() ? palette().color(QPalette::Highlight) : ink;
        border.setAlphaF(hasFocus() ? 0.85F : (own_ground ? 0.24F : 0.18F));
        const auto area = QRectF{rect()}.adjusted(0.5, 0.5, -0.5, -0.5);
        painter.setBrush(fill);
        painter.setPen(QPen{border, 1.0});
        painter.drawRoundedRect(area, 6.0, 6.0);
        painter.setPen(ink);
        painter.setFont(font());
        painter.drawText(rect().adjusted(10, 0, -10, 0), Qt::AlignCenter, text());
    }

  private:
    const LyricsPanel* panel_{nullptr};
};

// The cover small and soft: a few passes of a box blur over a thumbnail,
// drawn large it is a wash of the sleeve's colours.
[[nodiscard]] QImage blurred(const QImage& cover) {
    if (cover.isNull()) {
        return {};
    }
    auto image = cover.scaled(48, 48, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation)
                     .convertToFormat(QImage::Format_ARGB32);
    const int width = image.width();
    const int height = image.height();
    constexpr int radius = 3;
    auto pass = [&](const bool across) {
        const QImage source = image.copy();
        const int length = across ? width : height;
        const int lines = across ? height : width;
        for (int line = 0; line < lines; ++line) {
            for (int at = 0; at < length; ++at) {
                int r = 0;
                int g = 0;
                int b = 0;
                int n = 0;
                for (int k = std::max(0, at - radius); k <= std::min(length - 1, at + radius);
                     ++k) {
                    const QRgb pixel = across ? source.pixel(k, line) : source.pixel(line, k);
                    r += qRed(pixel);
                    g += qGreen(pixel);
                    b += qBlue(pixel);
                    ++n;
                }
                const auto value = qRgb(r / n, g / n, b / n);
                if (across) {
                    image.setPixel(at, line, value);
                } else {
                    image.setPixel(line, at, value);
                }
            }
        }
    };
    for (int round = 0; round < 3; ++round) {
        pass(true);
        pass(false);
    }
    return image;
}

} // namespace

LyricsPanel::LyricsPanel(QWidget* parent) : QWidget(parent) {
    setFocusPolicy(Qt::ClickFocus);
    auto* paste_shortcut = new QShortcut(QKeySequence::Paste, this);
    paste_shortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(paste_shortcut, &QShortcut::activated, this, [this] {
        if (track_available_) {
            emit pasteLyricsRequested();
        }
    });
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto* heading = new QHBoxLayout;
    heading->setContentsMargins(12, 10, 6, 8);
    auto* titles = new QVBoxLayout;
    titles->setSpacing(1);
    title_ = new QLabel(QStringLiteral("Lyrics"), this);
    auto font = title_->font();
    font.setWeight(QFont::DemiBold);
    font.setPointSizeF(font.pointSizeF() * 1.08);
    title_->setFont(font);
    titles->addWidget(title_);
    source_ = new QLabel(this);
    source_->setObjectName(QStringLiteral("lyrics-source"));
    source_->setForegroundRole(QPalette::PlaceholderText);
    titles->addWidget(source_);
    heading->addLayout(titles, 1);

    // Track actions: edit/save in tagger, paste from clipboard, search Google.
    actions_menu_ = new QMenu(this);
    actions_menu_->setObjectName(QStringLiteral("lyrics-actions-menu"));
    edit_tags_action_ = actions_menu_->addAction(QStringLiteral("Edit in tag editor\u2026"));
    edit_tags_action_->setObjectName(QStringLiteral("lyrics-action-edit-tags"));
    connect(edit_tags_action_, &QAction::triggered, this, &LyricsPanel::editInTaggerRequested);
    paste_action_ = actions_menu_->addAction(QStringLiteral("Paste lyrics"));
    paste_action_->setObjectName(QStringLiteral("lyrics-action-paste"));
    connect(paste_action_, &QAction::triggered, this, &LyricsPanel::pasteLyricsRequested);
    google_action_ = actions_menu_->addAction(QStringLiteral("Search on Google"));
    google_action_->setObjectName(QStringLiteral("lyrics-action-search-google"));
    connect(google_action_, &QAction::triggered, this, &LyricsPanel::searchGoogleRequested);

    actions_button_ = new QToolButton(this);
    actions_button_->setObjectName(QStringLiteral("lyrics-actions"));
    actions_button_->setAutoRaise(true);
    actions_button_->setIconSize(QSize{15, 15});
    actions_button_->setFixedSize(26, 26);
    actions_button_->setToolTip(QStringLiteral("Lyrics actions"));
    actions_button_->setAccessibleName(QStringLiteral("Lyrics actions"));
    actions_button_->setPopupMode(QToolButton::InstantPopup);
    actions_button_->setMenu(actions_menu_);
    actions_button_->setVisible(false);
    heading->addWidget(actions_button_, 0, Qt::AlignTop);

    // The looks, and the font and colours of the one chosen.
    look_ = readLyricsLook();
    look_settings_ = readLyricsLookSettings(look_);
    look_menu_ = new QMenu(this);
    look_menu_->setObjectName(QStringLiteral("lyrics-look-menu"));
    auto* looks = new QActionGroup(look_menu_);
    for (const auto look : all_lyrics_looks) {
        auto* action = look_menu_->addAction(lyricsLookName(look));
        action->setObjectName(QStringLiteral("lyrics-look-") + lyricsLookKey(look));
        action->setCheckable(true);
        action->setChecked(look == look_);
        looks->addAction(action);
        connect(action, &QAction::triggered, this, [this, look] { setLook(look); });
    }
    look_menu_->addSeparator();
    auto* adjust = look_menu_->addAction(QStringLiteral("Font and colours\u2026"));
    adjust->setObjectName(QStringLiteral("lyrics-look-adjust"));
    connect(adjust, &QAction::triggered, this, &LyricsPanel::openLookDialog);
    look_button_ = new QToolButton(this);
    look_button_->setObjectName(QStringLiteral("lyrics-look"));
    look_button_->setAutoRaise(true);
    look_button_->setIconSize(QSize{15, 15});
    look_button_->setFixedSize(26, 26);
    look_button_->setToolTip(QStringLiteral("Look"));
    look_button_->setAccessibleName(QStringLiteral("Lyrics look"));
    look_button_->setPopupMode(QToolButton::InstantPopup);
    look_button_->setMenu(look_menu_);
    heading->addWidget(look_button_, 0, Qt::AlignTop);
    layout->addLayout(heading);
    loading_bar_ = new LyricsLoadingBar(this);
    layout->addWidget(loading_bar_);

    lines_ = new LyricsLines(this);
    lines_->setObjectName(QStringLiteral("lyrics-lines"));
    lines_->setFrameShape(QFrame::NoFrame);
    lines_->setSelectionMode(QAbstractItemView::NoSelection);
    lines_->setFocusPolicy(Qt::NoFocus);
    lines_->setMouseTracking(true);
    lines_->setItemDelegate(new LyricsLineDelegate(this, lines_));
    lines_->setWordWrap(true);
    lines_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    lines_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    lines_->setSpacing(3);
    connect(lines_, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        const auto row = lines_->row(item);
        if (synced_ && row >= 0 && row < static_cast<int>(times_.size())) {
            emit seekRequested(times_[static_cast<std::size_t>(row)]);
        }
    });
    layout->addWidget(lines_, 1);

    // Empty state shown when a track is playing and no lyrics were found.
    no_lyrics_page_ = new QWidget(this);
    no_lyrics_page_->setObjectName(QStringLiteral("lyrics-no-lyrics"));
    no_lyrics_page_->setBackgroundRole(QPalette::Base);
    no_lyrics_page_->setAutoFillBackground(true);
    auto* empty_layout = new QVBoxLayout(no_lyrics_page_);
    empty_layout->setContentsMargins(20, 16, 20, 16);
    empty_layout->setSpacing(14);
    empty_layout->addStretch(2);
    no_lyrics_label_ = new QLabel(no_lyrics_page_);
    no_lyrics_label_->setObjectName(QStringLiteral("lyrics-no-lyrics-message"));
    no_lyrics_label_->setAlignment(Qt::AlignCenter);
    no_lyrics_label_->setWordWrap(true);
    empty_layout->addWidget(no_lyrics_label_);
    auto* button_column = new QWidget(no_lyrics_page_);
    button_column->setMaximumWidth(210);
    auto* buttons = new QVBoxLayout(button_column);
    buttons->setContentsMargins(0, 0, 0, 0);
    buttons->setSpacing(7);
    google_button_ =
        new LyricsActionButton(QStringLiteral("Search on Google"), this, button_column);
    google_button_->setObjectName(QStringLiteral("lyrics-search-google"));
    connect(google_button_, &QPushButton::clicked, this, &LyricsPanel::searchGoogleRequested);
    paste_button_ = new LyricsActionButton(QStringLiteral("Paste lyrics"), this, button_column);
    paste_button_->setObjectName(QStringLiteral("lyrics-paste"));
    connect(paste_button_, &QPushButton::clicked, this, &LyricsPanel::pasteLyricsRequested);
    edit_tags_button_ =
        new LyricsActionButton(QStringLiteral("Edit in tag editor\u2026"), this, button_column);
    edit_tags_button_->setObjectName(QStringLiteral("lyrics-edit-tags"));
    connect(edit_tags_button_, &QPushButton::clicked, this, &LyricsPanel::editInTaggerRequested);
    buttons->addWidget(google_button_);
    buttons->addWidget(paste_button_);
    buttons->addWidget(edit_tags_button_);
    empty_layout->addWidget(button_column, 0, Qt::AlignHCenter);
    empty_layout->addStretch(3);
    no_lyrics_page_->hide();
    layout->addWidget(no_lyrics_page_, 1);

    scroll_ = new QVariantAnimation(this);
    scroll_->setDuration(450);
    scroll_->setEasingCurve(QEasingCurve::InOutCubic);
    connect(scroll_, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
        lines_->verticalScrollBar()->setValue(value.toInt());
    });
    lines_->viewport()->installEventFilter(this);
    setTrackAvailable(false);
    showMessage(QStringLiteral("Nothing is playing"));
    restyle();
}

void LyricsPanel::showLyrics(const metadata::Lyrics& lyrics) {
    if (auto* bar = static_cast<LyricsLoadingBar*>(loading_bar_); bar != nullptr) {
        bar->setActive(false);
    }
    no_lyrics_page_->hide();
    lines_->show();
    scroll_->stop();
    lines_->clear();
    times_.clear();
    current_ = -1;
    synced_ = lyrics.synced;
    message_ = false;
    source_->setText(source_text(lyrics));
    const bool from_tag = lyrics.source.starts_with("tag:");
    edit_tags_action_->setText(from_tag ? QStringLiteral("Edit in tag editor\u2026")
                                        : QStringLiteral("Save to tags\u2026"));
    for (const auto& line : lyrics.lines) {
        // An empty synced line is a pause in the singing: kept, so the last
        // line sung stops being highlighted.
        new QListWidgetItem(QString::fromStdString(line.text), lines_);
        times_.push_back(line.time_ms.value_or(0));
    }
    restyleLines();
    lines_->scrollToTop();
    lines_->setCursor(synced_ ? Qt::PointingHandCursor : Qt::ArrowCursor);
    if (synced_ && reported_ms_) {
        setPosition(*reported_ms_, playing_);
    }
}

void LyricsPanel::showMessage(const QString& message) {
    if (auto* bar = static_cast<LyricsLoadingBar*>(loading_bar_); bar != nullptr) {
        bar->setActive(false);
    }
    no_lyrics_page_->hide();
    lines_->show();
    scroll_->stop();
    lines_->clear();
    times_.clear();
    current_ = -1;
    synced_ = false;
    message_ = true;
    source_->clear();
    edit_tags_action_->setText(QStringLiteral("Edit in tag editor\u2026"));
    auto* item = new QListWidgetItem(message, lines_);
    item->setTextAlignment(Qt::AlignCenter);
    item->setForeground(style_.messageColor());
    lines_->setCursor(Qt::ArrowCursor);
}

void LyricsPanel::showNoLyrics(const QString& message) {
    if (auto* bar = static_cast<LyricsLoadingBar*>(loading_bar_); bar != nullptr) {
        bar->setActive(false);
    }
    scroll_->stop();
    lines_->clear();
    times_.clear();
    current_ = -1;
    synced_ = false;
    message_ = true;
    source_->clear();
    edit_tags_action_->setText(QStringLiteral("Edit in tag editor\u2026"));
    no_lyrics_label_->setText(message);
    lines_->hide();
    no_lyrics_page_->show();
    restyleLines();
}

void LyricsPanel::showLoading(const QString& message) {
    showMessage(message);
    if (auto* bar = static_cast<LyricsLoadingBar*>(loading_bar_); bar != nullptr) {
        bar->setActive(true);
    }
}

void LyricsPanel::setTrackAvailable(const bool available) {
    track_available_ = available;
    actions_button_->setVisible(available);
    edit_tags_action_->setEnabled(available);
    paste_action_->setEnabled(available);
    google_action_->setEnabled(available);
}

void LyricsPanel::setPosition(const qint64 position_ms, const bool playing) {
    // Reports come twice a second and a moment late; the clock between them
    // is this one. A report moves it only when it is far off -- a seek made
    // elsewhere, a stall -- or when playing starts or stops.
    constexpr qint64 tolerance_ms = 400;
    const bool fresh = reported_ms_ != position_ms || playing_ != playing;
    const bool started_or_stopped = playing_ != playing;
    reported_ms_ = position_ms;
    if (fresh) {
        const auto predicted = position();
        playing_ = playing;
        if (seek_ms_) {
            // Until a report agrees with the seek, or a moment has passed,
            // the reports are from before it.
            const auto expected = *seek_ms_ + (playing ? seek_clock_.elapsed() : 0);
            if (std::llabs(position_ms - expected) <= 1'500) {
                seek_ms_.reset();
            } else if (seek_clock_.elapsed() < 2'000) {
                if (synced_) {
                    highlight(lineAt(position()));
                }
                return;
            } else {
                seek_ms_.reset();
            }
        }
        if (started_or_stopped || !anchor_clock_.isValid() ||
            std::llabs(position_ms - predicted) > tolerance_ms) {
            anchor_ms_ = position_ms;
            anchor_clock_.start();
        }
    }
    if (synced_) {
        highlight(lineAt(position()));
    }
}

void LyricsPanel::seekTo(const qint64 position_ms) {
    seek_ms_ = position_ms;
    seek_clock_.start();
    anchor_ms_ = position_ms;
    anchor_clock_.start();
    // Asked for here: the person wants to see it, not what they scrolled to.
    manual_scroll_.invalidate();
    if (synced_) {
        highlight(lineAt(position()));
    }
}

qint64 LyricsPanel::position() const {
    if (!anchor_clock_.isValid()) {
        return reported_ms_.value_or(0);
    }
    return anchor_ms_ + (playing_ ? anchor_clock_.elapsed() : 0);
}

int LyricsPanel::lineAt(const qint64 position_ms) const {
    // The last line begun by now.
    const auto after = std::upper_bound(times_.begin(), times_.end(), position_ms);
    return static_cast<int>(after - times_.begin()) - 1;
}

void LyricsPanel::highlight(const int line) {
    if (line == current_) {
        return;
    }
    current_ = line;
    restyleLines();
    follow(current_ < 0 ? 0 : current_);
}

void LyricsPanel::follow(const int line) {
    // Scrolled by hand a moment ago: the person is reading elsewhere.
    if (manual_scroll_.isValid() && manual_scroll_.elapsed() < 4'000) {
        return;
    }
    auto* item = lines_->item(line);
    if (item == nullptr) {
        return;
    }
    auto* bar = lines_->verticalScrollBar();
    const auto rect = lines_->visualItemRect(item);
    const auto target =
        std::clamp(bar->value() + rect.center().y() - lines_->viewport()->height() / 2,
                   bar->minimum(), bar->maximum());
    scroll_->stop();
    if (!isVisible() || std::abs(target - bar->value()) > lines_->viewport()->height() * 2 ||
        !QSettings{}.value(QStringLiteral("appearance/panel-animations"), true).toBool()) {
        // Far away -- a seek -- or not seen: there at once.
        bar->setValue(target);
        return;
    }
    scroll_->setStartValue(bar->value());
    scroll_->setEndValue(target);
    scroll_->start();
}

bool LyricsPanel::eventFilter(QObject* watched, QEvent* event) {
    if (watched == lines_->viewport() && event->type() == QEvent::Wheel) {
        scroll_->stop();
        manual_scroll_.start();
    }
    return QWidget::eventFilter(watched, event);
}

void LyricsPanel::changeEvent(QEvent* event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::FontChange) {
        restyle();
    }
}

void LyricsPanel::contextMenuEvent(QContextMenuEvent* event) {
    if (!track_available_) {
        look_menu_->popup(event->globalPos());
        event->accept();
        return;
    }
    auto* menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->addAction(edit_tags_action_);
    menu->addAction(paste_action_);
    menu->addAction(google_action_);
    menu->addSeparator();
    for (auto* action : look_menu_->actions()) {
        menu->addAction(action);
    }
    menu->popup(event->globalPos());
    event->accept();
}

void LyricsPanel::paintEvent(QPaintEvent* event) {
    QWidget::paintEvent(event);
    if (!style_.cover && !style_.background.isValid()) {
        return;
    }
    QPainter painter{this};
    if (style_.cover && !blurred_cover_.isNull()) {
        // The sleeve fills the panel, cropped to it, never stretched.
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        const QSizeF size = QSizeF{blurred_cover_.size()}.scaled(QSizeF{rect().size()},
                                                                 Qt::KeepAspectRatioByExpanding);
        const QRectF target{QPointF{(width() - size.width()) / 2, (height() - size.height()) / 2},
                            size};
        painter.drawImage(target, blurred_cover_);
        painter.fillRect(rect(), style_.background);
        return;
    }
    auto ground = style_.background;
    if (style_.cover) {
        // No cover: the veil alone, opaque.
        ground.setAlpha(255);
    }
    painter.fillRect(rect(), ground);
}

void LyricsPanel::setLook(const LyricsLook look) {
    look_ = look;
    writeLyricsLook(look);
    look_settings_ = readLyricsLookSettings(look);
    for (auto* action : look_menu_->actions()) {
        if (action->objectName() == QStringLiteral("lyrics-look-") + lyricsLookKey(look)) {
            action->setChecked(true);
        }
    }
    restyle();
}

void LyricsPanel::previewLookSettings(const LyricsLookSettings& settings) {
    look_settings_ = settings;
    restyle();
}

void LyricsPanel::setLookSettings(const LyricsLookSettings& settings) {
    writeLyricsLookSettings(look_, settings);
    previewLookSettings(settings);
}

void LyricsPanel::setCover(const QImage& cover) {
    if (cover.cacheKey() == cover_.cacheKey() && cover.isNull() == cover_.isNull()) {
        return;
    }
    cover_ = cover;
    blurred_cover_ = style_.cover ? blurred(cover_) : QImage{};
    update();
}

void LyricsPanel::openLookDialog() {
    auto* dialog = new LyricsLookDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->open();
}

void LyricsPanel::restyle() {
    style_ = lyricsStyle(look_, look_settings_, palette(), font());
    if (style_.cover && blurred_cover_.isNull()) {
        blurred_cover_ = blurred(cover_);
    }
    // Drawn on the panel's own ground when the look has one: the list lets
    // it through.
    const bool own_ground = style_.cover || style_.background.isValid();
    auto list_palette = palette();
    if (own_ground) {
        list_palette.setColor(QPalette::Base, Qt::transparent);
    }
    lines_->setPalette(list_palette);
    lines_->viewport()->setAutoFillBackground(!own_ground);
    lines_->setAutoFillBackground(!own_ground);
    static_cast<LyricsLines*>(lines_)->setEdgeFade(!own_ground);
    lines_->setSpacing(style_.spacing);
    no_lyrics_page_->setPalette(list_palette);
    no_lyrics_page_->setAutoFillBackground(!own_ground);
    auto heading = title_->palette();
    heading.setColor(QPalette::WindowText,
                     own_ground ? style_.sung : palette().color(QPalette::WindowText));
    title_->setPalette(heading);
    auto source = source_->palette();
    source.setColor(QPalette::WindowText, own_ground ? style_.messageColor()
                                                     : palette().color(QPalette::PlaceholderText));
    source_->setPalette(source);
    source_->setForegroundRole(QPalette::WindowText);
    // Match the thin monochrome Lucide dock icons above this header.
    auto icon_palette = palette();
    icon_palette.setColor(QPalette::WindowText, own_ground
                                                    ? style_.messageColor()
                                                    : palette().color(QPalette::PlaceholderText));
    const auto edit_icon = svgIcon(QStringLiteral(":/melody/panels/pencil.svg"), icon_palette);
    if (!edit_icon.isNull()) {
        actions_button_->setIcon(edit_icon);
        actions_button_->setText({});
    } else {
        actions_button_->setText(QStringLiteral("Edit"));
    }
    const auto look_icon = svgIcon(QStringLiteral(":/melody/panels/sliders.svg"), icon_palette);
    if (!look_icon.isNull()) {
        look_button_->setIcon(look_icon);
        look_button_->setText({});
    } else {
        look_button_->setText(QStringLiteral("Look"));
    }
    restyleLines();
    update();
}

void LyricsPanel::restyleLines() {
    auto empty_palette = no_lyrics_label_->palette();
    empty_palette.setColor(QPalette::WindowText, style_.messageColor());
    no_lyrics_label_->setPalette(empty_palette);
    no_lyrics_label_->setForegroundRole(QPalette::WindowText);
    no_lyrics_label_->setFont(style_.line_font);
    google_button_->update();
    paste_button_->update();
    edit_tags_button_->update();
    if (message_) {
        if (auto* item = lines_->item(0)) {
            item->setForeground(style_.messageColor());
            item->setFont(style_.line_font);
        }
        lines_->doItemsLayout();
        return;
    }
    for (int row = 0; row < lines_->count(); ++row) {
        auto* item = lines_->item(row);
        const bool sung = synced_ && row == current_;
        item->setTextAlignment(style_.alignment | Qt::AlignVCenter);
        item->setFont(sung ? style_.sung_font : style_.line_font);
        if (!synced_) {
            item->setForeground(style_.plainColor());
        } else if (current_ < 0) {
            // Not begun: every line waits alike.
            item->setForeground(style_.lineColor(1));
        } else {
            item->setForeground(style_.lineColor(row - current_));
        }
    }
    lines_->doItemsLayout();
}

} // namespace trackknife::bench
