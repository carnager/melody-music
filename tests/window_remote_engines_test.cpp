// SPDX-License-Identifier: GPL-3.0-only

// The window test: engines elsewhere: their tabs, passwords and libraries.

#include "bench/lists_panel.hpp"
#include "bench/playback_tab_widget.hpp"
#include "bench/setup_dialog.hpp"
#include "bench/up_next_panel.hpp"
#include "trackknife/discovery/mdns.hpp"
#include "trackknife/engine/catalogue.hpp"
#include "window_test.hpp"
#include "workspace/file_opening.hpp"
#include "workspace/settings_session.hpp"

#include "trackknife/core/engine_state.hpp"
#include "trackknife/persistence/saved_profiles.hpp"
#include "uicommon/library_tree_view.hpp"
#include "workspace/artwork_session.hpp"
#include "workspace/sources.hpp"

#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <QLabel>
#include <QMessageBox>
#include <QPainter>
#include <QStandardItemModel>
#include <sqlite3.h>

namespace trackknife::bench {

class BenchMainWindowTest::RemoteEngines final : public window_test::Fixture {
    Q_OBJECT

  private slots:
    void theRemotesListsTakeItsIdOnceItSaysIt();
    void remoteEnginesAreKeptAsAList();
    void enginesAddedOrRemovedApplyAtOnce();
    void aPasswordGivenLaterReachesTheEngine();
    void anotherEngineAtTheSameAddressLeavesTheOldOnesLists();
    void aRemoteTabPlaysAndEditsOnItsEngine();
    void theWindowFollowsAnEngineStartedElsewhere();
    void whatPlaysNeedsNoEmptyTabBesideIt();
    void aRemoteTabRatesOnItsEngine();
    void aReleaseIsChosenThroughTheLibrarysEngine();
    void thisComputersListsStandApartFromTheLibrarys();
    void aListMadeForFilesIsNamedAfterTheirFolder();
    void thisComputersFilesMoveIntoTheLibrary();
    void enginesFoundOnTheNetworkAreAdded();
    void theFirstStartChoosesTheLibrary();
    void remoteUpNextKeepsItsIdentityAcrossARestart();
};

// An engine elsewhere not reached yet is known by its address.
// Reached, it says who it is: its lists take its id, which is remembered,
// and a restart finds them under it without asking again.
void BenchMainWindowTest::RemoteEngines::theRemotesListsTakeItsIdOnceItSaysIt() {
    QTemporaryDir remote_state;
    QVERIFY(remote_state.isValid());
    testing::TestEngine remote;
    QVERIFY2(remote.start(remote_state.path().toStdString(), true), remote.log().constData());
    QFile id_file{remote_state.path() + QStringLiteral("/engine-id")};
    QVERIFY(id_file.open(QIODevice::ReadOnly));
    const auto id = QString::fromUtf8(id_file.readAll()).trimmed();
    QVERIFY(!id.isEmpty());
    std::string list_id;
    {
        BenchMainWindow window;
        window.show();
        QTRY_VERIFY(window.workspace_->lists_restored_);
        QTRY_VERIFY(window.remotePlayback() != nullptr && window.remotePlayback()->active());
        auto* tab = window.workspace_->remoteQueueTab();
        QVERIFY(tab != nullptr);
        list_id = tab->document.id.to_string();
        QTRY_COMPARE(QString::fromStdString(tab->document.engine), id);
        QCOMPARE(testing::rememberedRemoteId(), id);
        window.workspace_->persistNow(true);
        window.close();
    }
    // Again: known by its id from the start, and its tab with it.
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QVERIFY(window.remoteEngine() != nullptr);
    QCOMPARE(window.remoteEngine()->key.text(), id);
    auto* tab = window.workspace_->tabForDocument(QString::fromStdString(list_id));
    QVERIFY(tab != nullptr);
    QCOMPARE(QString::fromStdString(tab->document.engine), id);
    QTRY_VERIFY(window.remotePlayback() != nullptr && window.remotePlayback()->active());
    QCOMPARE(window.workspace_->remoteQueueTab(), tab);
}

// The address now leads to another engine than the one whose id was kept --
// a NAS replaced, say. The link takes the new id; the lists of the engine it
// led to before stay that engine's rather than move to one without their files.
void BenchMainWindowTest::RemoteEngines::anotherEngineAtTheSameAddressLeavesTheOldOnesLists() {
    QTemporaryDir remote_state;
    QVERIFY(remote_state.isValid());
    testing::TestEngine remote;
    QVERIFY2(remote.start(remote_state.path().toStdString(), true), remote.log().constData());
    const auto before = QString::fromStdString(core::StableId::random().to_string());
    rememberEngineId(remote.socket(), before);
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    // A list of the engine that was there before, open as the window starts.
    auto* old_tab =
        window.workspace_->addList(persistence::ListDocument{.id = core::StableId::random(),
                                                             .name = "Of the old NAS",
                                                             .pinned = false,
                                                             .dirty = false,
                                                             .items = {},
                                                             .engine = before.toStdString()},
                                   false);
    QTRY_VERIFY(window.remotePlayback() != nullptr && window.remotePlayback()->active());
    QTRY_VERIFY(window.remoteEngine()->key.text() != before);
    QCOMPARE(QString::fromStdString(old_tab->document.engine), before);
    QVERIFY(window.workspace_->remoteQueueTab() != old_tab);
}

// The library elsewhere: its tabs first -- after a restart too, when it is
// not connected yet -- and this computer's lists after them, as their
// playlists are under Playlists.
void BenchMainWindowTest::RemoteEngines::thisComputersListsStandApartFromTheLibrarys() {
    QTemporaryDir remote_state;
    QVERIFY(remote_state.isValid());
    testing::TestEngine remote;
    QVERIFY2(remote.start(remote_state.path().toStdString(), true), remote.log().constData());
    testing::holdLibraryOnTheRemote();
    const auto groups = [](const BenchMainWindow& window) {
        QStringList found;
        for (int index = 0; index < window.tabs_->count(); ++index) {
            const auto group =
                window.workspace_->tabGroup(engineOfView(window.tabs_->widget(index)));
            if (found.isEmpty() || found.back() != group) {
                found.push_back(group);
            }
        }
        return found;
    };
    QStringList library_first{QString{}, QStringLiteral("This computer")};
    {
        BenchMainWindow window;
        window.show();
        QTRY_VERIFY(window.workspace_->lists_restored_);
        QTRY_VERIFY(window.remotePlayback() != nullptr && window.remotePlayback()->active());
        library_first.front() = window.remoteEngine()->catalogue->name();
        // Nothing open yet: an empty list of each engine, the library's shown.
        const auto one_each = [&window, &groups, &library_first] {
            return window.tabs_->count() == 2 && groups(window) == library_first;
        };
        QTRY_VERIFY(one_each());
        QCOMPARE(window.tabs_->currentIndex(), 0);
        // Closing an engine's last list leaves it an empty one, shown if the
        // closed one was.
        for (const int index : {0, 1}) {
            window.tabs_->setCurrentIndex(index);
            const QPointer<QWidget> closed{window.tabs_->widget(index)};
            window.closeTabAt(index);
            QTRY_VERIFY(closed == nullptr || window.tabs_->indexOf(closed) < 0);
            QCoreApplication::processEvents();
            QVERIFY(one_each());
            QCOMPARE(window.tabs_->currentIndex(), index);
        }
        // What the engine plays takes the empty one's place, and leaves one
        // when it goes.
        const auto library = window.workspace_->libraryKey();
        auto* playing = window.workspace_->playingTab(library);
        QVERIFY(one_each());
        QCOMPARE(window.tabs_->indexOf(playing->view), 0);
        QCOMPARE(window.tabs_->tabText(0), QStringLiteral("Now playing"));
        window.closeTabAt(0);
        QTRY_VERIFY(one_each());
        QVERIFY(!window.workspace_->list_tabs_.back()->queue_view);
        window.workspace_->createList(QStringLiteral("Tintenherz"), EngineKey::local());
        window.workspace_->createList(QStringLiteral("Kept"), EngineKey::local());
        window.workspace_->createList(QStringLiteral("Of the library"),
                                      window.workspace_->libraryKey());
        QCOMPARE(groups(window), library_first);
        // One engine's are shown at a time, the library's here; the switch
        // before them goes to the other's, at the tab last shown there.
        auto* tabs = static_cast<PlaybackTabWidget*>(window.tabs_);
        const auto shown = [tabs] {
            QList<int> found;
            for (int index = 0; index < tabs->count(); ++index) {
                if (tabs->isTabVisible(index)) {
                    found.push_back(index);
                }
            }
            return found;
        };
        const auto& engines = tabs->groupSwitch().buttons();
        QCOMPARE(engines.size(), 2U);
        QCOMPARE(engines[0]->accessibleName(), library_first[0]);
        QCOMPARE(engines[1]->accessibleName(), library_first[1]);
        window.tabs_->setCurrentIndex(1);
        QCOMPARE(shown(), (QList<int>{0, 1}));
        QVERIFY(engines[0]->isChecked() && !engines[1]->isChecked());
        window.tabs_->setCurrentIndex(3);
        QCOMPARE(shown(), (QList<int>{2, 3, 4}));
        QTest::mouseClick(engines[0], Qt::LeftButton);
        QCOMPARE(window.tabs_->currentIndex(), 1);
        QVERIFY(engines[0]->isChecked() && !engines[1]->isChecked());
        QTest::mouseClick(engines[1], Qt::LeftButton);
        QCOMPARE(window.tabs_->currentIndex(), 3);
        QCOMPARE(shown(), (QList<int>{2, 3, 4}));
        // A pinned tab stays without its close button as it comes back.
        window.toggleCurrentTabPinned();
        QTest::mouseClick(engines[0], Qt::LeftButton);
        QTest::mouseClick(engines[1], Qt::LeftButton);
        QVERIFY(tabs->bar().tabButton(3, QTabBar::RightSide)->isHidden());
        QVERIFY(!tabs->bar().tabButton(4, QTabBar::RightSide)->isHidden());
        window.toggleCurrentTabPinned();
        QVERIFY(!tabs->bar().tabButton(3, QTabBar::RightSide)->isHidden());
        // Dragging moves a tab among those shown.
        const auto& bar = tabs->bar();
        auto* kept = window.tabs_->widget(4);
        auto* first = window.tabs_->widget(2);
        const auto from = bar.tabRect(4).center();
        const auto mouse = [&window](const QEvent::Type type, const QPoint& at) {
            QMouseEvent event{type,
                              QPointF{at},
                              QPointF{window.tabs_->tabBar()->mapToGlobal(at)},
                              type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                              type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,
                              Qt::NoModifier};
            QApplication::sendEvent(window.tabs_->tabBar(), &event);
        };
        mouse(QEvent::MouseButtonPress, from);
        mouse(QEvent::MouseMove, {5, from.y()});
        mouse(QEvent::MouseButtonRelease, {5, from.y()});
        QCOMPARE(window.tabs_->widget(2), kept);
        QCOMPARE(window.tabs_->widget(3), first);
        QCOMPARE(groups(window), library_first);
        window.workspace_->persistNow(true);
        window.close();
    }
    remote.stop();
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    // Away, it goes by its address.
    library_first.front() = window.remoteEngine()->catalogue->name();
    QCOMPARE(groups(window), library_first);

    window.local_source_tabs_->setCurrentIndex(window.playlists_tab_);
    auto* panel = window.playlists_view_;
    const auto heading = [panel]() -> QTreeWidgetItem* {
        const auto found = panel->findItems(QStringLiteral("This computer"), Qt::MatchExactly);
        return found.isEmpty() ? nullptr : found.front();
    };
    const auto row = [panel] {
        const auto found =
            panel->findItems(QStringLiteral("Tintenherz"), Qt::MatchExactly | Qt::MatchRecursive);
        return found.isEmpty() ? nullptr : found.front();
    };
    // A tab is no playlist; one saved is, under its engine.
    QTRY_VERIFY(window.localPlayback()->active() && window.localEngine().lists.has_value());
    window.presentListsPanel();
    QVERIFY(row() == nullptr);
    auto other = protocol::Client::connect(protocol::Endpoint{
        .socket = engine_.socket().toStdString(), .host = {}, .port = 0, .token = {}});
    QVERIFY(other.has_value());
    const auto made = (*other)->call(
        "list.save",
        protocol::Json{{"name", "Tintenherz"}, {"items", listItems({"/music/Tintenherz/1.mp3"})}});
    QVERIFY(made.has_value());
    (*other)->close();
    const auto id = QString::fromStdString(made->value("id", std::string{}));
    QTRY_VERIFY(row() != nullptr && row()->parent() == heading());
    QCOMPARE(ListsPanel::idOf(row()), id);

    // Folded, it stays so as the lists are drawn anew; a search looks in it.
    QTest::mouseClick(panel->viewport(), Qt::LeftButton, {},
                      panel->visualItemRect(heading()).center());
    QVERIFY(!heading()->isExpanded());
    window.presentListsPanel();
    QVERIFY(!heading()->isExpanded());
    panel->setFilter(QStringLiteral("tinten"));
    QVERIFY(heading()->isExpanded());
    panel->setFilter({});
    QVERIFY(!heading()->isExpanded());
    heading()->setExpanded(true);

    panel->setCurrentItem(row());
    QTRY_VERIFY2(window.workspace_->tabOfPlaylist(EngineKey::local(), id) != nullptr,
                 qPrintable(window.statusBar()->currentMessage()));
    QCOMPARE(groups(window), library_first);
}

void BenchMainWindowTest::RemoteEngines::aListMadeForFilesIsNamedAfterTheirFolder() {
    const auto named = [](const std::vector<std::string>& paths) {
        std::vector<LocalTrackRow> rows;
        for (const auto& path : paths) {
            rows.emplace_back().raw_path = path;
        }
        return folderNameOf(rows);
    };
    QCOMPARE(named({"/music/Tintenherz/1.mp3", "/music/Tintenherz/2.mp3"}),
             QStringLiteral("Tintenherz"));
    QCOMPARE(named({"/music/Album/CD1/1.mp3", "/music/Album/CD2/1.mp3"}), QStringLiteral("Album"));
    QCOMPARE(named({"/music/ab/1.mp3", "/music/a/1.mp3"}), QStringLiteral("music"));
    QCOMPARE(named({"/music/a/1.mp3", "/other/1.mp3"}), QString{});
    QCOMPARE(named({}), QString{});
}

// Several engines elsewhere, kept as a list in order, with the id each
// gave.
void BenchMainWindowTest::RemoteEngines::remoteEnginesAreKeptAsAList() {
    testing::configureRemoteEngine(QStringLiteral("192.0.2.7:6603"));
    auto engines = loadRemoteEngines();
    QCOMPARE(engines.size(), std::size_t{1});
    QCOMPARE(engines.front().address, QStringLiteral("192.0.2.7:6603"));

    engines.push_back({.address = QStringLiteral("198.51.100.3:6603"), .id = {}});
    saveRemoteEngines(engines);
    QCOMPARE(loadRemoteEngines(), engines);

    rememberEngineId(QStringLiteral("198.51.100.3:6603"), QStringLiteral("def"));
    QCOMPARE(loadRemoteEngines().back().id, QStringLiteral("def"));

    saveRemoteEngines({});
    QVERIFY(loadRemoteEngines().empty());
}

// Engines added in Settings are connected, and those removed let go, at
// once -- no restart. A removed engine's lists stay, as an engine's that is
// not reached.
void BenchMainWindowTest::RemoteEngines::enginesAddedOrRemovedApplyAtOnce() {
    QTemporaryDir first_state;
    QTemporaryDir second_state;
    QVERIFY(first_state.isValid() && second_state.isValid());
    testing::TestEngine first;
    testing::TestEngine second;
    QVERIFY2(first.start(first_state.path().toStdString(), true), first.log().constData());
    QVERIFY2(second.start(second_state.path().toStdString(), true), second.log().constData());
    const RemoteEngineSetting first_setting{.address = first.socket(), .id = {}};
    const RemoteEngineSetting second_setting{.address = second.socket(), .id = {}};
    saveRemoteEngines({first_setting});
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY(window.workspace_->engines_[1]->playback->active());

    // Added: connected.
    saveRemoteEngines({first_setting, second_setting});
    window.workspace_->syncRemoteEngines();
    QCOMPARE(window.workspace_->engines_.size(), std::size_t{3});
    QTRY_VERIFY(window.workspace_->engines_[2]->playback->active());
    const auto first_key = window.workspace_->engines_[1]->key;
    auto* first_tab = window.workspace_->engineTab(*window.workspace_->engines_[1]);
    QVERIFY(first_tab != nullptr);
    const auto first_list = QString::fromStdString(first_tab->document.id.to_string());

    // Removed: let go, its list kept.
    saveRemoteEngines({second_setting});
    window.workspace_->syncRemoteEngines();
    QCOMPARE(window.workspace_->engines_.size(), std::size_t{2});
    QVERIFY(window.workspace_->link(first_key) == nullptr);
    QVERIFY(window.workspace_->tabForDocument(first_list) != nullptr);
    QVERIFY(window.workspace_->engines_[1]->playback->active());
    saveRemoteEngines({});
}

// An engine on the network added without its password, and "the password
// above" filled in afterwards: pressing OK again connects with it, rather
// than keeping the connection made with none until Melody restarts.
void BenchMainWindowTest::RemoteEngines::aPasswordGivenLaterReachesTheEngine() {
    QTemporaryDir state;
    QTemporaryDir music;
    QVERIFY(state.isValid() && music.isValid());
    const auto port = [] {
        QTcpServer probe;
        probe.listen(QHostAddress::LocalHost, 0);
        return probe.serverPort();
    }();
    const auto password = QStringLiteral("correct horse");
    QProcess engine;
    engine.setProgram(QStringLiteral(MELODY_ENGINE_BINARY));
    engine.setArguments({QStringLiteral("--socket"), state.filePath(QStringLiteral("melodyd.sock")),
                         QStringLiteral("--state"), state.path(), QStringLiteral("--listen"),
                         QStringLiteral("127.0.0.1:%1").arg(port), QStringLiteral("--password"),
                         password});
    engine.setProcessChannelMode(QProcess::MergedChannels);
    engine.start();
    QVERIFY(engine.waitForStarted());
    const auto address = QStringLiteral("127.0.0.1:%1").arg(port);
    QTRY_VERIFY_WITH_TIMEOUT(
        protocol::Client::connect(
            *protocol::Endpoint::parse(address.toStdString(), password.toStdString()))
            .has_value(),
        10'000);
    saveRemoteEngines({});
    QSettings{}.remove(QLatin1String(SettingsDialog::engine_password_key));
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    saveRemoteEngines({{.address = address, .id = {}}});
    window.workspace_->syncRemoteEngines();
    QCOMPARE(window.workspace_->engines_.size(), std::size_t{2});
    // Refused: no password yet.
    QVERIFY(!window.workspace_->engines_[1]->catalogue->open()->roots().has_value());
    QSettings{}.setValue(QLatin1String(SettingsDialog::engine_password_key), password);
    window.workspace_->syncRemoteEngines();
    QCOMPARE(window.workspace_->engines_.size(), std::size_t{2});
    auto& link = *window.workspace_->engines_[1];
    const auto folder = QFile::encodeName(music.path()).toStdString();
    link.library->addRoot(folder);
    const auto roots = [&link] {
        std::vector<std::string> found;
        if (auto listed = link.catalogue->open()->roots()) {
            for (const auto& root : *listed) {
                found.push_back(root.raw_path);
            }
        }
        return found;
    };
    QTRY_VERIFY_WITH_TIMEOUT(std::ranges::contains(roots(), folder), 5'000);
    saveRemoteEngines({});
    QSettings{}.remove(QLatin1String(SettingsDialog::engine_password_key));
    engine.terminate();
    QVERIFY(engine.waitForFinished(5'000));
}

// The smoke for a remote engine's list: filled from its library, it plays
// there. Rows added while it plays keep their identity and tags rather than
// being traded for the engine's bare paths; a removal reaches the engine.
// And an edit on its way survives an older state from a busy engine -- a
// remote scanning, as gemenon was -- which once blocked the window, dropped
// the new row and brought it back as a bare path.
void BenchMainWindowTest::RemoteEngines::aRemoteTabPlaysAndEditsOnItsEngine() {
    QTemporaryDir remote_state;
    QTemporaryDir media;
    QVERIFY(remote_state.isValid() && media.isValid());
    testing::TestEngine remote;
    QVERIFY2(remote.start(remote_state.path().toStdString(), true), remote.log().constData());
    const auto music = media.filePath(QStringLiteral("remote-music"));
    QVERIFY(QDir{}.mkpath(music));
    // Long enough to still be playing when looked at.
    write_wave(music + QStringLiteral("/long.wav"), wave_sample_rate * 60U);
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY(window.remotePlayback() != nullptr && window.remotePlayback()->active());
    {
        auto catalogue = window.remoteCatalogue()->open();
        QVERIFY(catalogue->add_root(QFile::encodeName(music).toStdString()).has_value());
        persistence::LibraryScanProgress progress;
        QVERIFY(catalogue->scan({}, progress).has_value());
    }
    auto* tab = window.workspace_->remoteQueueTab();
    QVERIFY(tab != nullptr);
    persistence::LibraryQuery albums;
    albums.kind = persistence::LibraryEntryKind::album;
    const auto page = window.remoteCatalogue()->open()->query(albums);
    QVERIFY(page && page->entries.size() == 1U);
    emit window.remoteLibrary()->browser().actionRequested(page->entries,
                                                           LocalLibraryAction::replace);
    QTRY_COMPARE(tab->model->rowCount(), 1);
    QTRY_COMPARE_WITH_TIMEOUT(window.remotePlayback()->state().status, QStringLiteral("playing"),
                              10'000);

    // Added while it plays.
    emit window.remoteLibrary()->browser().actionRequested(page->entries,
                                                           LocalLibraryAction::append);
    QTRY_COMPARE(tab->model->rowCount(), 2);
    const auto added = tab->model->rows();
    QTRY_COMPARE(window.remotePlayback()->state().queue_size, std::size_t{2});
    QTRY_VERIFY(!window.remotePlayback()->settling());
    const auto& now = tab->model->rows();
    QCOMPARE(now.size(), std::size_t{2});
    for (std::size_t index = 0; index < now.size(); ++index) {
        QCOMPARE(now[index].entry_id, added[index].entry_id);
        QVERIFY2(now[index].probed && now[index].title == added[index].title,
                 now[index].title.c_str());
    }
    tab->model->removeRowIndexes({1});
    window.workspace_->markTabDirty(*tab);
    QTRY_VERIFY(!window.remotePlayback()->settling());
    QTRY_COMPARE(window.remotePlayback()->state().queue_size, std::size_t{1});

    // An edit on its way, and a state from before it.
    auto extra = tab->model->rows().front();
    extra.entry_id = core::StableId::random();
    const auto pid = static_cast<pid_t>(remote.processId());
    QVERIFY(pid > 0);
    QVERIFY(::kill(pid, SIGSTOP) == 0);
    const auto resume = qScopeGuard([pid] { ::kill(pid, SIGCONT); });
    // The signal is only on its way: a loaded machine's engine answered the
    // edit before it stopped.
    siginfo_t stopped{};
    QVERIFY(::waitid(P_PID, static_cast<id_t>(pid), &stopped, WSTOPPED | WNOWAIT) == 0);
    tab->model->appendRows({extra});
    window.workspace_->markTabDirty(*tab);
    QVERIFY(window.remotePlayback()->settling());
    window.workspace_->engine_queue_revision_ = 0;
    QElapsedTimer waited;
    waited.start();
    emit window.remotePlayback()->changed();
    QVERIFY2(waited.elapsed() < 1'000, "the window does not wait on a busy engine");
    QCOMPARE(tab->model->rowCount(), 2);
    QCOMPARE(tab->model->rows().back().entry_id, extra.entry_id);
    ::kill(pid, SIGCONT);
    QTRY_VERIFY(!window.remotePlayback()->settling());
    QCOMPARE(tab->model->rowCount(), 2);
    QCOMPARE(tab->model->rows().back().entry_id, extra.entry_id);
    QVERIFY(tab->model->rows().back().probed);
    window.remotePlayback()->stop();
}

// Another client -- a picker, a script -- starts the remote engine while the
// window follows this computer's: the window follows the music there, shows
// it in the engine's playing list rather than a list of the user's, and
// leaves the engine's tags as the other client gave them -- it once sent its
// rows back in their place, which left a phone showing no tags.
void BenchMainWindowTest::RemoteEngines::theWindowFollowsAnEngineStartedElsewhere() {
    QTemporaryDir remote_state;
    QTemporaryDir media;
    QVERIFY(remote_state.isValid() && media.isValid());
    testing::TestEngine remote;
    QVERIFY2(remote.start(remote_state.path().toStdString(), true), remote.log().constData());
    std::vector<std::string> paths;
    for (const auto* name : {"old.wav", "one.wav", "two.wav", "three.wav"}) {
        const auto path = media.filePath(QString::fromLatin1(name));
        write_wave(path, wave_sample_rate * 60U);
        paths.push_back(QFile::encodeName(path).toStdString());
    }

    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY(window.remotePlayback() != nullptr && window.remotePlayback()->active());
    QVERIFY(window.workspace_->transport_ == window.localPlayback());

    auto other = protocol::Client::connect(protocol::Endpoint{
        .socket = remote.socket().toStdString(), .host = {}, .port = 0, .token = {}});
    QVERIFY(other.has_value());
    const auto queue = [&](const std::vector<std::size_t>& which) {
        std::vector<std::string> ids;
        auto entries = protocol::Json::array();
        for (const auto index : which) {
            ids.push_back(core::StableId::random().to_string());
            entries.push_back(protocol::Json{{"entry", ids.back()},
                                             {"path", protocol::encode_raw_path(paths[index])},
                                             {"title", "Track " + std::to_string(index)},
                                             {"group", protocol::Json{{"album_artist", "Band"},
                                                                      {"artist", "Band"},
                                                                      {"album", "Record"},
                                                                      {"date", "1992"}}}});
        }
        static_cast<void>((*other)->call("playback.replace_queue",
                                         protocol::Json{{"entries", std::move(entries)}}));
        return ids;
    };
    // A list of the user's on that engine, which what plays never replaces.
    auto* mine = window.workspace_->addList(
        persistence::ListDocument{.id = core::StableId::random(),
                                  .name = "Mine",
                                  .pinned = false,
                                  .dirty = false,
                                  .items = {},
                                  .engine = window.remoteEngine()->key.stored()},
        false);
    QVERIFY(mine != nullptr);
    // The server's queue already holds an album played there before.
    static_cast<void>(queue({0}));

    // A picker replaces it with an album and plays its second track -- the
    // window kept busy so both reach it in one report.
    const auto album = queue({1, 2, 3});
    QVERIFY((*other)->call("playback.play", protocol::Json{{"entry", album[1]}}).has_value());
    std::this_thread::sleep_for(std::chrono::milliseconds{600});

    QTRY_VERIFY_WITH_TIMEOUT(window.workspace_->transport_ == window.remotePlayback(), 10'000);
    auto* tab = window.workspace_->playingTab(window.remoteEngine()->key);
    QVERIFY(tab != nullptr && tab != mine);
    const auto id = [](const std::string& text) { return *core::StableId::parse(text); };
    QTRY_VERIFY(tab->model->rowOfEntry(id(album[0]), -1) >= 0 &&
                tab->model->rowOfEntry(id(album[2]), -1) >= 0);
    QCOMPARE(tab->model->rowCount(), 3);
    QCOMPARE(mine->model->rowCount(), 0);
    const auto marked = [&](const std::string& entry) {
        const auto row = tab->model->rowOfEntry(id(entry), -1);
        return row >= 0 && tab->model->index(row, 0).data(ui::track_current_role).toBool();
    };
    QTRY_VERIFY2(marked(album[1]), "the playing row is not marked");
    QVERIFY(!marked(album[0]) && !marked(album[2]));
    const auto held = (*other)->call("playback.queue");
    QVERIFY(held.has_value());
    QCOMPARE(held->at("entries").size(), std::size_t{3});
    for (const auto& entry : held->at("entries")) {
        QVERIFY2(entry.value("title", std::string{}).starts_with("Track "), entry.dump().c_str());
        QCOMPARE(entry.at("group").value("album", std::string{}), std::string{"Record"});
    }
    static_cast<void>((*other)->call("playback.stop"));
    (*other)->close();
}

// An engine with a queue has a tab: the one of what plays. Until it has said
// so an empty one stands there, at every start, as what plays is not kept.
void BenchMainWindowTest::RemoteEngines::whatPlaysNeedsNoEmptyTabBesideIt() {
    QTemporaryDir remote_state;
    QTemporaryDir media;
    QVERIFY(remote_state.isValid() && media.isValid());
    testing::TestEngine remote;
    QVERIFY2(remote.start(remote_state.path().toStdString(), true), remote.log().constData());
    const auto path = media.filePath(QStringLiteral("one.wav"));
    write_wave(path, wave_sample_rate * 60U);
    auto other = protocol::Client::connect(protocol::Endpoint{
        .socket = remote.socket().toStdString(), .host = {}, .port = 0, .token = {}});
    QVERIFY(other.has_value());
    const auto entry = core::StableId::random().to_string();
    QVERIFY((*other)->call(
        "playback.replace_queue",
        protocol::Json{
            {"entries",
             protocol::Json::array({protocol::Json{
                 {"entry", entry},
                 {"path", protocol::encode_raw_path(QFile::encodeName(path).toStdString())}}})}}));
    QVERIFY((*other)->call("playback.play", protocol::Json{{"entry", entry}}).has_value());
    const auto names = [](const BenchMainWindow& window) {
        QStringList found;
        for (const auto& tab : window.workspace_->list_tabs_) {
            if (!EngineKey::of(tab->document).isLocal()) {
                found.push_back(displayText(tab->document.name));
            }
        }
        return found;
    };
    for (int start = 0; start < 2; ++start) {
        BenchMainWindow window;
        window.show();
        QTRY_VERIFY(window.workspace_->lists_restored_);
        QTRY_VERIFY(window.remotePlayback() != nullptr && window.remotePlayback()->active());
        QTRY_COMPARE(names(window), QStringList{QStringLiteral("Now playing")});
        // A list of the user's is no stand-in, empty or not.
        const auto engine = window.remoteEngine()->key;
        auto* mine = window.workspace_->createList(QStringLiteral("Untitled"), engine);
        QCOMPARE(window.workspace_->playingTab(engine)->model->rowCount(), 1);
        QCOMPARE(names(window).size(), 2);
        window.workspace_->closeList(*mine);
        QCOMPARE(names(window), QStringList{QStringLiteral("Now playing")});
    }
    static_cast<void>((*other)->call("playback.stop"));
    (*other)->close();
}

void BenchMainWindowTest::RemoteEngines::aRemoteTabRatesOnItsEngine() {
    QTemporaryDir remote_state;
    QTemporaryDir media;
    QVERIFY(remote_state.isValid() && media.isValid());
    testing::TestEngine remote;
    QVERIFY2(remote.start(remote_state.path().toStdString(), true), remote.log().constData());
    const auto music = media.filePath(QStringLiteral("remote-music"));
    QVERIFY(QDir{}.mkpath(music));
    QVERIFY(materialize_audio_fixture(QStringLiteral("art-tone-flac.b64"),
                                      music + QStringLiteral("/art.flac")));

    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY(window.remotePlayback() != nullptr && window.remotePlayback()->active());
    {
        auto catalogue = window.remoteCatalogue()->open();
        QVERIFY(catalogue->add_root(QFile::encodeName(music).toStdString()).has_value());
        persistence::LibraryScanProgress progress;
        QVERIFY(catalogue->scan({}, progress).has_value());
    }
    auto* tab = window.workspace_->remoteQueueTab();
    QVERIFY(tab != nullptr);
    persistence::LibraryQuery albums;
    albums.kind = persistence::LibraryEntryKind::album;
    const auto page = window.remoteCatalogue()->open()->query(albums);
    QVERIFY(page && page->entries.size() == 1U);
    emit window.remoteLibrary()->browser().actionRequested(page->entries,
                                                           LocalLibraryAction::append);
    QTRY_COMPARE(tab->model->rowCount(), 1);
    QTRY_VERIFY(!tab->model->rows().front().album_rating_hash.empty());
    const auto track_hash = tab->model->rows().front().rating_hash;
    const auto album_hash = tab->model->rows().front().album_rating_hash;

    window.tabs_->setCurrentWidget(tab->view);
    tab->view->selectionModel()->select(
        tab->model->index(0, 0), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    QVERIFY(QMetaObject::invokeMethod(
        tab->view, "customContextMenuRequested", Qt::DirectConnection,
        Q_ARG(QPoint, tab->view->visualRect(tab->model->index(0, local_title_column)).center())));
    auto* track_stars = window.findChild<QAction*>(QStringLiteral("action-local-rate-6"));
    auto* album_stars = window.findChild<QAction*>(QStringLiteral("action-local-album-rate-8"));
    QVERIFY(track_stars != nullptr && album_stars != nullptr);
    track_stars->trigger();
    album_stars->trigger();
    window.findChild<QMenu*>(QStringLiteral("bench-track-context-menu"))->close();

    // Stored where the track lives, not on this computer's engine.
    const auto remote_ratings = [&window, &track_hash, &album_hash] {
        auto found = window.remoteCatalogue()->open()->ratings({track_hash, album_hash});
        return found ? *found : std::vector<unsigned>{};
    };
    QTRY_COMPARE(remote_ratings(), (std::vector<unsigned>{6U, 8U}));
    const auto here = window.localCatalogue()->open()->ratings({track_hash, album_hash});
    QVERIFY(here.has_value());
    QCOMPARE(*here, (std::vector<unsigned>{0U, 0U}));
}

// With the library on another engine, the tagger's Move offers
// its folders for this computer's files: sent there and taken into that
// engine's library, and undone while the tagger is open.
// A plugin's melody://choose/release where this computer's engine is not
// reached -- an older one, still running after an update: the library's asks
// MusicBrainz. With neither, it is said, not left as a button doing nothing.
void BenchMainWindowTest::RemoteEngines::aReleaseIsChosenThroughTheLibrarysEngine() {
    engine_.stop();
    const QUrl link{QStringLiteral(
        "melody://choose/release?panel=audiodump/rip&action=release&length=61000&length=59000")};
    {
        BenchMainWindow window;
        window.show();
        window.openLinkUrl(link);
        QVERIFY(window.findChild<QDialog*>(QStringLiteral("bench-release-chooser")) == nullptr);
        auto* refused =
            window.findChild<QMessageBox*>(QStringLiteral("bench-release-chooser-refused"));
        QVERIFY(refused != nullptr && refused->isVisible());
        refused->close();
    }
    QTemporaryDir remote_state;
    QVERIFY(remote_state.isValid());
    testing::TestEngine remote;
    QVERIFY2(remote.start(remote_state.path().toStdString(), true), remote.log().constData());
    testing::holdLibraryOnTheRemote();
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY_WITH_TIMEOUT(
        window.workspace_->fileWorkOf(window.workspace_->libraryKey()) != nullptr, 10'000);
    QVERIFY(!window.workspace_->libraryKey().isLocal());
    QVERIFY(window.workspace_->fileWorkOf(EngineKey::local()) == nullptr);
    window.openLinkUrl(link);
    auto* chooser = window.findChild<QDialog*>(QStringLiteral("bench-release-chooser"));
    QVERIFY(chooser != nullptr && chooser->isVisible());
    chooser->close();
}

void BenchMainWindowTest::RemoteEngines::thisComputersFilesMoveIntoTheLibrary() {
    QTemporaryDir remote_state;
    QTemporaryDir media;
    QVERIFY(remote_state.isValid() && media.isValid());
    testing::TestEngine remote;
    // With a stream port: what is sent to it comes in there.
    const auto stream_port = [] {
        const auto probe = ::socket(AF_INET, SOCK_STREAM, 0);
        if (probe < 0) {
            return std::uint16_t{0};
        }
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t length = sizeof(address);
        ::bind(probe, reinterpret_cast<const sockaddr*>(&address), sizeof(address));
        ::getsockname(probe, reinterpret_cast<sockaddr*>(&address), &length);
        ::close(probe);
        return std::uint16_t{ntohs(address.sin_port)};
    }();
    QVERIFY(stream_port != 0);
    QVERIFY2(
        remote.start(remote_state.path().toStdString(), true,
                     {QStringLiteral("--http"), QStringLiteral("127.0.0.1:%1").arg(stream_port)}),
        remote.log().constData());
    const auto music = media.filePath(QStringLiteral("remote-music"));
    QVERIFY(QDir{}.mkpath(music));
    const auto here = media.filePath(QStringLiteral("here.flac"));
    QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-flac.b64"), here));
    const auto raw = [](const QString& path) {
        const auto encoded = QFile::encodeName(path);
        return std::string{encoded.constData(), static_cast<std::size_t>(encoded.size())};
    };
    // The remote holds the library.
    testing::holdLibraryOnTheRemote();

    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY(window.remotePlayback() != nullptr && window.remotePlayback()->active());
    QVERIFY(window.remoteCatalogue()->open()->add_root(raw(music)).has_value());
    const auto* library = window.workspace_->libraryElsewhere();
    QVERIFY(library != nullptr && library->browser);
    library->browser->reload();
    QTRY_VERIFY(!library->browser->rootPaths().empty());
    bool layout_saved = false;
    window.workspace_->preset_service_->saveOutputLayoutProfile(
        persistence::SavedOutputLayoutProfile{
            .id = core::StableId::random(),
            .profile =
                operations::OutputLayoutProfile{
                    .schema_version = 1U,
                    .name = "Added",
                    .dialect = {},
                    .relative_directory_expression = "Added",
                    .basename_expression = "moved",
                    .sanitization_policy = {"linux", 1U},
                },
        },
        [&layout_saved](const QString& error) { layout_saved = error.isEmpty(); });
    QTRY_VERIFY(layout_saved);

    window.workspace_->openLocalPaths({raw(here)});
    ListTab* tab = nullptr;
    QTRY_VERIFY((tab = [&window]() -> ListTab* {
                    for (auto& candidate : window.workspace_->list_tabs_) {
                        if (EngineKey::of(candidate->document).isLocal() &&
                            candidate->model->rowCount() == 1) {
                            return candidate.get();
                        }
                    }
                    return nullptr;
                }()) != nullptr);
    window.tabs_->setCurrentWidget(tab->view);
    QTRY_VERIFY_WITH_TIMEOUT(tab->model->rows().front().probed, 5'000);
    tab->view->selectionModel()->select(
        tab->model->index(0, 0), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    auto* properties_action = window.findChild<QAction*>(QStringLiteral("action-track-properties"));
    QTRY_VERIFY(properties_action->isEnabled());
    QTRY_VERIFY_WITH_TIMEOUT(window.localEngine().does_file_work, 10'000);
    properties_action->trigger();
    auto* properties = window.findChild<QDialog*>(QStringLiteral("bench-metadata-properties"));
    QVERIFY(properties != nullptr);
    auto* tagger = properties->findChild<TaggerSession*>();
    QVERIFY(tagger != nullptr);
    QTRY_VERIFY(tagger->layoutsAvailable());
    const auto layouts = tagger->layouts();
    const auto layout =
        std::ranges::find(layouts, QStringLiteral("Added"), &TaggerSession::Choice::name);
    QVERIFY(layout != layouts.end());
    tagger->selectLayout(static_cast<int>(std::distance(layouts.begin(), layout)));

    // The library's folder is offered, by the engine holding it.
    const auto choices = tagger->destinations();
    const auto offered =
        std::ranges::find_if(choices, [&music](const TaggerSession::Choice& choice) {
            return choice.name.startsWith(QStringLiteral("Library on ")) &&
                   choice.name.endsWith(music);
        });
    QVERIFY2(offered != choices.end(),
             qPrintable(choices.empty() ? QString{} : choices.back().name));
    tagger->selectDestination(static_cast<int>(std::distance(choices.begin(), offered)));
    tagger->chooseRename(true);
    tagger->chooseMove(true);
    QVERIFY2(tagger->moveAvailable(), qPrintable(tagger->moveTooltip()));
    auto* apply =
        properties->findChild<QPushButton*>(QStringLiteral("bench-metadata-apply-changes"));
    QTRY_VERIFY(apply->isEnabled());
    QTest::mouseClick(apply, Qt::LeftButton);

    // Sent into the library's folder -- no folder shared between the two
    // engines -- and the library has it.
    const auto target = music + QStringLiteral("/Added/moved.flac");
    QTRY_VERIFY2_WITH_TIMEOUT(QFile::exists(target),
                              qPrintable(window.statusBar()->currentMessage()), 10'000);
    QVERIFY(!QFile::exists(here));
    const auto in_library = [&window, &raw, &target] {
        persistence::LibraryQuery lookup;
        lookup.kind = persistence::LibraryEntryKind::track;
        lookup.raw_path = raw(target);
        lookup.limit = 1;
        const auto found = window.remoteCatalogue()->open()->query(lookup);
        return found && found->entries.size() == 1U;
    };
    QTRY_VERIFY_WITH_TIMEOUT(in_library(), 10'000);

    // Undone while the tagger is open: taken back there, and here again.
    QTRY_VERIFY(tagger->canUndoWrite());
    tagger->undoWrite();
    QTRY_VERIFY_WITH_TIMEOUT(!tagger->undoingWrite(), 10'000);
    QVERIFY(QFile::exists(here));
    QVERIFY(!QFile::exists(target));
    QTRY_VERIFY_WITH_TIMEOUT(!in_library(), 10'000);
    QCOMPARE(tab->model->rowCount(), 1);
    QCOMPARE(tab->model->rows().front().raw_path, raw(here));

    // Undone as soon as it can be, while the file is still on its way: the
    // library keeps no copy of it either.
    QTRY_VERIFY(apply->isEnabled());
    QTest::mouseClick(apply, Qt::LeftButton);
    QTRY_VERIFY_WITH_TIMEOUT(tagger->canUndoWrite(), 10'000);
    tagger->undoWrite();
    QTRY_VERIFY_WITH_TIMEOUT(!tagger->undoingWrite(), 10'000);
    QVERIFY(QFile::exists(here));
    QVERIFY(!QFile::exists(target));

    // Sent again, and the tagger closed: nothing can bring it back here, so
    // the list does not go on naming the copy that waited in the outbox.
    QTRY_VERIFY(apply->isEnabled());
    QTest::mouseClick(apply, Qt::LeftButton);
    QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(target), 10'000);
    properties->close();
    QTRY_COMPARE_WITH_TIMEOUT(tab->model->rowCount(), 0, 10'000);
    QTRY_VERIFY(!tab->document.dirty);
    QVERIFY(QFile::exists(target));
    testing::holdLibraryHere();
}

// What is asked to play next on a remote engine is held there by the
// window's identity, and found by it again after a restart.
void BenchMainWindowTest::RemoteEngines::remoteUpNextKeepsItsIdentityAcrossARestart() {
    QTemporaryDir remote_state;
    QTemporaryDir media;
    QVERIFY(remote_state.isValid() && media.isValid());
    testing::TestEngine remote;
    QVERIFY2(remote.start(remote_state.path().toStdString(), true), remote.log().constData());
    const auto music = media.filePath(QStringLiteral("remote-music"));
    QVERIFY(QDir{}.mkpath(music));
    write_wave(music + QStringLiteral("/first.wav"), wave_sample_rate * 60U);
    write_wave(music + QStringLiteral("/asked.wav"), wave_sample_rate * 60U);
    const auto engine_requests = [&remote] {
        auto client = protocol::Client::connect(protocol::Endpoint{
            .socket = remote.socket().toStdString(), .host = {}, .port = 0, .token = {}});
        std::vector<std::string> ids;
        if (!client) {
            return ids;
        }
        if (auto answer = (*client)->call("playback.requests")) {
            for (const auto& id : answer->value("entries", protocol::Json::array())) {
                ids.push_back(id.get<std::string>());
            }
        }
        (*client)->close();
        return ids;
    };

    std::string asked_id;
    {
        BenchMainWindow window;
        window.show();
        QTRY_VERIFY(window.workspace_->lists_restored_);
        QTRY_VERIFY(window.remotePlayback() != nullptr && window.remotePlayback()->active());
        {
            auto catalogue = window.remoteCatalogue()->open();
            QVERIFY(catalogue->add_root(QFile::encodeName(music).toStdString()).has_value());
            persistence::LibraryScanProgress progress;
            QVERIFY(catalogue->scan({}, progress).has_value());
        }
        persistence::LibraryQuery tracks;
        tracks.kind = persistence::LibraryEntryKind::track;
        const auto page = window.remoteCatalogue()->open()->query(tracks);
        QVERIFY(page && page->entries.size() == 2U);
        emit window.remoteLibrary()->browser().actionRequested({page->entries[0]},
                                                               LocalLibraryAction::replace);
        QTRY_COMPARE(window.remotePlayback()->state().status, QStringLiteral("playing"));
        window.remotePlayback()->setVolume(0);
        std::vector<LocalTrackRow> asked;
        window.remoteLibrary()->resolveEntryRows(
            {page->entries[1]},
            [&asked](std::vector<LocalTrackRow> rows) { asked = std::move(rows); });
        QTRY_COMPARE(asked.size(), std::size_t{1});
        window.workspace_->enqueueLocalRequests(asked, -1, window.remoteEngine()->key);
        QCOMPARE(window.workspace_->playback_.requests.pending().size(), std::size_t{1});
        asked_id =
            window.workspace_->playback_.requests.pending().front().source.entry_id.to_string();
        QTRY_VERIFY(engine_requests() == std::vector<std::string>{asked_id});

        // Up Next is that of the engine that plays: the other's is not
        // shown, stays with its engine, and is there again on the way back.
        auto& workspace = *window.workspace_;
        const auto waiting = [&window] {
            return window.up_next_->findChild<QLabel*>(QStringLiteral("up-next-status"))->text();
        };
        const auto remote_name = window.remoteCatalogue()->name();
        QCOMPARE(waiting(), remote_name + QStringLiteral(" · 1 waiting"));
        workspace.followPlayback(window.localPlayback(), false);
        QCOMPARE(waiting(), QStringLiteral("This computer · 0 waiting"));
        QVERIFY(engine_requests() == std::vector<std::string>{asked_id});
        workspace.followPlayback(window.remotePlayback(), false);
        workspace.reattachToEngine();
        QTRY_COMPARE(waiting(), remote_name + QStringLiteral(" · 1 waiting"));
        QVERIFY(engine_requests() == std::vector<std::string>{asked_id});
    }

    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY(window.remotePlayback() != nullptr && window.remotePlayback()->active());
    QTRY_COMPARE(window.workspace_->playback_.requests.pending().size(), std::size_t{1});
    QCOMPARE(window.workspace_->playback_.requests.pending().front().source.entry_id.to_string(),
             asked_id);
    QVERIFY(engine_requests() == std::vector<std::string>{asked_id});
    // Played, it leaves the waiting list.
    QTRY_VERIFY(window.workspace_->transport_ == window.remotePlayback());
    window.remotePlayback()->next();
    QTRY_VERIFY(window.workspace_->playback_.requests.pending().empty());
    window.remotePlayback()->stop();
}

// Engines find each other: one found on the network that takes this
// computer's password is added and connected; one that does not, or this
// computer's own, is not; and one removed in Settings is not added again.
void BenchMainWindowTest::RemoteEngines::enginesFoundOnTheNetworkAreAdded() {
    QTemporaryDir state;
    QVERIFY(state.isValid());
    const auto free_port = [] {
        QTcpServer probe;
        probe.listen(QHostAddress::LocalHost, 0);
        return probe.serverPort();
    };
    const auto port = free_port();
    const auto password = QStringLiteral("correct horse");
    QProcess engine;
    engine.setProgram(QStringLiteral(MELODY_ENGINE_BINARY));
    engine.setArguments({QStringLiteral("--socket"), state.filePath(QStringLiteral("melodyd.sock")),
                         QStringLiteral("--state"), state.path(), QStringLiteral("--listen"),
                         QStringLiteral("127.0.0.1:%1").arg(port), QStringLiteral("--password"),
                         password});
    engine.setProcessEnvironment([] {
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert(QStringLiteral("MELODYD_CONFIG"), QStringLiteral("empty"));
        return environment;
    }());
    engine.setProcessChannelMode(QProcess::MergedChannels);
    engine.start();
    QVERIFY(engine.waitForStarted());
    const auto address = QStringLiteral("127.0.0.1:%1").arg(port);
    QTRY_VERIFY_WITH_TIMEOUT(
        protocol::Client::connect(
            *protocol::Endpoint::parse(address.toStdString(), password.toStdString()))
            .has_value(),
        10'000);
    saveRemoteEngines({});
    QSettings{}.setValue(QLatin1String(SettingsDialog::engine_password_key), password);
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY(!window.workspace_->localCatalogue()->engineId().isEmpty());
    const auto own = window.workspace_->localCatalogue()->engineId().toStdString();

    const auto found = [](const QString& name, std::uint16_t at, std::string id) {
        return discovery::Found{.instance = name.toStdString(),
                                .address = "127.0.0.1",
                                .port = at,
                                .txt = {{"id", std::move(id)}}};
    };
    window.workspace_->enginesFound({found(QStringLiteral("Shelf"), port, "shelf-id"),
                                     found(QStringLiteral("Nobody"), free_port(), "nobody-id"),
                                     found(QStringLiteral("Me"), free_port(), own)});
    QVERIFY(!window.workspace_->engines_tried_.contains(QString::fromStdString(own)));
    QTRY_COMPARE(window.workspace_->engines_.size(), std::size_t{2});
    QTRY_VERIFY(window.workspace_->engines_[1]->playback->active());
    QCOMPARE(loadRemoteEngines().size(), std::size_t{1});
    QCOMPARE(loadRemoteEngines().front().address, address);

    // Removed in Settings: forgotten, and not asked again when found.
    QTRY_VERIFY(!loadRemoteEngines().front().id.isEmpty());
    {
        SettingsSession settings;
        settings.selectEngine(0);
        settings.removeEngine();
        QVERIFY(!settings.save().has_value());
    }
    QCOMPARE(forgottenEngines().size(), 1);
    window.workspace_->syncRemoteEngines();
    QCOMPARE(window.workspace_->engines_.size(), std::size_t{1});
    window.workspace_->engines_tried_.clear();
    window.workspace_->enginesFound(
        {found(QStringLiteral("Shelf"), port, forgottenEngines().front().toStdString())});
    QVERIFY(window.workspace_->engines_tried_.empty());
    QVERIFY(loadRemoteEngines().empty());

    saveForgottenEngines({});
    QSettings{}.remove(QLatin1String(SettingsDialog::engine_password_key));
    engine.terminate();
    QVERIFY(engine.waitForFinished(5'000));
}

// The first start: an engine found elsewhere is not started without its
// password; one that does not answer is said, and nothing is saved; the one
// chosen is kept, with the password, as the library's engine.
void BenchMainWindowTest::RemoteEngines::theFirstStartChoosesTheLibrary() {
    saveRemoteEngines({});
    QSettings{}.remove(QLatin1String(SettingsDialog::engine_password_key));
    QVERIFY(SetupSession::wanted());
    SetupDialog setup{std::make_unique<SetupSession>(false, std::chrono::milliseconds{0})};
    setup.show();
    auto* engines = setup.findChild<QListWidget*>(QStringLiteral("bench-setup-engines"));
    auto* password = setup.findChild<QLineEdit*>(QStringLiteral("bench-setup-password"));
    auto* start = setup.findChild<QPushButton*>(QStringLiteral("bench-setup-start"));
    auto* problem = setup.findChild<QLabel*>(QStringLiteral("bench-setup-problem"));
    auto* typed = setup.findChild<QLineEdit*>(QStringLiteral("bench-setup-address"));
    QVERIFY(engines && password && start && problem && typed);
    // Nothing answered yet: the address is offered.
    QTRY_VERIFY(typed->isVisible());

    setup.session().take({discovery::Found{
        .instance = "Shelf", .address = "192.0.2.7", .port = 6600, .txt = {{"id", "shelf-id"}}}});
    QCOMPARE(engines->count(), 2);
    // Chosen without its password: not started.
    engines->setCurrentRow(1);
    QTest::mouseClick(start, Qt::LeftButton);
    QVERIFY(setup.isVisible());
    QVERIFY(SetupSession::wanted());
    QVERIFY(!setup.session().addAddress(QStringLiteral("shelf:99999")));

    // One that does not answer is said, and nothing is saved.
    const auto silent = [] {
        QTcpServer probe;
        probe.listen(QHostAddress::LocalHost, 0);
        return probe.serverPort();
    }();
    typed->setText(QStringLiteral("127.0.0.1:%1").arg(silent));
    QTest::keyClick(typed, Qt::Key_Return);
    password->setText(QStringLiteral("correct horse"));
    QTest::mouseClick(start, Qt::LeftButton);
    QTRY_VERIFY2(problem->text().contains(QStringLiteral("did not answer")),
                 qPrintable(problem->text()));
    QVERIFY(setup.isVisible());
    QVERIFY(SetupSession::wanted());

    engines->setCurrentRow(1);
    setup.save();
    QCOMPARE(QSettings{}.value(QLatin1String(SettingsDialog::engine_password_key)).toString(),
             QStringLiteral("correct horse"));
    QCOMPARE(libraryEngine(), QStringLiteral("192.0.2.7:6600"));
    const auto saved = loadRemoteEngines();
    QCOMPARE(saved.size(), std::size_t{1});
    QCOMPARE(saved.front().name, QStringLiteral("Shelf"));
    QCOMPARE(saved.front().id, QStringLiteral("shelf-id"));
    QVERIFY(!SetupSession::wanted());

    saveRemoteEngines({});
    QSettings{}.remove(QLatin1String(SettingsDialog::engine_password_key));
}

} // namespace trackknife::bench

MELODY_QTEST_SHARDED_MAIN(trackknife::bench::BenchMainWindowTest::RemoteEngines)

#include "window_remote_engines_test.moc"
