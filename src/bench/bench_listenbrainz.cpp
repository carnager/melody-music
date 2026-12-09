// SPDX-License-Identifier: GPL-3.0-only

#include "bench/bench_main_window.hpp"
#include "workspace/listenbrainz_settings_session.hpp"

#include <QCheckBox>
#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <memory>
#include <utility>
#include <vector>

namespace trackknife::bench {

// The Scrobbling page: ListenBrainz first, Last.fm after.
QWidget* BenchMainWindow::buildScrobblingSettings(QWidget* parent) {
    auto* scroll = new QScrollArea(parent);
    scroll->setObjectName(QStringLiteral("scrobbling-settings"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* page = new QWidget(scroll);
    auto* layout = new QVBoxLayout(page);
    auto* listenbrainz = new QGroupBox(QStringLiteral("ListenBrainz"), page);
    auto* listenbrainz_layout = new QVBoxLayout(listenbrainz);
    listenbrainz_layout->addWidget(buildListenBrainzSettings(listenbrainz));
    layout->addWidget(listenbrainz);
    auto* lastfm = new QGroupBox(QStringLiteral("Last.fm"), page);
    auto* lastfm_layout = new QVBoxLayout(lastfm);
    lastfm_layout->addWidget(buildLastFmSettings(lastfm));
    layout->addWidget(lastfm);
    layout->addStretch(1);
    scroll->setWidget(page);
    return scroll;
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

    // One row per engine: what it says, and handing the account to it or
    // taking it back.
    struct Row {
        QLabel* state;
        QPushButton* use;
        QPushButton* stop;
    };
    auto rows = std::make_shared<std::vector<Row>>();
    const auto sync = [session, server, token, library_only, rows] {
        const auto show = [](QLineEdit* field, const QString& text) {
            if (field->text() != text) {
                const QSignalBlocker blocker{field};
                field->setText(text);
            }
        };
        show(server, session->server());
        show(token, session->token());
        {
            const QSignalBlocker blocker{library_only};
            library_only->setChecked(session->libraryOnly());
        }
        for (const auto& row : *rows) {
            row.use->setEnabled(session->canUse());
        }
    };
    const auto sync_engines = [session, engines, engines_form, rows] {
        const auto& listed = session->engines();
        while (rows->size() < listed.size()) {
            const auto index = static_cast<int>(rows->size());
            const auto& engine = listed[rows->size()];
            auto* line = new QHBoxLayout;
            auto* state = new QLabel(engines);
            state->setObjectName(engine.id + QStringLiteral("-state"));
            state->setWordWrap(true);
            auto* use = new QPushButton(QStringLiteral("Use this account"), engines);
            use->setObjectName(engine.id + QStringLiteral("-use"));
            auto* stop = new QPushButton(QStringLiteral("Stop"), engines);
            stop->setObjectName(engine.id + QStringLiteral("-stop"));
            line->addWidget(state, 1);
            line->addWidget(use);
            line->addWidget(stop);
            engines_form->addRow(engine.name + QStringLiteral(":"), line);
            QObject::connect(use, &QPushButton::clicked, session,
                             [session, index] { session->useAccount(index); });
            QObject::connect(stop, &QPushButton::clicked, session,
                             [session, index] { session->stopUsing(index); });
            rows->push_back({state, use, stop});
        }
        for (std::size_t index = 0; index < rows->size(); ++index) {
            const auto& [state, use, stop] = (*rows)[index];
            state->setText(listed[index].state);
            use->setEnabled(session->canUse());
            stop->setVisible(!listed[index].account.isEmpty());
        }
    };
    connect(session, &ListenBrainzSettingsSession::changed, page, sync);
    connect(session, &ListenBrainzSettingsSession::enginesChanged, page, sync_engines);
    connect(server, &QLineEdit::textEdited, session, &ListenBrainzSettingsSession::setServer);
    connect(token, &QLineEdit::textEdited, session, &ListenBrainzSettingsSession::setToken);
    connect(library_only, &QCheckBox::toggled, session,
            &ListenBrainzSettingsSession::setLibraryOnly);
    sync_engines();
    sync();
    return page;
}

} // namespace trackknife::bench
