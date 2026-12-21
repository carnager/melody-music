// SPDX-License-Identifier: GPL-3.0-only

// The window test: the settings dialog, shortcuts, backup and restore.

#include "bench/lastfm_service.hpp"
#include "window_test.hpp"
#include "workspace/desktop_presence.hpp"
#include "workspace/lastfm_settings_session.hpp"

#include "bench/file_scope_view.hpp"
#include "trackknife/core/engine_state.hpp"
#include "trackknife/engine/remote_file_work.hpp"
#include "trackknife/persistence/list_repository.hpp"
#include "uicommon/library_tree_view.hpp"
#include "workspace/artwork_session.hpp"
#include "workspace/library_watch_session.hpp"
#include "workspace/playlist_folder_session.hpp"
#include "workspace/sources.hpp"
#include "workspace/startup.hpp"
#include "workspace/tab_store.hpp"
#include "workspace/undo_location_session.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QMessageBox>
#include <QPainter>
#include <QStandardItemModel>
#include <sqlite3.h>

namespace trackknife::bench {

class BenchMainWindowTest::Settings final : public window_test::Fixture {
    Q_OBJECT

  private slots:
    void shortcutSettingsValidateSaveAndCancel();
    void aRestoreTakesBackOnlyWhatIsTicked();
    void lastFmIsHandedToTheEngine();
    void listenBrainzIsHandedToTheEngine();
    void lastFmSignInWaitsOnlyWhileAsked();
    void upnpSettingRoundTrip();
    void playbackSettingsApplyLiveAndCancel();
    void ratingsInTagsIsAnEngineOption();
    void settingsLeftOffReadAsOff();
    void serviceKeysHaveIndependentDraftsAndRevealControls();
    void engineSelectionKeepsTheLibraryOnItsChosenEngine();
    void failedSettingsKeepTheLastEngineAnswer();
};

void BenchMainWindowTest::Settings::serviceKeysHaveIndependentDraftsAndRevealControls() {
    SettingsDialog dialog;
    auto* session = dialog.findChild<SettingsSession*>();
    QVERIFY(session);
    struct Field {
        const char* name;
        const char* reveal;
        const char* key;
    };
    constexpr Field fields[]{
        {"acoustid-key", "acoustid-show", SettingsKeys::acoustid_client_key},
        {"discogs-token", "discogs-show", SettingsKeys::discogs_token_key},
        {"fanart-key", "fanart-show", SettingsKeys::fanart_api_key},
        {"engine-password", "engine-password-show", SettingsKeys::engine_password_key},
    };
    const auto prefix = QStringLiteral("bench-settings-");
    for (const auto& field : fields) {
        auto* edit = dialog.findChild<QLineEdit*>(prefix + QLatin1String(field.name));
        auto* reveal = dialog.findChild<QCheckBox*>(prefix + QLatin1String(field.reveal));
        QVERIFY(edit && reveal);
        QCOMPARE(edit->echoMode(), QLineEdit::Password);
        edit->setText(QLatin1String(field.name));
        reveal->click();
        for (const auto& other : fields) {
            auto* input = dialog.findChild<QLineEdit*>(prefix + QLatin1String(other.name));
            QVERIFY(input);
            QCOMPARE(input->echoMode(), input == edit ? QLineEdit::Normal : QLineEdit::Password);
        }
        reveal->click();
        QCOMPARE(edit->echoMode(), QLineEdit::Password);
    }
    for (const auto& field : fields) {
        QCOMPARE(session->value(QLatin1String(field.key)).toString(), QLatin1String(field.name));
    }
}

void BenchMainWindowTest::Settings::shortcutSettingsValidateSaveAndCancel() {
    QSettings{}.remove(QStringLiteral("shortcuts"));
    BenchMainWindow window;
    window.show();
    auto* jump = window.findChild<QAction*>(QStringLiteral("action-jump-to-playing"));
    QVERIFY(jump);
    auto* dialog = window.showSettingsDialog(SettingsDialog::Page::shortcuts);
    auto* edit =
        dialog->findChild<QKeySequenceEdit*>(QStringLiteral("shortcut-action-jump-to-playing"));
    QVERIFY(edit);
    edit->setKeySequence(QKeySequence(QStringLiteral("Ctrl+O")));
    auto* save = dialog->findChild<QDialogButtonBox*>(QStringLiteral("bench-settings-buttons"))
                     ->button(QDialogButtonBox::Save);
    save->click();
    QVERIFY(dialog->isVisible());
    QVERIFY(!dialog->findChild<QLabel*>(QStringLiteral("shortcut-conflict"))->text().isEmpty());
    QCOMPARE(jump->shortcut(), QKeySequence(QStringLiteral("Ctrl+J")));
    edit->setKeySequence(QKeySequence(QStringLiteral("Ctrl+Alt+J")));
    save->click();
    QCOMPARE(jump->shortcut(), QKeySequence(QStringLiteral("Ctrl+Alt+J")));
    QCOMPARE(QSettings{}.value(QStringLiteral("shortcuts/action-jump-to-playing")).toString(),
             QStringLiteral("Ctrl+Alt+J"));
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    dialog = window.showSettingsDialog(SettingsDialog::Page::shortcuts);
    dialog->findChild<QPushButton*>(QStringLiteral("shortcut-restore-defaults"))->click();
    dialog->reject();
    QCOMPARE(jump->shortcut(),
             QKeySequence(QStringLiteral("Ctrl+Alt+J"))); // Cancel keeps live binding.
    {
        BenchMainWindow reopened;
        QCOMPARE(reopened.findChild<QAction*>(QStringLiteral("action-jump-to-playing"))->shortcut(),
                 QKeySequence(QStringLiteral("Ctrl+Alt+J")));
    }
    QSettings{}.remove(QStringLiteral("shortcuts"));
}

// Signing in to Last.fm: a key is checked before anything is sent, the
// secret is never kept in Settings, and waiting for the browser stops when
// approved, cancelled or timed out -- a late reply does not start it again.
void BenchMainWindowTest::Settings::lastFmSignInWaitsOnlyWhileAsked() {
    BenchMainWindow window;
    window.show();
    // The service talks to an endpoint that accepts and never answers, so no
    // request leaves this machine and no real reply races the ones fed below.
    QTcpServer silent;
    QVERIFY(silent.listen(QHostAddress::LocalHost));
    QTemporaryDir state;
    QVERIFY(state.isValid());
    delete window.workspace_->desktop_->lastfm_;
    window.workspace_->desktop_->lastfm_ =
        new LastFmService(state.filePath(QStringLiteral("lastfm.json")), &window,
                          QUrl(QStringLiteral("http://127.0.0.1:%1/").arg(silent.serverPort())));
    const auto reply = [&window](const QString& op, const QByteArray& json) {
        emit window.workspace_->desktop_->lastfm_->completed(
            op, QJsonDocument::fromJson(json).object(), {});
    };
    auto* dialog = window.showSettingsDialog(SettingsDialog::Page::scrobbling);
    auto* status = dialog->findChild<QLabel*>(QStringLiteral("lastfm-status"));
    auto* secret = dialog->findChild<QLineEdit*>(QStringLiteral("lastfm-account-secret"));
    QVERIFY(status && secret);
    QCOMPARE(secret->echoMode(), QLineEdit::Password);
    QTRY_VERIFY(status->text().contains(QStringLiteral("Not connected")));
    auto* key = dialog->findChild<QLineEdit*>(QStringLiteral("lastfm-account-key"));
    auto* begin = dialog->findChild<QPushButton*>(QStringLiteral("lastfm-authorize"));
    auto* cancel = dialog->findChild<QPushButton*>(QStringLiteral("lastfm-cancel"));
    auto* poll = dialog->findChild<QTimer*>(QStringLiteral("lastfm-auth-poll"));
    auto* deadline = dialog->findChild<QTimer*>(QStringLiteral("lastfm-auth-deadline"));
    QVERIFY(key && begin && cancel && poll && deadline);
    key->setText(QStringLiteral("invalid"));
    begin->click();
    QVERIFY(status->text().contains(QStringLiteral("32-character")));
    key->setText(QString(32, 'a'));
    secret->setText(QString(32, 'b'));
    begin->click();
    QVERIFY(!QSettings{}.contains(QStringLiteral("lastfm/api-key")));
    reply(QStringLiteral("status"),
          QByteArray(R"({"credentials_saved":true,"authorization_pending":true})"));
    QVERIFY(!poll->isActive());
    // Feed deterministic replies without opening a real browser or contacting Last.fm.
    auto* page = dialog->findChild<QWidget*>(QStringLiteral("lastfm-settings"));
    auto* session = page->findChild<LastFmSettingsSession*>();
    QVERIFY(session != nullptr);
    session->setWaiting(true);
    reply(QStringLiteral("begin"),
          QByteArray(R"({"credentials_saved":true,"authorization_pending":true})"));
    QVERIFY(poll->isActive());
    QVERIFY(status->text().contains(QStringLiteral("Waiting for browser approval")));
    reply(QStringLiteral("finish"),
          QByteArray(R"({"credentials_saved":true,"authorization_pending":true})"));
    QVERIFY(poll->isActive());
    reply(QStringLiteral("finish"),
          QByteArray(R"({"credentials_saved":true,"connected":true,"user":"listener"})"));
    QVERIFY(!poll->isActive());
    QVERIFY(!session->waiting());
    QVERIFY(status->text().contains(QStringLiteral("Connected as listener")));
    session->setWaiting(true);
    poll->start();
    cancel->click();
    QVERIFY(!poll->isActive());
    QVERIFY(status->text().contains(QStringLiteral("Stopped waiting")));
    // A late reply after cancellation must not restart polling.
    reply(QStringLiteral("finish"), QByteArray(R"({"authorization_pending":true})"));
    QVERIFY(!poll->isActive());
    session->setWaiting(true);
    poll->start();
    QMetaObject::invokeMethod(deadline, "timeout", Qt::DirectConnection);
    QVERIFY(!poll->isActive());
    QVERIFY(status->text().contains(QStringLiteral("timed out")));
    dialog->close();
}

// The account signed in here is handed to an engine, which then
// scrobbles what it plays.
void BenchMainWindowTest::Settings::lastFmIsHandedToTheEngine() {
    {
        const auto path = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) +
                          QStringLiteral("/lastfm-v1.json");
        QDir{}.mkpath(QFileInfo{path}.absolutePath());
        QFile file{path};
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(QJsonDocument{QJsonObject{{"version", 1},
                                             {"key", QString(32, QLatin1Char('k'))},
                                             {"secret", QString(32, QLatin1Char('s'))},
                                             {"session", "session-key"},
                                             {"user", "listener"}}}
                       .toJson());
    }
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY(window.localPlayback() != nullptr && window.localPlayback()->active());

