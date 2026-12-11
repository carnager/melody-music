// SPDX-License-Identifier: GPL-3.0-only

#include "settings_dialog.hpp"
#include "bench/desktop_notifier.hpp"
#include "bench/dialog_helpers.hpp"
#include "bench/output_icons.hpp"
#include "bench/plugin_settings_dialog.hpp"
#include "bench/shortcut_settings.hpp"
#include "bench/two_line_delegate.hpp"
#include "trackknife/audio/local_audition.hpp"
#include "trackknife/audio/local_playback.hpp"
#include "trackknife/discovery/mdns.hpp"
#include "uicommon/colour_mix.hpp"
#include "workspace/color_scheme.hpp"
#include "workspace/interface_scale.hpp"
#include "workspace/plugins.hpp"

#include <QAbstractButton>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPainter>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollArea>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStyledItemDelegate>
#include <QSysInfo>
#include <QTabWidget>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <cstdint>
#include <utility>

namespace trackknife::bench {
namespace {

// An engine row's address: "local" for this computer's.
constexpr int engine_address_role = Qt::UserRole + 2;

// A round colour swatch for the Accent override row in Appearance.
class AccentSwatch final : public QAbstractButton {
  public:
    AccentSwatch(const QColor& color, const QString& label, QWidget* parent)
        : QAbstractButton(parent), color_(color) {
        setCheckable(true);
        setFixedSize(24, 24);
        setToolTip(label);
        setAccessibleName(label);
        setCursor(Qt::PointingHandCursor);
    }
    [[nodiscard]] const QColor& color() const { return color_; }

  protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter{this};
        painter.setRenderHint(QPainter::Antialiasing, true);
        const QRectF bounds{rect()};
        if (isChecked()) {
            painter.setPen(QPen{palette().color(QPalette::WindowText), 2.0});
            painter.setBrush(Qt::NoBrush);
            painter.drawEllipse(bounds.adjusted(1.5, 1.5, -1.5, -1.5));
        }
        const auto inset = isChecked() ? 4.5 : 3.0;
        const auto edge = ui::mix(color_, palette().color(QPalette::WindowText), 0.22);
        painter.setPen(QPen{edge, 1.0});
        painter.setBrush(color_);
        painter.drawEllipse(bounds.adjusted(inset, inset, -inset, -inset));
    }

  private:
    QColor color_;
};

[[nodiscard]] QIcon swatchIcon(const QColor& color, const QPalette& palette) {
    QPixmap pixmap{14, 14};
    pixmap.fill(Qt::transparent);
    QPainter painter{&pixmap};
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(QPen{ui::mix(color, palette.color(QPalette::WindowText), 0.25), 1.0});
    painter.setBrush(color);
    painter.drawEllipse(QRectF{1.5, 1.5, 11.0, 11.0});
    painter.end();
    return QIcon{pixmap};
}

class SettingsPageDelegate final : public QStyledItemDelegate {
  public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        auto cell = option;
        initStyleOption(&cell, index);
        const auto base = cell.palette.color(QPalette::Base);
        const auto accent = cell.palette.color(QPalette::Highlight);
        cell.palette.setColor(QPalette::Highlight, ui::mix(base, accent, 0.125));
        cell.palette.setColor(QPalette::HighlightedText, cell.palette.color(QPalette::Text));
        const bool selected = option.state.testFlag(QStyle::State_Selected);
        painter->save();
        painter->fillRect(option.rect, selected ? cell.palette.color(QPalette::Highlight) : base);
        auto font = cell.font;
        font.setBold(selected);
        painter->setFont(font);
        painter->setPen(cell.palette.color(QPalette::Text));
        painter->drawText(option.rect.adjusted(12, 0, -8, 0), Qt::AlignVCenter | Qt::AlignLeft,
                          cell.text);
        if (selected) {
            painter->fillRect(
                QRect(option.rect.left(), option.rect.top() + 5, 3, option.rect.height() - 10),
                accent);
        }
        painter->restore();
    }
    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        auto size = QStyledItemDelegate::sizeHint(option, index);
        size.rheight() += 12;
        return size;
    }
};

// A sleek pill switch matching PluginPanelView's toggle switches.
class PluginToggleSwitch final : public QAbstractButton {
  public:
    explicit PluginToggleSwitch(QWidget* parent) : QAbstractButton(parent) {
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
        const auto radius = track.height() / 2.0;
        const auto off =
            ui::mix(colours.color(QPalette::Window), colours.color(QPalette::WindowText), 0.26);
        auto fill = isChecked() ? colours.color(QPalette::Highlight) : off;
        if (underMouse() && isEnabled()) {
            fill = fill.lighter(108);
        }
        if (!isEnabled()) {
            fill.setAlphaF(0.45F);
        }
        painter.setPen(Qt::NoPen);
        painter.setBrush(fill);
        painter.drawRoundedRect(track, radius, radius);
        const auto knob = track.height() - 4.0;
        const auto x = isChecked() ? track.right() - 2.0 - knob : track.left() + 2.0;
        painter.setBrush(Qt::white);
        painter.drawEllipse(QRectF{x, track.top() + 2.0, knob, knob});
        if (hasFocus()) {
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen{colours.color(QPalette::Highlight), 1.5});
            painter.drawRoundedRect(track.adjusted(-1, -1, 1, 1), radius + 1.0, radius + 1.0);
        }
    }
};

// Palette-reactive SVG icon label for plugin cards.
class PluginIconLabel final : public QLabel {
  public:
    PluginIconLabel(QString svg_path, const int extent, QWidget* parent)
        : QLabel(parent), svg_path_(std::move(svg_path)), extent_(extent) {
        setFixedSize(extent_, extent_);
        setAlignment(Qt::AlignCenter);
        refresh();
    }

  protected:
    void changeEvent(QEvent* event) override {
        QLabel::changeEvent(event);
        if (event->type() == QEvent::PaletteChange ||
            event->type() == QEvent::ApplicationPaletteChange) {
            refresh();
        }
    }

  private:
    void refresh() {
        if (!svg_path_.isEmpty()) {
            setPixmap(svgIcon(svg_path_, palette()).pixmap(extent_, extent_));
        }
    }

    QString svg_path_;
    int extent_{18};
};

// Compact rounded capability pill on a plugin card ("Panel", "Lyrics", ...).
class CapabilityBadge final : public QWidget {
  public:
    CapabilityBadge(QString label, QWidget* parent) : QWidget(parent), text_(std::move(label)) {
        auto f = font();
        f.setPointSizeF(std::max(7.0, f.pointSizeF() - 1.5));
        f.setWeight(QFont::Medium);
        setFont(f);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    }
    [[nodiscard]] QSize sizeHint() const override {
        const auto fm = fontMetrics();
        return {fm.horizontalAdvance(text_) + 14, fm.height() + 5};
    }

  protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter{this};
        painter.setRenderHint(QPainter::Antialiasing);
        const auto window = palette().color(QPalette::Window);
        const auto text = palette().color(QPalette::WindowText);
        const QRectF area = QRectF{rect()}.adjusted(0.5, 0.5, -0.5, -0.5);
        painter.setPen(QPen{ui::mix(window, text, 0.14), 1.0});
        painter.setBrush(ui::mix(window, text, 0.055));
        painter.drawRoundedRect(area, area.height() / 2.0, area.height() / 2.0);
        painter.setPen(palette().color(QPalette::PlaceholderText));
        painter.drawText(rect(), Qt::AlignCenter, text_);
    }

  private:
    QString text_;
};

// Rounded card for a plugin in Settings › Plugins; subtly tinted when enabled.
class PluginCard final : public QWidget {
  public:
    PluginCard(const bool active, const bool broken, QWidget* parent)
        : QWidget(parent), active_(active), broken_(broken) {}

    void setActive(const bool active) {
        if (active_ != active) {
            active_ = active;
            update();
        }
    }

  protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter{this};
        painter.setRenderHint(QPainter::Antialiasing);
        const auto window = palette().color(QPalette::Window);
        const auto text = palette().color(QPalette::WindowText);
        const auto accent = palette().color(QPalette::Highlight);
        QColor fill = ui::mix(window, text, 0.03);
        QColor border = ui::mix(window, text, 0.12);
        if (broken_) {
            const auto err = ColorSchemes::instance().semantic().error;
            border = ui::mix(window, err, 0.55);
            fill = ui::mix(window, err, 0.06);
        } else if (active_) {
            fill = ui::mix(window, accent, 0.065);
            border = ui::mix(window, accent, 0.30);
        }
        painter.setPen(QPen{border, 1.0});
        painter.setBrush(fill);
        painter.drawRoundedRect(QRectF{rect()}.adjusted(0.5, 0.5, -0.5, -0.5), 8.0, 8.0);
    }

  private:
    bool active_{false};
    bool broken_{false};
};

} // namespace

SettingsDialog::~SettingsDialog() = default;

