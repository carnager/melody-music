// SPDX-License-Identifier: GPL-3.0-only

#include "bench/plugin_settings_dialog.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QStyle>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <limits>
#include <utility>
#include <vector>

namespace trackknife::bench {
namespace {

// What is said of a setting beneath it: its help, and its page as a link.
[[nodiscard]] QLabel* caption(const PluginSetting& setting, QWidget* parent) {
    QStringList lines;
    if (!setting.help.isEmpty()) {
        lines << setting.help.toHtmlEscaped();
    }
    if (!setting.link.isEmpty()) {
        const QUrl url{setting.link};
        auto shown = url.host() + url.path();
        if (shown.endsWith(QLatin1Char('/'))) {
            shown.chop(1);
        }
        lines << QStringLiteral("<a href=\"%1\">%2</a>")
                     .arg(setting.link.toHtmlEscaped(), shown.toHtmlEscaped());
    }
    if (lines.isEmpty()) {
        return nullptr;
    }
    auto* label = new QLabel(lines.join(QStringLiteral("<br>")), parent);
    label->setTextFormat(Qt::RichText);
    label->setWordWrap(true);
    label->setForegroundRole(QPalette::PlaceholderText);
    label->setOpenExternalLinks(true);
    label->setTextInteractionFlags(Qt::TextBrowserInteraction);
    return label;
}

} // namespace

PluginSettingsDialog::PluginSettingsDialog(const Plugin& plugin, QVariantMap current,
                                           QWidget* parent)
    : QDialog(parent), values_(std::move(current)) {
    setObjectName(QStringLiteral("bench-plugin-settings-%1").arg(plugin.name));
    setWindowTitle(QStringLiteral("%1 Settings").arg(plugin.title));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(12);
    if (!plugin.description.isEmpty()) {
        auto* about = new QLabel(plugin.description, this);
        about->setTextFormat(Qt::PlainText);
        about->setWordWrap(true);
        about->setForegroundRole(QPalette::PlaceholderText);
        layout->addWidget(about);
    }

    auto* scroll = new QScrollArea(this);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* body = new QWidget(scroll);
    auto* body_layout = new QVBoxLayout(body);
    body_layout->setContentsMargins(0, 0, 0, 0);
    body_layout->setSpacing(8);
    scroll->setWidget(body);
    layout->addWidget(scroll, 1);

    // Settings in their order, except that what needs an optional feature
    // is beneath that feature's toggle, indented, and greyed with it off.
    // Beneath a toggle is beneath its text.
    const auto toggle_indent = style()->pixelMetric(QStyle::PM_IndicatorWidth) +
                               style()->pixelMetric(QStyle::PM_CheckBoxLabelSpacing);
    // Each field's label, and how far in its form is: the fields line up.
    std::vector<std::pair<QLabel*, int>> labels;
    QFormLayout* form = nullptr;
    const auto formIn = [&form, body_layout]() {
        if (form == nullptr) {
            form = new QFormLayout;
            form->setContentsMargins(0, 0, 0, 0);
            body_layout->addLayout(form);
        }
        return form;
    };
    const auto addField = [this, &plugin, &labels, toggle_indent](const PluginSetting& setting,
                                                                  QFormLayout* into, QWidget* owner,
                                                                  const int indent) -> QCheckBox* {
        const auto name =
            QStringLiteral("bench-settings-plugin-%1-%2").arg(plugin.name, setting.key);
        const auto value = values_.value(setting.key, setting.fallback);
        QWidget* row_widget = nullptr;
        QWidget* input_widget = nullptr;
        QCheckBox* toggle = nullptr;
        switch (setting.kind) {
        case PluginSetting::Kind::text: {
            auto* edit = new QLineEdit(value.toString(), owner);
            edit->setPlaceholderText(setting.fallback.toString());
            connect(edit, &QLineEdit::textEdited, this,
                    [this, key = setting.key](const QString& text) { values_[key] = text; });
            row_widget = edit;
            input_widget = edit;
            break;
        }
        case PluginSetting::Kind::secret: {
            auto* row = new QWidget(owner);
            auto* row_layout = new QHBoxLayout(row);
            row_layout->setContentsMargins(0, 0, 0, 0);
            row_layout->setSpacing(6);
            auto* edit = new QLineEdit(value.toString(), row);
            edit->setEchoMode(QLineEdit::Password);
            connect(edit, &QLineEdit::textEdited, this,
                    [this, key = setting.key](const QString& text) { values_[key] = text; });
            auto* reveal = new QToolButton(row);
            reveal->setObjectName(name + QStringLiteral("-reveal"));
            reveal->setText(tr("Show"));
            reveal->setCheckable(true);
            reveal->setAutoRaise(true);
            connect(reveal, &QToolButton::toggled, edit, [edit, reveal](const bool shown) {
                edit->setEchoMode(shown ? QLineEdit::Normal : QLineEdit::Password);
                reveal->setText(shown ? tr("Hide") : tr("Show"));
            });
            row_layout->addWidget(edit, 1);
            row_layout->addWidget(reveal);
            row_widget = row;
            input_widget = edit;
            break;
        }
        case PluginSetting::Kind::toggle: {
            toggle = new QCheckBox(setting.label, owner);
            toggle->setChecked(value.toBool());
            connect(toggle, &QCheckBox::toggled, this,
                    [this, key = setting.key](const bool on) { values_[key] = on; });
            row_widget = toggle;
            input_widget = toggle;
            break;
        }
        case PluginSetting::Kind::choice: {
            auto* combo = new QComboBox(owner);
            combo->addItems(setting.choices);
            combo->setCurrentText(value.toString());
            connect(combo, &QComboBox::currentTextChanged, this,
                    [this, key = setting.key](const QString& text) { values_[key] = text; });
            row_widget = combo;
            input_widget = combo;
            break;
        }
        case PluginSetting::Kind::number: {
            auto* spin = new QSpinBox(owner);
            spin->setRange(setting.min.value_or(std::numeric_limits<int>::min()),
                           setting.max.value_or(std::numeric_limits<int>::max()));
            spin->setValue(value.toInt());
            connect(spin, &QSpinBox::valueChanged, this,
                    [this, key = setting.key](const int number) { values_[key] = number; });
            row_widget = spin;
            input_widget = spin;
            break;
        }
        case PluginSetting::Kind::multiline: {
            auto* edit = new QPlainTextEdit(value.toString(), owner);
            edit->setPlaceholderText(setting.fallback.toString());
            edit->setTabChangesFocus(true);
            edit->setFixedHeight(edit->fontMetrics().lineSpacing() * 4 + 14);
            connect(edit, &QPlainTextEdit::textChanged, this,
                    [this, edit, key = setting.key] { values_[key] = edit->toPlainText(); });
            row_widget = edit;
            input_widget = edit;
            break;
        }
        case PluginSetting::Kind::folder: {
            auto* row = new QWidget(owner);
            auto* row_layout = new QHBoxLayout(row);
            row_layout->setContentsMargins(0, 0, 0, 0);
            row_layout->setSpacing(6);
            auto* edit = new QLineEdit(value.toString(), row);
            edit->setPlaceholderText(setting.fallback.toString());
            connect(edit, &QLineEdit::textEdited, this,
                    [this, key = setting.key](const QString& text) { values_[key] = text; });
            auto* browse = new QPushButton(tr("Browse…"), row);
            browse->setObjectName(name + QStringLiteral("-browse"));
            browse->setAutoDefault(false);
            connect(browse, &QPushButton::clicked, this,
                    [this, edit, key = setting.key, label = setting.label] {
                        auto* chooser = new QFileDialog(this, label,
                                                        edit->text().trimmed().isEmpty()
                                                            ? QDir::homePath()
                                                            : edit->text().trimmed());
                        chooser->setFileMode(QFileDialog::Directory);
                        chooser->setOption(QFileDialog::ShowDirsOnly, true);
                        chooser->setWindowModality(Qt::WindowModal);
                        chooser->setAttribute(Qt::WA_DeleteOnClose);
                        connect(chooser, &QFileDialog::fileSelected, edit,
                                [this, edit, key](const QString& folder) {
                                    edit->setText(folder);
                                    values_[key] = folder;
                                });
                        chooser->open();
                    });
            row_layout->addWidget(edit, 1);
            row_layout->addWidget(browse);
            row_widget = row;
            input_widget = edit;
            break;
        }
        }
        input_widget->setObjectName(name);
        input_widget->setToolTip(setting.help);
        // A toggle is its own label.
        if (toggle != nullptr) {
            into->addRow(toggle);
        } else {
            auto* label = new QLabel(setting.label + QLatin1Char(':'), owner);
            label->setBuddy(input_widget);
            labels.emplace_back(label, indent);
            into->addRow(label, row_widget);
        }
        if (auto* said = caption(setting, owner); said != nullptr) {
            said->setObjectName(name + QStringLiteral("-caption"));
            if (toggle != nullptr) {
                said->setContentsMargins(toggle_indent, 0, 0, 0);
                into->addRow(said);
            } else {
                into->addRow(QString{}, said);
            }
        }
        return toggle;
    };
    for (const auto& setting : plugin.settings) {
        if (!setting.needs.isEmpty()) {
            continue;
        }
        auto* toggle = addField(setting, formIn(), body, 0);
        const auto needing = std::ranges::any_of(
            plugin.settings, [&setting](const auto& other) { return other.needs == setting.key; });
        if (toggle == nullptr || !needing) {
            continue;
        }
        auto* options = new QWidget(body);
        options->setObjectName(
            QStringLiteral("bench-settings-plugin-%1-%2-options").arg(plugin.name, setting.key));
        auto* options_form = new QFormLayout(options);
        options_form->setContentsMargins(toggle_indent, 0, 0, 0);
        for (const auto& dependent : plugin.settings) {
            if (dependent.needs == setting.key) {
                addField(dependent, options_form, options, toggle_indent);
            }
        }
        body_layout->addWidget(options);
        options->setEnabled(toggle->isChecked());
        connect(toggle, &QCheckBox::toggled, options, &QWidget::setEnabled);
        // What follows is in a form of its own, beneath these.
        form = nullptr;
    }
    int widest = 0;
    for (const auto& [label, indent] : labels) {
        widest = std::max(widest, label->sizeHint().width() + indent);
    }
    for (const auto& [label, indent] : labels) {
        label->setMinimumWidth(widest - indent);
    }
    body_layout->addStretch(1);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->setObjectName(QStringLiteral("bench-plugin-settings-buttons"));
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);

    const auto preferred_body = body->sizeHint();
    const auto preferred_height = std::min(preferred_body.height() + 120, 620);
    resize(std::max(preferred_body.width() + 56, 460), std::max(preferred_height, 220));
}

} // namespace trackknife::bench