    QWidget host;
    auto* page = window.buildLastFmSettings(&host);
    auto* use = page->findChild<QPushButton*>(QStringLiteral("lastfm-engine-local-use"));
    auto* state = page->findChild<QLabel*>(QStringLiteral("lastfm-engine-local-state"));
    QVERIFY(use != nullptr && state != nullptr);
    QTRY_COMPARE(state->text(), QStringLiteral("Not scrobbling"));
    // Adding another row while the handover is pending must keep both replies
    // on their own rows, even if the vector grows.
    auto* session = page->findChild<LastFmSettingsSession*>();
    QVERIFY(session);
    use->click();
    QVERIFY(session->addEngine(engine_.socket() + QStringLiteral(".missing"), {}).isEmpty());
    auto* other = page->findChild<QLabel*>(QStringLiteral("lastfm-engine-other-state"));
    QVERIFY(other);
    QTRY_COMPARE(other->text(), QStringLiteral("Not reachable"));
    QTRY_COMPARE(state->text(), QStringLiteral("Scrobbling as listener"));
    // Several changes before any response reaches the window must have
    // the same effect as making them one at a time.
    session->setLibraryOnly(true);
    session->setLibraryOnly(false);
    session->setLibraryOnly(true);
    QTRY_COMPARE(state->text(), QStringLiteral("Scrobbling as listener, library only · 0 waiting"));
    auto client = protocol::Client::connect(protocol::Endpoint{
        .socket = engine_.socket().toStdString(), .host = {}, .port = 0, .token = {}});
    QVERIFY(client);
    const auto reported = (*client)->call("lastfm.status");
    QVERIFY(reported && reported->at("library_only") == true && reported->size() == 5 &&
            !reported->contains("server") && !reported->contains("session_key") &&
            !reported->contains("api_key") && !reported->contains("secret"));
    session->setLibraryOnly(false);
    QTRY_COMPARE(state->text(), QStringLiteral("Scrobbling as listener · 0 waiting"));
    QFile::remove(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) +
                  QStringLiteral("/lastfm-v1.json"));
}

