// SPDX-License-Identifier: GPL-3.0-only

// The window test: dynamic playlists.

#include "window_test.hpp"

#include "trackknife/core/engine_state.hpp"

namespace trackknife::bench {

class BenchMainWindowTest::Dynamic final : public window_test::Fixture {
    Q_OBJECT

  private slots:
    void dynamicPlaylistsAskTheEngineToPick();
    void dynamicPlaylistRetainsChangesDuringRefresh();
    void dynamicResultActionsUseTheirOwnSources();
};

void BenchMainWindowTest::Dynamic::dynamicPlaylistRetainsChangesDuringRefresh() {
    using Service = DynamicPlaylistService;
    std::vector<Service::Completion> pending;
    DynamicPlaylistDialog dialog(
        {}, {},
        [&](const EngineKey&, DynamicPlaylistDefinition, core::CancellationToken, Service::Progress,
            Service::Completion done) { pending.push_back(std::move(done)); });
    dialog.setAttribute(Qt::WA_DeleteOnClose, false);
    auto* refresh = dialog.findChild<QPushButton*>(QStringLiteral("dynamic-refresh"));
    auto* stop = dialog.findChild<QPushButton*>(QStringLiteral("dynamic-stop"));
    refresh->click();
    QCOMPARE(pending.size(), 1U);
    dialog.libraryChanged();
    dialog.libraryChanged();
    LocalTrackRow stale;
    stale.raw_path = "/stale.flac";
    auto complete = std::move(pending.front());
    complete(Service::Picked{.tracks = {stale}, .matched = 1U, .unmatched = 0U});
    QCOMPARE(dialog.view()->model()->rowCount(), 0);
    QTRY_COMPARE(pending.size(), 2U);
    LocalTrackRow fresh;
    fresh.raw_path = "/fresh.flac";
    complete = std::move(pending.back());
    complete(Service::Picked{.tracks = {fresh}, .matched = 1U, .unmatched = 0U});
    QTRY_COMPARE(dialog.view()->model()->rowCount(), 1);
    QCOMPARE(qobject_cast<LocalListModel*>(dialog.view()->model())->rows().front().raw_path,
             fresh.raw_path);
    dialog.libraryChanged();
    stop->click();
    QTest::qWait(600);
    QCOMPARE(pending.size(), 2U);
}

void BenchMainWindowTest::Dynamic::dynamicResultActionsUseTheirOwnSources() {
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    window.tabs_->setCurrentWidget(window.workspace_->list_tabs_.front()->view);
    window.showDynamicPlaylists();
    auto* dialog = window.findChild<DynamicPlaylistDialog*>();
    QVERIFY(dialog);
    LocalTrackRow row;
    row.raw_path = "/dynamic/source.flac";
    row.title = "Dynamic source";
    auto* service = dialog->findChild<DynamicPlaylistService*>();
    QVERIFY(service);
    emit service->finished(DynamicPlaylistService::Tracks{std::vector{row}}, 0, {});
    auto* view = dialog->view();
    view->selectRow(0);
    auto* target = window.currentListTab();
    QVERIFY(target);
    const auto count = target->model->rowCount();
    const auto id = QString::fromStdString(target->document.id.to_string());
    QVERIFY(!window.transferRows(view, {0}, id, true, -1));
    QVERIFY(window.transferRows(view, {0}, id, false, -1));
    QCOMPARE(target->model->rowCount(), count + 1);
    // What a selection reads is its own, though the results are refreshed.
    auto* model = qobject_cast<LocalListModel*>(view->model());
    const auto reader = window.workspace_->selectionSourceReader(
        model, {QPersistentModelIndex{model->index(0, 0)}});
    model->replaceRows({});
    QVERIFY(reader(0));
    QCOMPARE(reader(0)->source.raw_path, row.raw_path);
    dialog->close();
}

// The window does not pick -- not from the library, not from
// Last.fm. It asks the engine with the rule as written and shows what it
// picked; matching Last.fm's suggestions and preferring
// tracks not picked the last time are the engine's (dynamic-rules).
void BenchMainWindowTest::Dynamic::dynamicPlaylistsAskTheEngineToPick() {
    using Service = DynamicPlaylistService;
    std::vector<DynamicPlaylistDefinition> asked;
    std::vector<Service::Progress> progressing;
    std::vector<Service::Completion> pending;
    std::vector<core::CancellationToken> tokens;
    Service service([&](DynamicPlaylistDefinition rule, core::CancellationToken cancellation,
                        Service::Progress progress, Service::Completion completion) {
        asked.push_back(std::move(rule));
        tokens.push_back(std::move(cancellation));
        progressing.push_back(std::move(progress));
        pending.push_back(std::move(completion));
    });
    QStringList said;
    connect(&service, &Service::progress, &service,
            [&said](const QString& message) { said.push_back(message); });
    int completions = 0;
    Service::Tracks output;
    QString failure;
    int unmatched = 0;
    connect(&service, &Service::finished, &service,
            [&](const Service::Tracks& rows, int missing, const QString& error) {
                ++completions;
                output = rows;
                unmatched = missing;
                failure = error;
            });
    LocalTrackRow row;
    row.raw_path = std::string("/raw-\xff.flac");
    row.artist = "A & B";
    row.title = "Song";

    // A Last.fm rule goes to the engine as it is.
    DynamicPlaylistDefinition similar{.id = {},
                                      .name = QStringLiteral("Like it"),
                                      .profile = {},
                                      .source = QStringLiteral("similar"),
                                      .artist = QStringLiteral("Seed"),
                                      .track = QStringLiteral("Song"),
                                      .limit = 2};
    service.refresh(similar);
    QCOMPARE(asked.size(), 1U);
    QCOMPARE(asked.back().source, QStringLiteral("similar"));
    QCOMPARE(asked.back().artist, QStringLiteral("Seed"));
    progressing.back()(20U, 120U);
    QCOMPARE(said.size(), 2);
    pending.back()(Service::Picked{.tracks = {row}, .matched = 7U, .unmatched = 3U});
    QCOMPARE(completions, 1);
    QVERIFY(failure.isEmpty());
    QCOMPARE(output.size(), 1U);
    QCOMPARE(output.front().raw_path, row.raw_path);
    QCOMPARE(unmatched, 3);
    QCOMPARE(service.matchedPoolSize(), 7U);

    // What the engine says went wrong is said.
    service.refresh(similar);
    pending.back()(std::unexpected(core::Error{
        .code = core::ErrorCode::unsupported, .message = "Sign in to Last.fm", .context = {}}));
    QCOMPARE(completions, 2);
    QCOMPARE(failure, QStringLiteral("Sign in to Last.fm"));

    // A library rule, the same way.
    DynamicPlaylistDefinition favourites{.id = QStringLiteral("rules"),
                                         .name = QStringLiteral("Favorites"),
                                         .profile = QStringLiteral("local")};
    service.refresh(favourites);
    QCOMPARE(asked.back().query, QStringLiteral("rating GREATER 6"));
    // Refreshed again before the engine answered: the first is cancelled,
    // and its answer, coming late, is not shown.
    auto late = pending.back();
    const auto first_token = tokens.back();
    service.refresh(favourites);
    QVERIFY(first_token.is_cancellation_requested());
    late(Service::Picked{.tracks = {}, .matched = 0U, .unmatched = 0U});
    const auto said_before_late = said.size();
    progressing[progressing.size() - 2U](1U, 2U);
    QCOMPARE(completions, 2);
    QCOMPARE(said.size(), said_before_late);
    pending.back()(Service::Picked{.tracks = {row}, .matched = 1U, .unmatched = 0U});
    QCOMPARE(completions, 3);
    QCOMPARE(output.size(), 1U);
    service.refresh(favourites);
    auto cancelled = pending.back();
    service.cancel();
    cancelled(Service::Picked{.tracks = {row}, .matched = 1U, .unmatched = 0U});
    QCOMPARE(completions, 3);
}

} // namespace trackknife::bench

MELODY_QTEST_SHARDED_MAIN(trackknife::bench::BenchMainWindowTest::Dynamic)

#include "window_dynamic_test.moc"