// SPDX-License-Identifier: GPL-3.0-only

#include "bench/setup_dialog.hpp"

#include "bench/dialog_helpers.hpp"
#include "bench/settings_keys.hpp"
#include "bench/two_line_delegate.hpp"
#include "workspace/color_scheme.hpp"

#include <QButtonGroup>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>

#include <tuple>

namespace trackknife::bench {
namespace {

constexpr int address_role = Qt::UserRole + 2;

// Quieter than the text around it: what explains, not what is asked.
void quiet(QLabel* label) {
    label->setWordWrap(true);
    label->setForegroundRole(QPalette::PlaceholderText);
}

} // namespace

SetupDialog::SetupDialog(std::unique_ptr<SetupSession> session, QWidget* parent)
    : QDialog(parent), session_(std::move(session)) {
    setObjectName(QStringLiteral("bench-setup"));
    setWindowTitle(tr("Welcome to Melody"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(24, 20, 24, 16);
    layout->setSpacing(6);

    auto* question = new QLabel(tr("Where is your music?"), this);
    auto font = question->font();
    font.setPointSizeF(font.pointSizeF() * 1.35);
    font.setWeight(QFont::DemiBold);
    question->setFont(font);
    layout->addWidget(question);
    auto* explained = new QLabel(tr("Melody finds the engines on this network. Choose the one "
                                    "that keeps your library."),
                                 this);
    quiet(explained);
    layout->addWidget(explained);
    layout->addSpacing(10);

    engines_ = new QListWidget(this);
    engines_->setObjectName(QStringLiteral("bench-setup-engines"));
    engines_->setItemDelegate(new TwoLineDelegate(engines_));
    engines_->setIconSize(QSize{32, 32});
    engines_->setSelectionMode(QAbstractItemView::SingleSelection);
    engines_->setMinimumHeight(4 * 46);
    layout->addWidget(engines_, 1);

    warning_ = new QLabel(this);
    warning_->setObjectName(QStringLiteral("bench-setup-warning"));
    quiet(warning_);
    warning_->setVisible(false);
    layout->addWidget(warning_);

    // An engine not found, by its address: asked for when wanted.
    by_address_ = new QToolButton(this);
    by_address_->setObjectName(QStringLiteral("bench-setup-by-address"));
    by_address_->setText(tr("Add one by its address…"));
    by_address_->setAutoRaise(true);
    layout->addWidget(by_address_, 0, Qt::AlignLeft);
    typed_row_ = new QWidget(this);
    auto* typed = new QHBoxLayout(typed_row_);
    typed->setContentsMargins(0, 0, 0, 0);
    address_ = new QLineEdit(typed_row_);
    address_->setObjectName(QStringLiteral("bench-setup-address"));
    address_->setPlaceholderText(tr("host, or host:port"));
    auto* add = new QPushButton(tr("Add"), typed_row_);
    add->setObjectName(QStringLiteral("bench-setup-add"));
    add->setEnabled(false);
    add->setAutoDefault(false);
    typed->addWidget(address_, 1);
    typed->addWidget(add);
    typed_row_->setVisible(false);
    layout->addWidget(typed_row_);
    connect(by_address_, &QToolButton::clicked, this, [this] {
        by_address_->setVisible(false);
        typed_row_->setVisible(true);
        address_->setFocus();
    });
    connect(address_, &QLineEdit::textChanged, add,
            [add](const QString& text) { add->setEnabled(!text.trimmed().isEmpty()); });
    connect(add, &QPushButton::clicked, this, &SetupDialog::addTyped);
    address_->installEventFilter(this);

    // The password, once an engine elsewhere is chosen.
    password_row_ = new QWidget(this);
    auto* password_layout = new QVBoxLayout(password_row_);
    password_layout->setContentsMargins(0, 10, 0, 0);
    password_layout->setSpacing(4);
    password_label_ = new QLabel(password_row_);
    password_layout->addWidget(password_label_);
    auto* password_line = new QHBoxLayout;
    password_line->setContentsMargins(0, 0, 0, 0);
    password_line->setSpacing(6);
    password_ = new QLineEdit(password_row_);
    password_->setObjectName(QStringLiteral("bench-setup-password"));
    password_->setEchoMode(QLineEdit::Password);
    password_label_->setBuddy(password_);
    auto* reveal = new QToolButton(password_row_);
    reveal->setObjectName(QStringLiteral("bench-setup-password-reveal"));
    reveal->setText(tr("Show"));
    reveal->setCheckable(true);
    reveal->setAutoRaise(true);
    reveal->setCursor(Qt::PointingHandCursor);
    connect(reveal, &QToolButton::toggled, password_, [this, reveal](const bool shown) {
        password_->setEchoMode(shown ? QLineEdit::Normal : QLineEdit::Password);
        reveal->setText(shown ? tr("Hide") : tr("Show"));
    });
    password_line->addWidget(password_, 1);
    password_line->addWidget(reveal);
    password_layout->addLayout(password_line);
    auto* shared = new QLabel(tr("The one all your engines share. This computer's engine takes "
                                 "it too, so they can play for each other."),
                              password_row_);
    quiet(shared);
    password_layout->addWidget(shared);
    password_row_->setVisible(false);
    layout->addWidget(password_row_);

    problem_ = new ErrorBanner(this);
    problem_->setObjectName(QStringLiteral("bench-setup-problem"));
    problem_->setVisible(false);
    layout->addWidget(problem_);

    layout->addSpacing(12);
    // How it looks, chosen here as well: shown at once, kept at once.
    auto* bottom = new QHBoxLayout;
    auto* schemes = new QButtonGroup(this);
    const auto chosen_scheme = chosenColorScheme();
    for (const auto& [label, name, scheme] :
         {std::tuple{tr("Light"), QStringLiteral("light"), ColorScheme::light},
          std::tuple{tr("Dark"), QStringLiteral("dark"), ColorScheme::dark},
          std::tuple{tr("System"), QStringLiteral("system"), ColorScheme::system}}) {
        auto* button = new QToolButton(this);
        button->setObjectName(QStringLiteral("bench-setup-scheme-") + name);
        button->setText(label);
        button->setCheckable(true);
        button->setChecked(scheme == chosen_scheme);
        button->setAutoRaise(true);
        schemes->addButton(button);
        bottom->addWidget(button);
        connect(button, &QToolButton::clicked, this, [name, scheme] {
            QSettings{}.setValue(QLatin1String(color_scheme_key), name);
            ColorSchemes::instance().apply(scheme);
        });
    }
    bottom->addStretch(1);
    auto* buttons = new QDialogButtonBox(this);
    start_ = buttons->addButton(tr("Start"), QDialogButtonBox::AcceptRole);
    start_->setObjectName(QStringLiteral("bench-setup-start"));
    start_->setDefault(true);
    buttons->addButton(tr("Later"), QDialogButtonBox::RejectRole)
        ->setObjectName(QStringLiteral("bench-setup-later"));
    bottom->addWidget(buttons);
    layout->addLayout(bottom);
    connect(buttons, &QDialogButtonBox::accepted, this, &SetupDialog::tryStart);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    connect(session_.get(), &SetupSession::changed, this, &SetupDialog::refresh);
    // A problem is said until what it was about changes.
    connect(engines_, &QListWidget::currentRowChanged, this, [this] {
        sayProblem({});
        refreshPassword();
    });
    connect(password_, &QLineEdit::textChanged, this, [this] { sayProblem({}); });
    refresh();
    resize(460, sizeHint().height());
}

bool SetupDialog::eventFilter(QObject* watched, QEvent* event) {
    if (watched == address_ && event->type() == QEvent::KeyPress) {
        const auto key = static_cast<QKeyEvent*>(event)->key();
        if (key == Qt::Key_Return || key == Qt::Key_Enter) {
            addTyped();
            return true;
        }
    }
    return QDialog::eventFilter(watched, event);
}

void SetupDialog::refresh() {
    const auto keep = chosen();
    const QSignalBlocker quietly{engines_};
    engines_->clear();
    auto* here =
        new QListWidgetItem(QIcon::fromTheme(QStringLiteral("computer"),
                                             style()->standardIcon(QStyle::SP_ComputerIcon)),
                            tr("This computer"), engines_);
    here->setData(second_line_role, tr("Its own folders, played here"));
    here->setData(address_role, QLatin1String(SettingsKeys::library_engine_local));
    const auto server = QIcon::fromTheme(QStringLiteral("network-server"),
                                         style()->standardIcon(QStyle::SP_DriveNetIcon));
    for (const auto& found : session_->found()) {
        auto* item = new QListWidgetItem(server, found.label, engines_);
        item->setData(second_line_role,
                      found.label == found.address ? tr("Added by its address") : found.address);
        item->setData(address_role, found.address);
    }
    engines_->setCurrentRow(0);
    for (int row = 0; row < engines_->count(); ++row) {
        if (engines_->item(row)->data(address_role).toString() == keep) {
            engines_->setCurrentRow(row);
        }
    }
    const auto warning = session_->warning();
    warning_->setText(warning);
    warning_->setVisible(!warning.isEmpty());
    // Nothing found: the address is the way, offered at once.
    if (!warning.isEmpty() && by_address_->isVisible()) {
        by_address_->click();
    }
    refreshPassword();
}

void SetupDialog::refreshPassword() {
    const auto library = chosen();
    const bool elsewhere = library != QLatin1String(SettingsKeys::library_engine_local);
    password_label_->setText(tr("%1's password:").arg(session_->labelOf(library)));
    password_row_->setVisible(elsewhere);
}

void SetupDialog::addTyped() {
    const auto text = address_->text().trimmed();
    if (!session_->addAddress(text)) {
        sayProblem(tr("%1 is no address: a host, or host:port").arg(text));
        return;
    }
    address_->clear();
    // The one typed is the one meant.
    for (int row = 0; row < engines_->count(); ++row) {
        if (engines_->item(row)->data(address_role).toString().startsWith(text)) {
            engines_->setCurrentRow(row);
        }
    }
    password_->setFocus();
}

QString SetupDialog::chosen() const {
    const auto* item = engines_->currentItem();
    return item != nullptr ? item->data(address_role).toString()
                           : QLatin1String(SettingsKeys::library_engine_local);
}

void SetupDialog::sayProblem(const QString& problem) {
    problem_->setText(problem);
    problem_->setVisible(!problem.isEmpty());
}

void SetupDialog::tryStart() {
    const auto library = chosen();
    if (library == QLatin1String(SettingsKeys::library_engine_local)) {
        accept();
        return;
    }
    // An engine elsewhere is reached with the password, and only with it.
    const auto label = session_->labelOf(library);
    if (password_->text().trimmed().isEmpty()) {
        sayProblem(tr("%1 wants the password your engines share.").arg(label));
        password_->setFocus();
        return;
    }
    start_->setEnabled(false);
    sayProblem(tr("Asking %1…").arg(label));
    session_->check(library, password_->text().trimmed(),
                    [self = QPointer{this}, library](const QString& problem) {
                        if (!self) {
                            return;
                        }
                        self->start_->setEnabled(true);
                        // Chosen otherwise meanwhile: asked again on Start.
                        if (self->chosen() != library) {
                            return;
                        }
                        if (problem.isEmpty()) {
                            self->accept();
                            return;
                        }
                        self->sayProblem(problem);
                        self->password_->setFocus();
                        self->password_->selectAll();
                    });
}

void SetupDialog::save() const {
    const auto library = chosen();
    // This computer alone: no password, its engine kept to it.
    session_->save(library == QLatin1String(SettingsKeys::library_engine_local) ? QString{}
                                                                                : password_->text(),
                   library);
}

} // namespace trackknife::bench
