// SPDX-License-Identifier: GPL-3.0-only

// The window test: plugins: their panels, actions and triggers.

#include "bench/desktop_notifier.hpp"
#include "trackknife/engine/catalogue.hpp"
#include "window_test.hpp"
#include "workspace/plugin_host.hpp"
#include "workspace/plugin_triggers.hpp"

#include "bench/plugin_panel_view.hpp"
#include "bench/plugin_panel_window.hpp"
#include "bench/plugin_status_button.hpp"

#include <QContextMenuEvent>
#include <QDialogButtonBox>
#include <QMenu>
#include <QRadioButton>
#include <QScopeGuard>
#include <QTcpSocket>
#include <QToolButton>
#include <QUrlQuery>

namespace trackknife::bench {

class BenchMainWindowTest::Plugins final : public window_test::Fixture {
    Q_OBJECT

  private slots:
    void aPluginActionSharesWhatIsChosen();
    void theTrackMenuHasWhatSettingsPutsInIt();
    void pluginTriggersRunOnTheLibrarysNews();
    void aPluginPanelIsToldTheLibrary();
    void artistImageFromLinkAndFile();
    void aPanelsControlsAskItAgain();
    void lyricsProvidersAreAskedWhenTheFileHasNone();
    void aPluginPanelIsToldWhatAnotherClientStarted();
    void aPluginStatusShowsItsPanel();
    void aPanelsLinksAskAnotherPanelAndFillAList();
    void panelRefreshPreservesFocusAndReloadKeepsDocks();
    void activeSidePanelRestoresAcrossRestarts();
};

// The menu of a list's tracks as it is, and after its entries were placed in
// Settings: no submenu is left empty, and Play always stays.
void BenchMainWindowTest::Plugins::theTrackMenuHasWhatSettingsPutsInIt() {
    const auto folder = pluginFolders().value(0) + QStringLiteral("/echo");
    QVERIFY(QDir{}.mkpath(folder));
    {
        QFile manifest{folder + QStringLiteral("/plugin.json")};
        QVERIFY(manifest.open(QIODevice::WriteOnly));
        manifest.write(R"({"schema": 1, "name": "Echo", "actions": [{"id": "share",
                          "label": "Share album", "run": ["true"]}]})");
    }
    QSettings{}.setValue(pluginEnabledKey(QStringLiteral("echo")), true);
    const auto restore = qScopeGuard([&folder] {
        QSettings{}.remove(QStringLiteral("plugins"));
        QSettings{}.remove(QStringLiteral("track-menu"));
        QDir{folder}.removeRecursively();
    });

    BenchMainWindow window;
    window.resize(1200, 800);
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    auto* tab = window.workspace_->addList(persistence::ListDocument{.id = core::StableId::random(),
                                                                     .name = "mixed",
                                                                     .pinned = false,
                                                                     .dirty = false,
                                                                     .items = {}},
                                           true);
    LocalTrackRow row;
    row.raw_path = "/music/one.flac";
    row.title = "one";
    row.rating_hash = "track";
    row.album_rating_hash = "album";
    tab->model->appendRows({row});
    tab->view->selectRow(0);

    // An entry a word, a submenu with what is in it.
    const auto entries = [&window, tab] {
        QMenu menu;
        window.fillTrackMenu(menu, *tab);
        QStringList found;
        for (const auto* action : menu.actions()) {
            if (action->isSeparator() || !action->isVisible()) {
                continue;
            }
            found.push_back(action->text());
            // Ratings and lists are not the menu's own entries.
            if (action->menu() != nullptr && action->menu()->objectName().isEmpty()) {
                QStringList inside;
                for (const auto* entry : action->menu()->actions()) {
                    inside.push_back(entry->text());
                }
                found.back() += u'(' + inside.join(u'|') + u')';
            }
        }
        return found;
    };
    const QStringList by_default{"Play",
                                 "Play next",
                                 "Add to Up Next",
                                 "Edit tags…",
                                 "Tools(Identify…|ReplayGain…|Convert files…)",
                                 "Rate(Track|Album)",
                                 "Locate(Artist|Album)",
                                 "Copy to list",
                                 "Move to list",
                                 "Plugins(Share album|Last.fm)",
                                 "Remove selected"};
    QCOMPARE(entries(), by_default);

    // Copied and moved to the other lists of its engine, whose files they are.
    for (const auto& [name, engine] : {std::pair{"here", ""}, std::pair{"elsewhere", "other"}}) {
        window.workspace_->addList(persistence::ListDocument{.id = core::StableId::random(),
                                                             .name = name,
                                                             .pinned = false,
                                                             .dirty = false,
                                                             .items = {},
                                                             .engine = engine},
                                   true);
    }
    for (const auto* name : {"bench-track-copy-menu", "bench-track-move-menu"}) {
        QMenu menu;
        window.fillTrackMenu(menu, *tab);
        QStringList lists;
        for (const auto* action : menu.findChild<QMenu*>(QLatin1String(name))->actions()) {
            lists.push_back(action->text());
        }
        QVERIFY(lists.contains(QStringLiteral("here")));
        QVERIFY(!lists.contains(QStringLiteral("mixed")));
        QVERIFY(!lists.contains(QStringLiteral("elsewhere")));
    }

    auto* settings = window.showSettingsDialog(SettingsPage::track_menu);
    const auto choose = [&settings](const QString& entry, const QString& place) {
        auto* choice = settings->findChild<QRadioButton*>(
            QStringLiteral("bench-settings-track-menu-%1-%2").arg(entry, place));
        QVERIFY2(choice != nullptr, qPrintable(entry));
        choice->click();
    };
    for (const auto* hidden : {"play-next", "up-next", "identify", "replaygain", "convert",
                               "locate-artist", "lastfm", "copy"}) {
        choose(QLatin1String(hidden), QStringLiteral("hidden"));
    }
    // Said of what the menu bar has not, and only once it is hidden.
    const auto warned = [&settings](const QString& entry) {
        const auto* note = settings->findChild<QLabel*>(
            QStringLiteral("bench-settings-track-menu-%1-note").arg(entry));
        return note != nullptr && note->isVisible();
    };
    QVERIFY(warned(QStringLiteral("copy")));
    QVERIFY(!warned(QStringLiteral("move")));
    QVERIFY(!warned(QStringLiteral("identify")));
    choose(QStringLiteral("rate"), QStringLiteral("menu"));
    choose(QStringLiteral("plugins-echo-share"), QStringLiteral("menu"));
    choose(QStringLiteral("sort"), QStringLiteral("submenu"));
    settings->findChild<QDialogButtonBox*>(QStringLiteral("bench-settings-buttons"))
        ->button(QDialogButtonBox::Save)
        ->click();
    QCOMPARE(entries(),
             (QStringList{"Play", "Edit tags…", "Rate", "Rate(Album)", "Locate(Album)",
                          "Move to list", "Share album", "Remove selected", "List(Sort list)"}));

    settings = window.showSettingsDialog(SettingsPage::track_menu);
    settings->findChild<QPushButton*>(QStringLiteral("bench-settings-track-menu-reset"))->click();
    settings->findChild<QDialogButtonBox*>(QStringLiteral("bench-settings-buttons"))
        ->button(QDialogButtonBox::Save)
        ->click();
    QCOMPARE(entries(), by_default);
}

