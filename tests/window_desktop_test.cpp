// SPDX-License-Identifier: GPL-3.0-only

// The window test: the desktop: notifications, MPRIS, keeping the computer awake.

#include "bench/desktop_notifier.hpp"
#include "window_test.hpp"
#include "workspace/desktop_presence.hpp"

namespace trackknife::bench {

class BenchMainWindowTest::Desktop final : public window_test::Fixture {
    Q_OBJECT

  private slots:
    void theDesktopNamesWhatPlaysAfterARestart();
    void desktopNotificationsNotifyBackgroundTrackChanges();
    void mprisOrderFollowsTheWorkspace();
    void longJobsKeepTheComputerAwake();
};

// The desktop -- notifications, media keys -- names what plays as the header
// does, by finding its entry in any open list: after a restart the list
// played from is not known until something plays, and it said only the file
// name.
void BenchMainWindowTest::Desktop::theDesktopNamesWhatPlaysAfterARestart() {
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    auto* tab = window.currentListTab();
    QVERIFY(tab != nullptr);
    LocalTrackRow row;
    row.raw_path = "/music/Someone/Album/01 file name.flac";
    row.title = "The Title";
    row.artist = "Someone";
    row.album = "Album";
    tab->model->appendRows({row});
    const auto entry = QString::fromStdString(tab->model->rows().front().entry_id.to_string());
    // Restarted: playing, but from no list this window knows of.
    window.workspace_->playback_.anchors = {};
    EnginePlayback::State engine;
    engine.status = QStringLiteral("playing");
    engine.entry = entry;
    engine.path = QStringLiteral("/music/Someone/Album/01 file name.flac");
    const auto state = window.workspace_->desktop_->desktopStateOf(engine);
    QCOMPARE(state.title, QStringLiteral("The Title"));
    QCOMPARE(state.artist, QStringLiteral("Someone"));
    QCOMPARE(state.album, QStringLiteral("Album"));
    QCOMPARE(state.track_key, entry);
}

// A long file job holds idle sleep off, one hold however many jobs run,
// let go with the last.
void BenchMainWindowTest::Desktop::longJobsKeepTheComputerAwake() {
    QCOMPARE(KeepAwake::holds(), 0);
    auto first = KeepAwake::hold(QStringLiteral("Writing tags"));
    auto second = KeepAwake::hold(QStringLiteral("Measuring ReplayGain"));
    QCOMPARE(KeepAwake::holds(), 2);
    first.reset();
    QCOMPARE(KeepAwake::holds(), 1);
    second.reset();
    QCOMPARE(KeepAwake::holds(), 0);
}

// Notifications fire only for track changes while playing in
// the background and never retro-notify.
void BenchMainWindowTest::Desktop::desktopNotificationsNotifyBackgroundTrackChanges() {
    DesktopNotifier notifier;
    notifier.setBackgroundOnly(true);
    QStringList sent;
    notifier.setSendOverride([&sent](const QString& summary, const QString& body) {
        sent << summary + QStringLiteral("|") + body;
    });
    MprisPlaybackState playing;
    playing.status = QStringLiteral("Playing");
    playing.title = QStringLiteral("First Song");
    playing.artist = QStringLiteral("Artist");
    playing.album = QStringLiteral("Album");
    playing.track_key = QStringLiteral("key-1");
    // Disabled: tracked but silent; enabling never retro-notifies.
    QVERIFY(!notifier.publish(playing, false));
    notifier.setEnabled(true);
    QVERIFY(!notifier.publish(playing, false));
    // A background track change notifies with a markup-escaped body.
    playing.track_key = QStringLiteral("key-2");
    playing.title = QStringLiteral("Second Song");
    playing.artist = QStringLiteral("A & B");
    QVERIFY(notifier.publish(playing, false));
    QCOMPARE(notifier.sentCount(), 1ULL);
    QCOMPARE(sent.size(), 1);
#ifdef __APPLE__
    QCOMPARE(sent.front(), QStringLiteral("Second Song|A & B — Album"));
#else
    QCOMPARE(sent.front(), QStringLiteral("Second Song|A &amp; B — Album"));
#endif
    // A change while the window is active stays silent and is tracked.
    playing.track_key = QStringLiteral("key-3");
    QVERIFY(!notifier.publish(playing, true));
    QVERIFY(!notifier.publish(playing, false));
    // Pause never notifies; resuming into a new track does.
    playing.track_key = QStringLiteral("key-4");
    playing.status = QStringLiteral("Paused");
    QVERIFY(!notifier.publish(playing, false));
    playing.status = QStringLiteral("Playing");
    QVERIFY(notifier.publish(playing, false));
    QCOMPARE(notifier.sentCount(), 2ULL);
    notifier.setBackgroundOnly(false);
    playing.track_key = QStringLiteral("key-5");
    QVERIFY(notifier.publish(playing, true));
    QCOMPARE(notifier.sentCount(), 3ULL);
    QSignalSpy delivered(&notifier, &DesktopNotifier::deliveryFinished);
    notifier.setEnabled(false);
    notifier.sendTest();
    QCOMPARE(delivered.size(), 1);
    QVERIFY(delivered.front().front().toString().isEmpty());
}

// MPRIS's play order is the workspace's modes -- repeat and single
// loop the track, repeat the list, random or album random shuffle -- both
// ways.
void BenchMainWindowTest::Desktop::mprisOrderFollowsTheWorkspace() {
    BenchMainWindow window;
    auto& workspace = *window.workspace_;
    workspace.desktop_->setLoopStatus(QStringLiteral("Track"));
    QCOMPARE(workspace.desktop_->loopStatus(), QStringLiteral("Track"));
    QVERIFY(workspace.modeTexts().repeat.checked && workspace.modeTexts().single.checked);
    workspace.desktop_->setLoopStatus(QStringLiteral("Playlist"));
    QCOMPARE(workspace.desktop_->loopStatus(), QStringLiteral("Playlist"));
    QVERIFY(!workspace.modeTexts().single.checked);
    workspace.desktop_->setLoopStatus(QStringLiteral("None"));
    QCOMPARE(workspace.desktop_->loopStatus(), QStringLiteral("None"));
    QVERIFY(!workspace.modeTexts().repeat.checked);
    workspace.setAlbumRandom(true);
    QVERIFY(workspace.desktop_->shuffled());
    workspace.desktop_->setShuffled(false);
    QVERIFY(!workspace.desktop_->shuffled() && !workspace.modeTexts().album_random.checked);
    workspace.desktop_->setShuffled(true);
    QVERIFY(workspace.desktop_->shuffled() && workspace.modeTexts().random.checked);
    workspace.desktop_->setShuffled(false);
}

} // namespace trackknife::bench

MELODY_QTEST_SHARDED_MAIN(trackknife::bench::BenchMainWindowTest::Desktop)

#include "window_desktop_test.moc"