// The ListenBrainz account typed here is handed to an engine, which checks
// the token with the server and then submits what it plays; taken back, it
// stops.
void BenchMainWindowTest::Settings::listenBrainzIsHandedToTheEngine() {
    bool accept_token = true;
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    connect(&server, &QTcpServer::newConnection, &server, [&server, &accept_token] {
        while (auto* socket = server.nextPendingConnection()) {
            connect(socket, &QTcpSocket::readyRead, socket, [socket, &accept_token] {
                if (!socket->readAll().contains("\r\n\r\n")) {
                    return;
                }
                const QByteArray body = accept_token
                                            ? R"({"code":200,"valid":true,"user_name":"listener"})"
                                            : R"({"code":200,"valid":false})";
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                              "Connection: close\r\nContent-Length: " +
                              QByteArray::number(body.size()) + "\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        }
    });
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY(window.localPlayback() != nullptr && window.localPlayback()->active());

    QWidget host;
    auto* page = window.buildScrobblingSettings(&host);
    auto* address = page->findChild<QLineEdit*>(QStringLiteral("listenbrainz-server"));
    auto* token = page->findChild<QLineEdit*>(QStringLiteral("listenbrainz-token"));
    auto* use = page->findChild<QPushButton*>(QStringLiteral("listenbrainz-engine-local-use"));
    auto* stop = page->findChild<QPushButton*>(QStringLiteral("listenbrainz-engine-local-stop"));
    auto* state = page->findChild<QLabel*>(QStringLiteral("listenbrainz-engine-local-state"));
    QVERIFY(address && token && use && stop && state);
    QCOMPARE(token->echoMode(), QLineEdit::Password);
    QTRY_COMPARE(state->text(), QStringLiteral("Not submitting listens"));
    const auto at = QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort());
    address->clear();
    QTest::keyClicks(address, at);
    QTest::keyClicks(token, QStringLiteral("a-token"));
    QVERIFY(use->isEnabled());
    use->click();
    QTRY_COMPARE_WITH_TIMEOUT(
        state->text(), QStringLiteral("Submitting as listener at %1 · 0 waiting").arg(at), 10'000);
    // Kept for the next engine, and the next time.
    QCOMPARE(QSettings{}.value(QStringLiteral("listenbrainz/server")).toString(), at);
    auto* only = page->findChild<QCheckBox*>(QStringLiteral("listenbrainz-library-only"));
    QVERIFY(only);
    only->click();
    only->click();
    only->click();
    QTRY_COMPARE(state->text(),
                 QStringLiteral("Submitting as listener at %1, library only · 0 waiting").arg(at));
    auto client = protocol::Client::connect(protocol::Endpoint{
        .socket = engine_.socket().toStdString(), .host = {}, .port = 0, .token = {}});
    QVERIFY(client);
    const auto reported = (*client)->call("listenbrainz.status");
    QVERIFY(reported && reported->at("library_only") == true && reported->size() == 6 &&
            reported->at("server") == at.toStdString() && !reported->contains("token"));
    // A rejected replacement leaves the original account in place.
    accept_token = false;
    token->clear();
    QTest::keyClicks(token, QStringLiteral("bad-token"));
    use->click();
    QTRY_VERIFY(state->text().startsWith(QStringLiteral("Not handed over: ")));
    QVERIFY(!stop->isHidden());
    stop->click();
    QTRY_COMPARE(state->text(), QStringLiteral("Not submitting listens"));
    QVERIFY(stop->isHidden());
    QSettings{}.remove(QStringLiteral("listenbrainz"));
}

// Writing ratings into the files is an option in
// Settings, off by default, handed to the engines that keep the ratings.
void BenchMainWindowTest::Settings::ratingsInTagsIsAnEngineOption() {
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY_WITH_TIMEOUT(window.localEngine().does_file_work, 10'000);
    auto client = protocol::Client::connect(protocol::Endpoint{
        .socket = engine_.socket().toStdString(), .host = {}, .port = 0, .token = {}});
    QVERIFY(client.has_value());
    const auto writes_tags = [&client] {
        auto answer = (*client)->call("ratings.tags");
        return answer && answer->value("write_tags", false);
    };
    QVERIFY(!writes_tags());
    const auto choose = [&window](const bool on) {
        window.findChild<QAction*>(QStringLiteral("action-settings"))->trigger();
        auto* dialog = window.findChild<SettingsDialog*>();
        QVERIFY(dialog != nullptr);
        auto* option =
            dialog->findChild<QCheckBox*>(QStringLiteral("bench-settings-ratings-in-tags"));
        QVERIFY(option != nullptr);
        option->setChecked(on);
        QPointer<SettingsDialog> lifetime = dialog;
        dialog->findChild<QDialogButtonBox*>(QStringLiteral("bench-settings-buttons"))
            ->button(QDialogButtonBox::Save)
            ->click();
        QTRY_VERIFY(lifetime.isNull());
    };
    choose(true);
    QTRY_VERIFY_WITH_TIMEOUT(writes_tags(), 5'000);

    // The backup tag, named in Settings, is the engine's.
    const auto backup = [&client] {
        auto answer = (*client)->call("ratings.tags");
        return answer ? answer->value("backup_tag", std::string{"?"}) : std::string{"?"};
    };
    QCOMPARE(backup(), std::string{});
    {
        window.findChild<QAction*>(QStringLiteral("action-settings"))->trigger();
        auto* dialog = window.findChild<SettingsDialog*>();
        QVERIFY(dialog != nullptr);
        auto* copy = dialog->findChild<QCheckBox*>(QStringLiteral("bench-settings-rating-backup"));
        auto* name =
            dialog->findChild<QLineEdit*>(QStringLiteral("bench-settings-rating-backup-tag"));
        QVERIFY(copy && name);
        copy->setChecked(true);
        name->setText(QStringLiteral("COMMENT"));
        QPointer<SettingsDialog> lifetime = dialog;
        dialog->findChild<QDialogButtonBox*>(QStringLiteral("bench-settings-buttons"))
            ->button(QDialogButtonBox::Save)
            ->click();
        QTRY_VERIFY(lifetime.isNull());
    }
    QTRY_COMPARE_WITH_TIMEOUT(backup(), std::string{"COMMENT"}, 5'000);
    choose(false);
    QTRY_VERIFY_WITH_TIMEOUT(!writes_tags(), 5'000);
    (*client)->close();
}

void BenchMainWindowTest::Settings::playbackSettingsApplyLiveAndCancel() {
    BenchMainWindow window;
    window.show();
    auto* action = window.findChild<QAction*>(QStringLiteral("action-settings"));
    QVERIFY(action);
    action->trigger();
    auto* dialog = window.findChild<SettingsDialog*>();
    QVERIFY(dialog);
    dialog->showPage(SettingsDialog::Page::playback);
    auto* profile = dialog->findChild<QComboBox*>(QStringLiteral("bench-settings-buffer-profile"));
    auto* capacity = dialog->findChild<QSpinBox*>(QStringLiteral("bench-settings-buffer-capacity"));
    auto* threshold =
        dialog->findChild<QSpinBox*>(QStringLiteral("bench-settings-buffer-threshold"));
    auto* with_gain =
        dialog->findChild<QDoubleSpinBox*>(QStringLiteral("bench-settings-preamp-with"));
    auto* without_gain =
        dialog->findChild<QDoubleSpinBox*>(QStringLiteral("bench-settings-preamp-without"));
    auto* notifications =
        dialog->findChild<QCheckBox*>(QStringLiteral("bench-settings-notifications"));
    QVERIFY(profile && capacity && threshold && with_gain && without_gain && notifications);
    QCOMPARE(profile->currentData().toString(), QStringLiteral("balanced"));
    QCOMPARE(capacity->value(), 750);
    QVERIFY(!capacity->isEnabled());
    profile->setCurrentIndex(profile->findData(QStringLiteral("resilient")));
    QCOMPARE(capacity->value(), 2000);
    QCOMPARE(threshold->value(), 250);
    profile->setCurrentIndex(profile->findData(QStringLiteral("custom")));
    QVERIFY(capacity->isEnabled());
    capacity->setValue(100);
    QCOMPARE(threshold->maximum(), 100);
    QCOMPARE(threshold->value(), 100);
    capacity->setValue(1234);
    threshold->setValue(234);
    with_gain->setValue(-3.5);
    without_gain->setValue(-6.0);
    notifications->setChecked(true);
    auto* buttons = dialog->findChild<QDialogButtonBox*>(QStringLiteral("bench-settings-buttons"));
    QVERIFY(buttons);
    QPointer<SettingsDialog> lifetime = dialog;
    buttons->button(QDialogButtonBox::Save)->click();
    QTRY_VERIFY(lifetime.isNull());
    QTRY_COMPARE(window.property("trackknife-player-buffer-capacity-ms").toLongLong(), 1234);
    QTRY_COMPARE(window.property("trackknife-player-rg-preamp-with").toDouble(), -3.5);
    QTRY_COMPARE(window.property("trackknife-player-rg-preamp-without").toDouble(), -6.0);
    auto* notification_action =
        window.findChild<QAction*>(QStringLiteral("action-desktop-notifications"));
    QVERIFY(notification_action && notification_action->isChecked());
    QVERIFY(window.findChild<QAction*>(QStringLiteral("action-buffer-custom"))->isChecked());
    QCOMPARE(QSettings{}.value(QStringLiteral("playback/buffer-start-threshold-ms")).toInt(), 234);

    action->trigger();
    dialog = window.findChild<SettingsDialog*>();
    QVERIFY(dialog);
    profile = dialog->findChild<QComboBox*>(QStringLiteral("bench-settings-buffer-profile"));
    QCOMPARE(profile->currentData().toString(), QStringLiteral("custom"));
    with_gain = dialog->findChild<QDoubleSpinBox*>(QStringLiteral("bench-settings-preamp-with"));
    QCOMPARE(with_gain->value(), -3.5);
    profile->setCurrentIndex(profile->findData(QStringLiteral("responsive")));
    with_gain->setValue(10);
    dialog->findChild<QCheckBox*>(QStringLiteral("bench-settings-notifications"))
        ->setChecked(false);
    lifetime = dialog;
    dialog->reject();
    QTRY_VERIFY(lifetime.isNull());
    QCOMPARE(QSettings{}.value(QStringLiteral("playback/buffer-profile")).toString(),
             QStringLiteral("custom"));
    QCOMPARE(QSettings{}.value(QStringLiteral("playback/rg-preamp-with")).toDouble(), -3.5);
    QVERIFY(notification_action->isChecked());
    QCOMPARE(window.property("trackknife-player-buffer-capacity-ms").toLongLong(), 1234);
}

void BenchMainWindowTest::Settings::failedSettingsKeepTheLastEngineAnswer() {
    const protocol::Endpoint endpoint{
        .socket = engine_.socket().toStdString(), .host = {}, .port = 0, .token = {}};
    auto work = std::make_shared<engine::RemoteFileWork>(endpoint);
    PlaylistFolderSession playlists(work, {});
    UndoLocationSession undo(work, {});
    LibraryWatchSession watch(endpoint);
    playlists.load();
    undo.load();
    watch.load();
    QTRY_VERIFY(playlists.loaded() && undo.loaded() && watch.known());

    playlists.choose(std::nullopt, "absolute");
    QTRY_VERIFY(!playlists.busy());
    QCOMPARE(playlists.style(), std::string{"absolute"});
    playlists.choose(std::nullopt, "unknown");
    QTRY_VERIFY(!playlists.busy());
    QVERIFY(!playlists.status().isEmpty());
    QCOMPARE(playlists.style(), std::string{"absolute"});

    const auto previous = undo.place();
    const auto watching = watch.watching();
    engine_.stop();
    watch.setWatching(!watching);
    undo.choose(previous == UndoLocationSession::Place::engine
                    ? UndoLocationSession::Place::beside
                    : UndoLocationSession::Place::engine);
    QTRY_VERIFY(!watch.busy() && !undo.busy());
    QVERIFY(!watch.status().isEmpty() && !undo.status().isEmpty());
    QCOMPARE(undo.place(), previous);
    QCOMPARE(watch.watching(), watching);
}

void BenchMainWindowTest::Settings::engineSelectionKeepsTheLibraryOnItsChosenEngine() {
    const auto remote = QStringLiteral("music.example:6601");
    SettingsDialog dialog(nullptr, {}, [&](QWidget* parent) {
        // Deliberately put the pages in a different order from the engine list.
        std::vector<SettingsDialog::EnginePages> pages;
        for (const auto& address : {remote, QStringLiteral("local")}) {
            pages.push_back({.address = address,
                             .state = {},
                             .watch = new QWidget(parent),
                             .outputs = new QWidget(parent),
                             .folders = new QWidget(parent),
                             .playlists = new QWidget(parent)});
        }
        return pages;
    });
    auto* engines = dialog.findChild<QListWidget*>(QStringLiteral("bench-settings-engines"));
    auto* address = dialog.findChild<QLineEdit*>(QStringLiteral("bench-settings-engine-address"));
    auto* add = dialog.findChild<QPushButton*>(QStringLiteral("bench-settings-engine-add"));
    auto* here = dialog.findChild<QPushButton*>(QStringLiteral("bench-settings-library-here"));
    auto* watch = dialog.findChild<QStackedWidget*>(QStringLiteral("bench-settings-library-watch"));
    auto* outputs =
        dialog.findChild<QStackedWidget*>(QStringLiteral("bench-settings-output-names"));
    auto* folders =
        dialog.findChild<QStackedWidget*>(QStringLiteral("bench-settings-library-folders"));
    auto* playlists =
        dialog.findChild<QStackedWidget*>(QStringLiteral("bench-settings-playlist-folders"));
    QVERIFY(engines && address && add && here && watch && outputs && folders && playlists);
    address->setText(remote);
    add->click();
    QCOMPARE(watch->currentIndex(), 0);
    QCOMPARE(outputs->currentIndex(), 0);
    QCOMPARE(folders->currentIndex(), 1);
    QCOMPARE(playlists->currentIndex(), 1);
    here->click();
    engines->setCurrentRow(0);
    QCOMPARE(watch->currentIndex(), 1);
    QCOMPARE(outputs->currentIndex(), 1);
    QCOMPARE(folders->currentIndex(), 0);
    QCOMPARE(playlists->currentIndex(), 0);
}

// The UPnP choice is saved and shown as saved when Settings opens
// again -- it was saved, and then shown off.
void BenchMainWindowTest::Settings::upnpSettingRoundTrip() {
#if MELODY_ENABLE_UPNP
    QSettings{}.remove(QStringLiteral("engine/upnp"));
    {
        SettingsDialog dialog;
        dialog.showPage(SettingsDialog::Page::engine);
        auto* upnp = dialog.findChild<QCheckBox*>(QStringLiteral("bench-settings-engine-upnp"));
        auto* buttons =
            dialog.findChild<QDialogButtonBox*>(QStringLiteral("bench-settings-buttons"));
        QVERIFY(upnp != nullptr && buttons != nullptr);
        QVERIFY(upnp->isEnabled() && !upnp->isChecked());
        upnp->setChecked(true);
        buttons->button(QDialogButtonBox::Save)->click();
    }
    QVERIFY(QSettings{}.value(QStringLiteral("engine/upnp")).toBool());
    SettingsDialog reopened;
    QVERIFY(
        reopened.findChild<QCheckBox*>(QStringLiteral("bench-settings-engine-upnp"))->isChecked());
    reopened.reject();
    QSettings{}.remove(QStringLiteral("engine/upnp"));
#else
    QSKIP("built without UPnP");
#endif
}

// An INI file hands every value back as text, and the text "false" is true to
// anything that only asks whether a value is there: the Qt Quick window once
// showed every option left off as on. Settings come out as their type.
void BenchMainWindowTest::Settings::settingsLeftOffReadAsOff() {
    QSettings stored;
    stored.setValue(QLatin1String(SettingsKeys::ratings_in_tags_key), QStringLiteral("false"));
    stored.setValue(QLatin1String(SettingsKeys::rating_backup_key), QStringLiteral("false"));
    stored.setValue(QStringLiteral("playback/rg-preamp-with"), QStringLiteral("-3.5"));
    stored.setValue(QLatin1String(SettingsKeys::rating_tag_scale_key), QStringLiteral("10"));
    stored.sync();
    const SettingsSession session;
    const auto& values = session.values();
    const auto in_tags = values.value(QLatin1String(SettingsKeys::ratings_in_tags_key));
    QCOMPARE(in_tags.metaType(), QMetaType::fromType<bool>());
    QVERIFY(!in_tags.toBool());
    const auto backup = values.value(QLatin1String(SettingsKeys::rating_backup_key));
    QCOMPARE(backup.metaType(), QMetaType::fromType<bool>());
    QVERIFY(!backup.toBool());
    const auto preamp = values.value(QStringLiteral("playback/rg-preamp-with"));
    QCOMPARE(preamp.metaType(), QMetaType::fromType<double>());
    QCOMPARE(preamp.toDouble(), -3.5);
    QCOMPARE(values.value(QLatin1String(SettingsKeys::rating_tag_scale_key)).toString(),
             QStringLiteral("10"));
    stored.remove(QLatin1String(SettingsKeys::ratings_in_tags_key));
    stored.remove(QLatin1String(SettingsKeys::rating_backup_key));
    stored.remove(QStringLiteral("playback/rg-preamp-with"));
    stored.remove(QLatin1String(SettingsKeys::rating_tag_scale_key));
}

// A backup is Melody's presets, settings and tabs; a restore puts back the
// parts ticked and never the engine's database.
void BenchMainWindowTest::Settings::aRestoreTakesBackOnlyWhatIsTicked() {
    const auto engine_database = core::engine_state_directory() / "lists.sqlite";
    QTemporaryDir backups;
    QVERIFY(backups.isValid());
    const auto backup = backups.filePath(QStringLiteral("melody-workspace.sqlite"));
    QSettings{}.setValue(QStringLiteral("test/restore-probe"), QStringLiteral("backed up"));
    {
        BenchMainWindow window;
        window.show();
        auto* open_tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
        QTRY_COMPARE(open_tabs->count(), 1);
        window.workspace_->backupWorkspace(backup);
        QTRY_VERIFY(QFile::exists(backup + QStringLiteral(".settings.ini")));
        QVERIFY(QFile::exists(backup));
        QVERIFY(QDir{backup + QStringLiteral(".tabs")}.exists());

        // Every part it holds is offered and ticked; none ticked, nothing to do.
        window.chooseWorkspaceRestore(backup);
        QDialog* dialog = nullptr;
        QTRY_VERIFY((dialog = window.findChild<QDialog*>(
                         QStringLiteral("bench-restore-workspace"))) != nullptr);
        auto* presets = dialog->findChild<QCheckBox*>(QStringLiteral("restore-presets"));
        auto* settings = dialog->findChild<QCheckBox*>(QStringLiteral("restore-settings"));
        auto* tabs = dialog->findChild<QCheckBox*>(QStringLiteral("restore-tabs"));
        auto* apply = dialog->findChild<QPushButton*>(QStringLiteral("restore-apply"));
        QVERIFY(presets->isChecked() && settings->isChecked() && tabs->isChecked());
        for (auto* box : {presets, settings, tabs}) {
            box->setChecked(false);
        }
        QVERIFY(!apply->isEnabled());
        presets->setChecked(true);
        settings->setChecked(true);
        apply->click();
    }

    // What has changed since: the presets, a setting, the open tabs.
    const auto live = core::presets_database_path();
    {
        auto repository = persistence::ListRepository::open(live);
        QVERIFY(repository.has_value());
        QVERIFY(repository
                    ->save_search(persistence::SavedSearch{.id = core::StableId::random(),
                                                           .name = "Changed since",
                                                           .expression = "artist IS x"})
                    .has_value());
    }
    const auto backed_up_tabs =
        QSettings{backup + QStringLiteral(".settings.ini"), QSettings::IniFormat}.value(
            QStringLiteral("values/tabs/v1"));
    {
        QSettings settings;
        settings.setValue(QStringLiteral("test/restore-probe"), QStringLiteral("changed"));
        settings.setValue(QStringLiteral("tabs/v1"), QStringLiteral("open now"));
    }
    const auto engine_before = std::filesystem::exists(engine_database)
                                   ? std::filesystem::last_write_time(engine_database)
                                   : std::filesystem::file_time_type{};

    const auto notice = applyPendingWorkspaceRestore();
    QVERIFY2(notice.startsWith(QStringLiteral("Restored presets, settings from")),
             qPrintable(notice));
    {
        auto restored = persistence::ListRepository::open(live);
        auto original = persistence::ListRepository::open(
            std::filesystem::path{QFile::encodeName(backup).toStdString()});
        QVERIFY(restored.has_value() && original.has_value());
        QCOMPARE(restored->load_saved_searches().value(), original->load_saved_searches().value());
    }
    QCOMPARE(QSettings{}.value(QStringLiteral("test/restore-probe")).toString(),
             QStringLiteral("backed up"));
    // The tabs were not ticked: those open now stay.
    QCOMPARE(QSettings{}.value(QStringLiteral("tabs/v1")).toString(), QStringLiteral("open now"));
    const auto kept =
        QDir{QFile::decodeName(QByteArray::fromStdString(core::melody_data_directory().native()))}
            .entryList({QStringLiteral("*-before-restore-*")});
    QCOMPARE(kept.size(), 2);
    // Nothing pending is applied twice.
    QVERIFY(applyPendingWorkspaceRestore().isEmpty());

    // Then the tabs alone.
    scheduleWorkspaceRestore({.from = backup, .tabs = true});
    QSettings{}.setValue(QStringLiteral("test/restore-probe"), QStringLiteral("changed again"));
    const auto tabs_notice = applyPendingWorkspaceRestore();
    QVERIFY2(tabs_notice.startsWith(QStringLiteral("Restored tabs from")), qPrintable(tabs_notice));
    QVERIFY(backed_up_tabs.isValid());
    QCOMPARE(QSettings{}.value(QStringLiteral("tabs/v1")), backed_up_tabs);
    QCOMPARE(QSettings{}.value(QStringLiteral("test/restore-probe")).toString(),
             QStringLiteral("changed again"));

    // The engine's database is the engine's.
    QCOMPARE(std::filesystem::exists(engine_database)
                 ? std::filesystem::last_write_time(engine_database)
                 : std::filesystem::file_time_type{},
             engine_before);
    QVERIFY(
        QDir{QFile::decodeName(QByteArray::fromStdString(core::engine_state_directory().native()))}
            .entryList({QStringLiteral("lists-before-restore-*")})
            .isEmpty());
    QSettings{}.remove(QStringLiteral("test/restore-probe"));
    QSettings{}.remove(QStringLiteral("tabs/v1"));
}

} // namespace trackknife::bench

MELODY_QTEST_SHARDED_MAIN(trackknife::bench::BenchMainWindowTest::Settings)

#include "window_settings_test.moc"