// An enabled plugin's action in a tab's context menu, handed what is
// chosen; its answer notified and copied.
void BenchMainWindowTest::Plugins::aPluginActionSharesWhatIsChosen() {
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto file = media.filePath(QStringLiteral("01.flac"));
    QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-flac.b64"), file));
    // A plugin answering with the album's folder within the music folder,
    // else with its name.
    const auto folder = pluginFolders().value(0) + QStringLiteral("/echo");
    QVERIFY(QDir{}.mkpath(folder));
    {
        QFile manifest{folder + QStringLiteral("/plugin.json")};
        QVERIFY(manifest.open(QIODevice::WriteOnly));
        manifest.write(R"({"schema": 1, "name": "Echo", "actions": [{"id": "share",
                          "label": "Share album", "run": ["./share"],
                          "result": "notify-and-copy"}]})");
        QFile script{folder + QStringLiteral("/share")};
        QVERIFY(script.open(QIODevice::WriteOnly));
        script.write(R"sh(#!/bin/sh
input=$(cat)
relative=$(printf '%s' "$input" | sed -n 's/.*"relative_folder":"\([^"]*\)".*/\1/p')
album=$(printf '%s' "$input" | sed -n 's/.*"album":"\([^"]*\)".*/\1/p')
echo "shared:${relative:-$album}"
)sh");
        script.close();
        script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    }
    QSettings{}.setValue(pluginEnabledKey(QStringLiteral("echo")), true);

    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QVERIFY(window.workspace_->notifier_ != nullptr);
    QStringList notified;
    window.workspace_->notifier_->setSendOverride(
        [&notified](const QString& summary, const QString& body) {
            notified << summary + ": " + body;
        });
    const auto encoded = QFile::encodeName(file);
    window.workspace_->openLocalPaths(
        {std::string{encoded.constData(), static_cast<std::size_t>(encoded.size())}});
    ListTab* tab = nullptr;
    QTRY_VERIFY((tab = [&window]() -> ListTab* {
                    for (auto& candidate : window.workspace_->list_tabs_) {
                        if (candidate->model->rowCount() == 1) {
                            return candidate.get();
                        }
                    }
                    return nullptr;
                }()) != nullptr);
    window.tabs_->setCurrentWidget(tab->view);
    QTRY_VERIFY_WITH_TIMEOUT(tab->model->rows().front().probed, 5'000);
    const auto album = QString::fromStdString(tab->model->rows().front().album);
    QVERIFY(!album.isEmpty());
    tab->view->selectionModel()->select(
        tab->model->index(0, 0), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    QVERIFY(QMetaObject::invokeMethod(
        tab->view, "customContextMenuRequested", Qt::DirectConnection,
        Q_ARG(QPoint, tab->view->visualRect(tab->model->index(0, local_title_column)).center())));
    auto* share = window.findChild<QAction*>(QStringLiteral("action-plugin-echo-share"));
    QVERIFY(share != nullptr);
    window.findChild<QMenu*>(QStringLiteral("bench-track-context-menu"))->close();
    QGuiApplication::clipboard()->clear();
    share->trigger();
    // Not in a music folder of this computer's: its album's name.
    QTRY_COMPARE(QGuiApplication::clipboard()->text(), QStringLiteral("shared:") + album);
    QTRY_VERIFY(notified.contains(QStringLiteral("Echo: shared:") + album));
    QSettings{}.remove(QStringLiteral("plugins"));
    QDir{folder}.removeRecursively();
}

// A panel of controls, asked with nothing playing; a button
// pressed runs it again, told what was pressed and what was typed -- which
// stays typed when it answers.
void BenchMainWindowTest::Plugins::aPanelsControlsAskItAgain() {
    QTemporaryDir out;
    QVERIFY(out.isValid());
    const auto folder = pluginFolders().value(0) + QStringLiteral("/controls");
    QVERIFY(QDir{}.mkpath(folder));
    {
        QFile manifest{folder + QStringLiteral("/plugin.json")};
        QVERIFY(manifest.open(QIODevice::WriteOnly));
        manifest.write(R"({"schema": 1, "name": "Controls", "panels": [{"id": "p",
                          "label": "Controls", "run": ["./p"], "always": true}]})");
        QFile script{folder + QStringLiteral("/p")};
        QVERIFY(script.open(QIODevice::WriteOnly));
        script.write(QStringLiteral(R"sh(#!/bin/sh
input=$(cat)
printf '%s\n' "$input" >> '%1'
did=$(printf '%s' "$input" | grep -o '"action":{"id":"[^"]*","value":"[^"]*"}' | sed 's/.*"id":"\([^"]*\)","value":"\([^"]*\)".*/\1:\2/')
printf '{"title": "did %s", "parts": [{"input": "room", "label": "Room"},
  {"button": "Start", "action": "start", "role": "primary"},
  {"text": "Glow", "buttons": [{"text": "vote", "action": "vote", "value": "7"}]}]}' "$did"
)sh")
                         .arg(out.filePath(QStringLiteral("told")))
                         .toUtf8());
        script.close();
        script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    }
    QSettings{}.setValue(pluginEnabledKey(QStringLiteral("controls")), true);

    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    auto* dock = window.findChild<QDockWidget*>(QStringLiteral("bench-plugin-panel-controls-p"));
    QVERIFY(dock != nullptr);
    if (dock->isHidden()) {
        window.findChild<QAction*>(QStringLiteral("action-toggle-panels"))->trigger();
    }
    dock->raise();
    QTRY_VERIFY(dock->isVisible());
    QTest::qWait(500);
    window.transport_timer_->stop();
    // Nothing playing: asked all the same.
    window.refreshPluginPanels(EnginePlayback::State{});
    QLabel* title = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT(
        (title = dock->findChild<QLabel*>(QStringLiteral("bench-plugin-panel-title"))) != nullptr,
        10'000);
    auto* room = dock->findChild<QLineEdit*>(QStringLiteral("bench-plugin-panel-input-room"));
    QVERIFY(room != nullptr);
    QTest::keyClicks(room, QStringLiteral("friday-doom"));
    QPushButton* start = nullptr;
    for (auto* button :
         dock->findChildren<QPushButton*>(QStringLiteral("bench-plugin-panel-button"))) {
        if (button->text() == QStringLiteral("Start")) {
            start = button;
        }
    }
    QVERIFY(start != nullptr);
    start->click();
    QTRY_VERIFY_WITH_TIMEOUT(
        (title = dock->findChild<QLabel*>(QStringLiteral("bench-plugin-panel-title"))) != nullptr &&
            title->text() == QStringLiteral("did start:"),
        10'000);
    QFile told{out.filePath(QStringLiteral("told"))};
    QVERIFY(told.open(QIODevice::ReadOnly));
    const auto lines = told.readAll().trimmed().split('\n');
    const auto last = QJsonDocument::fromJson(lines.last()).object();
    QCOMPARE(
        last.value(QStringLiteral("inputs")).toObject().value(QStringLiteral("room")).toString(),
        QStringLiteral("friday-doom"));
    QVERIFY(last.value(QStringLiteral("playing")).isNull());
    // Typed, it stays typed over the answer.
    QCOMPARE(dock->findChild<QLineEdit*>(QStringLiteral("bench-plugin-panel-input-room"))->text(),
             QStringLiteral("friday-doom"));
    // An item's button: its action and value.
    auto* vote = dock->findChild<QToolButton*>(QStringLiteral("bench-plugin-panel-item-button"));
    QVERIFY(vote != nullptr);
    vote->click();
    QTRY_VERIFY_WITH_TIMEOUT(
        dock->findChild<QLabel*>(QStringLiteral("bench-plugin-panel-title"))->text() ==
            QStringLiteral("did vote:7"),
        10'000);
    QSettings{}.remove(QStringLiteral("plugins"));
    QDir{folder}.removeRecursively();
}

// A panel photo can be replaced from a direct link. The view and the
// library must both get the engine copy, including when a fallback is listed.
void BenchMainWindowTest::Plugins::artistImageFromLinkAndFile() {
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.localEngine().does_file_work);
    const auto work = window.localEngine().file_work;
    const auto png = [](int side) {
        QImage photo{side, side, QImage::Format_RGB32};
        photo.fill(Qt::blue);
        QBuffer buffer;
        buffer.open(QIODevice::WriteOnly);
        photo.save(&buffer, "PNG");
        return buffer.data();
    };
    const auto initial = png(64);
    QVERIFY(work->set_artist_image(
        "A & B", std::span{reinterpret_cast<const std::uint8_t*>(initial.constData()),
                           static_cast<std::size_t>(initial.size())}));
    const auto folder = pluginFolders().value(0) + QStringLiteral("/photo");
    QVERIFY(QDir{}.mkpath(folder));
    QFile manifest{folder + QStringLiteral("/plugin.json")};
    QVERIFY(manifest.open(QIODevice::WriteOnly));
    manifest.write(R"({"schema":1,"name":"Photo","panels":[{"id":"photo","label":"Photo",
        "always":true,"run":["echo","{\"parts\":[{\"image\":[\"melody://artist-image?artist=A%20%26%20B\",\"https://example.invalid/photo.jpg\"]}]}"]}]})");
    manifest.close();
    QSettings{}.setValue(pluginEnabledKey(QStringLiteral("photo")), true);
    window.plugin_host_->reload();
    window.buildPluginPanels();
    auto* dock = window.findChild<QDockWidget*>(QStringLiteral("bench-plugin-panel-photo-photo"));
    QVERIFY(dock);
    dock->show();
    dock->raise();
    QWidget* picture = nullptr;
    QTRY_VERIFY((picture = dock->findChild<QWidget*>(QStringLiteral("bench-plugin-panel-image"))) &&
                picture->isVisible());
    QTRY_COMPARE(picture->sizeHint().width(), 64);

    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));
    connect(&server, &QTcpServer::newConnection, &server, [&server, bytes = png(96)] {
        auto* socket = server.nextPendingConnection();
        connect(socket, &QTcpSocket::readyRead, socket, [socket, bytes] {
            socket->readAll();
            socket->write(
                "HTTP/1.1 200 OK\r\nContent-Type: image/png\r\nConnection: close\r\n\r\n");
            socket->write(bytes);
            socket->disconnectFromHost();
        });
    });
    QContextMenuEvent event{QContextMenuEvent::Mouse, QPoint{5, 5},
                            picture->mapToGlobal(QPoint{5, 5})};
    QApplication::sendEvent(picture, &event);
    auto* link = window.findChild<QAction*>(QStringLiteral("action-artist-image-link"));
    QVERIFY(link);
    qobject_cast<QMenu*>(link->parent())->close();
    link->trigger();
    auto* dialog = window.findChild<QInputDialog*>();
    QVERIFY(dialog);
    dialog->setTextValue(QStringLiteral("http://127.0.0.1:%1/image.png").arg(server.serverPort()));
    dialog->accept();
    QTRY_COMPARE(picture->sizeHint().width(), 96);
    server.close();
    const auto saved = window.localCatalogue()->open()->artist_artwork("A & B");
    QVERIFY(saved);
    QCOMPARE(QImage::fromData(saved->data(), static_cast<int>(saved->size())).width(), 96);
    QTemporaryDir media;
    const auto path = media.filePath(QStringLiteral("photo #1.png"));
    {
        QFile photo{path};
        QVERIFY(photo.open(QIODevice::WriteOnly));
        QVERIFY(photo.write(png(128)) > 0);
    }
    QApplication::sendEvent(picture, &event);
    auto* file = window.findChild<QAction*>(QStringLiteral("action-artist-image-file"));
    QVERIFY(file);
    qobject_cast<QMenu*>(file->parent())->close();
    file->trigger();
    auto* picker = window.findChild<QFileDialog*>();
    QVERIFY(picker);
    picker->selectFile(path);
    QVERIFY(QMetaObject::invokeMethod(picker, "accept"));
    QTRY_COMPARE(picture->sizeHint().width(), 128);
    QVERIFY(QFile::remove(path));
    const auto copy = work->artist_image({}, "A & B", {});
    QVERIFY(copy);
    QCOMPARE(QImage::fromData(copy->data(), static_cast<int>(copy->size())).width(), 128);
    QVERIFY(work->set_artist_image("A & B", std::nullopt));
    QSettings{}.remove(QStringLiteral("plugins"));
    QDir{folder}.removeRecursively();
}

