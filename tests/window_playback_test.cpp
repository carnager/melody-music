// SPDX-License-Identifier: GPL-3.0-only

// The window test: playback: the playing row, quitting.

#include "window_test.hpp"

#include "trackknife/core/engine_state.hpp"
#include "trackknife/persistence/list_types.hpp"
#include "uicommon/library_tree_view.hpp"
#include "workspace/artwork_session.hpp"
#include "workspace/sources.hpp"
#include "workspace/startup.hpp"
#include "workspace/tab_store.hpp"

namespace trackknife::bench {

class BenchMainWindowTest::Playback final : public window_test::Fixture {
    Q_OBJECT

  private slots:
    void thePlayingRowFollowsItsList();
    void quittingStopsTheEngineForGood();
};

// The row of what plays is looked for where it was last found, several
// times a refresh: wherever the list has moved it since, or edited it, it is
// that entry's row -- and once it has left the list, none.
void BenchMainWindowTest::Playback::thePlayingRowFollowsItsList() {
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    auto* tab = window.currentListTab();
    QVERIFY(tab != nullptr);
    std::vector<LocalTrackRow> rows;
    for (const auto* title : {"One", "Two", "Three"}) {
        LocalTrackRow row;
        row.raw_path = std::string{"/music/"} + title + ".flac";
        row.title = title;
        rows.push_back(std::move(row));
    }
    tab->model->appendRows(std::move(rows));
    QCOMPARE(tab->model->rows().size(), 3U);
    auto& workspace = *window.workspace_;
    workspace.playback_.anchors.document = tab->document.id;
    const auto playing = tab->model->rows()[2].entry_id;
    const auto entry = QString::fromStdString(playing.to_string());
    const auto* found = workspace.playingRow(entry);
    QVERIFY(found != nullptr);
    QCOMPARE(found->title, std::string{"Three"});
    QCOMPARE(workspace.playingRow(entry), found);

    // Moved to the top: found there, not at the row it was.
    QVERIFY(tab->model->applyPermutation({2, 0, 1}, QStringLiteral("Move")));
    found = workspace.playingRow(entry);
    QVERIFY(found != nullptr);
    QCOMPARE(found->entry_id, playing);
    QCOMPARE(found, &tab->model->rows()[0]);
    QCOMPARE(workspace.playingRow(entry), found);

    // Another entry now where it was found: not taken for it.
    QVERIFY(tab->model->applyPermutation({1, 2, 0}, QStringLiteral("Move")));
    found = workspace.playingRow(entry);
    QVERIFY(found != nullptr);
    QCOMPARE(found->entry_id, playing);
    QCOMPARE(found->title, std::string{"Three"});

    // Gone from every list: none.
    const auto at = static_cast<int>(found - tab->model->rows().data());
    tab->model->removeRowIndexes({at});
    QCOMPARE(workspace.playingRow(entry), nullptr);
}

// Quit stops this computer's engine -- and it stays stopped. The window's
// engine connection starts its engine again when it goes away, every few
// seconds, and the event loop ran on for a moment after Quit: the engine
// came back, and the music with it.
void BenchMainWindowTest::Playback::quittingStopsTheEngineForGood() {
    // The window's own engine, as the application starts it, in place of
    // the one every other case runs against: same data directory, a socket
    // of its own. cleanup() clears the settings again.
    engine_.stop();
    QSettings settings;
    settings.remove(QLatin1String(SettingsDialog::library_local_engine_socket_key));
    saveRemoteEngines({});
    settings.sync();
    const auto program = qgetenv("MELODY_ENGINE");
    qputenv("MELODY_ENGINE", MELODY_ENGINE_BINARY);
    allowLocalEngine(true);
    const auto engine = localEngine();
    QVERIFY(engine.has_value());
    const auto restore = qScopeGuard([&] {
        static_cast<void>(stopLocalEngine(*engine));
        allowLocalEngine(false);
        qputenv("MELODY_ENGINE", program);
    });

    qputenv("MELODY_ENGINE_RETRY_MS", "200");
    const auto retry = qScopeGuard([] { qunsetenv("MELODY_ENGINE_RETRY_MS"); });
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY2_WITH_TIMEOUT(window.localPlayback() != nullptr && window.localPlayback()->active(),
                              qPrintable(window.localCatalogue()
                                             ? window.localCatalogue()->describe()
                                             : QStringLiteral("no source")),
                              15'000);
    QVERIFY(!lockHolders(engine->state / "engine.lock").empty());

    window.quitAndStopEngine();
    QVERIFY(lockHolders(engine->state / "engine.lock").empty());
    // The loop turns on past several of the reconnect timer's ticks, as it
    // does while the process ends.
    QTest::qWait(1'000);
    QVERIFY2(lockHolders(engine->state / "engine.lock").empty(),
             "quitting must not leave anything that starts the engine again");
}

} // namespace trackknife::bench

MELODY_QTEST_SHARDED_MAIN(trackknife::bench::BenchMainWindowTest::Playback)

#include "window_playback_test.moc"
