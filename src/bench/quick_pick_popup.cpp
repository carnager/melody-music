// SPDX-License-Identifier: GPL-3.0-only

#include "bench/quick_pick_popup.hpp"
#include "bench/dialog_helpers.hpp"
#include "uicommon/colour_mix.hpp"

#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QScreen>
#include <QStyledItemDelegate>
#include <QVBoxLayout>

#include <algorithm>

namespace trackknife::bench {
namespace {

constexpr int name_role = Qt::UserRole + 1;
constexpr int details_role = Qt::UserRole + 2;

// Compact subtle pill showing which library/engine is being searched.
class ScopeBadge final : public QLabel {
  public:
    ScopeBadge(const QString& text, QWidget* parent) : QLabel(text, parent) {
        setTextFormat(Qt::PlainText);
        setForegroundRole(QPalette::PlaceholderText);
        setContentsMargins(8, 2, 8, 2);
        auto f = font();
        f.setPointSizeF(std::max(7.5, f.pointSizeF() - 1.0));
        f.setWeight(QFont::Medium);
        setFont(f);
    }

  protected:
    void paintEvent(QPaintEvent* event) override {
        QPainter painter{this};
        painter.setRenderHint(QPainter::Antialiasing);
        const auto window = palette().color(QPalette::Window);
        const auto ink = palette().color(QPalette::WindowText);
        const QRectF area = QRectF{rect()}.adjusted(0.5, 0.5, -0.5, -0.5);
        painter.setPen(QPen{ui::mix(window, ink, 0.14), 1.0});
        painter.setBrush(ui::mix(window, ink, 0.055));
        painter.drawRoundedRect(area, area.height() / 2.0, area.height() / 2.0);
        QLabel::paintEvent(event);
    }
};

// One line per album: its title, then quieter who, when and how long.
class AlbumRowDelegate final : public QStyledItemDelegate {
  public:
    using QStyledItemDelegate::QStyledItemDelegate;