// A panel is told every tag the library has of what plays, and,
// asking for them, the artist's albums there -- by the album artist's
// MusicBrainz id and name, one for each release group.
void BenchMainWindowTest::Plugins::aPluginPanelIsToldTheLibrary() {
    const auto folder = pluginFolders().value(0) + QStringLiteral("/told");
    QVERIFY(QDir{}.mkpath(folder));
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto input = media.filePath(QStringLiteral("input.json"));
    {
        QFile manifest{folder + QStringLiteral("/plugin.json")};
        QVERIFY(manifest.open(QIODevice::WriteOnly));
        manifest.write(R"({"schema": 1, "name": "Told", "panels": [{"id": "told",
                          "label": "Told", "run": ["./told"], "library": ["artist-albums"],
                          "provided": ["discography"]}], "providers": [
                          {"id": "empty", "provides": "discography", "run": ["./told", "empty"]},
                          {"id": "known", "provides": "discography", "run": ["./told", "known"]}]})");
        QFile script{folder + QStringLiteral("/told")};
        QVERIFY(script.open(QIODevice::WriteOnly));
        // Only the second provider knows this artist. Both need the library tags.
        script.write(QStringLiteral(R"sh(#!/bin/sh
if [ -n "$1" ]; then
    grep -q musicbrainzalbumartistid || exit 1
    echo "$1" >> '%1.providers'
    if [ "$1" = empty ]; then echo '{}'; else echo '{"source":"known","albums":[]}'; fi
else
    cat > '%1'
    echo '{"title": "Told", "parts": []}'
fi
)sh")
                         .arg(input)
                         .toUtf8());
        script.close();
        script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    }
    QSettings{}.setValue(pluginEnabledKey(QStringLiteral("told")), true);
    // Two tracks of one release group, and another artist's.
    const auto music = media.filePath(QStringLiteral("music"));
    for (const auto* name : {"Credit/Rich/one.flac", "Credit/Rich/two.flac"}) {
        const auto path = music + QLatin1Char('/') + QLatin1String(name);
        QVERIFY(QDir{}.mkpath(QFileInfo{path}.absolutePath()));
        QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-flac.b64"), path));
    }
    const auto other = music + QStringLiteral("/Project/Tone/tone.flac");
    QVERIFY(QDir{}.mkpath(QFileInfo{other}.absolutePath()));
    QVERIFY(materialize_audio_fixture(QStringLiteral("tagged-tone-flac.b64"), other));

    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY_WITH_TIMEOUT(window.localEngine().does_file_work, 10'000);
    auto* panel = window.localLibrary();
    QVERIFY(panel != nullptr);
    panel->browser().addRoot(QFile::encodeName(music).toStdString());
    QTRY_VERIFY(!panel->browser().rootPaths().empty());
    {
        persistence::LibraryScanProgress progress;
        QVERIFY(window.localCatalogue()->open()->scan({}, progress).has_value());
    }
    auto* dock = window.findChild<QDockWidget*>(QStringLiteral("bench-plugin-panel-told-told"));
    QVERIFY(dock != nullptr);
    if (dock->isHidden()) {
        window.findChild<QAction*>(QStringLiteral("action-toggle-panels"))->trigger();
    }
    dock->raise();
    QTRY_VERIFY(dock->isVisible());

    // Told here that it plays; the engine, playing nothing, says nothing
    // of it, and the library says the rest.
    QTest::qWait(500);
    window.transport_timer_->stop();
    EnginePlayback::State state;
    state.status = QStringLiteral("playing");
    state.entry = QStringLiteral("e1");
    state.path = music + QStringLiteral("/Credit/Rich/one.flac");
    window.refreshPluginPanels(state);
    QTRY_VERIFY_WITH_TIMEOUT(
        dock->findChild<QLabel*>(QStringLiteral("bench-plugin-panel-title")) != nullptr, 10'000);
    QFile told_file{input};
    QVERIFY(told_file.open(QIODevice::ReadOnly));
    const auto told = QJsonDocument::fromJson(told_file.readAll()).object();
    QFile providers{input + QStringLiteral(".providers")};
    QVERIFY(providers.open(QIODevice::ReadOnly));
    QCOMPARE(providers.readAll(), QByteArray("empty\nknown\n"));
    QCOMPARE(told.value(QStringLiteral("discography"))
                 .toObject()
                 .value(QStringLiteral("source"))
                 .toString(),
             QStringLiteral("known"));
    const auto tags =
        told.value(QStringLiteral("playing")).toObject().value(QStringLiteral("tags")).toObject();
    QCOMPARE(tags.value(QStringLiteral("musicbrainzalbumartistid")).toArray().first().toString(),
             QStringLiteral("77777777-7777-7777-7777-777777777777"));
    QCOMPARE(tags.value(QStringLiteral("artist")).toArray().size(), 2);
    // A tag the library does not know as it is spelled, case aside.
    QCOMPARE(tags.value(QStringLiteral("custom_field")).toArray().last().toString(),
             QStringLiteral("second custom value"));
    const auto albums = told.value(QStringLiteral("artist_albums")).toArray();
    QCOMPARE(albums.size(), 1);
    const auto album = albums.first().toObject();
    QCOMPARE(album.value(QStringLiteral("album")).toString(), QStringLiteral("Rich Metadata"));
    QCOMPARE(album.value(QStringLiteral("tracks")).toInt(), 2);
    QSettings{}.remove(QStringLiteral("plugins"));
    QDir{folder}.removeRecursively();
}

// No lyrics in the file -- the lyrics providers asked in turn,
// the first to find them shown in the Lyrics panel.
void BenchMainWindowTest::Plugins::lyricsProvidersAreAskedWhenTheFileHasNone() {
    const auto provider = [](const QString& name, const QByteArray& answer) {
        const auto folder = pluginFolders().value(0) + QLatin1Char('/') + name;
        QVERIFY(QDir{}.mkpath(folder));
        QFile manifest{folder + QStringLiteral("/plugin.json")};
        QVERIFY(manifest.open(QIODevice::WriteOnly));
        manifest.write(QStringLiteral(R"({"schema": 1, "name": "%1", "providers": [{"id": "l",
                                         "provides": "lyrics", "run": ["./words"]}]})")
                           .arg(name)
                           .toUtf8());
        QFile script{folder + QStringLiteral("/words")};
        QVERIFY(script.open(QIODevice::WriteOnly));
        script.write("#!/bin/sh\ncat > /dev/null\nprintf '%s' '" + answer + "'\n");
        script.close();
        script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        QSettings{}.setValue(pluginEnabledKey(name), true);
    };
    provider(QStringLiteral("a-nothing"), R"({"lyrics": null})");
    provider(
        QStringLiteral("words"),
        R"({"lyrics": "[00:01.00]First line\n[00:02.00]Second line", "source": "Words test"})");
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto file = media.filePath(QStringLiteral("no-lyrics.wav"));
    write_wave(file, 44'100);

    BenchMainWindow window;
    window.show();
    QTRY_VERIFY_WITH_TIMEOUT(window.localEngine().does_file_work, 10'000);
    QTest::qWait(500);
    window.transport_timer_->stop();
    auto* show_lyrics = window.findChild<QAction*>(QStringLiteral("action-show-lyrics"));
    QVERIFY(show_lyrics != nullptr);
    if (!show_lyrics->isChecked()) {
        show_lyrics->trigger();
    }
    auto* dock = window.findChild<QDockWidget*>(QStringLiteral("bench-lyrics"));
    QTRY_VERIFY(dock != nullptr && dock->isVisible());
    EnginePlayback::State state;
    state.status = QStringLiteral("playing");
    state.entry = QStringLiteral("e1");
    state.path = file;
    window.refreshLyrics(state);
    auto* lines = dock->findChild<QListWidget*>(QStringLiteral("lyrics-lines"));
    QVERIFY(lines != nullptr);
    QTRY_COMPARE_WITH_TIMEOUT(lines->count(), 2, 15'000);
    QCOMPARE(lines->item(0)->text(), QStringLiteral("First line"));
    show_lyrics->trigger();
    QSettings{}.remove(QStringLiteral("plugins"));
    QSettings{}.remove(QStringLiteral("lyrics"));
    for (const auto* name : {"a-nothing", "words"}) {
        QDir{pluginFolders().value(0) + QLatin1Char('/') + QLatin1String(name)}.removeRecursively();
    }
}

// A plugin's triggers -- at start, by hand from Workspace › Run,
// when the library has changed and been still, for new albums -- one run of
// each at a time, asked again while it runs, once more after.
void BenchMainWindowTest::Plugins::pluginTriggersRunOnTheLibrarysNews() {
    QTemporaryDir out;
    QVERIFY(out.isValid());
    const auto log = out.filePath(QStringLiteral("log"));
    const auto folder = pluginFolders().value(0) + QStringLiteral("/hooks");
    QVERIFY(QDir{}.mkpath(folder));
    {
        QFile manifest{folder + QStringLiteral("/plugin.json")};
        QVERIFY(manifest.open(QIODevice::WriteOnly));
        manifest.write(R"({"schema": 1, "name": "Hooks", "triggers": [
            {"id": "page", "label": "Write the page", "run": ["./hook"],
             "on": ["start", "hand", "library-changed"]},
            {"id": "new", "on": "albums-added", "run": ["./hook"]}]})");
        QFile script{folder + QStringLiteral("/hook")};
        QVERIFY(script.open(QIODevice::WriteOnly));
        script.write(QStringLiteral(R"sh(#!/bin/sh
input=$(cat)
on=$(printf '%s' "$input" | grep -o '"on":"[^"]*"' | cut -d '"' -f 4)
folders=$(printf '%s' "$input" | grep -o '"folder":"[^"]*"' | cut -d '"' -f 4 | tr '\n' ' ')
echo "$on $folders" >> '%1'
while [ -f '%1.hold' ]; do sleep 0.05; done
exit 0
)sh")
                         .arg(log)
                         .toUtf8());
        script.close();
        script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    }
    QSettings{}.setValue(pluginEnabledKey(QStringLiteral("hooks")), true);
    qputenv("MELODY_LIBRARY_SETTLE_SECONDS", "0");
    const auto lines = [&log] {
        QFile file{log};
        if (!file.open(QIODevice::ReadOnly)) {
            return QStringList{};
        }
        QStringList read;
        for (const auto& line :
             QString::fromUtf8(file.readAll()).trimmed().split(QLatin1Char('\n'))) {
            read << line.trimmed();
        }
        return read;
    };

    BenchMainWindow window;
    window.show();
    // At start, once.
    QTRY_COMPARE(lines(), QStringList{QStringLiteral("start")});

    // By hand, from Workspace › Run.
    auto* page = window.findChild<QAction*>(QStringLiteral("action-run-plugin-hooks-page"));
    QVERIFY(page != nullptr);
    page->trigger();
    QTRY_COMPARE(lines().size(), 2);
    QCOMPARE(lines().back(), QStringLiteral("hand"));

    auto& triggers = *window.workspace_->triggers_;
    const auto running = [&folder] {
        return std::ranges::any_of(qApp->findChildren<QProcess*>(), [&folder](const QProcess* p) {
            return p->workingDirectory() == folder && p->state() != QProcess::NotRunning;
        });
    };
    QTRY_VERIFY(!running());
    QFile hold{log + QStringLiteral(".hold")};
    QVERIFY(hold.open(QIODevice::WriteOnly));
    hold.close();
    // Library changes during the first run cause just one follow-up.
    triggers.libraryChanged();
    QTRY_COMPARE(lines().size(), 3);
    triggers.libraryChanged();
    triggers.libraryChanged();
    QCoreApplication::processEvents();
    QVERIFY(hold.remove());
    QTRY_COMPARE(lines().size(), 4);
    QTRY_VERIFY(!running());
    QCOMPARE(lines().mid(2),
             (QStringList{QStringLiteral("library-changed"), QStringLiteral("library-changed")}));

    // Saving settings keeps the current run and every album waiting for it.
    const auto arrive = [&triggers](const std::string& album) {
        const auto path = "/srv/music/A/" + album;
        triggers.albumsAdded({AlbumArrival{.artist = "A",
                                           .album = album,
                                           .date = "1999",
                                           .folder = path,
                                           .paths = {path + "/01.flac"}}});
    };
    QVERIFY(hold.open(QIODevice::WriteOnly));
    hold.close();
    arrive("B");
    QTRY_COMPARE(lines().size(), 5);
    QCOMPARE(lines().back(), QStringLiteral("albums-added /srv/music/A/B"));
    arrive("C");
    window.plugin_host_->reload();
    window.buildPluginTriggers();
    arrive("D");
    QVERIFY(hold.remove());
    QTRY_COMPARE(lines().size(), 6);
    QTRY_VERIFY(!running());
    QCOMPARE(lines().back(), QStringLiteral("albums-added /srv/music/A/C /srv/music/A/D"));

    // Disabling the plugin cancels both a blocked program and its queued work.
    QVERIFY(hold.open(QIODevice::WriteOnly));
    hold.close();
    arrive("E");
    QTRY_COMPARE(lines().size(), 7);
    QVERIFY(running());
    arrive("F");
    QSettings{}.setValue(pluginEnabledKey(QStringLiteral("hooks")), false);
    window.plugin_host_->reload();
    window.buildPluginTriggers();
    QTRY_VERIFY(!running());
    QCOMPARE(lines().size(), 7);
    QVERIFY(!window.findChild<QAction*>(QStringLiteral("action-run-plugin-hooks-page")));

    qunsetenv("MELODY_LIBRARY_SETTLE_SECONDS");
    QSettings{}.remove(QStringLiteral("plugins"));
    QDir{folder}.removeRecursively();
}