SettingsDialog::SettingsDialog(QWidget* parent, OutputProfileStore profile_store,
                               std::function<QWidget*(QWidget*)> library_folders,
                               std::function<QWidget*(QWidget*)> scrobbling,
                               QList<QAction*> shortcuts,
                               std::function<QWidget*(QWidget*)> undo_locations,
                               std::function<QWidget*(QWidget*)> playlist_folders,
                               std::function<QWidget*(QWidget*)> library_watch,
                               std::function<QWidget*(QWidget*)> output_names)
    : QDialog(parent) {
    setWindowTitle(QStringLiteral("Settings"));
    setObjectName(QStringLiteral("bench-settings-dialog"));
    setAttribute(Qt::WA_DeleteOnClose);
    resize(940, 640);
    // Its size, as it was last left.
    static constexpr auto geometry_key = "workspace/settings-dialog-geometry";
    if (const auto geometry = QSettings{}.value(QString::fromLatin1(geometry_key)).toByteArray();
        !geometry.isEmpty()) {
        static_cast<void>(restoreGeometry(geometry));
    }
    connect(this, &QDialog::finished, this,
            [this] { QSettings{}.setValue(QString::fromLatin1(geometry_key), saveGeometry()); });

    session_ = new SettingsSession(this);
    auto* root = new QVBoxLayout(this);
    auto* body = new QHBoxLayout;
    pages_ = new QListWidget(this);
    pages_->setObjectName(QStringLiteral("bench-settings-pages"));
    pages_->setFixedWidth(164);
    pages_->setItemDelegate(new SettingsPageDelegate(pages_));
    pages_->setFrameShape(QFrame::NoFrame);
    stack_ = new QStackedWidget(this);
    stack_->setObjectName(QStringLiteral("bench-settings-stack"));
    body->addWidget(pages_);
    body->addWidget(stack_, 1);
    root->addLayout(body, 1);
    const auto add_page = [this](const QString& title, QWidget* page) {
        pages_->addItem(title);
        for (auto* form : page->findChildren<QFormLayout*>()) {
            if (form->rowWrapPolicy() != QFormLayout::WrapAllRows)
                form->setRowWrapPolicy(QFormLayout::WrapLongRows);
            form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
            // Fields as wide as what goes in them, not the whole page: a
            // number or a choice stays short, text gets room for a path.
            for (int row = 0; row < form->rowCount(); ++row) {
                auto* item = form->itemAt(row, QFormLayout::FieldRole);
                auto* field = item != nullptr ? item->widget() : nullptr;
                if (field == nullptr) {
                    continue;
                }
                if (qobject_cast<QAbstractSpinBox*>(field) != nullptr ||
                    qobject_cast<QComboBox*>(field) != nullptr) {
                    field->setMaximumWidth(260);
                } else if (qobject_cast<QLineEdit*>(field) != nullptr ||
                           qobject_cast<QKeySequenceEdit*>(field) != nullptr) {
                    field->setMaximumWidth(460);
                }
            }
        }
        // The page says what it is at its top.
        auto* framed = new QWidget(stack_);
        auto* framed_layout = new QVBoxLayout(framed);
        framed_layout->setContentsMargins(12, 8, 12, 8);
        framed_layout->setSpacing(10);
        auto* heading = new QLabel(title, framed);
        heading->setObjectName(QStringLiteral("bench-settings-page-title"));
        auto heading_font = heading->font();
        heading_font.setPointSizeF(heading_font.pointSizeF() * 1.3);
        heading_font.setWeight(QFont::DemiBold);
        heading->setFont(heading_font);
        framed_layout->addWidget(heading);
        framed_layout->addWidget(page, 1);
        auto* scroll = new QScrollArea(stack_);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidget(framed);
        stack_->addWidget(scroll);
    };
    connect(pages_, &QListWidget::currentRowChanged, stack_, &QStackedWidget::setCurrentIndex);

    // --- General -----------------------------------------------------------
    auto* general = new QWidget(this);
    auto* general_layout = new QVBoxLayout(general);
    general_layout->setContentsMargins(0, 0, 0, 0);
    general_layout->setSpacing(12);

    auto* appearance_card = new SectionCard(QStringLiteral("Appearance"), general);
    auto* appearance_form = new QFormLayout;
    appearance_form->setVerticalSpacing(10);
    // The system's colours, a shipped theme, or a user theme JSON file.
    color_scheme_ = new QComboBox(appearance_card);
    color_scheme_->setObjectName(QStringLiteral("bench-settings-color-scheme"));
    color_scheme_->setToolTip(
        QStringLiteral("The system's colours, Light or Dark, or any theme JSON file in your "
                       "themes folder (docs/themes.md). As the system uses Dark where the "
                       "desktop is dark but gives Qt no dark colours."));
    bind(color_scheme_, SettingsSession::colorSchemes(), color_scheme_key);
    auto* theme_row = new QWidget(appearance_card);
    auto* theme_row_layout = new QHBoxLayout(theme_row);
    theme_row_layout->setContentsMargins(0, 0, 0, 0);
    theme_row_layout->setSpacing(8);
    theme_row_layout->addWidget(color_scheme_);
    const auto themes_home = userThemesFolder();
    auto* open_themes = new QPushButton(QStringLiteral("Open themes folder"), theme_row);
    open_themes->setObjectName(QStringLiteral("bench-settings-open-themes"));
    open_themes->setAutoDefault(false);
    open_themes->setToolTip(themes_home);
    connect(open_themes, &QPushButton::clicked, this, [themes_home] {
        QDir{}.mkpath(themes_home);
        QDesktopServices::openUrl(QUrl::fromLocalFile(themes_home));
    });
    theme_row_layout->addWidget(open_themes);
    theme_row_layout->addStretch(1);
    appearance_form->addRow(QStringLiteral("Colours:"), theme_row);
    QStringList theme_problems;
    for (const auto& found : discoverThemes()) {
        if (!found.problem.isEmpty()) {
            theme_problems.push_back(QStringLiteral("%1.json: %2").arg(found.id, found.problem));
        }
    }
    if (!theme_problems.isEmpty()) {
        auto* warning = new QLabel(
            QStringLiteral("Skipped themes: %1").arg(theme_problems.join(QStringLiteral("; "))),
            appearance_card);
        warning->setObjectName(QStringLiteral("bench-settings-theme-problems"));
        warning->setWordWrap(true);
        auto pal = warning->palette();
        pal.setColor(QPalette::WindowText, ColorSchemes::instance().semantic().warning);
        warning->setPalette(pal);
        appearance_form->addRow(QString{}, warning);
    }
    // Optional accent override on top of any theme ("Dark + pick your accent").
    auto* accent_row = new QWidget(appearance_card);
    auto* accent_layout = new QHBoxLayout(accent_row);
    accent_layout->setContentsMargins(0, 0, 0, 0);
    accent_layout->setSpacing(6);
    struct AccentPreset {
        const char* label;
        const char* hex;
    };
    static constexpr AccentPreset accent_presets[] = {
        {"Blue", "#3a8ee6"},  {"Indigo", "#7c6ef0"},  {"Rose", "#e05a7a"}, {"Coral", "#e0644a"},
        {"Amber", "#e69138"}, {"Emerald", "#3ab77a"}, {"Teal", "#2ba6a4"},
    };
    auto swatches = std::make_shared<std::vector<AccentSwatch*>>();
    for (const auto& preset : accent_presets) {
        const QColor color{QLatin1String(preset.hex)};
        auto* swatch = new AccentSwatch(color, QLatin1String(preset.label), accent_row);
        swatch->setObjectName(QStringLiteral("bench-settings-accent-%1")
                                  .arg(QString::fromLatin1(preset.label).toLower()));
        connect(swatch, &QAbstractButton::clicked, this, [this, hex = color.name()] {
            session_->setValue(QLatin1String(accent_override_key), hex);
        });
        accent_layout->addWidget(swatch);
        swatches->push_back(swatch);
    }
    auto* custom_accent = new QPushButton(QStringLiteral("Custom…"), accent_row);
    custom_accent->setObjectName(QStringLiteral("bench-settings-accent-custom"));
    custom_accent->setAutoDefault(false);
    connect(custom_accent, &QPushButton::clicked, this, [this] {
        const auto current_hex = session_->value(QLatin1String(accent_override_key)).toString();
        const QColor initial = QColor::isValidColorName(current_hex)
                                   ? QColor{current_hex}
                                   : palette().color(QPalette::Highlight);
        const auto chosen =
            QColorDialog::getColor(initial, this, QStringLiteral("Choose accent colour"));
        if (chosen.isValid()) {
            session_->setValue(QLatin1String(accent_override_key), chosen.name());
        }
    });
    accent_layout->addWidget(custom_accent);
    auto* reset_accent = new QPushButton(QStringLiteral("Theme default"), accent_row);
    reset_accent->setObjectName(QStringLiteral("bench-settings-accent-reset"));
    reset_accent->setAutoDefault(false);
    reset_accent->setToolTip(QStringLiteral("Use the active theme's own accent colour"));
    connect(reset_accent, &QPushButton::clicked, this,
            [this] { session_->setValue(QLatin1String(accent_override_key), QString{}); });
    accent_layout->addWidget(reset_accent);
    accent_layout->addStretch(1);
    syncs_.emplace_back([this, swatches, custom_accent, reset_accent] {
        const auto hex = session_->value(QLatin1String(accent_override_key)).toString().trimmed();
        const QColor chosen = QColor::isValidColorName(hex) ? QColor{hex} : QColor{};
        bool matched_preset = false;
        for (auto* swatch : *swatches) {
            const bool active = chosen.isValid() && swatch->color().name().compare(
                                                        chosen.name(), Qt::CaseInsensitive) == 0;
            const QSignalBlocker block{swatch};
            swatch->setChecked(active);
            matched_preset = matched_preset || active;
        }
        if (chosen.isValid() && !matched_preset) {
            custom_accent->setIcon(swatchIcon(chosen, custom_accent->palette()));
            custom_accent->setText(chosen.name());
        } else {
            custom_accent->setIcon({});
            custom_accent->setText(QStringLiteral("Custom…"));
        }
        reset_accent->setEnabled(chosen.isValid());
    });
    appearance_form->addRow(QStringLiteral("Accent:"), accent_row);
    // Larger or smaller than the desktop's own scaling.
    auto* interface_scale = new QComboBox(appearance_card);
    interface_scale->setObjectName(QStringLiteral("bench-settings-interface-scale"));
    interface_scale->setMaximumWidth(240);
    interface_scale->setToolTip(
        QStringLiteral("How large Melody draws itself, on top of the scaling your desktop "
                       "already applies (a Retina or 5K display's, a 125% Linux desktop's). "
                       "Takes effect when Melody starts again."));
    bind(interface_scale, SettingsSession::interfaceScales(), interface_scale_key);
    auto* interface_scale_row = new QWidget(appearance_card);
    auto* interface_scale_layout = new QHBoxLayout(interface_scale_row);
    interface_scale_layout->setContentsMargins(0, 0, 0, 0);
    interface_scale_layout->setSpacing(8);
    interface_scale_layout->addWidget(interface_scale);
    auto* restart_note = new QLabel(QStringLiteral("after a restart"), interface_scale_row);
    restart_note->setForegroundRole(QPalette::PlaceholderText);
    interface_scale_layout->addWidget(restart_note);
    interface_scale_layout->addStretch(1);
    appearance_form->addRow(QStringLiteral("Interface size:"), interface_scale_row);
    panel_animations_ =
        new QCheckBox(QStringLiteral("Animate panel opening and closing"), appearance_card);
    panel_animations_->setObjectName(QStringLiteral("bench-settings-panel-animations"));
    bind(panel_animations_, "appearance/panel-animations");
    appearance_form->addRow(QString{}, panel_animations_);
    // An artist's initials in the library on a tile of the name's colour, as
    // an album without a cover is drawn; off, a quiet grey one.
    auto* coloured_initials = new QCheckBox(
        QStringLiteral("Colour the artists' initials in the library"), appearance_card);
    coloured_initials->setObjectName(QStringLiteral("bench-settings-coloured-initials"));
    bind(coloured_initials, "appearance/library-coloured-initials");
    appearance_form->addRow(QString{}, coloured_initials);
    appearance_card->bodyLayout()->addLayout(appearance_form);
    general_layout->addWidget(appearance_card);

    auto* desktop_card = new SectionCard(QStringLiteral("Desktop notifications"), general);
    notifications_ = new QCheckBox(QStringLiteral("Track-change notifications"), desktop_card);
    notifications_->setObjectName(QStringLiteral("bench-settings-notifications"));
    notifications_->setToolTip(
        QStringLiteral("Show a notification when playback changes to another track."));
    bind(notifications_, "desktop/notifications");
    desktop_card->bodyLayout()->addWidget(notifications_);
    notifications_background_ =
        new QCheckBox(QStringLiteral("Only while the app is in the background"), desktop_card);
    notifications_background_->setObjectName(
        QStringLiteral("bench-settings-notifications-background"));
    bind(notifications_background_, "desktop/notifications-background-only");
    desktop_card->bodyLayout()->addWidget(notifications_background_);
    auto* test_row = new QHBoxLayout;
    test_row->setContentsMargins(0, 4, 0, 0);
    test_row->setSpacing(10);
    auto* test_notification = new QPushButton(QStringLiteral("Test notification"), desktop_card);
    test_notification->setObjectName(QStringLiteral("bench-settings-notification-test"));
    test_notification->setAutoDefault(false);
    auto* notification_status = new QLabel(desktop_card);
    notification_status->setWordWrap(true);
    notification_status->setForegroundRole(QPalette::PlaceholderText);
    notification_status->setObjectName(QStringLiteral("bench-settings-notification-status"));
    test_row->addWidget(test_notification);
    test_row->addWidget(notification_status, 1);
    desktop_card->bodyLayout()->addLayout(test_row);
    auto* test_notifier = new DesktopNotifier(this);
    connect(test_notification, &QPushButton::clicked, this, [test_notifier, notification_status] {
        notification_status->setText(QStringLiteral("Sending…"));
        test_notifier->sendTest();
    });
    connect(test_notifier, &DesktopNotifier::deliveryFinished, this,
            [notification_status](const QString& error) {
                notification_status->setText(
                    error.isEmpty()
                        ? QStringLiteral("Accepted by your desktop. If no popup appears, check Do "
                                         "Not Disturb and desktop notification rules.")
                        : QStringLiteral("Notification failed: %1").arg(error));
            });
    general_layout->addWidget(desktop_card);
    general_layout->addStretch(1);

    add_page(QStringLiteral("General"), general);

    auto* playback = new QWidget(this);
    auto* playback_layout = new QVBoxLayout(playback);
    playback_layout->setContentsMargins(0, 0, 0, 0);
    playback_layout->setSpacing(12);
    auto* resume_note =
        new QLabel(QStringLiteral("The engine plays the music and keeps its queue: closing this "
                                  "window never interrupts it, and an engine that restarts "
                                  "restores its queue, paused."),
                   playback);
    resume_note->setWordWrap(true);
    resume_note->setForegroundRole(QPalette::PlaceholderText);
    playback_layout->addWidget(resume_note);

    auto* buffer_card = new SectionCard(QStringLiteral("Playback buffer"), playback);
    auto* buffer_form = new QFormLayout;
    buffer_form->setVerticalSpacing(10);
    buffer_profile_ = new QComboBox(buffer_card);
    buffer_profile_->setObjectName(QStringLiteral("bench-settings-buffer-profile"));
    buffer_form->addRow(QStringLiteral("Profile:"), buffer_profile_);
    buffer_capacity_ = new QSpinBox(buffer_card);
    buffer_capacity_->setObjectName(QStringLiteral("bench-settings-buffer-capacity"));
    buffer_capacity_->setRange(10, 10000);
    buffer_capacity_->setSuffix(QStringLiteral(" ms"));
    buffer_threshold_ = new QSpinBox(buffer_card);
    buffer_threshold_->setObjectName(QStringLiteral("bench-settings-buffer-threshold"));
    buffer_threshold_->setRange(1, 10000);
    buffer_threshold_->setSuffix(QStringLiteral(" ms"));
    buffer_form->addRow(QStringLiteral("Capacity:"), buffer_capacity_);
    buffer_form->addRow(QStringLiteral("Start playback at:"), buffer_threshold_);
    buffer_card->bodyLayout()->addLayout(buffer_form);
    bind(buffer_capacity_, "playback/buffer-capacity-ms");
    bind(buffer_threshold_, "playback/buffer-start-threshold-ms");
    bind(buffer_profile_, SettingsSession::bufferProfiles(), "playback/buffer-profile");
    syncs_.push_back([this] {
        const auto custom = session_->bufferCustom();
        buffer_capacity_->setEnabled(custom);
        buffer_threshold_->setEnabled(custom);
        buffer_threshold_->setMaximum(buffer_capacity_->value());
    });
    auto* buffer_note = new QLabel(
        QStringLiteral("Responsive starts sooner; Resilient tolerates longer interruptions. "
                       "Changes take effect on the next track."),
        buffer_card);
    buffer_note->setWordWrap(true);
    buffer_note->setForegroundRole(QPalette::PlaceholderText);
    buffer_card->bodyLayout()->addWidget(buffer_note);
    playback_layout->addWidget(buffer_card);

    auto* preamp_card = new SectionCard(QStringLiteral("ReplayGain preamp"), playback);
    auto* preamp_form = new QFormLayout;
    preamp_form->setVerticalSpacing(10);
    const auto make_preamp = [&](const QString& name, const char* key) {
        auto* spin = new QDoubleSpinBox(preamp_card);
        spin->setObjectName(name);
        const auto limit = SettingsSession::maximumPreamp();
        spin->setRange(-limit, limit);
        spin->setSingleStep(0.5);
        spin->setDecimals(1);
        spin->setSuffix(QStringLiteral(" dB"));
        bind(spin, key);
        return spin;
    };
    preamp_with_ =
        make_preamp(QStringLiteral("bench-settings-preamp-with"), "playback/rg-preamp-with");
    preamp_without_ =
        make_preamp(QStringLiteral("bench-settings-preamp-without"), "playback/rg-preamp-without");
    preamp_form->addRow(QStringLiteral("With ReplayGain data:"), preamp_with_);
    preamp_form->addRow(QStringLiteral("Without ReplayGain data:"), preamp_without_);
    preamp_card->bodyLayout()->addLayout(preamp_form);
    auto* preamp_note =
        new QLabel(QStringLiteral("Preamps apply when local ReplayGain is enabled (Track, Album, "
                                  "or Automatic in the status bar)."),
                   preamp_card);
    preamp_note->setWordWrap(true);
    preamp_note->setForegroundRole(QPalette::PlaceholderText);
    preamp_card->bodyLayout()->addWidget(preamp_note);
    playback_layout->addWidget(preamp_card);
    playback_layout->addStretch(1);
    add_page(QStringLiteral("Playback"), playback);

    // --- Engines -----------------------------------------------------------
    // One page for every engine -- which of them there are, the one that
    // holds the library and its music folders, and the password they share.
    auto* engine = new QWidget(this);
    auto* engine_layout = new QVBoxLayout(engine);
    engine_layout->setContentsMargins(0, 0, 0, 0);
    engine_layout->setSpacing(12);
    auto* engine_intro = new QLabel(
        QStringLiteral("melodyd plays the music and keeps the library, on this computer and on "
                       "the engines elsewhere. It plays on after the window closes."),
        engine);
    engine_intro->setWordWrap(true);
    engine_intro->setForegroundRole(QPalette::PlaceholderText);
    engine_layout->addWidget(engine_intro);

    // The engines: this computer's first, then those elsewhere -- found on
    // the network by themselves, or added by their address. One of them
    // holds the library; a row chosen shows what is its below.
    auto* engines_card = new SectionCard(QStringLiteral("Known engines"), engine);
    engines_view_ = new QListWidget(engines_card);
    engines_view_->setObjectName(QStringLiteral("bench-settings-engines"));
    engines_view_->setAccessibleName(QStringLiteral("Engines"));
    engines_view_->setItemDelegate(new TwoLineDelegate(engines_view_));
    engines_view_->setIconSize(QSize{20, 20});
    engines_view_->setMinimumHeight(2 * 44 + 6);
    engines_view_->setMaximumHeight(4 * 44 + 6);
    engines_card->bodyLayout()->addWidget(engines_view_);
    auto* engine_buttons = new QHBoxLayout;
    engine_buttons->setSpacing(6);
    library_here_ = new QPushButton(QStringLiteral("Keep the library here"), engines_card);
    library_here_->setObjectName(QStringLiteral("bench-settings-library-here"));
    library_here_->setAutoDefault(false);
    forget_engine_ = new QPushButton(QStringLiteral("Forget"), engines_card);
    forget_engine_->setObjectName(QStringLiteral("bench-settings-engine-forget"));
    forget_engine_->setAutoDefault(false);
    forget_engine_->setToolTip(QStringLiteral("Not added again when it is found on the network"));
    auto* by_address = new QToolButton(engines_card);
    by_address->setObjectName(QStringLiteral("bench-settings-engine-by-address"));
    by_address->setText(QStringLiteral("Add by address…"));
    by_address->setToolTip(
        QStringLiteral("For an engine not found on this network: through a VPN, say"));
    by_address->setAutoRaise(true);
    engine_buttons->addWidget(library_here_);
    engine_buttons->addWidget(by_address);
    engine_buttons->addStretch(1);
    engine_buttons->addWidget(forget_engine_);
    engines_card->bodyLayout()->addLayout(engine_buttons);
    auto* address_row = new QWidget(engines_card);
    auto* address_layout = new QHBoxLayout(address_row);
    address_layout->setContentsMargins(0, 0, 0, 0);
    engine_address_ = new QLineEdit(address_row);
    engine_address_->setObjectName(QStringLiteral("bench-settings-engine-address"));
    engine_address_->setPlaceholderText(QStringLiteral("host, or host:port"));
    engine_address_->setMaximumWidth(340);
    auto* add_engine = new QPushButton(QStringLiteral("Add"), address_row);
    add_engine->setObjectName(QStringLiteral("bench-settings-engine-add"));
    add_engine->setAutoDefault(false);
    address_layout->addWidget(engine_address_, 1);
    address_layout->addWidget(add_engine);
    address_layout->addStretch(1);
    address_row->setVisible(false);
    engines_card->bodyLayout()->addWidget(address_row);
    connect(by_address, &QToolButton::clicked, this, [this, by_address, address_row] {
        by_address->setVisible(false);
        address_row->setVisible(true);
        engine_address_->setFocus();
    });
    const auto add_typed = [this, by_address, address_row] {
        if (!session_->addEngineAt(engine_address_->text())) {
            engine_address_->selectAll();
            engine_address_->setFocus();
            return;
        }
        engine_address_->clear();
        address_row->setVisible(false);
        by_address->setVisible(true);
    };
    connect(add_engine, &QPushButton::clicked, this, add_typed);
    connect(engine_address_, &QLineEdit::returnPressed, this, add_typed);

    engines_card->bodyLayout()->addWidget(makeHairlineRule(engines_card));
    // One password for every engine and agent, as melodyd has one.
    // With it, this computer's engine is on the network too.
    auto* password_form = new QFormLayout;
    password_form->setContentsMargins(0, 2, 0, 0);
    engine_password_ = new QLineEdit(engines_card);
    engine_password_->setObjectName(QStringLiteral("bench-settings-engine-password"));
    engine_password_->setEchoMode(QLineEdit::Password);
    engine_password_->setMaximumWidth(320);
    engine_password_->setPlaceholderText(QStringLiteral("the same on every engine and agent"));
    engine_password_->setToolTip(QStringLiteral(
        "Given to every engine, and asked of whoever connects to this computer's. Without one "
        "this computer's engine keeps to this computer. It travels unencrypted: across an "
        "untrusted network, use WireGuard or a TLS proxy."));
    bind(engine_password_, engine_password_key);
    auto* password_row = new QHBoxLayout;
    password_row->setSpacing(8);
    password_row->addWidget(engine_password_, 1);
    auto* show_password = new QCheckBox(QStringLiteral("Show"), engines_card);
    show_password->setObjectName(QStringLiteral("bench-settings-engine-password-show"));
    connect(show_password, &QCheckBox::toggled, this, [this](const bool show) {
        engine_password_->setEchoMode(show ? QLineEdit::Normal : QLineEdit::Password);
    });
    password_row->addWidget(show_password);
    password_row->addStretch(1);
    password_form->addRow(QStringLiteral("Shared password:"), password_row);
    engines_card->bodyLayout()->addLayout(password_form);
    engine_layout->addWidget(engines_card);

    // Whether the engine chosen above watches its library's
    // folders -- asked of it, and changed on it at once.
    library_watch_ = new QStackedWidget(engine);
    library_watch_->setObjectName(QStringLiteral("bench-settings-library-watch"));
    if (library_watch) {
        auto* pages = library_watch(library_watch_);
        for (auto* page : pages->findChildren<QWidget*>(Qt::FindDirectChildrenOnly)) {
            if (page->property("engine-address").isValid()) {
                page->setParent(nullptr);
                library_watch_->addWidget(page);
            }
        }
        pages->deleteLater();
    }
    library_watch_->setVisible(false);
    engine_layout->addWidget(library_watch_);

    // The outputs of the engine chosen above -- its own audio, its
    // agents, the UPnP speakers it found -- each named and shown or not.
    outputs_box_ = new SectionCard(QStringLiteral("Outputs"), engine);
    outputs_box_->setObjectName(QStringLiteral("bench-settings-outputs"));
    output_names_ = new QStackedWidget(outputs_box_);
    output_names_->setObjectName(QStringLiteral("bench-settings-output-names"));
    if (output_names) {
        auto* pages = output_names(output_names_);
        for (auto* page : pages->findChildren<QWidget*>(Qt::FindDirectChildrenOnly)) {
            if (page->property("engine-address").isValid()) {
                page->setParent(nullptr);
                output_names_->addWidget(page);
            }
        }
        pages->deleteLater();
    }
    outputs_box_->bodyLayout()->addWidget(output_names_);
    outputs_box_->setVisible(false);
    engine_layout->addWidget(outputs_box_);

    // The library's music folders: the same folders its Folders… opens,
    // shown for the engine that holds it.
    folders_box_ = new SectionCard(QStringLiteral("Music folders"), engine);
    library_folders_ = new QStackedWidget(folders_box_);
    library_folders_->setObjectName(QStringLiteral("bench-settings-library-folders"));
    if (library_folders) {
        auto* pages = library_folders(library_folders_);
        // One page per engine with a library, each naming its engine.
        for (auto* page : pages->findChildren<QWidget*>(Qt::FindDirectChildrenOnly)) {
            if (page->property("engine-address").isValid()) {
                page->setParent(nullptr);
                library_folders_->addWidget(page);
            }
        }
        pages->deleteLater();
    }
    folders_missing_ = new QLabel(folders_box_);
    folders_missing_->setObjectName(QStringLiteral("bench-settings-library-folders-missing"));
    folders_missing_->setWordWrap(true);
    folders_missing_->setForegroundRole(QPalette::PlaceholderText);
    library_folders_->addWidget(folders_missing_);
    folders_box_->bodyLayout()->addWidget(library_folders_);
    engine_layout->addWidget(folders_box_);

    // Where its playlists are -- each file there a playlist.
    playlists_box_ = new SectionCard(QStringLiteral("Playlists"), engine);
    playlists_box_->setObjectName(QStringLiteral("bench-settings-playlists"));
    playlist_folders_ = new QStackedWidget(playlists_box_);
    playlist_folders_->setObjectName(QStringLiteral("bench-settings-playlist-folders"));
    if (playlist_folders) {
        auto* pages = playlist_folders(playlist_folders_);
        for (auto* page : pages->findChildren<QWidget*>(Qt::FindDirectChildrenOnly)) {
            if (page->property("engine-address").isValid()) {
                page->setParent(nullptr);
                playlist_folders_->addWidget(page);
            }
        }
        pages->deleteLater();
    }
    playlists_box_->bodyLayout()->addWidget(playlist_folders_);
    engine_layout->addWidget(playlists_box_);

    // This computer's speakers, offered to every engine.
    auto* local_card = new SectionCard(QStringLiteral("This computer"), engine);
    play_for_remote_ = new QCheckBox(
        QStringLiteral("Let other engines play on this computer's speakers"), local_card);
    play_for_remote_->setObjectName(QStringLiteral("bench-settings-play-for-remote"));
    play_for_remote_->setToolTip(QStringLiteral(
        "This computer's engine appears among the outputs of every engine listed or found on "
        "the network, so no melody-agent is needed here. Whichever starts playing last has the "
        "speakers."));
    bind(play_for_remote_, engine_play_for_remote_key);
    local_card->bodyLayout()->addWidget(play_for_remote_);
    engine_upnp_ = new QCheckBox(QStringLiteral("Discover UPnP speakers"), local_card);
    engine_upnp_->setObjectName(QStringLiteral("bench-settings-engine-upnp"));
    bind(engine_upnp_, engine_upnp_key);
    engine_upnp_->setToolTip(
        QStringLiteral("Play on network speakers. ReplayGain is unavailable on these outputs. "
                       "Changing this restarts the engine."));
#if !MELODY_ENABLE_UPNP
    engine_upnp_->setChecked(false);
    engine_upnp_->setEnabled(false);
    engine_upnp_->setToolTip(
        QStringLiteral("UPnP support was disabled when this build was configured"));
#endif
    local_card->bodyLayout()->addWidget(engine_upnp_);
    engine_layout->addWidget(local_card);

    // Row 0 is this computer; the rows after it, the engines elsewhere.
    connect(engines_view_, &QListWidget::currentRowChanged, this, [this](const int row) {
        if (syncing_) {
            return;
        }
        const auto chosen = row >= 0 ? engines_view_->item(row)->data(Qt::UserRole).toInt() : -1;
        if (chosen >= 0) {
            session_->selectEngine(chosen);
        } else {
            showChosenEngine();
        }
    });
    connect(library_here_, &QPushButton::clicked, this, [this] {
        const auto* item = engines_view_->currentItem();
        if (item == nullptr) {
            return;
        }
        session_->setLibraryEngine(item->data(engine_address_role).toString());
        refreshEngineRows();
        showChosenEngine();
        showLibraryFolders();
    });
    connect(forget_engine_, &QPushButton::clicked, session_, &SettingsSession::removeEngine);
    connect(session_, &SettingsSession::enginesChanged, this, &SettingsDialog::refreshEngines);
    refreshEngines();

    engine_layout->addStretch(1);
    add_page(QStringLiteral("Engines"), engine);

    // --- File operations ---------------------------------------------------
    // What writing files does -- renamed and moved by naming
    // layout, ReplayGain written, and what a write keeps to be undone -- as
    // tabs of one page.
    file_operations_ = new QTabWidget(this);
    file_operations_->setObjectName(QStringLiteral("bench-settings-file-operations"));
    file_operations_->setDocumentMode(true);
    if (profile_store.load) {
        // Naming layouts and Move destinations, as tabs of their own.
        auto* manager = new OutputProfilesManager(std::move(profile_store), file_operations_);
        output_profiles_ = manager;
        connect(manager, &OutputProfilesManager::profilesChanged, this,
                &SettingsDialog::outputProfilesChanged);
    } else {
        auto* placeholder =
            new QLabel(QStringLiteral("Naming layouts and move destinations are managed from the "
                                      "running application."),
                       file_operations_);
        placeholder->setWordWrap(true);
        placeholder->setAlignment(Qt::AlignTop | Qt::AlignLeft);
        file_operations_->addTab(placeholder, QStringLiteral("Rename && move"));
    }
    // ReplayGain: written into tags, or kept in sidecars -- not tagging alone,
    // so a tab of its own beside the tagger's writing.
    auto* replaygain = new QWidget(file_operations_);
    replaygain_tab_ = replaygain;
    auto* replaygain_layout = new QVBoxLayout(replaygain);
    replaygain_layout->setContentsMargins(0, 10, 0, 0);
    auto* replaygain_card = new SectionCard(QStringLiteral("Scanning"), replaygain);
    replaygain_sidecar_only_ =
        new QCheckBox(QStringLiteral("Store scan results in sidecar only"), replaygain_card);
    replaygain_sidecar_only_->setObjectName(QStringLiteral("bench-replaygain-sidecar-only"));
    replaygain_sidecar_only_->setToolTip(
        QStringLiteral("Keep ReplayGain values out of file tags; scans write the loudness "
                       "sidecar instead"));
    bind(replaygain_sidecar_only_, replaygain_sidecar_only_key);
    replaygain_card->bodyLayout()->addWidget(replaygain_sidecar_only_);
    replaygain_true_peak_ =
        new QCheckBox(QStringLiteral("True peak as ReplayGain peak"), replaygain_card);
    replaygain_true_peak_->setObjectName(QStringLiteral("bench-replaygain-true-peak"));
    replaygain_true_peak_->setToolTip(
        QStringLiteral("Scan oversampled true peak instead of the plain sample peak"));
    bind(replaygain_true_peak_, replaygain_true_peak_key);
    replaygain_card->bodyLayout()->addWidget(replaygain_true_peak_);
    replaygain_layout->addWidget(replaygain_card);
    replaygain_layout->addStretch(1);
    file_operations_->addTab(replaygain, QStringLiteral("ReplayGain"));

    // The tagger keeps what its writes replace while it is open,
    // to undo them; where each engine keeps that is said here.
    auto* undo = new QWidget(file_operations_);
    undo_tab_ = undo;
    undo->setObjectName(QStringLiteral("bench-settings-undo"));
    auto* undo_layout = new QVBoxLayout(undo);
    auto* undo_note = new QLabel(
        QStringLiteral("The tagger keeps the files its writes replace -- tags rewritten, files "
                       "moved -- so it can undo them while it is open. They are let go of when "
                       "it closes. Nothing else keeps any."),
        undo);
    undo_note->setWordWrap(true);
    undo_note->setForegroundRole(QPalette::PlaceholderText);
    undo_layout->addWidget(undo_note);
    // Where each engine keeps them -- its own, said by it.
    if (undo_locations) {
        auto* where = new SectionCard(QStringLiteral("Where undo copies are kept"), undo);
        where->setObjectName(QStringLiteral("bench-settings-undo-location"));
        where->bodyLayout()->addWidget(undo_locations(where));
        undo_layout->addWidget(where);
    }
    undo_layout->addStretch(1);
    file_operations_->addTab(undo, QStringLiteral("Undo"));
    add_page(QStringLiteral("File operations"), file_operations_);

    // --- Ratings -----------------------------------------------------------
    // Handed to every engine: what it writes into files, and reads from them.
    auto* ratings_page = new QWidget(this);
    auto* ratings_layout = new QVBoxLayout(ratings_page);
    // Ratings in the files: written, their backup copy, and read
    // from other players' tags.
    auto* ratings = new SectionCard(QStringLiteral("Ratings in the files"), ratings_page);
    auto* ratings_form = new QFormLayout;
    ratings->bodyLayout()->addLayout(ratings_form);
    ratings_in_tags_ = new QCheckBox(QStringLiteral("Write track ratings into the files"), ratings);
    ratings_in_tags_->setObjectName(QStringLiteral("bench-settings-ratings-in-tags"));
    ratings_in_tags_->setToolTip(
        QStringLiteral("Ratings stay in each engine's library either way. With this on, each "
                       "engine also writes a track's rating into its files as FMPS_RATING, "
                       "which other players read. Album ratings are not written."));
    bind(ratings_in_tags_, ratings_in_tags_key);
    ratings_form->addRow(QStringLiteral("In the files:"), ratings_in_tags_);

    auto* backup_row = new QHBoxLayout;
    rating_backup_ = new QCheckBox(QStringLiteral("Also write to the tag"), ratings);
    rating_backup_->setObjectName(QStringLiteral("bench-settings-rating-backup"));
    rating_backup_->setToolTip(
        QStringLiteral("A second copy of each rating, as its plain 0-10 number, in a tag other "
                       "players leave alone -- so a player that rewrites FMPS_RATING or POPM "
                       "cannot lose it. A tagging script's Convert rating step (scale 0-10) "
                       "brings it back."));
    bind(rating_backup_, rating_backup_key);
    rating_backup_tag_ = new QLineEdit(ratings);
    rating_backup_tag_->setObjectName(QStringLiteral("bench-settings-rating-backup-tag"));
    rating_backup_tag_->setMaximumWidth(260);
    bind(rating_backup_tag_, rating_backup_tag_key);
    backup_row->addWidget(rating_backup_);
    backup_row->addWidget(rating_backup_tag_, 1);
    backup_row->addStretch(1);
    auto* backup_label = new QLabel(QStringLiteral("Backup copy:"), ratings);
    ratings_form->addRow(backup_label, backup_row);
    // Under the field: why the name will not do, or what an official tag
    // loses.
    rating_backup_note_ = new QLabel(ratings);
    rating_backup_note_->setObjectName(QStringLiteral("bench-settings-rating-backup-note"));
    rating_backup_note_->setWordWrap(true);
    rating_backup_note_->setForegroundRole(QPalette::PlaceholderText);
    ratings_form->addRow(QString{}, rating_backup_note_);

    rating_tag_scale_ = new QComboBox(ratings);
    rating_tag_scale_->setObjectName(QStringLiteral("bench-settings-rating-tag-scale"));
    rating_tag_scale_->setToolTip(
        QStringLiteral("Ratings other players left in your files are taken into the library. "
                       "FMPS_RATING and MP3 POPM always are; a plain RATING tag has no agreed "
                       "scale, so it is read only on the one chosen here."));
    bind(rating_tag_scale_, SettingsSession::ratingScales(), rating_tag_scale_key);
    ratings_form->addRow(QStringLiteral("Other players' RATING tags:"), rating_tag_scale_);
    ratings_layout->addWidget(ratings);

    const auto refresh_backup = [this, backup_label] {
        const auto writing = ratings_in_tags_->isChecked();
        rating_backup_->setEnabled(writing);
        backup_label->setEnabled(writing);
        rating_backup_tag_->setEnabled(writing && rating_backup_->isChecked());
        const auto note = SettingsSession::ratingBackupNote(rating_backup_tag_->text());
        rating_backup_note_->setText(note);
        rating_backup_note_->setVisible(writing && rating_backup_->isChecked() && !note.isEmpty());
    };
    connect(ratings_in_tags_, &QCheckBox::toggled, this, refresh_backup);
    connect(rating_backup_, &QCheckBox::toggled, this, refresh_backup);
    connect(rating_backup_tag_, &QLineEdit::textChanged, this, refresh_backup);
    refresh_backup();
    ratings_layout->addStretch(1);
    add_page(QStringLiteral("Ratings"), ratings_page);

    // --- Covers ------------------------------------------------------------
    auto* covers = new QWidget(this);
    auto* covers_layout = new QVBoxLayout(covers);
    covers_layout->setContentsMargins(0, 0, 0, 0);
    covers_layout->setSpacing(12);

    auto* covers_storage = new SectionCard(QStringLiteral("Storage"), covers);
    artwork_embed_ = new QCheckBox(QStringLiteral("Embed covers into the files"), covers_storage);
    artwork_embed_->setObjectName(QStringLiteral("bench-artwork-embed"));
    bind(artwork_embed_, artwork_embed_key);
    covers_storage->bodyLayout()->addWidget(artwork_embed_);
    artwork_folder_image_ = new QCheckBox(
        QStringLiteral("Write a front-cover image next to the tracks"), covers_storage);
    artwork_folder_image_->setObjectName(QStringLiteral("bench-artwork-folder-image"));
    bind(artwork_folder_image_, artwork_folder_image_key);
    covers_storage->bodyLayout()->addWidget(artwork_folder_image_);
    auto* storage_form = new QFormLayout;
    storage_form->setVerticalSpacing(10);
    artwork_folder_image_name_ = new QComboBox(covers_storage);
    artwork_folder_image_name_->setObjectName(QStringLiteral("bench-artwork-folder-image-name"));
    artwork_folder_image_name_->setEditable(true);
    artwork_folder_image_name_->addItems(SettingsSession::folderImageNames());
    bind(artwork_folder_image_name_->lineEdit(), artwork_folder_image_name_key);
    storage_form->addRow(QStringLiteral("Folder image name:"), artwork_folder_image_name_);
    covers_storage->bodyLayout()->addLayout(storage_form);
    covers_layout->addWidget(covers_storage);

    auto* covers_fetch = new SectionCard(QStringLiteral("Fetching & size limits"), covers);
    auto* covers_form = new QFormLayout;
    covers_form->setVerticalSpacing(10);
    artwork_fetch_source_ = new QComboBox(covers_fetch);
    artwork_fetch_source_->setObjectName(QStringLiteral("bench-artwork-fetch-source"));
    bind(artwork_fetch_source_, SettingsSession::fetchSources(), artwork_fetch_source_key);
    covers_form->addRow(QStringLiteral("Fetch covers from:"), artwork_fetch_source_);
    const auto edge_box = [&](const char* key, const QString& name) {
        auto* box = new QSpinBox(covers_fetch);
        box->setObjectName(name);
        box->setRange(0, 10'000);
        box->setSingleStep(100);
        box->setSuffix(QStringLiteral(" px"));
        box->setSpecialValueText(QStringLiteral("No limit"));
        bind(box, key);
        return box;
    };
    artwork_max_embedded_edge_ =
        edge_box(artwork_max_embedded_edge_key, QStringLiteral("bench-artwork-max-embedded-edge"));
    covers_form->addRow(QStringLiteral("Largest embedded cover:"), artwork_max_embedded_edge_);
    artwork_max_folder_edge_ =
        edge_box(artwork_max_folder_edge_key, QStringLiteral("bench-artwork-max-folder-edge"));
    covers_form->addRow(QStringLiteral("Largest folder image:"), artwork_max_folder_edge_);
    covers_fetch->bodyLayout()->addLayout(covers_form);
    auto* covers_note = new QLabel(
        QStringLiteral("Applied when writing new covers (existing covers stay untouched). Images "
                       "larger than the limit are scaled down to JPEG, or PNG when transparent."),
        covers_fetch);
    covers_note->setWordWrap(true);
    covers_note->setForegroundRole(QPalette::PlaceholderText);
    covers_fetch->bodyLayout()->addWidget(covers_note);
    covers_layout->addWidget(covers_fetch);

    auto* artist_images_card = new SectionCard(QStringLiteral("Artist images"), covers);
    artist_image_store_ = new QCheckBox(
        QStringLiteral("Save fetched artist images in the music library"), artist_images_card);
    artist_image_store_->setObjectName(QStringLiteral("bench-artist-image-store"));
    bind(artist_image_store_, artist_image_store_key);
    artist_images_card->bodyLayout()->addWidget(artist_image_store_);
    auto* artist_images_form = new QFormLayout;
    artist_images_form->setVerticalSpacing(10);
    artist_image_location_ = new QComboBox(artist_images_card);
    artist_image_location_->setObjectName(QStringLiteral("bench-artist-image-location"));
    bind(artist_image_location_, SettingsSession::artistImageLocations(),
         artist_image_location_key);
    artist_images_form->addRow(QStringLiteral("Location:"), artist_image_location_);
    artist_images_card->bodyLayout()->addLayout(artist_images_form);
    syncs_.push_back([this] {
        artist_image_location_->setEnabled(
            session_->value(QLatin1String(artist_image_store_key)).toBool());
    });
    auto* artist_images_note = new QLabel(
        QStringLiteral("Engines always check artist folders (artist.jpg) and .melody/artists "
                       "first. When saving is off, fetched photos stay in the engine's cache. "
                       "Existing files are never overwritten."),
        artist_images_card);
    artist_images_note->setWordWrap(true);
    artist_images_note->setForegroundRole(QPalette::PlaceholderText);
    artist_images_card->bodyLayout()->addWidget(artist_images_note);
    covers_layout->addWidget(artist_images_card);

    covers_layout->addStretch(1);
    add_page(QStringLiteral("Covers"), covers);

    auto* metadata_services = new QWidget(this);
    auto* metadata_layout = new QVBoxLayout(metadata_services);
    metadata_layout->setContentsMargins(0, 0, 0, 0);
    metadata_layout->setSpacing(12);
    auto* musicbrainz_note =
        new QLabel(QStringLiteral("MusicBrainz text search works without an account or API key. "
                                  "Lookups start only when you request identification."),
                   metadata_services);
    musicbrainz_note->setWordWrap(true);
    musicbrainz_note->setForegroundRole(QPalette::PlaceholderText);
    metadata_layout->addWidget(musicbrainz_note);

    auto* acoustid_card =
        new SectionCard(QStringLiteral("AcoustID (fingerprinting)"), metadata_services);
    auto* key_form = new QFormLayout;
    acoustid_key_ = new QLineEdit(acoustid_card);
    acoustid_key_->setObjectName(QStringLiteral("bench-settings-acoustid-key"));
    acoustid_key_->setEchoMode(QLineEdit::Password);
    acoustid_key_->setMaximumWidth(380);
    acoustid_key_->setPlaceholderText(
        QStringLiteral("Client/application key for fingerprint lookup"));
    bind(acoustid_key_, acoustid_client_key);
    auto* key_row = new QHBoxLayout;
    key_row->setSpacing(8);
    key_row->addWidget(acoustid_key_, 1);
    auto* reveal = new QCheckBox(QStringLiteral("Show"), acoustid_card);
    reveal->setObjectName(QStringLiteral("bench-settings-acoustid-show"));
    reveal->setAccessibleName(QStringLiteral("Show AcoustID client key"));
    connect(reveal, &QCheckBox::toggled, this, [this](bool show) {
        acoustid_key_->setEchoMode(show ? QLineEdit::Normal : QLineEdit::Password);
    });
    key_row->addWidget(reveal);
    key_row->addStretch(1);
    key_form->addRow(QStringLiteral("Client key:"), key_row);
    acoustid_card->bodyLayout()->addLayout(key_form);
    auto* acoustid_note = new QLabel(
        QStringLiteral("Uses fpcalc for audio fingerprint lookups. Use an application key, not a "
                       "user key; clear it to remove."),
        acoustid_card);
    acoustid_note->setWordWrap(true);
    acoustid_note->setForegroundRole(QPalette::PlaceholderText);
    acoustid_card->bodyLayout()->addWidget(acoustid_note);
    auto* acoustid_link =
        new QLabel(QStringLiteral("<a href=\"https://acoustid.org/new-application\">Register an "
                                  "application to get an AcoustID client key</a>"),
                   acoustid_card);
    acoustid_link->setObjectName(QStringLiteral("bench-settings-acoustid-link"));
    acoustid_link->setOpenExternalLinks(true);
    acoustid_link->setTextInteractionFlags(Qt::TextBrowserInteraction);
    acoustid_link->setWordWrap(true);
    acoustid_card->bodyLayout()->addWidget(acoustid_link);
    metadata_layout->addWidget(acoustid_card);

    // Discogs, asked after MusicBrainz where a token is set.
    auto* discogs_card = new SectionCard(QStringLiteral("Discogs"), metadata_services);
    auto* discogs_form = new QFormLayout;
    discogs_token_ = new QLineEdit(discogs_card);
    discogs_token_->setObjectName(QStringLiteral("bench-settings-discogs-token"));
    discogs_token_->setEchoMode(QLineEdit::Password);
    discogs_token_->setMaximumWidth(380);
    discogs_token_->setPlaceholderText(QStringLiteral("Personal access token"));
    bind(discogs_token_, discogs_token_key);
    auto* discogs_row = new QHBoxLayout;
    discogs_row->setSpacing(8);
    discogs_row->addWidget(discogs_token_, 1);
    auto* discogs_reveal = new QCheckBox(QStringLiteral("Show"), discogs_card);
    discogs_reveal->setObjectName(QStringLiteral("bench-settings-discogs-show"));
    discogs_reveal->setAccessibleName(QStringLiteral("Show Discogs token"));
    connect(discogs_reveal, &QCheckBox::toggled, this, [this](bool show) {
        discogs_token_->setEchoMode(show ? QLineEdit::Normal : QLineEdit::Password);
    });
    discogs_row->addWidget(discogs_reveal);
    discogs_row->addStretch(1);
    discogs_form->addRow(QStringLiteral("Personal access token:"), discogs_row);
    discogs_card->bodyLayout()->addLayout(discogs_form);
    auto* discogs_note = new QLabel(
        QStringLiteral("When set, Identify also searches Discogs after MusicBrainz. Clear the "
                       "token to disable."),
        discogs_card);
    discogs_note->setWordWrap(true);
    discogs_note->setForegroundRole(QPalette::PlaceholderText);
    discogs_card->bodyLayout()->addWidget(discogs_note);
    auto* discogs_link = new QLabel(
        QStringLiteral("<a href=\"https://www.discogs.com/settings/developers\">Generate a "
                       "personal access token on Discogs</a>"),
        discogs_card);
    discogs_link->setObjectName(QStringLiteral("bench-settings-discogs-link"));
    discogs_link->setOpenExternalLinks(true);
    discogs_link->setTextInteractionFlags(Qt::TextBrowserInteraction);
    discogs_link->setWordWrap(true);
    discogs_card->bodyLayout()->addWidget(discogs_link);
    metadata_layout->addWidget(discogs_card);

    // fanart.tv, preferred for artist photos where a personal API key is set.
    auto* fanart_card = new SectionCard(QStringLiteral("fanart.tv"), metadata_services);
    auto* fanart_form = new QFormLayout;
    fanart_key_ = new QLineEdit(fanart_card);
    fanart_key_->setObjectName(QStringLiteral("bench-settings-fanart-key"));
    fanart_key_->setEchoMode(QLineEdit::Password);
    fanart_key_->setMaximumWidth(380);
    fanart_key_->setPlaceholderText(QStringLiteral("Personal API key"));
    bind(fanart_key_, fanart_api_key);
    auto* fanart_row = new QHBoxLayout;
    fanart_row->setSpacing(8);
    fanart_row->addWidget(fanart_key_, 1);
    auto* fanart_reveal = new QCheckBox(QStringLiteral("Show"), fanart_card);
    fanart_reveal->setObjectName(QStringLiteral("bench-settings-fanart-show"));
    fanart_reveal->setAccessibleName(QStringLiteral("Show fanart.tv API key"));
    connect(fanart_reveal, &QCheckBox::toggled, this, [this](bool show) {
        fanart_key_->setEchoMode(show ? QLineEdit::Normal : QLineEdit::Password);
    });
    fanart_row->addWidget(fanart_reveal);
    fanart_row->addStretch(1);
    fanart_form->addRow(QStringLiteral("API key:"), fanart_row);
    fanart_card->bodyLayout()->addLayout(fanart_form);
    auto* fanart_note = new QLabel(
        QStringLiteral("When set, artist images prefer the highest-liked photo on fanart.tv "
                       "before falling back to Discogs and Wikipedia. Clear the key to disable."),
        fanart_card);
    fanart_note->setWordWrap(true);
    fanart_note->setForegroundRole(QPalette::PlaceholderText);
    fanart_card->bodyLayout()->addWidget(fanart_note);
    auto* fanart_link = new QLabel(
        QStringLiteral("<a href=\"https://fanart.tv/get-an-api-key/\">Get a personal API key on "
                       "fanart.tv</a>"),
        fanart_card);
    fanart_link->setObjectName(QStringLiteral("bench-settings-fanart-link"));
    fanart_link->setOpenExternalLinks(true);
    fanart_link->setTextInteractionFlags(Qt::TextBrowserInteraction);
    fanart_link->setWordWrap(true);
    fanart_card->bodyLayout()->addWidget(fanart_link);
    metadata_layout->addWidget(fanart_card);

    metadata_layout->addStretch(1);
    add_page(QStringLiteral("Metadata services"), metadata_services);

    // The plugins found, each off until enabled here.
    auto* plugins_page = new QWidget(this);
    plugins_page->setObjectName(QStringLiteral("bench-settings-plugins"));
    auto* plugins_layout = new QVBoxLayout(plugins_page);
    plugins_layout->setContentsMargins(0, 0, 0, 0);
    plugins_layout->setSpacing(10);
    auto* plugin_intro = new QLabel(
        QStringLiteral("Plugins can add context-menu actions, side panels, windows, lyrics or "
                       "discography providers, status indicators, and background commands. Each is "
                       "a program of its own and runs with your rights: enable only those you "
                       "trust."),
        plugins_page);
    plugin_intro->setWordWrap(true);
    plugin_intro->setForegroundRole(QPalette::PlaceholderText);
    plugins_layout->addWidget(plugin_intro);

    const auto plugin_home = pluginFolders().value(0);
    const auto found = discoverPlugins();
    for (const auto& plugin : found) {
        const bool is_valid = plugin.plugin.has_value();
        const bool is_enabled = is_valid && pluginEnabled(plugin.name);
        auto* card = new PluginCard(is_enabled, !is_valid, plugins_page);
        card->setToolTip(plugin.folder);
        auto* card_layout = new QVBoxLayout(card);
        card_layout->setContentsMargins(14, 11, 14, 11);
        card_layout->setSpacing(6);

        // Header row: icon + bold title on the left, Settings… + switch on the right.
        auto* header = new QHBoxLayout;
        header->setContentsMargins(0, 0, 0, 0);
        header->setSpacing(8);
        if (is_valid && !plugin.plugin->icon.isEmpty()) {
            header->addWidget(new PluginIconLabel(plugin.plugin->icon, 18, card), 0,
                              Qt::AlignVCenter);
        }
        auto* title = new QLabel(is_valid ? plugin.plugin->title : plugin.name, card);
        title->setTextFormat(Qt::PlainText);
        auto title_font = title->font();
        title_font.setWeight(QFont::DemiBold);
        title_font.setPointSizeF(title_font.pointSizeF() * 1.05);
        title->setFont(title_font);
        header->addWidget(title, 1);

        if (is_valid && !plugin.plugin->settings.empty()) {
            auto* configure = new QPushButton(QStringLiteral("Settings\u2026"), card);
            configure->setObjectName(
                QStringLiteral("bench-settings-plugin-%1-settings").arg(plugin.name));
            configure->setAutoDefault(false);
            connect(configure, &QPushButton::clicked, this,
                    [this, found_plugin = *plugin.plugin] { editPluginSettings(found_plugin); });
            header->addWidget(configure, 0, Qt::AlignVCenter);
        }

        auto* enabled = new PluginToggleSwitch(card);
        enabled->setObjectName(QStringLiteral("bench-settings-plugin-%1").arg(plugin.name));
        enabled->setAccessibleName(is_valid ? plugin.plugin->title : plugin.name);
        enabled->setChecked(is_enabled);
        enabled->setEnabled(is_valid);
        const auto key = pluginEnabledKey(plugin.name);
        connect(enabled, &QAbstractButton::toggled, this, [this, key, card](const bool on) {
            card->setActive(on);
            session_->setValue(key, on);
        });
        header->addWidget(enabled, 0, Qt::AlignVCenter);
        card_layout->addLayout(header);

        if (is_valid) {
            if (!plugin.plugin->description.isEmpty()) {
                auto* desc = new QLabel(plugin.plugin->description, card);
                desc->setTextFormat(Qt::PlainText);
                desc->setWordWrap(true);
                desc->setForegroundRole(QPalette::PlaceholderText);
                card_layout->addWidget(desc);
            }
            // Concise capability badges instead of a wall of comma-separated labels.
            QStringList badges;
            const auto add_badge = [&badges](const QString& text) {
                if (!badges.contains(text)) {
                    badges.push_back(text);
                }
            };
            for (const auto& panel : plugin.plugin->panels) {
                add_badge(panel.window ? QStringLiteral("Window") : QStringLiteral("Side panel"));
            }
            if (!plugin.plugin->actions.empty()) {
                add_badge(QStringLiteral("Context menu"));
            }
            for (const auto& provider : plugin.plugin->providers) {
                if (provider.provides == QStringLiteral("lyrics")) {
                    add_badge(QStringLiteral("Lyrics"));
                } else if (provider.provides == QStringLiteral("discography")) {
                    add_badge(QStringLiteral("Discography"));
                } else {
                    add_badge(provider.provides);
                }
            }
            if (!plugin.plugin->statuses.empty()) {
                add_badge(QStringLiteral("Status bar"));
            }
            if (!plugin.plugin->triggers.empty()) {
                add_badge(QStringLiteral("Triggers"));
            }
            if (plugin.folder.startsWith(plugin_home + QLatin1Char('/'))) {
                add_badge(QStringLiteral("User plugin"));
            }
            if (!badges.isEmpty()) {
                auto* badge_row = new QHBoxLayout;
                badge_row->setContentsMargins(0, 2, 0, 0);
                badge_row->setSpacing(6);
                for (const auto& badge : badges) {
                    badge_row->addWidget(new CapabilityBadge(badge, card));
                }
                badge_row->addStretch(1);
                card_layout->addLayout(badge_row);
            }
        } else {
            auto* problem = new QLabel(
                QStringLiteral("Cannot be used: %1\n%2").arg(plugin.problem, plugin.folder), card);
            problem->setTextFormat(Qt::PlainText);
            problem->setWordWrap(true);
            problem->setTextInteractionFlags(Qt::TextSelectableByMouse);
            card_layout->addWidget(problem);
        }
        plugins_layout->addWidget(card);
    }

    auto* footer_row = new QHBoxLayout;
    footer_row->setContentsMargins(0, 4, 0, 0);
    footer_row->setSpacing(10);
    auto* plugin_note = new QLabel(
        found.empty()
            ? QStringLiteral("No plugins yet. A plugin is a folder with a plugin.json in %1 "
                             "(docs/plugins.md).")
                  .arg(plugin_home)
            : QStringLiteral("User plugins folder: %1").arg(plugin_home),
        plugins_page);
    plugin_note->setWordWrap(true);
    plugin_note->setForegroundRole(QPalette::PlaceholderText);
    plugin_note->setTextInteractionFlags(Qt::TextSelectableByMouse);
    footer_row->addWidget(plugin_note, 1);
    auto* open_plugins = new QPushButton(QStringLiteral("Open plugin folder"), plugins_page);
    open_plugins->setObjectName(QStringLiteral("bench-settings-open-plugins"));
    open_plugins->setAutoDefault(false);
    connect(open_plugins, &QPushButton::clicked, this, [plugin_home] {
        QDir{}.mkpath(plugin_home);
        QDesktopServices::openUrl(QUrl::fromLocalFile(plugin_home));
    });
    footer_row->addWidget(open_plugins, 0, Qt::AlignVCenter);
    plugins_layout->addLayout(footer_row);
    plugins_layout->addStretch(1);
    add_page(QStringLiteral("Plugins"), plugins_page);
    if (scrobbling)
        add_page(QStringLiteral("Scrobbling"), scrobbling(this));
    if (!shortcuts.isEmpty()) {
        if (!scrobbling)
            add_page(QStringLiteral("Scrobbling"), new QWidget(this));
        shortcuts_ = new ShortcutSettings(shortcuts, this);
        add_page(tr("Shortcuts"), shortcuts_);
    }

    auto* save_note = new QLabel(this);
    save_note->setObjectName(QStringLiteral("bench-settings-save-note"));
    save_note->setWordWrap(true);
    save_note->setForegroundRole(QPalette::PlaceholderText);
    root->addWidget(save_note);
    connect(pages_, &QListWidget::currentRowChanged, save_note, [save_note](int row) {
        save_note->setText(SettingsSession::saveNote(static_cast<SettingsSession::Page>(row)));
        // Said only where a page does not wait for Save.
        save_note->setVisible(!save_note->text().isEmpty());
    });
    save_note->hide();
    pages_->setCurrentRow(0);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    buttons->setObjectName(QStringLiteral("bench-settings-buttons"));
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        if (shortcuts_ && !shortcuts_->apply()) {
            showPage(Page::shortcuts);
            return;
        }
        // Sharing without a password is not a thing to save.
        if (const auto refused = session_->save()) {
            showPage(static_cast<Page>(*refused));
            engine_password_->setFocus();
            return;
        }
        accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(buttons);
    connect(session_, &SettingsSession::changed, this, &SettingsDialog::sync);
    sync();
}

void SettingsDialog::bind(QCheckBox* box, const char* key) {
    const auto name = QLatin1String(key);
    connect(box, &QCheckBox::toggled, this, [this, name](const bool on) {
        if (!syncing_) {
            session_->setValue(name, on);
        }
    });
    syncs_.push_back([this, box, name] { box->setChecked(session_->value(name).toBool()); });
}

void SettingsDialog::bind(QLineEdit* field, const char* key) {
    const auto name = QLatin1String(key);
    connect(field, &QLineEdit::textChanged, this, [this, name](const QString& text) {
        if (!syncing_) {
            session_->setValue(name, text);
        }
    });
    syncs_.push_back([this, field, name] {
        if (const auto text = session_->value(name).toString(); field->text() != text) {
            field->setText(text);
        }
    });
}

void SettingsDialog::bind(QSpinBox* box, const char* key) {
    const auto name = QLatin1String(key);
    connect(box, &QSpinBox::valueChanged, this, [this, name](const int value) {
        if (!syncing_) {
            session_->setValue(name, value);
        }
    });
    syncs_.push_back([this, box, name] { box->setValue(session_->value(name).toInt()); });
}

void SettingsDialog::bind(QDoubleSpinBox* box, const char* key) {
    const auto name = QLatin1String(key);
    connect(box, &QDoubleSpinBox::valueChanged, this, [this, name](const double value) {
        if (!syncing_) {
            session_->setValue(name, value);
        }
    });
    syncs_.push_back([this, box, name] { box->setValue(session_->value(name).toDouble()); });
}

void SettingsDialog::bind(QComboBox* box, const std::vector<SettingsSession::Choice>& choices,
                          const char* key) {
    for (const auto& choice : choices) {
        box->addItem(choice.label, choice.value);
    }
    const auto name = QLatin1String(key);
    connect(box, &QComboBox::currentIndexChanged, this, [this, box, name] {
        if (!syncing_) {
            session_->setValue(name, box->currentData());
        }
    });
    syncs_.push_back([this, box, name] {
        box->setCurrentIndex(std::max(0, box->findData(session_->value(name))));
    });
}

void SettingsDialog::editPluginSettings(const Plugin& plugin) {
    // As the draft has them, else as they are saved.
    QVariantMap current;
    const auto keyOf = [](const QString& name, const PluginSetting& setting) {
        return setting.kind == PluginSetting::Kind::secret ? pluginSecretKey(name, setting.key)
                                                           : pluginSettingKey(name, setting.key);
    };
    for (const auto& setting : plugin.settings) {
        const auto key = keyOf(plugin.name, setting);
        current[setting.key] = session_->values().contains(key)
                                   ? session_->value(key)
                                   : pluginSettingValue(plugin.name, setting);
    }
    // Not held up for: the dialog answers when it closes.
    auto* dialog = new PluginSettingsDialog(plugin, current, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &QDialog::accepted, this, [this, dialog, keyOf, plugin, current] {
        for (const auto& setting : plugin.settings) {
            const auto edited = dialog->values().value(setting.key);
            if (edited != current.value(setting.key)) {
                session_->setValue(keyOf(plugin.name, setting), edited);
            }
        }
    });
    dialog->open();
}

void SettingsDialog::sync() {
    syncing_ = true;
    for (const auto& sync : syncs_) {
        sync();
    }
    syncing_ = false;
}

void SettingsDialog::editCustomBuffer() {
    showPage(Page::playback);
    buffer_profile_->setCurrentIndex(buffer_profile_->findData(QStringLiteral("custom")));
    buffer_capacity_->setFocus();
}

void SettingsDialog::focusReplayGainPreamp() {
    showPage(Page::playback);
    preamp_with_->setFocus();
}

void SettingsDialog::showNamingLayouts() {
    showPage(Page::naming);
    if (output_profiles_ != nullptr) {
        output_profiles_->showNamingLayouts();
    }
}

void SettingsDialog::showDestinationsOf(const QString& key) {
    showPage(Page::naming);
    if (output_profiles_ != nullptr) {
        output_profiles_->showDestinationsOf(key);
    }
}

void SettingsDialog::showPage(const Page page) {
    // The tabs of File operations open that page at the tab.
    QWidget* tab = nullptr;
    switch (page) {
    case Page::naming:
        tab = file_operations_->widget(0);
        break;
    case Page::replaygain:
        tab = replaygain_tab_;
        break;
    case Page::undo:
        tab = undo_tab_;
        break;
    default:
        break;
    }
    if (tab != nullptr) {
        file_operations_->setCurrentWidget(tab);
        pages_->setCurrentRow(static_cast<int>(Page::file_operations));
        return;
    }
    pages_->setCurrentRow(static_cast<int>(page));
}

void SettingsDialog::refreshEngines() {
    syncing_ = true;
    refreshEngineRows();
    {
        const QSignalBlocker blocker{engines_view_};
        // The engine elsewhere chosen -- one in the list -- else this
        // computer.
        int row = 0;
        for (int index = 1; index < engines_view_->count(); ++index) {
            if (engines_view_->item(index)->data(Qt::UserRole).toInt() ==
                session_->currentEngine()) {
                row = index;
            }
        }
        engines_view_->setCurrentRow(row);
    }
    syncing_ = false;
    showChosenEngine();
    showLibraryFolders();
}

void SettingsDialog::changeEvent(QEvent* event) {
    QDialog::changeEvent(event);
    if (event->type() == QEvent::PaletteChange && engines_view_ != nullptr) {
        refreshEngineRows();
    }
}

void SettingsDialog::refreshEngineRows() {
    const auto library = session_->libraryEngine();
    // Beneath each name: where it is, how it is, and whether it holds the
    // library.
    const auto beneath = [this, &library](const QString& where, const QString& address) {
        QStringList parts;
        if (!where.isEmpty()) {
            parts << where;
        }
        if (const auto state = engineState(address); !state.isEmpty()) {
            parts << state;
        }
        if (address == library) {
            parts << QStringLiteral("holds the library");
        }
        return parts.join(QStringLiteral("  \u00b7  "));
    };
    const QSignalBlocker blocker{engines_view_};
    const auto current = engines_view_->currentRow();
    engines_view_->clear();
    const auto add = [this](const QIcon& icon, const QString& name, const QString& second,
                            const QString& address, const int engine) {
        auto* item = new QListWidgetItem(icon, name, engines_view_);
        item->setData(second_line_role, second);
        item->setData(engine_address_role, address);
        item->setData(Qt::UserRole, engine);
    };
    const auto computer = svgIcon(QStringLiteral(":/melody/outputs/computer.svg"), palette());
    const auto server = svgIcon(QStringLiteral(":/melody/panels/server.svg"), palette());
    add(computer.isNull() ? QIcon::fromTheme(QStringLiteral("computer"),
                                             style()->standardIcon(QStyle::SP_ComputerIcon))
                          : computer,
        QStringLiteral("This computer"), beneath({}, QLatin1String(library_engine_local)),
        QLatin1String(library_engine_local), -1);
    const auto server_icon = server.isNull()
                                 ? QIcon::fromTheme(QStringLiteral("network-server"),
                                                    style()->standardIcon(QStyle::SP_DriveNetIcon))
                                 : server;
    for (int index = 0; index < session_->engineCount(); ++index) {
        const auto engine = session_->engineAt(index);
        add(server_icon, engine.label(),
            beneath(engine.label() == engine.address ? QString{} : engine.address, engine.address),
            engine.address, index);
    }
    const int rows = std::clamp(engines_view_->count(), 2, 4);
    engines_view_->setFixedHeight(rows * 44 + 6);
    engines_view_->setCurrentRow(std::clamp(current, 0, engines_view_->count() - 1));
}

QString SettingsDialog::engineState(const QString& address) const {
    for (int index = 0; index < library_folders_->count(); ++index) {
        const auto* page = library_folders_->widget(index);
        if (page->property("engine-address").toString() == address) {
            return page->property("engine-state").toString();
        }
    }
    return {};
}

void SettingsDialog::showChosenEngine() {
    // This computer chosen: nothing of an engine elsewhere to forget.
    const bool elsewhere = engines_view_->currentRow() > 0;
    forget_engine_->setEnabled(elsewhere);
    const auto* item = engines_view_->currentItem();
    const auto address = item != nullptr ? item->data(engine_address_role).toString()
                                         : QString::fromLatin1(library_engine_local);
    library_here_->setEnabled(address != session_->libraryEngine());
    bool watched = false;
    for (int index = 0; index < library_watch_->count(); ++index) {
        if (library_watch_->widget(index)->property("engine-address").toString() == address) {
            library_watch_->setCurrentIndex(index);
            watched = true;
        }
    }
    library_watch_->setVisible(watched);
    bool outputs = false;
    for (int index = 0; index < output_names_->count(); ++index) {
        if (output_names_->widget(index)->property("engine-address").toString() == address) {
            output_names_->setCurrentIndex(index);
            outputs = true;
        }
    }
    outputs_box_->setTitle(elsewhere
                               ? QStringLiteral("Outputs of %1").arg(session_->engine().label())
                               : QStringLiteral("Outputs of this computer's engine"));
    outputs_box_->setVisible(outputs);
}

void SettingsDialog::showLibraryFolders() {
    const auto library = session_->libraryEngine();
    const bool local = library == QLatin1String(library_engine_local);
    QString name = QStringLiteral("this computer");
    for (int index = 0; !local && index < session_->engineCount(); ++index) {
        if (session_->engineAt(index).address == library) {
            name = session_->engineAt(index).label();
        }
    }
    // Not to be taken for the paths above, which only say where its music
    // is reached from here: these are what its library holds.
    folders_box_->setTitle(QStringLiteral("Folders in the library of %1").arg(name));
    playlists_box_->setVisible(false);
    for (int index = 0; index < playlist_folders_->count(); ++index) {
        if (playlist_folders_->widget(index)->property("engine-address").toString() == library) {
            playlist_folders_->setCurrentIndex(index);
            playlists_box_->setTitle(QStringLiteral("Playlists of %1").arg(name));
            playlists_box_->setVisible(true);
        }
    }
    for (int index = 0; index < library_folders_->count(); ++index) {
        if (library_folders_->widget(index)->property("engine-address").toString() == library) {
            library_folders_->setCurrentIndex(index);
            return;
        }
    }
    folders_missing_->setText(
        QStringLiteral("%1 is not reached yet: its folders show once it is connected, after "
                       "Save.")
            .arg(name));
    library_folders_->setCurrentWidget(folders_missing_);
}

} // namespace trackknife::bench
