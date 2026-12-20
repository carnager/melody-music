// SPDX-License-Identifier: GPL-3.0-only

#include "bench/bench_main_window.hpp"
#include "bench/dialog_helpers.hpp"
#include "workspace/lastfm_settings_session.hpp"
#include "workspace/listenbrainz_settings_session.hpp"

#include <QCheckBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QVBoxLayout>

namespace trackknife::bench {
namespace {

void showField(QLineEdit* field, const QString& text) {
    if (field->text() != text) {
        const QSignalBlocker blocker{field};
        field->setText(text);
    }
}

struct EngineRow {
    QHBoxLayout* line;
    QLabel* state;
    QPushButton* use;
};

EngineRow addEngineRow(QFormLayout* form, ScrobblingSettings* session, int row) {
    const auto& engine = session->engines()[static_cast<std::size_t>(row)];
    auto* line = new QHBoxLayout;
    auto* state = new QLabel(form->parentWidget());
    state->setObjectName(engine.id + QStringLiteral("-state"));
    auto* use = new QPushButton(QStringLiteral("Use this account"), form->parentWidget());
    use->setObjectName(engine.id + QStringLiteral("-use"));
    line->addWidget(state, 1);
    line->addWidget(use);
    form->insertRow(row, engine.name + QStringLiteral(":"), line);
    QObject::connect(use, &QPushButton::clicked, session,
                     [session, row] { session->useAccount(row); });
    return {line, state, use};
}

} // namespace

// The Scrobbling page: ListenBrainz first, Last.fm after.
QWidget* BenchMainWindow::buildScrobblingSettings(QWidget* parent) {
    auto* page = new QWidget(parent);
    page->setObjectName(QStringLiteral("scrobbling-settings"));
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(12);
    auto* listenbrainz = new SectionCard(QStringLiteral("ListenBrainz"), page);
    listenbrainz->bodyLayout()->addWidget(buildListenBrainzSettings(listenbrainz));
    layout->addWidget(listenbrainz);
    auto* lastfm = new SectionCard(QStringLiteral("Last.fm"), page);
    lastfm->bodyLayout()->addWidget(buildLastFmSettings(lastfm));
    layout->addWidget(lastfm);
    layout->addStretch(1);
    return page;
}

QWidget* BenchMainWindow::buildListenBrainzSettings(QWidget* parent) {
    auto* page = new QWidget(parent);
    page->setObjectName(QStringLiteral("listenbrainz-settings"));
    auto* session = new ListenBrainzSettingsSession(*workspace_, page);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* note = new QLabel(
        QStringLiteral("Listens go to ListenBrainz, or to a server of your own that speaks its "
                       "API. Hand the account to an engine and it submits what it plays, with "
                       "Melody closed too; your token is on your ListenBrainz settings page."),
        page);
    note->setWordWrap(true);
    note->setForegroundRole(QPalette::PlaceholderText);
    layout->addWidget(note);
    auto* form = new QFormLayout;
    auto* server = new QLineEdit(page);
    server->setObjectName(QStringLiteral("listenbrainz-server"));
    server->setPlaceholderText(QString::fromLatin1(ListenBrainzSettingsSession::default_server));
    auto* token = new QLineEdit(page);
    token->setObjectName(QStringLiteral("listenbrainz-token"));
    token->setEchoMode(QLineEdit::Password);
    form->addRow(QStringLiteral("Server:"), server);
    form->addRow(QStringLiteral("User token:"), token);
    layout->addLayout(form);
    auto* library_only = new QCheckBox(QStringLiteral("Only submit tracks in the library"), page);
    library_only->setObjectName(QStringLiteral("listenbrainz-library-only"));
    library_only->setToolTip(
        QStringLiteral("Files played from elsewhere and streams are not submitted. Applies "
                       "to every engine below."));
    layout->addWidget(library_only);

    auto* engines = new QWidget(page);
    engines->setObjectName(QStringLiteral("listenbrainz-engines"));
    auto* engines_form = new QFormLayout(engines);
    engines_form->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(engines);

    const auto sync = [session, server, token, library_only] {
        showField(server, session->server());
        showField(token, session->token());
        {
            const QSignalBlocker blocker{library_only};
            library_only->setChecked(session->libraryOnly());
        }
    };
    connect(session, &ListenBrainzSettingsSession::changed, page, sync);
    for (std::size_t row = 0; row < session->engines().size(); ++row) {
        const auto index = static_cast<int>(row);
        const auto widgets = addEngineRow(engines_form, session, index);
        widgets.state->setWordWrap(true);
        auto* stop = new QPushButton(QStringLiteral("Stop"), engines);
        stop->setObjectName(session->engines()[row].id + QStringLiteral("-stop"));
        widgets.line->addWidget(stop);
        connect(stop, &QPushButton::clicked, session,
                [session, index] { session->stopUsing(index); });
        const auto update = [session, widgets, stop, row] {
            const auto& engine = session->engines()[row];
            widgets.state->setText(engine.state);
            widgets.use->setEnabled(session->canUse());
            stop->setVisible(!engine.account.isEmpty());
        };
        connect(session, &ListenBrainzSettingsSession::enginesChanged, page, update);
        connect(session, &ListenBrainzSettingsSession::changed, page, update);
        update();
    }
    connect(server, &QLineEdit::textEdited, session, &ListenBrainzSettingsSession::setServer);
    connect(token, &QLineEdit::textEdited, session, &ListenBrainzSettingsSession::setToken);
    connect(library_only, &QCheckBox::toggled, session,
            &ListenBrainzSettingsSession::setLibraryOnly);
    sync();
    return page;
}

QWidget* BenchMainWindow::buildLastFmSettings(QWidget* parent) {
    auto* page = new QWidget(parent);
    page->setObjectName(QStringLiteral("lastfm-settings"));
    auto* session = new LastFmSettingsSession(*workspace_, page);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* note = new QLabel(
        QStringLiteral("Sign in here once. Hand the account to an engine below and it scrobbles "
                       "what it plays, with Melody closed too, and plays Last.fm dynamic "
                       "playlists -- similar, loved, top or tag tracks. Account actions take "
                       "effect immediately."),
        page);
    note->setWordWrap(true);
    note->setForegroundRole(QPalette::PlaceholderText);
    layout->addWidget(note);
    auto* credentials = new QWidget(page);
    credentials->setObjectName(QStringLiteral("lastfm-credentials"));
    auto* credentials_layout = new QVBoxLayout(credentials);
    credentials_layout->setContentsMargins(0, 0, 0, 0);
    auto* instructions = new QLabel(
        QStringLiteral("1. Register a free Last.fm API application using the link below. "
                       "Choose an application name such as Melody; "
                       "no callback URL is needed for desktop authorization.\n"
                       "2. Paste the API key and shared secret here once.\n"
                       "3. Connect, then approve access in your browser. "
                       "This page connects automatically once you approve."),
        credentials);
    instructions->setWordWrap(true);
    instructions->setForegroundRole(QPalette::PlaceholderText);
    credentials_layout->addWidget(instructions);
    auto* form = new QFormLayout;
    auto* key = new QLineEdit(page);
    key->setObjectName(QStringLiteral("lastfm-account-key"));
    key->setEchoMode(QLineEdit::Password);
    auto* secret = new QLineEdit(page);
    secret->setObjectName(QStringLiteral("lastfm-account-secret"));
    secret->setEchoMode(QLineEdit::Password);
    form->addRow(QStringLiteral("API key:"), key);
    form->addRow(QStringLiteral("Shared secret:"), secret);
    credentials_layout->addLayout(form);
    auto* link = new QLabel(
        QStringLiteral(
            "<a href=\"https://www.last.fm/api/account/create\">Create a Last.fm API account</a> · "
            "<a href=\"https://www.last.fm/api/accounts\">Find your key and shared secret</a>"),
        page);
    link->setOpenExternalLinks(true);
    link->setWordWrap(true);
    credentials_layout->addWidget(link);
    layout->addWidget(credentials);
    auto* security =
        new QLabel(QStringLiteral("Credentials are saved privately on this computer."), page);
    security->setWordWrap(true);
    security->setForegroundRole(QPalette::PlaceholderText);
    layout->addWidget(security);
    auto* buttons = new QHBoxLayout;
    buttons->setSpacing(6);
    auto* begin = new QPushButton(page);
    begin->setObjectName(QStringLiteral("lastfm-authorize"));
    auto* cancel = new QPushButton(QStringLiteral("Cancel"), page);
    cancel->setObjectName(QStringLiteral("lastfm-cancel"));
    auto* disconnect = new QPushButton(QStringLiteral("Disconnect"), page);
    buttons->addWidget(begin);
    buttons->addWidget(cancel);
    buttons->addWidget(disconnect);
    buttons->addStretch(1);
    layout->addLayout(buttons);
    auto* library_only = new QCheckBox(QStringLiteral("Only scrobble tracks in the library"), page);
    library_only->setObjectName(QStringLiteral("lastfm-library-only"));
    library_only->setToolTip(
        QStringLiteral("Files played from elsewhere and streams are not scrobbled. Applies "
                       "to every engine below."));
    layout->addWidget(library_only);
    // A favourite loved there too, and unloved when it is no more.
    auto* love = new QCheckBox(QStringLiteral("Favourite tracks are also loved on Last.fm"), page);
    love->setObjectName(QStringLiteral("lastfm-love-favorites"));
    love->setChecked(QSettings{}.value(QStringLiteral("lastfm/love-favorites"), false).toBool());
    connect(love, &QCheckBox::toggled, page, [](const bool on) {
        QSettings{}.setValue(QStringLiteral("lastfm/love-favorites"), on);
    });
    layout->addWidget(love);
    auto* status = new QLabel(page);
    status->setObjectName(QStringLiteral("lastfm-status"));
    status->setWordWrap(true);
    layout->addWidget(status);

    layout->addWidget(makeHairlineRule(page));
    auto* engines_heading = new QLabel(QStringLiteral("Engines scrobble what they play"), page);
    auto heading_font = engines_heading->font();
    heading_font.setWeight(QFont::DemiBold);
    engines_heading->setFont(heading_font);
    layout->addWidget(engines_heading);
    auto* engines = new QWidget(page);
    engines->setObjectName(QStringLiteral("lastfm-engines"));
    auto* engines_form = new QFormLayout(engines);
    engines_form->setContentsMargins(0, 0, 0, 0);
    auto* another = new QPushButton(QStringLiteral("Another engine…"), engines);
    another->setObjectName(QStringLiteral("lastfm-engine-another"));
    another->setAutoDefault(false);
    auto* another_row = new QHBoxLayout;
    another_row->addWidget(another);
    another_row->addStretch(1);
    engines_form->addRow(another_row);
    layout->addWidget(engines);

    const auto sync = [session, key, secret, credentials, begin, cancel, library_only, status] {
        showField(key, session->key());
        showField(secret, session->secret());
        credentials->setVisible(!session->credentialsSaved());
        begin->setText(session->connectText());
        begin->setProperty("credentials-saved", session->credentialsSaved());
        begin->setEnabled(session->canConnect());
        cancel->setVisible(session->waiting());
        {
            const QSignalBlocker blocker{library_only};
            library_only->setChecked(session->libraryOnly());
        }
        library_only->setEnabled(session->connected());
        status->setText(session->status());
    };
    const auto add_row = [session, engines_form](int row) {
        const auto widgets = addEngineRow(engines_form, session, row);
        const auto update = [session, widgets, row] {
            widgets.state->setText(session->engines()[static_cast<std::size_t>(row)].state);
            const bool in_use = session->inUse(row);
            widgets.use->setEnabled(!in_use);
            widgets.use->setText(in_use ? QStringLiteral("In use")
                                        : QStringLiteral("Use this account"));
        };
        QObject::connect(session, &LastFmSettingsSession::enginesChanged, widgets.state, update);
        update();
    };
    for (int row = 0; row < static_cast<int>(session->engines().size()); ++row) {
        add_row(row);
    }
    connect(session, &LastFmSettingsSession::engineAdded, page, add_row);
    connect(session, &LastFmSettingsSession::changed, page, sync);
    connect(key, &QLineEdit::textChanged, session, &LastFmSettingsSession::setKey);
    connect(secret, &QLineEdit::textChanged, session, &LastFmSettingsSession::setSecret);
    connect(begin, &QPushButton::clicked, session, &LastFmSettingsSession::connectAccount);
    connect(cancel, &QPushButton::clicked, session, &LastFmSettingsSession::stopWaiting);
    connect(disconnect, &QPushButton::clicked, session, &LastFmSettingsSession::disconnectAccount);
    connect(library_only, &QCheckBox::toggled, session, &LastFmSettingsSession::setLibraryOnly);
    connect(another, &QPushButton::clicked, this, [this, engines, session] {
        bool accepted = false;
        const auto address =
            QInputDialog::getText(engines, QStringLiteral("Another engine"),
                                  QStringLiteral("Address of the engine (host:port):"),
                                  QLineEdit::Normal, {}, &accepted)
                .trimmed();
        if (!accepted || address.isEmpty()) {
            return;
        }
        const auto password = QInputDialog::getText(engines, QStringLiteral("Another engine"),
                                                    QStringLiteral("Its password:"),
                                                    QLineEdit::Password, {}, &accepted);
        if (!accepted) {
            return;
        }
        if (const auto error = session->addEngine(address, password); !error.isEmpty()) {
            statusBar()->showMessage(error, 6'000);
        }
    });
    sync();
    return page;
}

} // namespace trackknife::bench