    [[nodiscard]] QSize sizeHint(const QStyleOptionViewItem& option,
                                 const QModelIndex& index) const override {
        auto size = QStyledItemDelegate::sizeHint(option, index);
        size.setHeight(std::max(30, option.fontMetrics.height() + 12));
        return size;
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        const auto& palette = option.palette;
        const auto base = palette.color(QPalette::Base);
        const auto ink = palette.color(QPalette::Text);
        const auto accent = palette.color(QPalette::Highlight);
        painter->save();
        if (option.state.testFlag(QStyle::State_Selected)) {
            painter->fillRect(option.rect, ui::mix(base, accent, 0.24));
            painter->fillRect(
                QRect{option.rect.left(), option.rect.top() + 4, 3, option.rect.height() - 8},
                accent);
        } else if (option.state.testFlag(QStyle::State_MouseOver)) {
            painter->fillRect(option.rect, ui::mix(base, ink, 0.06));
        }
        const auto area = option.rect.adjusted(12, 0, -12, 0);
        const auto album = index.data(name_role).toString(); // the album or the title
        const auto details = index.data(details_role).toString();
        auto album_font = option.font;
        album_font.setWeight(QFont::DemiBold);
        const QFontMetrics album_metrics{album_font};
        const auto shown = album_metrics.elidedText(album, Qt::ElideRight, area.width() * 3 / 5);
        painter->setFont(album_font);
        painter->setPen(palette.color(QPalette::Text));
        painter->drawText(area, Qt::AlignLeft | Qt::AlignVCenter, shown);
        const auto used = album_metrics.horizontalAdvance(shown) + 10;
        painter->setFont(option.font);
        painter->setPen(palette.color(QPalette::PlaceholderText));
        painter->drawText(area.adjusted(used, 0, 0, 0), Qt::AlignLeft | Qt::AlignVCenter,
                          option.fontMetrics.elidedText(details, Qt::ElideRight,
                                                        std::max(0, area.width() - used)));
        painter->restore();
    }
};

} // namespace

QuickPickPopup::QuickPickPopup(const QuickPickKind kind,
                               std::shared_ptr<engine::Catalogue> catalogue, const QString& scope,
                               QWidget* parent, const bool alone)
    : QFrame(parent, alone ? Qt::Window | Qt::FramelessWindowHint : Qt::Popup),
      session_(new QuickPickSession(kind, std::move(catalogue), scope, this)), alone_(alone) {
    const bool albums = kind == QuickPickKind::album;
    setObjectName(albums ? QStringLiteral("bench-quick-album")
                         : QStringLiteral("bench-quick-track"));
    setAttribute(Qt::WA_DeleteOnClose);
    setFrameShape(QFrame::StyledPanel);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(10, 10, 10, 8);
    layout->setSpacing(8);

    auto* row = new QHBoxLayout;
    input_ = new QLineEdit(this);
    input_->setObjectName(QStringLiteral("bench-quick-album-input"));
    input_->setPlaceholderText(session_->placeholder());
    input_->setClearButtonEnabled(true);
    input_->installEventFilter(this);
    auto input_font = input_->font();
    input_font.setPointSizeF(input_font.pointSizeF() * 1.1);
    input_->setFont(input_font);
    row->addWidget(input_, 1);
    // Which library is searched, so a remote tab's albums are not expected
    // from this computer's.
    auto* where = new ScopeBadge(scope, this);
    where->setObjectName(QStringLiteral("bench-quick-album-scope"));
    row->addWidget(where, 0, Qt::AlignVCenter);
    layout->addLayout(row);
    layout->addWidget(makeHairlineRule(this));

    results_ = new QListWidget(this);
    results_->setObjectName(QStringLiteral("bench-quick-album-results"));
    results_->setFrameShape(QFrame::NoFrame);
    results_->setMouseTracking(true);
    results_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    results_->setItemDelegate(new AlbumRowDelegate(results_));
    results_->setUniformItemSizes(true);
    results_->setFocusPolicy(Qt::NoFocus);
    results_->setSelectionMode(QAbstractItemView::SingleSelection);
    connect(results_, &QListWidget::itemActivated, this,
            [this] { session_->choose(results_->currentRow(), LocalLibraryAction::append); });
    layout->addWidget(results_, 1);
    layout->addWidget(makeHairlineRule(this));

    status_ = new QLabel(session_->status(), this);
    status_->setObjectName(QStringLiteral("bench-quick-album-status"));
    status_->setForegroundRole(QPalette::PlaceholderText);
    layout->addWidget(status_);
    auto* keys = new QLabel(QuickPickSession::keysText(!alone), this);
    keys->setObjectName(QStringLiteral("bench-quick-album-keys"));
    keys->setForegroundRole(QPalette::PlaceholderText);
    keys->setWordWrap(true);
    auto small = keys->font();
    small.setPointSizeF(small.pointSizeF() * 0.88);
    keys->setFont(small);
    status_->setFont(small);
    layout->addWidget(keys);

    connect(input_, &QLineEdit::textChanged, session_, &QuickPickSession::setText);
    connect(session_, &QuickPickSession::changed, this, &QuickPickPopup::showResults);
    connect(session_, &QuickPickSession::chosen, this,
            [this](std::vector<persistence::LibraryEntry> picked, LocalLibraryAction action) {
                emit chosen(std::move(picked), action);
                // Alone, it stays until the choice is queued: what fails is
                // said here.
                if (!alone_) {
                    close();
                }
            });
    if (alone) {
        setWindowTitle(albums ? tr("Quick album") : tr("Quick track"));
    }
}

QuickPickPopup::~QuickPickPopup() = default;

void QuickPickPopup::popUp(const QWidget* over) {
    // Centred on the window, not on the part asked for: the track area sits
    // beside the side panels, and centring on it put the popup off the
    // window's middle. Its own width as laid out, which a minimum can widen.
    const auto* window = over->window();
    resize(std::min(640, std::max(420, window->width() - 80)), 420);
    const auto top_left = window->mapToGlobal(QPoint{(window->width() - width()) / 2, 90});
    move(top_left);
    show();
    input_->setFocus(Qt::PopupFocusReason);
    session_->search();
}

void QuickPickPopup::showAlone() {
    resize(640, 420);
    if (const auto* screen = QGuiApplication::primaryScreen()) {
        const auto area = screen->availableGeometry();
        move(area.x() + (area.width() - width()) / 2, area.y() + (area.height() - height()) / 3);
    }
    show();
    raise();
    activateWindow();
    input_->setFocus(Qt::ActiveWindowFocusReason);
    session_->search();
}

void QuickPickPopup::say(const QString& text) { status_->setText(text); }

void QuickPickPopup::changeEvent(QEvent* event) {
    QFrame::changeEvent(event);
    if (!alone_ || event->type() != QEvent::ActivationChange) {
        return;
    }
    // Like a launcher: clicking elsewhere is leaving.
    if (isActiveWindow()) {
        focused_ = true;
    } else if (focused_) {
        close();
    }
}

void QuickPickPopup::showResults() {
    status_->setText(session_->status());
    const auto& rows = session_->rows();
    // The same rows: the current one stays.
    bool same = results_->count() == static_cast<int>(rows.size());
    for (int row = 0; same && row < results_->count(); ++row) {
        same = results_->item(row)->data(name_role).toString() ==
                   rows[static_cast<std::size_t>(row)].name &&
               results_->item(row)->data(details_role).toString() ==
                   rows[static_cast<std::size_t>(row)].details;
    }
    if (same) {
        return;
    }
    results_->clear();
    for (const auto& found : rows) {
        auto* item = new QListWidgetItem(results_);
        item->setData(name_role, found.name);
        item->setData(details_role, found.details);
        item->setText(found.name + QStringLiteral(" — ") + found.details);
    }
    if (!rows.empty()) {
        results_->setCurrentRow(0);
    }
}

bool QuickPickPopup::eventFilter(QObject* watched, QEvent* event) {
    if (watched != input_ || event->type() != QEvent::KeyPress) {
        return QFrame::eventFilter(watched, event);
    }
    const auto* key = static_cast<QKeyEvent*>(event);
    const auto move = [this](const int by) {
        if (results_->count() == 0) {
            return true;
        }
        results_->setCurrentRow(std::clamp(results_->currentRow() + by, 0, results_->count() - 1));
        return true;
    };
    switch (key->key()) {
    case Qt::Key_Down:
        return move(1);
    case Qt::Key_Up:
        return move(-1);
    case Qt::Key_PageDown:
        return move(8);
    case Qt::Key_PageUp:
        return move(-8);
    case Qt::Key_Escape:
        close();
        return true;
    case Qt::Key_Return:
    case Qt::Key_Enter:
        // Alone there are no tabs for Alt+Enter to open one in.
        if (alone_ &&
            QuickPickSession::actionFor(key->modifiers()) == LocalLibraryAction::new_list) {
            return true;
        }
        session_->choose(results_->currentRow(), QuickPickSession::actionFor(key->modifiers()));
        return true;
    default:
        return QFrame::eventFilter(watched, event);
    }
}

} // namespace trackknife::bench
