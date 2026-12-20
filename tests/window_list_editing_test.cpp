// SPDX-License-Identifier: GPL-3.0-only

// The window test: editing lists: reordering, undo and history.

#include "trackknife/formats/cue_sheet.hpp"
#include "trackknife/operations/loudness_sidecar_apply.hpp"
#include "window_test.hpp"

namespace trackknife::bench {

class BenchMainWindowTest::ListEditing final : public window_test::Fixture {
    Q_OBJECT

  private slots:
    void localListUndoRestoresOccurrencesAndFreshMetadata();
    void localListHistoryBranchesAndBounds();
    void staleRelocationRejectsVisibleRowsAndDiscardsUnsafeUndo();
    void replayGainRefreshPreservesLayersAndUndo();
    void crossTabMoveUndoIsOneTransaction();
    void localListUndoActionsRespectAuthorityAndTextEditing();
    void localListOrderingActionsRespectAuthorityAndPersist();
    void noncontiguousLocalReorderPreservesOccurrences();
};

void BenchMainWindowTest::ListEditing::replayGainRefreshPreservesLayersAndUndo() {
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    auto* view = qobject_cast<QTableView*>(tabs->currentWidget());
    QVERIFY(view);
    auto* model = qobject_cast<LocalListModel*>(view->model());
    QVERIFY(model);

    const std::string sheet = "/music/album-\xff.cue";
    LocalTrackRow track;
    track.probed = true;
    track.evaluated = std::make_shared<lists::EvaluatedRow>();
    track.raw_path = "/music/album.flac";
    track.logical_reference = formats::cue_track_logical_reference(sheet, 0, 1);
    track.selection.stream_index = 1;
    track.segment = formats::SampleRange{100, 200};
    auto other_track = track;
    other_track.logical_reference = formats::cue_track_logical_reference(sheet, 0, 2);
    other_track.segment = formats::SampleRange{200, 300};
    auto other_sheet = track;
    other_sheet.logical_reference = formats::cue_track_logical_reference(sheet + ".old", 0, 1);
    other_sheet.selection.stream_index = 2;
    model->replaceRows({track, other_track, other_sheet, track});
    model->removeRowIndexes({3});

    operations::CueReplayGainCommitResult cue;
    cue.raw_cue_path = sheet;
    cue.album_fields = {{"album gain", "Album gain", "-3 dB"}};
    cue.tracks = {{0, 1, {}, {{"track gain", "Track gain", "-6 dB"}}}};
    window.workspace_->applyCommittedCueReplayGain(cue);
    operations::LoudnessSidecarCommitResult sidecar;
    sidecar.raw_audio_path = track.raw_path;
    sidecar.entries = {{{1, {}, 100, 200}, {}, {{"track gain", "Track gain", "-8 dB"}}}};
    window.workspace_->applyCommittedLoudnessSidecar(sidecar);
    const auto& fields = model->rows()[0].metadata.fields;
    QCOMPARE(fields.size(), 3U);
    QCOMPARE(fields[1].provenance, metadata::FieldProvenance::segment);
    QCOMPARE(fields[2].provenance, metadata::FieldProvenance::sidecar);
    QCOMPARE(model->rows()[1].metadata.fields.size(), 1U);
    QCOMPARE(model->rows()[1].metadata.fields[0].values.front(), std::string{"-3 dB"});
    QVERIFY(model->rows()[2].metadata.fields.empty());
    sidecar.entries[0].fields[0].value.reset();
    window.workspace_->applyCommittedLoudnessSidecar(sidecar);
    QVERIFY(model->undo());
    QCOMPARE(model->rows()[0].metadata.fields.size(), 2U);
    QCOMPARE(model->rows()[0].metadata.fields[1].values.front(), std::string{"-6 dB"});
    QCOMPARE(model->rows()[3].metadata.fields, model->rows()[0].metadata.fields);
    QVERIFY(!model->rows()[3].evaluated);
    QCOMPARE(model->rows()[2].evaluated, track.evaluated);
}

void BenchMainWindowTest::ListEditing::noncontiguousLocalReorderPreservesOccurrences() {
    LocalListModel model;
    const auto make_row = [](std::string path) {
        LocalTrackRow result;
        result.raw_path = std::move(path);
        result.title = result.raw_path;
        return result;
    };
    model.replaceRows({make_row("/music/one.flac"), make_row("/music/two.flac"),
                       make_row("/music/three.flac"), make_row("/music/four.flac")});
    std::vector<std::string> rows_seen_before_move;
    connect(&model, &QAbstractItemModel::layoutAboutToBeChanged, &model, [&] {
        for (const auto& row : model.rows()) {
            rows_seen_before_move.push_back(row.raw_path);
        }
    });
    QSignalSpy reset{&model, &QAbstractItemModel::modelReset};
    QAbstractItemModelTester tester{&model, QAbstractItemModelTester::FailureReportingMode::QtTest};
    const QPersistentModelIndex playing{model.index(2, local_title_column)};
    model.setCurrentSource(model.source(2), 2);

    model.reorderRows({0, 2}, 4);

    QCOMPARE(reset.count(), 0);
    QCOMPARE(rows_seen_before_move,
             (std::vector<std::string>{"/music/one.flac", "/music/two.flac", "/music/three.flac",
                                       "/music/four.flac"}));
    QCOMPARE(model.rows()[0].raw_path, std::string{"/music/two.flac"});
    QCOMPARE(model.rows()[1].raw_path, std::string{"/music/four.flac"});
    QCOMPARE(model.rows()[2].raw_path, std::string{"/music/one.flac"});
    QCOMPARE(model.rows()[3].raw_path, std::string{"/music/three.flac"});
    QCOMPARE(playing.row(), 3);
    QVERIFY(model.index(3, 0).data(ui::track_current_role).toBool());
    QVERIFY(model.undo());
    QCOMPARE(playing.row(), 2);
    QCOMPARE(model.rows()[2].raw_path, std::string{"/music/three.flac"});
    QVERIFY(model.redo());
    QCOMPARE(playing.row(), 3);
    QCOMPARE(reset.count(), 0);
}

void BenchMainWindowTest::ListEditing::localListUndoRestoresOccurrencesAndFreshMetadata() {
    LocalTrackRow whole;
    whole.raw_path = std::string{"/music/raw-"} + static_cast<char>(0xff) + ".flac";
    whole.title = "Original";
    whole.evaluated = std::make_shared<lists::EvaluatedRow>();
    whole.probed = true;
    const core::LocalSourceRevision before{.device = 1,
                                           .inode = 2,
                                           .size = 3,
                                           .modification_time_seconds = 4,
                                           .modification_time_nanoseconds = 5};
    auto published = before;
    published.inode = 6;
    auto relocated = published;
    relocated.inode = 7;
    whole.source_revision = before;
    auto logical = whole;
    logical.logical_reference = "cue-track-2";
    logical.segment = formats::SampleRange{.start_sample = 44100, .end_sample = 88200};
    metadata::MetadataField overlay;
    overlay.canonical_name = "title";
    overlay.native_name = "TITLE";
    overlay.values = {"Logical title"};
    overlay.provenance = metadata::FieldProvenance::sidecar;
    logical.metadata.fields.push_back(overlay);
    LocalTrackRow playing = whole;
    playing.raw_path = "/music/playing.flac";
    LocalListModel model;
    model.replaceRows({whole, logical, playing, whole});
    QAbstractItemModelTester tester{&model, QAbstractItemModelTester::FailureReportingMode::QtTest};
    const QPersistentModelIndex playback{model.index(2, 0)};
    model.setCurrentSource(model.source(2), 2);
    model.removeRowIndexes({3, 1, 0, 1, -1, 99});
    QCOMPARE(model.rowCount(), 1);
    QCOMPARE(playback.row(), 0);
    QVERIFY(model.canUndo());
    auto embedded = overlay;
    embedded.values = {"Published title"};
    embedded.provenance = metadata::FieldProvenance::embedded;
    metadata::MetadataDocument document;
    document.fields.push_back(embedded);
    // All instances of this physical file are detached, but history must still follow commits.
    const auto metadata_update = model.applyReadMetadata({{whole.raw_path, {document, published}}});
    QVERIFY(!metadata_update.issue);
    QCOMPARE(metadata_update.visible, 0U);
    const auto path_update = model.applyCommittedRelocation(whole.raw_path, "/archive/renamed.flac",
                                                            published, relocated);
    QVERIFY(path_update.has_value());
    QCOMPARE(*path_update, 0U);
    QVERIFY(model.undo());
    QCOMPARE(model.rowCount(), 4);
    QCOMPARE(playback.row(), 2);
    QVERIFY(model.index(2, 0).data(ui::track_current_role).toBool());
    QCOMPARE(model.rows()[0].raw_path, std::string{"/archive/renamed.flac"});
    QCOMPARE(model.rows()[0].title, std::string{"Published title"});
    QVERIFY(!model.rows()[0].evaluated);
    QCOMPARE(model.rows()[0].source_revision, std::optional{relocated});
    QCOMPARE(model.rows()[1].title, std::string{"Logical title"});
    QCOMPARE(model.rows()[1].segment, logical.segment);
    QCOMPARE(model.rows()[1].logical_reference, logical.logical_reference);
    QCOMPARE(model.rows()[3], model.rows()[0]);
    QVERIFY(model.redo());
    QCOMPARE(model.rowCount(), 1);
    QCOMPARE(playback.row(), 0);
    QVERIFY(model.undo());
    QCOMPARE(model.rows()[0].raw_path, std::string{"/archive/renamed.flac"});
}

void BenchMainWindowTest::ListEditing::staleRelocationRejectsVisibleRowsAndDiscardsUnsafeUndo() {
    LocalTrackRow original;
    original.raw_path = "/music/old.flac";
    const core::LocalSourceRevision before{.device = 1, .inode = 10};
    const core::LocalSourceRevision after{.device = 1, .inode = 11};
    original.source_revision = before;
    auto stale = original;
    stale.source_revision.reset();
    LocalListModel model;
    model.replaceRows({original, stale});
    const auto move = [&] {
        return model.applyCommittedRelocation(original.raw_path, "/music/new.flac", before, after);
    };
    QVERIFY(!move());
    QCOMPARE(model.rows()[0], original);
    model.removeRowIndexes({1});
    QVERIFY(model.canUndo());
    QSignalSpy discarded{&model, &LocalListModel::historyDiscarded};
    const auto moved = move();
    QVERIFY(moved && *moved == 1U);
    QCOMPARE(model.rows()[0].raw_path, std::string{"/music/new.flac"});
    QCOMPARE(model.rows()[0].source_revision, std::optional{after});
    QCOMPARE(discarded.size(), 1);
    QVERIFY(!model.canUndo());
}

void BenchMainWindowTest::ListEditing::localListHistoryBranchesAndBounds() {
    LocalTrackRow first;
    first.raw_path = "/music/a.flac";
    LocalTrackRow second;
    second.raw_path = "/music/b.flac";
    LocalTrackRow third;
    third.raw_path = "/music/c.flac";
    LocalListModel model;
    model.replaceRows({first, second, third});
    model.removeRowIndexes({1});
    model.reorderRows({0}, 2);
    QVERIFY(model.undo());
    QVERIFY(model.undo());
    QCOMPARE(model.rows(), (std::vector<LocalTrackRow>{first, second, third}));
    QVERIFY(model.redo());
    QCOMPARE(model.rows(), (std::vector<LocalTrackRow>{first, third}));
    model.reorderRows({0}, 0); // A no-op preserves the redo chain.
    QVERIFY(model.canRedo());
    model.removeRowIndexes({0});
    QVERIFY(!model.canRedo());
    QVERIFY(model.undo());
    QCOMPARE(model.rows(), (std::vector<LocalTrackRow>{first, third}));
    model.appendRows({second});
    QVERIFY(model.canUndo());
    QVERIFY(!model.canRedo());
    QVERIFY(model.undo());
    QCOMPARE(model.rows(), (std::vector<LocalTrackRow>{first, third}));
    QVERIFY(model.redo());
    QCOMPARE(model.rows(), (std::vector<LocalTrackRow>{first, third, second}));
    model.replaceRows({first, second}, true);
    QVERIFY(model.undo());
    QCOMPARE(model.rows(), (std::vector<LocalTrackRow>{first, third, second}));
    QVERIFY(model.redo());
    QCOMPARE(model.rows(), (std::vector<LocalTrackRow>{first, second}));
    model.removeRowIndexes({0});
    model.removeRowIndexes({0}, false); // Consume and cross-tab moves do not enter local history.
    QVERIFY(!model.canUndo());
    model.replaceRows({first, second});
    QSignalSpy discarded{&model, &LocalListModel::historyDiscarded};
    for (int edit = 0; edit < 101; ++edit)
        model.reorderRows({0}, 2);
    QCOMPARE(discarded.size(), 1);
    int undone = 0;
    while (model.undo())
        ++undone;
    QCOMPARE(undone, 100);
    QCOMPARE(model.rows(), (std::vector<LocalTrackRow>{second, first}));
    while (model.redo()) {
    }
    QCOMPARE(model.rows(), (std::vector<LocalTrackRow>{second, first}));
}

void BenchMainWindowTest::ListEditing::crossTabMoveUndoIsOneTransaction() {
    BenchMainWindow window;
    window.show();
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    QVERIFY(tabs != nullptr);
    QTRY_COMPARE(tabs->count(), 1);
    tabs->setCurrentIndex(0);
    auto* source_view = qobject_cast<QTableView*>(tabs->currentWidget());
    auto* source = qobject_cast<LocalListModel*>(source_view->model());
    QVERIFY(source != nullptr);
    LocalTrackRow first;
    first.raw_path = "/music/first.flac";
    LocalTrackRow second;
    second.raw_path = "/music/second.flac";
    source->replaceRows({first, second});
    window.duplicateCurrentTab();
    QCOMPARE(tabs->count(), 2);
    auto* target_view = qobject_cast<QTableView*>(tabs->currentWidget());
    auto* target = qobject_cast<LocalListModel*>(target_view->model());
    QVERIFY(target != nullptr && target != source);
    QCOMPARE(target->rowCount(), 2);

    QVERIFY(window.transferRows(source_view, {0},
                                target_view->property("bench-document-id").toString(), true, -1));
    QCOMPARE(source->rowCount(), 1);
    QCOMPARE(target->rowCount(), 3);
    QVERIFY(window.workspace_->canReplayCrossTabMove(true));
    window.replayListEdit(true);
    QCOMPARE(source->rows(), (std::vector<LocalTrackRow>{first, second}));
    QCOMPARE(target->rows(), (std::vector<LocalTrackRow>{first, second}));
    QVERIFY(window.workspace_->canReplayCrossTabMove(false));
    window.replayListEdit(false);
    QCOMPARE(source->rows(), (std::vector<LocalTrackRow>{second}));
    QCOMPARE(target->rows(), (std::vector<LocalTrackRow>{first, second, first}));
}

void BenchMainWindowTest::ListEditing::localListUndoActionsRespectAuthorityAndTextEditing() {
    BenchMainWindow window;
    window.show();
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    QTRY_COMPARE(tabs->count(), 1);
    auto* view = qobject_cast<QTableView*>(tabs->currentWidget());
    auto* model = qobject_cast<LocalListModel*>(view->model());
    QVERIFY(model);
    auto* undo = window.findChild<QAction*>(QStringLiteral("action-undo-list-edit"));
    auto* redo = window.findChild<QAction*>(QStringLiteral("action-redo-list-edit"));
    QVERIFY(undo && redo);
    LocalTrackRow row;
    row.raw_path = "/unavailable/track.flac";
    row.probed = true;
    model->replaceRows({row, row, row});
    view->setCurrentIndex(model->index(1, 0));
    view->setFocus();
    QTest::keyClick(view, Qt::Key_Delete);
    QCOMPARE(model->rowCount(), 2);
    QTest::keyClick(view, Qt::Key_Z, Qt::ControlModifier);
    releaseHeldModifiers(view);
    QCOMPARE(model->rowCount(), 3);
    QTest::keyClick(view, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
    releaseHeldModifiers(view);
    QCOMPARE(model->rowCount(), 2);
    // Undo follows the list on screen: another list has its own (empty)
    // history, and undoing there never reaches back into this one.
    auto* other =
        window.workspace_->addList(persistence::ListDocument{.id = core::StableId::random(),
                                                             .kind = persistence::ListKind::scratch,
                                                             .name = "Other",
                                                             .pinned = false,
                                                             .dirty = false,
                                                             .items = {}},
                                   true);
    QVERIFY(other != nullptr);
    QCOMPARE(tabs->currentWidget(), other->view);
    undo->trigger();
    QCOMPARE(model->rowCount(), 2);
    tabs->setCurrentWidget(view);
    QVERIFY(undo->isEnabled());
    auto* selector = window.findChild<QTabBar*>(QStringLiteral("bench-local-source-tabs"));
    QVERIFY(selector);
    selector->setCurrentIndex(1);
    auto* search = window.findChild<QLineEdit*>(QStringLiteral("local-library-search"));
    QVERIFY(search);
    search->setText(QStringLiteral("ab"));
    search->insert(QStringLiteral("c"));
    search->setFocus();
    QTest::keyClick(search, Qt::Key_Z, Qt::ControlModifier);
    releaseHeldModifiers(search);
    QCOMPARE(search->text(), QStringLiteral("ab"));
    QCOMPARE(model->rowCount(), 2);
    view->setFocus();
    undo->trigger();
    QCOMPARE(model->rowCount(), 3);
}

void BenchMainWindowTest::ListEditing::localListOrderingActionsRespectAuthorityAndPersist() {
    BenchMainWindow window;
    window.show();
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    QTRY_COMPARE(tabs->count(), 1);
    auto* view = qobject_cast<QTableView*>(tabs->currentWidget());
    auto* model = qobject_cast<LocalListModel*>(view->model());
    auto* sort = window.findChild<QAction*>(QStringLiteral("action-sort-list-title"));
    auto* reverse = window.findChild<QAction*>(QStringLiteral("action-reverse-list"));
    auto* deduplicate = window.findChild<QAction*>(QStringLiteral("action-deduplicate-list"));
    auto* bar = window.findChild<LocalListEditBar*>();
    QVERIFY(model && sort && reverse && deduplicate && bar);
    LocalTrackRow first;
    first.raw_path = "/unavailable/b.flac";
    first.title = "B";
    first.probed = true;
    auto second = first;
    second.raw_path = "/unavailable/a.flac";
    second.title = "A";
    model->replaceRows({first, second, second});
    QSignalSpy edits{bar, &LocalListEditBar::edited};
    sort->trigger();
    QTRY_COMPARE(edits.size(), 1);
    QCOMPARE(model->rows().front().title, std::string{"A"});
    reverse->trigger();
    QTRY_COMPARE(edits.size(), 2);
    QCOMPARE(model->rows().front().title, std::string{"B"});
    deduplicate->trigger();
    QTRY_COMPARE(edits.size(), 3);
    QCOMPARE(model->rowCount(), 2);
    window.findChild<QAction*>(QStringLiteral("action-undo-list-edit"))->trigger();
    QCOMPARE(model->rowCount(), 3);
    // Ordering actions follow the list on screen, and an empty one offers none.
    auto* other =
        window.workspace_->addList(persistence::ListDocument{.id = core::StableId::random(),
                                                             .kind = persistence::ListKind::scratch,
                                                             .name = "Other",
                                                             .pinned = false,
                                                             .dirty = false,
                                                             .items = {}},
                                   true);
    QVERIFY(other != nullptr);
    QCOMPARE(tabs->currentWidget(), other->view);
    // Even a directly invoked action cannot use a stale local destination.
    reverse->trigger();
    QCOMPARE(model->rowCount(), 3);
    // Closed again, so the restart below restores only the list under test.
    window.closeTabAt(tabs->indexOf(other->view));
    tabs->setCurrentWidget(view);
    // Closing cancels a pending edit before the durable workspace flush.
    reverse->trigger();
    window.close();
    BenchMainWindow reopened;
    reopened.show();
    auto* restored_tabs = reopened.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    QTRY_COMPARE(restored_tabs->count(), 1);
    auto* restored_view = qobject_cast<QTableView*>(restored_tabs->currentWidget());
    auto* restored_model = qobject_cast<LocalListModel*>(restored_view->model());
    QVERIFY(restored_model);
    QTRY_COMPARE(restored_model->rowCount(), 3);
    QCOMPARE(restored_model->rows()[0].raw_path, first.raw_path);
    QCOMPARE(restored_model->rows()[1].raw_path, second.raw_path);
    QCOMPARE(restored_model->rows()[2].raw_path, second.raw_path);
    QVERIFY(!restored_model->canUndo());
}

} // namespace trackknife::bench

MELODY_QTEST_SHARDED_MAIN(trackknife::bench::BenchMainWindowTest::ListEditing)

#include "window_list_editing_test.moc"