// An album melody-cli queued and played is in no list of the window's until
// its queue has come, after the entry that plays: a panel asked then was told
// no tags, and the About plugin said the track names no artist. What plays is
// the engine's to say.
void BenchMainWindowTest::Plugins::aPluginPanelIsToldWhatAnotherClientStarted() {
    const auto folder = pluginFolders().value(0) + QStringLiteral("/about");
    QVERIFY(QDir{}.mkpath(folder));
    {
        QFile manifest{folder + QStringLiteral("/plugin.json")};
        QVERIFY(manifest.open(QIODevice::WriteOnly));
        manifest.write(R"({"schema": 1, "name": "About", "panels": [{"id": "artist",
                          "label": "About the artist", "run": ["./about"]}]})");
        QFile script{folder + QStringLiteral("/about")};
        QVERIFY(script.open(QIODevice::WriteOnly));
        script.write(R"sh(#!/bin/sh
artist=$(cat | grep -o '"artist":"[^"]*"' | head -n 1 | cut -d '"' -f 4)
printf '{"title": "About %s", "parts": []}' "$artist"
)sh");
        script.close();
        script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    }
    QSettings{}.setValue(pluginEnabledKey(QStringLiteral("about")), true);

    QTemporaryDir remote_state;
    QTemporaryDir media;
    QVERIFY(remote_state.isValid() && media.isValid());
    testing::TestEngine remote;
    QVERIFY2(remote.start(remote_state.path().toStdString(), true), remote.log().constData());
    const auto path = media.filePath(QStringLiteral("track.wav"));
    write_wave(path, wave_sample_rate * 60U);

    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY(window.remotePlayback() != nullptr && window.remotePlayback()->active());
    auto* dock = window.findChild<QDockWidget*>(QStringLiteral("bench-plugin-panel-about-artist"));
    QVERIFY(dock != nullptr);
    if (dock->isHidden()) {
        window.findChild<QAction*>(QStringLiteral("action-toggle-panels"))->trigger();
    }
    dock->raise();
    QTRY_VERIFY(dock->isVisible());

    auto other = protocol::Client::connect(protocol::Endpoint{
        .socket = remote.socket().toStdString(), .host = {}, .port = 0, .token = {}});
    QVERIFY(other.has_value());
    const auto entry = core::StableId::random().to_string();
    auto entries = protocol::Json::array();
    entries.push_back(protocol::Json{
        {"entry", entry},
        {"path", protocol::encode_raw_path(QFile::encodeName(path).toStdString())},
        {"title", "Over the Wall"},
        {"group",
         protocol::Json{{"artist", "Testament"}, {"album", "The Legacy"}, {"date", "1987"}}}});
    QVERIFY((*other)
                ->call("playback.replace_queue", protocol::Json{{"entries", std::move(entries)}})
                .has_value());
    QVERIFY((*other)->call("playback.play", protocol::Json{{"entry", entry}}).has_value());

    QLabel* title = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT(
        (title = dock->findChild<QLabel*>(QStringLiteral("bench-plugin-panel-title"))) != nullptr,
        10'000);
    // Its first answer, not one asked again once the queue had come.
    QCOMPARE(title->text(), QStringLiteral("About Testament"));
    QSettings{}.remove(QStringLiteral("plugins"));
    QDir{folder}.removeRecursively();
}

