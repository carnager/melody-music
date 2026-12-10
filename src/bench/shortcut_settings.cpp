// SPDX-License-Identifier: GPL-3.0-only
#include "bench/shortcut_settings.hpp"
#include "bench/dialog_helpers.hpp"
#include "bench/themed_icon.hpp"
#include "workspace/shortcut_session.hpp"

#include <QAction>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QToolButton>
#include <QVBoxLayout>

#include <utility>
#include <vector>

namespace trackknife::bench {

ShortcutSettings::ShortcutSettings(const QList<QAction*>& actions, QWidget* parent)
    : QWidget(parent), actions_(actions) {
    std::vector<ShortcutSession::Command> commands;
    for (auto* action : actions) {
        auto label = action->text();
        label.remove('&');
        commands.push_back({action->objectName(), label, action->shortcut(),
                            QKeySequence(action->property("shortcut-default").toString(),
                                         QKeySequence::PortableText)});
    }
    session_ = new ShortcutSession(std::move(commands), this);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(10);

    auto* note = new QLabel(
        tr("Click a shortcut and press the new keys. Clear it to disable it. Changes take effect "
           "on Save. Shortcuts operate within Melody, not across the desktop."),
        this);
    note->setWordWrap(true);
    note->setForegroundRole(QPalette::PlaceholderText);
    layout->addWidget(note);

    auto* filter = new QLineEdit(this);
    filter->setObjectName(QStringLiteral("shortcut-filter"));
    filter->setPlaceholderText(tr("Filter commands or shortcuts…"));
    filter->setClearButtonEnabled(true);
    filter->setMaximumWidth(340);
    layout->addWidget(filter);

    auto* form = new QFormLayout;
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(6);
    struct FilterRow {
        QString label;
        QLabel* label_widget{nullptr};
        QWidget* field_widget{nullptr};
        QKeySequenceEdit* edit{nullptr};
    };
    auto filter_rows = std::make_shared<std::vector<FilterRow>>();
    for (int row = 0; const auto& command : session_->commands()) {
        auto* row_widget = new QWidget(this);
        auto* row_layout = new QHBoxLayout(row_widget);
        row_layout->setContentsMargins(0, 0, 0, 0);
        row_layout->setSpacing(4);
        auto* edit = new QKeySequenceEdit(command.key, row_widget);
        edit->setObjectName(QStringLiteral("shortcut-") + command.id);
        edit->setAccessibleName(command.label);
        edit->setMaximumWidth(220);
        auto* clear = new QToolButton(row_widget);
        clear->setAutoRaise(true);
        clear->setIcon(themedIcon(u"edit-clear|window-close|sp:SP_DialogResetButton"));
        clear->setToolTip(tr("Clear shortcut"));
        clear->setAccessibleName(tr("Clear %1 shortcut").arg(command.label));
        clear->setFixedSize(24, 24);
        clear->setEnabled(!command.key.isEmpty());
        connect(clear, &QToolButton::clicked, edit, &QKeySequenceEdit::clear);
        connect(edit, &QKeySequenceEdit::keySequenceChanged, this,
                [this, row, clear](const QKeySequence& key) {
                    clear->setEnabled(!key.isEmpty());
                    session_->setKey(row, key);
                });
        row_layout->addWidget(edit);
        row_layout->addWidget(clear);
        row_layout->addStretch(1);

        auto* label = new QLabel(command.label + QLatin1Char(':'), this);
        label->setBuddy(edit);
        form->addRow(label, row_widget);
        edits_.append(edit);
        filter_rows->push_back(FilterRow{
            .label = command.label,
            .label_widget = label,
            .field_widget = row_widget,
            .edit = edit,
        });
        ++row;
    }
    connect(filter, &QLineEdit::textChanged, this, [filter_rows](const QString& needle) {
        const auto trimmed = needle.trimmed();
        for (const auto& entry : *filter_rows) {
            const auto key_text = entry.edit->keySequence().toString(QKeySequence::NativeText);
            const bool match = trimmed.isEmpty() ||
                               entry.label.contains(trimmed, Qt::CaseInsensitive) ||
                               key_text.contains(trimmed, Qt::CaseInsensitive);
            entry.label_widget->setVisible(match);
            entry.field_widget->setVisible(match);
        }
    });
    layout->addLayout(form);

    error_ = new ErrorBanner(this);
    error_->setObjectName(QStringLiteral("shortcut-conflict"));
    error_->hide();
    layout->addWidget(error_);

    auto* actions_row = new QHBoxLayout;
    actions_row->setContentsMargins(0, 4, 0, 0);
    auto* reset = new QPushButton(tr("Restore defaults"), this);
    reset->setObjectName(QStringLiteral("shortcut-restore-defaults"));
    reset->setAutoDefault(false);
    connect(reset, &QPushButton::clicked, session_, &ShortcutSession::restoreDefaults);
    actions_row->addWidget(reset);
    actions_row->addStretch(1);
    layout->addLayout(actions_row);
    layout->addStretch();
    connect(session_, &ShortcutSession::changed, this, &ShortcutSettings::sync);
}

void ShortcutSettings::sync() {
    for (qsizetype row = 0; row < edits_.size(); ++row) {
        const auto& key = session_->commands()[static_cast<std::size_t>(row)].key;
        if (edits_[row]->keySequence() != key) {
            const QSignalBlocker blocker{edits_[row]};
            edits_[row]->setKeySequence(key);
        }
    }
    const auto err = session_->error();
    error_->setText(err);
    error_->setVisible(!err.isEmpty());
}

bool ShortcutSettings::apply() {
    if (!session_->apply()) {
        return false;
    }
    for (qsizetype row = 0; row < actions_.size(); ++row) {
        actions_[row]->setShortcut(session_->commands()[static_cast<std::size_t>(row)].key);
    }
    return true;
}

} // namespace trackknife::bench
