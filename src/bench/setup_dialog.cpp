// SPDX-License-Identifier: GPL-3.0-only

#include "bench/setup_dialog.hpp"

#include "bench/settings_keys.hpp"

#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QVBoxLayout>

namespace trackknife::bench {

SetupDialog::SetupDialog(std::unique_ptr<SetupSession> session, QWidget* parent)
    : QDialog(parent), session_(std::move(session)) {
    setObjectName(QStringLiteral("bench-setup"));
    setWindowTitle(tr("Welcome to Melody"));
    auto* layout = new QVBoxLayout(this);
    auto* intro = new QLabel(
        tr("melodyd plays your music and keeps the library: on this computer, and on every "
           "other machine that runs it. Engines on this network find each other."),
        this);
    intro->setWordWrap(true);
    layout->addWidget(intro);

    auto* password_label = new QLabel(tr("The password your engines share:"), this);
    layout->addWidget(password_label);
    password_ = new QLineEdit(this);
    password_->setObjectName(QStringLiteral("bench-setup-password"));
    password_->setEchoMode(QLineEdit::Password);
    password_->setPlaceholderText(tr("Empty: this computer alone"));
    password_label->setBuddy(password_);
    layout->addWidget(password_);

    auto* engines_label = new QLabel(tr("The library is on:"), this);
    layout->addWidget(engines_label);
    engines_ = new QListWidget(this);
    engines_->setObjectName(QStringLiteral("bench-setup-engines"));
    engines_label->setBuddy(engines_);
    layout->addWidget(engines_, 1);

    warning_ = new QLabel(this);
    warning_->setObjectName(QStringLiteral("bench-setup-warning"));
    warning_->setWordWrap(true);
    warning_->setVisible(false);
    layout->addWidget(warning_);

    auto* typed = new QHBoxLayout;
    address_ = new QLineEdit(this);
    address_->setObjectName(QStringLiteral("bench-setup-address"));
    address_->setPlaceholderText(tr("Another engine's address: host or host:port"));
    auto* add = new QPushButton(tr("Add"), this);
    add->setObjectName(QStringLiteral("bench-setup-add"));
    add->setEnabled(false);
    typed->addWidget(address_, 1);
    typed->addWidget(add);
    layout->addLayout(typed);
    connect(address_, &QLineEdit::textChanged, add,
            [add](const QString& text) { add->setEnabled(!text.trimmed().isEmpty()); });
    const auto add_typed = [this] {
        const auto text = address_->text();
        if (session_->addAddress(text)) {
            address_->clear();
            // The one typed is the one meant.
            for (int row = 0; row < engines_->count(); ++row) {
                if (engines_->item(row)->data(Qt::UserRole).toString().startsWith(text.trimmed())) {
                    engines_->setCurrentRow(row);
                }
            }
        }
    };
    connect(add, &QPushButton::clicked, this, add_typed);
    connect(address_, &QLineEdit::returnPressed, this, add_typed);

    auto* buttons = new QDialogButtonBox(this);
    start_ = buttons->addButton(tr("Start"), QDialogButtonBox::AcceptRole);
    start_->setObjectName(QStringLiteral("bench-setup-start"));
    start_->setDefault(true);
    buttons->addButton(tr("Later"), QDialogButtonBox::RejectRole)
        ->setObjectName(QStringLiteral("bench-setup-later"));
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    connect(session_.get(), &SetupSession::changed, this, &SetupDialog::refresh);
    connect(engines_, &QListWidget::currentRowChanged, this, &SetupDialog::refreshStart);
    connect(password_, &QLineEdit::textChanged, this, &SetupDialog::refreshStart);
    refresh();
    resize(480, 420);
}

void SetupDialog::refresh() {
    const auto keep = chosen();
    engines_->clear();
    auto* here = new QListWidgetItem(tr("This computer"), engines_);
    here->setData(Qt::UserRole, QLatin1String(SettingsKeys::library_engine_local));
    for (const auto& found : session_->found()) {
        auto* item =
            new QListWidgetItem(found.label == found.address
                                    ? found.address
                                    : QStringLiteral("%1 — %2").arg(found.label, found.address),
                                engines_);
        item->setData(Qt::UserRole, found.address);
    }
    engines_->setCurrentRow(0);
    for (int row = 0; row < engines_->count(); ++row) {
        if (engines_->item(row)->data(Qt::UserRole).toString() == keep) {
            engines_->setCurrentRow(row);
        }
    }
    const auto warning = session_->warning();
    warning_->setText(warning);
    warning_->setVisible(!warning.isEmpty());
    refreshStart();
}

QString SetupDialog::chosen() const {
    const auto* item = engines_->currentItem();
    return item != nullptr ? item->data(Qt::UserRole).toString()
                           : QLatin1String(SettingsKeys::library_engine_local);
}

void SetupDialog::refreshStart() {
    // An engine elsewhere is reached with the password, and only with it.
    const bool elsewhere = chosen() != QLatin1String(SettingsKeys::library_engine_local);
    const bool ready = !elsewhere || !password_->text().trimmed().isEmpty();
    start_->setEnabled(ready);
    start_->setToolTip(ready ? QString{} : tr("Give the password the engine elsewhere wants"));
}

void SetupDialog::save() const { session_->save(password_->text(), chosen()); }

} // namespace trackknife::bench