// A plugin's status in the status bar -- shown while it has something to
// say; pressed, its panel shows, and a press answered there asks the status
// again.
void BenchMainWindowTest::Plugins::aPluginStatusShowsItsPanel() {
    QTemporaryDir out;
    QVERIFY(out.isValid());
    const auto folder = pluginFolders().value(0) + QStringLiteral("/news");
    QVERIFY(QDir{}.mkpath(folder));
    const auto unread = out.filePath(QStringLiteral("unread"));
    {
        QFile manifest{folder + QStringLiteral("/plugin.json")};
        QVERIFY(manifest.open(QIODevice::WriteOnly));
        manifest.write(R"({"schema": 1, "name": "News",
                          "panels": [{"id": "releases", "label": "New releases",
                                      "run": ["./news", "panel"], "always": true}],
                          "status": [{"id": "new", "run": ["./news", "status"],
                                      "every": 30, "panel": "releases"}]})");
        QFile script{folder + QStringLiteral("/news")};
        QVERIFY(script.open(QIODevice::WriteOnly));
        script.write(QStringLiteral(R"sh(#!/bin/sh
input=$(cat)
if [ "$1" = status ]; then
    n=$(cat '%1')
    [ "$n" = 0 ] && { echo '{}'; exit 0; }
    printf '{"text": "New releases", "count": %s, "detail": "%s new"}' "$n" "$n"
    exit 0
fi
case "$input" in *'"id":"read"'*) echo 0 > '%1' ;; esac
printf '{"title": "Releases", "parts": [{"button": "Mark read", "action": "read"}]}'
)sh")
                         .arg(unread)
                         .toUtf8());
        script.close();
        script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        QFile count{unread};
        QVERIFY(count.open(QIODevice::WriteOnly));
        count.write("3\n");
    }
    QSettings{}.setValue(pluginEnabledKey(QStringLiteral("news")), true);

    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    window.transport_timer_->stop();
    auto* status =
        window.findChild<PluginStatusButton*>(QStringLiteral("bench-plugin-status-news-new"));
    QVERIFY(status != nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(status->isVisible(), 10'000);
    QCOMPARE(status->count(), 3);
    // Pressed, its panel shows, asked.
    auto* dock = window.findChild<QDockWidget*>(QStringLiteral("bench-plugin-panel-news-releases"));
    QVERIFY(dock != nullptr);
    dock->hide();
    QTRY_VERIFY(dock->isHidden());
    status->click();
    QTRY_VERIFY(dock->isVisible());
    QPushButton* read = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT((read = [dock]() -> QPushButton* {
                                 for (auto* button : dock->findChildren<QPushButton*>(
                                          QStringLiteral("bench-plugin-panel-button"))) {
                                     if (button->text() == QStringLiteral("Mark read")) {
                                         return button;
                                     }
                                 }
                                 return nullptr;
                             }()) != nullptr,
                             10'000);
    // A press answered: the status asked again, and with nothing to say
    // it goes.
    read->click();
    QTRY_VERIFY_WITH_TIMEOUT(status->isHidden(), 10'000);
    QSettings{}.remove(QStringLiteral("plugins"));
    QDir{folder}.removeRecursively();
}

// A panel's link asks another plugin's panel, told what to do,
// and puts files on this computer into a list of the name it gives -- but
// not when the link comes from outside Melody.
void BenchMainWindowTest::Plugins::aPanelsLinksAskAnotherPanelAndFillAList() {
    QTemporaryDir out;
    QVERIFY(out.isValid());
    const auto folder = pluginFolders().value(0) + QStringLiteral("/fetch");
    QVERIFY(QDir{}.mkpath(folder));
    const auto told = out.filePath(QStringLiteral("told"));
    {
        QFile manifest{folder + QStringLiteral("/plugin.json")};
        QVERIFY(manifest.open(QIODevice::WriteOnly));
        manifest.write(R"({"schema": 1, "name": "Fetch",
                          "panels": [{"id": "find", "label": "Find", "run": ["./find"],
                                      "always": true}]})");
        QFile script{folder + QStringLiteral("/find")};
        QVERIFY(script.open(QIODevice::WriteOnly));
        script.write(QStringLiteral(R"sh(#!/bin/sh
input=$(cat)
printf '%s\n' "$input" >> '%1'
printf '{"title": "Find", "parts": [{"text": "asked"}]}'
)sh")
                         .arg(told)
                         .toUtf8());
        script.close();
        script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    }
    QSettings{}.setValue(pluginEnabledKey(QStringLiteral("fetch")), true);
    const auto album = out.filePath(QStringLiteral("Downloads/Band - Record"));
    QVERIFY(QDir{}.mkpath(album));
    QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-flac.b64"),
                                      album + QStringLiteral("/01.flac")));

    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    window.transport_timer_->stop();
    auto* dock = window.findChild<QDockWidget*>(QStringLiteral("bench-plugin-panel-fetch-find"));
    QVERIFY(dock != nullptr);
    dock->hide();
    QTRY_VERIFY(dock->isHidden());
    const auto lastTold = [&told] {
        QFile file{told};
        if (!file.open(QIODevice::ReadOnly)) {
            return QJsonObject{};
        }
        return QJsonDocument::fromJson(file.readAll().trimmed().split('\n').last()).object();
    };
    // From a browser: neither followed.
    QVERIFY(window.openLink(
        QStringLiteral("melody://panel/fetch/find?action=search&value=Band%20Record")));
    QTest::qWait(300);
    QVERIFY(dock->isHidden());
    // From a panel: shown, and asked what the link says.
    window.openLinkUrl(
        QUrl{QStringLiteral("melody://panel/fetch/find?action=search&value=Band%20Record")});
    QTRY_VERIFY(dock->isVisible());
    QTRY_COMPARE_WITH_TIMEOUT(lastTold()
                                  .value(QStringLiteral("action"))
                                  .toObject()
                                  .value(QStringLiteral("value"))
                                  .toString(),
                              QStringLiteral("Band Record"), 10'000);
    // A folder into the list of that name, made for it.
    QUrl add{QStringLiteral("melody://list/add")};
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("name"), QStringLiteral("Downloads"));
    query.addQueryItem(QStringLiteral("path"), album);
    add.setQuery(query);
    QVERIFY(window.openLink(add.toString(QUrl::FullyEncoded)));
    QTest::qWait(300);
    const auto downloads = [&window]() -> ListTab* {
        for (auto& tab : window.workspace_->list_tabs_) {
            if (tab->document.name == "Downloads") {
                return tab.get();
            }
        }
        return nullptr;
    };
    QVERIFY(downloads() == nullptr);
    window.openLinkUrl(add);
    QTRY_VERIFY(downloads() != nullptr);
    QTRY_COMPARE_WITH_TIMEOUT(downloads()->model->rowCount(), 1, 10'000);
    QSettings{}.remove(QStringLiteral("plugins"));
    QDir{folder}.removeRecursively();
}

void BenchMainWindowTest::Plugins::panelRefreshPreservesFocusAndReloadKeepsDocks() {
    // 1. In-place refresh preserves keyboard focus and text selection on inputs.
    PluginPanelView view{QStringLiteral("Search")};
    view.resize(320, 400);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));

    PluginPanelContent content;
    content.title = QStringLiteral("Search");
    content.parts.emplace_back(PluginPanelContent::Input{
        .key = QStringLiteral("q"),
        .label = QStringLiteral("Query"),
        .value = QStringLiteral("initial"),
        .placeholder = {},
        .action = QStringLiteral("go"),
        .secret = false,
    });
    content.parts.emplace_back(PluginPanelContent::Heading{.text = QStringLiteral("Status")});
    content.parts.emplace_back(PluginPanelContent::Status{
        .text = QStringLiteral("Ready"),
        .detail = QStringLiteral("idle"),
        .live = true,
        .buttons = {},
    });
    view.showContent(content, false);

    auto* input = view.findChild<QLineEdit*>(QStringLiteral("bench-plugin-panel-input-q"));
    QVERIFY(input != nullptr);
    input->setFocus();
    view.activateWindow();
    QTRY_VERIFY(input->hasFocus());
    input->setSelection(1, 4);
    QCOMPARE(input->selectedText(), QStringLiteral("niti"));

    view.showContent(content, true);
    auto* refreshed = view.findChild<QLineEdit*>(QStringLiteral("bench-plugin-panel-input-q"));
    QVERIFY(refreshed != nullptr);
    QVERIFY(refreshed->hasFocus());
    QCOMPARE(refreshed->selectedText(), QStringLiteral("niti"));

    // 2. PluginPanelWindow keeps Ask again in the panel header and only Close in its button box.
    PluginPanelWindow panel_window{QStringLiteral("Search"), QStringLiteral("test/panel-window"),
                                   nullptr};
    auto* window_view = new PluginPanelView(QStringLiteral("Search"), &panel_window);
    panel_window.setContent(window_view);
    panel_window.show();
    auto* header_refresh =
        panel_window.findChild<QToolButton*>(QStringLiteral("bench-plugin-panel-refresh"));
    QVERIFY(header_refresh != nullptr);
    QVERIFY(!header_refresh->isHidden());
    auto* box = panel_window.findChild<QDialogButtonBox*>(
        QStringLiteral("bench-plugin-panel-window-buttons"));
    QVERIFY(box != nullptr);
    QCOMPARE(box->buttons().size(), 1);
    panel_window.close();

    // 3. Diff-based buildPluginPanels() keeps unchanged docks alive and populates Workspace ›
    // Panels.
    const auto folder = pluginFolders().value(0) + QStringLiteral("/steady");
    QVERIFY(QDir{}.mkpath(folder));
    {
        QFile manifest{folder + QStringLiteral("/plugin.json")};
        QVERIFY(manifest.open(QIODevice::WriteOnly));
        manifest.write(R"({"schema": 1, "name": "Steady",
                          "panels": [{"id": "side", "label": "Steady", "run": ["./side"],
                                      "always": true}]})");
        QFile script{folder + QStringLiteral("/side")};
        QVERIFY(script.open(QIODevice::WriteOnly));
        script.write("#!/bin/sh\ncat >/dev/null\nprintf '{\"title\":\"Steady\",\"parts\":[]}'\n");
        script.close();
        script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    }
    QSettings{}.setValue(pluginEnabledKey(QStringLiteral("steady")), true);

    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    window.transport_timer_->stop();

    auto* dock_before =
        window.findChild<QDockWidget*>(QStringLiteral("bench-plugin-panel-steady-side"));
    QVERIFY(dock_before != nullptr);
    const QPointer<QDockWidget> dock_guard{dock_before};

    window.plugin_host_->reload();
    window.buildPluginPanels();
    auto* dock_after =
        window.findChild<QDockWidget*>(QStringLiteral("bench-plugin-panel-steady-side"));
    QVERIFY(dock_guard != nullptr);
    QCOMPARE(dock_after, dock_before);

    auto* panels_menu = window.findChild<QMenu*>(QStringLiteral("menu-panels"));
    QVERIFY(panels_menu != nullptr);
    window.rebuildPanelsMenu();
    QStringList action_names;
    for (const auto* action : panels_menu->actions()) {
        if (!action->objectName().isEmpty()) {
            action_names << action->objectName();
        }
    }
    QVERIFY(action_names.contains(QStringLiteral("action-show-lyrics")));
    QVERIFY(action_names.contains(QStringLiteral("action-show-plugin-panel-steady-side")));
    QVERIFY(action_names.contains(QStringLiteral("action-toggle-panels")));

    QSettings{}.remove(QStringLiteral("plugins"));
    QDir{folder}.removeRecursively();
}

void BenchMainWindowTest::Plugins::activeSidePanelRestoresAcrossRestarts() {
    const auto make_panel_plugin = [](const QString& folder, const QString& name,
                                      const QString& label) {
        QVERIFY(QDir{}.mkpath(folder));
        QFile manifest{folder + QStringLiteral("/plugin.json")};
        QVERIFY(manifest.open(QIODevice::WriteOnly));
        manifest.write(QStringLiteral(R"({"schema": 1, "name": "%1",
                              "panels": [{"id": "side", "label": "%2", "run": ["./side"]}]})")
                           .arg(label, label)
                           .toUtf8());
        QFile script{folder + QStringLiteral("/side")};
        QVERIFY(script.open(QIODevice::WriteOnly));
        script.write("#!/bin/sh\ncat >/dev/null\nprintf '{\"title\":\"Side\",\"parts\":[]}'\n");
        script.close();
        script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        QSettings{}.setValue(pluginEnabledKey(name), true);
    };
    const auto find_panel = [](BenchMainWindow& window, const QString& name) {
        return dynamic_cast<AnimatedPanelDock*>(window.findChild<QDockWidget*>(name));
    };

    const auto alpha_folder = pluginFolders().value(0) + QStringLiteral("/alpha");
    const auto beta_folder = pluginFolders().value(0) + QStringLiteral("/beta");
    make_panel_plugin(alpha_folder, QStringLiteral("alpha"), QStringLiteral("Alpha"));
    make_panel_plugin(beta_folder, QStringLiteral("beta"), QStringLiteral("Beta"));
    QSettings{}.setValue(QStringLiteral("appearance/panel-animations"), false);
    QSettings{}.setValue(QStringLiteral("panels/shown"), true);
    QSettings{}.remove(QStringLiteral("panels/active"));
    QSettings{}.remove(QStringLiteral("panels/order"));

    // 1. Without a saved active panel, startup shows the first panel (Lyrics) rather than the last.
    {
        BenchMainWindow window;
        window.show();
        QTRY_VERIFY(window.workspace_->lists_restored_);
        window.transport_timer_->stop();

        auto* lyrics = find_panel(window, QStringLiteral("bench-lyrics"));
        auto* alpha = find_panel(window, QStringLiteral("bench-plugin-panel-alpha-side"));
        auto* beta = find_panel(window, QStringLiteral("bench-plugin-panel-beta-side"));
        QVERIFY(lyrics != nullptr);
        QVERIFY(alpha != nullptr);
        QVERIFY(beta != nullptr);
        QTRY_VERIFY(lyrics->isFront() && !alpha->isFront() && !beta->isFront());

        // 2. Switching to Alpha via the dock tab bar remembers it, and hiding/showing all panels
        // keeps Alpha in front instead of jumping to Beta.
        QTabBar* dock_tabs = nullptr;
        for (auto* bar : window.findChildren<QTabBar*>(Qt::FindDirectChildrenOnly)) {
            if (bar->count() >= 3) {
                dock_tabs = bar;
                break;
            }
        }
        QVERIFY(dock_tabs != nullptr);
        int alpha_tab = -1;
        for (int index = 0; index < dock_tabs->count(); ++index) {
            if (dock_tabs->tabText(index) == QStringLiteral("Alpha")) {
                alpha_tab = index;
                break;
            }
        }
        QVERIFY(alpha_tab >= 0);
        dock_tabs->setCurrentIndex(alpha_tab);
        QTRY_VERIFY(alpha->isFront() && !lyrics->isFront() && !beta->isFront());
        QCOMPARE(QSettings{}.value(QStringLiteral("panels/active")).toString(),
                 QStringLiteral("plugin-panels/alpha-side"));

        auto* toggle_panels = window.findChild<QAction*>(QStringLiteral("action-toggle-panels"));
        QVERIFY(toggle_panels != nullptr);
        toggle_panels->trigger();
        QTRY_VERIFY(lyrics->isHidden() && alpha->isHidden() && beta->isHidden());
        QCOMPARE(QSettings{}.value(QStringLiteral("panels/active")).toString(),
                 QStringLiteral("plugin-panels/alpha-side"));

        toggle_panels->trigger();
        QTRY_VERIFY(alpha->isFront() && !lyrics->isFront() && !beta->isFront());
        QTest::qWait(50);
        QVERIFY(alpha->isFront() && !lyrics->isFront() && !beta->isFront());
        window.close();
    }

    // 3. Restarting Melody brings back the remembered Alpha panel instead of Beta.
    {
        BenchMainWindow window;
        window.show();
        QTRY_VERIFY(window.workspace_->lists_restored_);
        window.transport_timer_->stop();

        auto* lyrics = find_panel(window, QStringLiteral("bench-lyrics"));
        auto* alpha = find_panel(window, QStringLiteral("bench-plugin-panel-alpha-side"));
        auto* beta = find_panel(window, QStringLiteral("bench-plugin-panel-beta-side"));
        QVERIFY(lyrics != nullptr);
        QVERIFY(alpha != nullptr);
        QVERIFY(beta != nullptr);
        QTRY_VERIFY(alpha->isFront() && !lyrics->isFront() && !beta->isFront());
        QTest::qWait(50);
        QVERIFY(alpha->isFront() && !lyrics->isFront() && !beta->isFront());

        // 4. Switching back to Lyrics remembers Lyrics for the next restart.
        lyrics->raise();
        QTRY_VERIFY(lyrics->isFront() && !alpha->isFront() && !beta->isFront());
        QCOMPARE(QSettings{}.value(QStringLiteral("panels/active")).toString(),
                 QStringLiteral("lyrics"));
        window.close();
    }

    {
        BenchMainWindow window;
        window.show();
        QTRY_VERIFY(window.workspace_->lists_restored_);
        window.transport_timer_->stop();

        auto* lyrics = find_panel(window, QStringLiteral("bench-lyrics"));
        auto* alpha = find_panel(window, QStringLiteral("bench-plugin-panel-alpha-side"));
        auto* beta = find_panel(window, QStringLiteral("bench-plugin-panel-beta-side"));
        QVERIFY(lyrics != nullptr);
        QVERIFY(alpha != nullptr);
        QVERIFY(beta != nullptr);
        QTRY_VERIFY(lyrics->isFront() && !alpha->isFront() && !beta->isFront());
        QTest::qWait(50);
        QVERIFY(lyrics->isFront() && !alpha->isFront() && !beta->isFront());

        // 4b. Reordering tabs in Qt's dock tab bar persists across hide/show and restarts.
        const auto find_dock_tabs = [](BenchMainWindow& target) -> QTabBar* {
            for (auto* bar : target.findChildren<QTabBar*>(Qt::FindDirectChildrenOnly)) {
                if (bar->count() >= 3) {
                    return bar;
                }
            }
            return nullptr;
        };
        const auto tab_titles = [](const QTabBar* bar) {
            QStringList titles;
            for (int i = 0; i < bar->count(); ++i) {
                titles << bar->tabText(i);
            }
            return titles;
        };
        auto* dock_tabs = find_dock_tabs(window);
        QVERIFY(dock_tabs != nullptr);
        const auto beta_tab =
            static_cast<int>(tab_titles(dock_tabs).indexOf(QStringLiteral("Beta")));
        QVERIFY(beta_tab > 0);
        dock_tabs->moveTab(beta_tab, 0);
        const QStringList expected_order{QStringLiteral("plugin-panels/beta-side"),
                                         QStringLiteral("lyrics"),
                                         QStringLiteral("plugin-panels/alpha-side")};
        QCOMPARE(QSettings{}.value(QStringLiteral("panels/order")).toStringList(), expected_order);

        auto* toggle_panels = window.findChild<QAction*>(QStringLiteral("action-toggle-panels"));
        QVERIFY(toggle_panels != nullptr);
        toggle_panels->trigger();
        QTRY_VERIFY(lyrics->isHidden() && alpha->isHidden() && beta->isHidden());
        toggle_panels->trigger();
        QTRY_VERIFY(!lyrics->isHidden() && !alpha->isHidden() && !beta->isHidden());
        QTest::qWait(50);
        dock_tabs = find_dock_tabs(window);
        QVERIFY(dock_tabs != nullptr);
        QCOMPARE(tab_titles(dock_tabs),
                 (QStringList{QStringLiteral("Beta"), QStringLiteral("Lyrics"),
                              QStringLiteral("Alpha")}));
        window.close();
    }

    // 4c. Restarting Melody restores the custom panel tab order.
    {
        BenchMainWindow window;
        window.show();
        QTRY_VERIFY(window.workspace_->lists_restored_);
        window.transport_timer_->stop();

        QTabBar* dock_tabs = nullptr;
        QTRY_VERIFY([&] {
            for (auto* bar : window.findChildren<QTabBar*>(Qt::FindDirectChildrenOnly)) {
                if (bar->count() >= 3) {
                    dock_tabs = bar;
                    return true;
                }
            }
            return false;
        }());
        QTest::qWait(50);
        QStringList titles;
        for (int i = 0; i < dock_tabs->count(); ++i) {
            titles << dock_tabs->tabText(i);
        }
        QCOMPARE(titles, (QStringList{QStringLiteral("Beta"), QStringLiteral("Lyrics"),
                                      QStringLiteral("Alpha")}));
        window.close();
    }

    // 5. If the remembered panel's plugin is disabled, startup falls back to the first panel.
    QSettings{}.remove(QStringLiteral("panels/order"));
    QSettings{}.setValue(QStringLiteral("panels/active"),
                         QStringLiteral("plugin-panels/alpha-side"));
    QSettings{}.setValue(pluginEnabledKey(QStringLiteral("alpha")), false);
    {
        BenchMainWindow window;
        window.show();
        QTRY_VERIFY(window.workspace_->lists_restored_);
        window.transport_timer_->stop();

        auto* lyrics = find_panel(window, QStringLiteral("bench-lyrics"));
        auto* beta = find_panel(window, QStringLiteral("bench-plugin-panel-beta-side"));
        QVERIFY(lyrics != nullptr);
        QVERIFY(beta != nullptr);
        QTRY_VERIFY(lyrics->isFront() && !beta->isFront());
        window.close();
    }

    QSettings{}.remove(QStringLiteral("panels"));
    QSettings{}.remove(QStringLiteral("plugins"));
    QSettings{}.remove(QStringLiteral("appearance/panel-animations"));
    QDir{alpha_folder}.removeRecursively();
    QDir{beta_folder}.removeRecursively();
}

} // namespace trackknife::bench

MELODY_QTEST_SHARDED_MAIN(trackknife::bench::BenchMainWindowTest::Plugins)

#include "window_plugins_test.moc"
