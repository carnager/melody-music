// SPDX-License-Identifier: GPL-3.0-only

// The window test: Up Next.

#include "window_test.hpp"

namespace trackknife::bench {

class BenchMainWindowTest::UpNext final : public window_test::Fixture {
    Q_OBJECT

  private slots:
    void upNextEditing();
    void upNextMultiSelectionEdits();
    void deleteInUpNextTakesItsTrackNotTheLists();
};

void BenchMainWindowTest::UpNext::upNextMultiSelectionEdits() {
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_ && !window.workspace_->list_tabs_.empty());
    window.tabs_->setCurrentWidget(window.workspace_->list_tabs_.front()->view);
    LocalTrackRow row;
    row.raw_path = "/tmp/request.flac";
    row.title = "Duplicate request";
    window.workspace_->enqueueLocalRequests({row, row, row, row, row});
    const auto original = window.workspace_->up_next_display_ids_;
    QCOMPARE(original.size(), std::size_t{5});
    auto* view = window.up_next_view_;
    const auto select = [&](std::initializer_list<int> rows) {
        view->selectionModel()->clearSelection();
        for (const auto i : rows)
            view->selectionModel()->select(view->model()->index(i, 0),
                                           QItemSelectionModel::Select | QItemSelectionModel::Rows);
    };
    select({1, 3});
    window.editUpNextSelection(4, 5);
    QCOMPARE(window.workspace_->up_next_display_ids_,
             (std::vector<std::uint64_t>{original[0], original[2], original[4], original[1],
                                         original[3]}));
    QCOMPARE(view->selectionModel()->selectedRows().size(), 2);
    window.editUpNextSelection(2);
    QCOMPARE(window.workspace_->up_next_display_ids_,
             (std::vector<std::uint64_t>{original[0], original[2], original[1], original[3],
                                         original[4]}));
    const auto moved = window.workspace_->up_next_display_ids_;
    window.editUpNextSelection(1);
    QCOMPARE(window.workspace_->playback_.requests.pending().size(), std::size_t{3});
    QVERIFY(window.workspace_->playback_.requests.undo());
    window.refreshUpNext();
    QCOMPARE(window.workspace_->up_next_display_ids_, moved);
    const auto revision = window.workspace_->playback_.requests.revision();
    QVERIFY(!window.workspace_->playback_.requests.retain({original[0], original[0]}));
    QCOMPARE(window.workspace_->playback_.requests.revision(), revision);
    QCOMPARE(window.workspace_->up_next_display_ids_, moved);
}

void BenchMainWindowTest::UpNext::upNextEditing() {
    audio::RequestQueue<std::string> queue;
    QVERIFY(queue.insert({"A", "A"}, 0));
    const auto first = queue.pending()[0];
    const auto second = queue.pending()[1];
    QVERIFY(first.id != second.id);
    QVERIFY(queue.insert({"X"}, 0));
    QCOMPARE(queue.pending()[0].source, std::string{"X"});
    QVERIFY(queue.canUndo());
    QVERIFY(queue.undo());
    QCOMPARE(queue.pending().size(), 2U);
    QVERIFY(queue.move(second.id, 0));
    QCOMPARE(queue.pending()[0].id, second.id);
    queue.started(second);
    QVERIFY(!queue.canUndo());
    queue.clear();
    QVERIFY(queue.active());
    QVERIFY(queue.pending().empty());
    queue.finished();
    QVERIFY(!queue.active());
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    window.tabs_->setCurrentIndex(0);
    LocalTrackRow row;
    row.raw_path = std::string{"/tmp/raw-"} + char(0xff) + ".flac";
    row.title = "Request";
    window.workspace_->enqueueLocalRequests({row, row});
    QCOMPARE(window.workspace_->playback_.requests.pending().size(), 2U);
    window.workspace_->editUpNext(1, 0);
    QCOMPARE(window.workspace_->playback_.requests.pending().size(), 1U);
}

// Delete takes what is chosen where the keyboard is: in Up Next, its track,
// never the row chosen in the list behind it.
void BenchMainWindowTest::UpNext::deleteInUpNextTakesItsTrackNotTheLists() {
    BenchMainWindow window;
    window.show();
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    QTRY_COMPARE(tabs->count(), 1);
    auto* view = qobject_cast<QTableView*>(tabs->currentWidget());
    auto* model = qobject_cast<LocalListModel*>(view->model());
    QVERIFY(model);
    LocalTrackRow row;
    row.raw_path = "/unavailable/track.flac";
    row.probed = true;
    model->replaceRows({row, row, row});
    // Nothing chosen in the list: Delete still works in Up Next.
    view->clearSelection();

    row.title = "Asked for";
    window.workspace_->enqueueLocalRequests({row, row});
    QCOMPARE(window.workspace_->up_next_display_ids_.size(), std::size_t{2});
    window.findChild<QAction*>(QStringLiteral("action-show-up-next"))->trigger();
    QTRY_VERIFY(window.up_next_view_->isVisible());
    window.up_next_view_->setCurrentIndex(window.up_next_view_->model()->index(0, 0));
    window.up_next_view_->setFocus();
    QTRY_VERIFY(window.up_next_view_->hasFocus());
    QTest::keyClick(window.up_next_view_, Qt::Key_Delete);
    QTRY_COMPARE(window.workspace_->up_next_display_ids_.size(), std::size_t{1});
    QCOMPARE(model->rowCount(), 3);

    // In the list, the list's row.
    view->setCurrentIndex(model->index(1, 0));
    view->setFocus();
    QTest::keyClick(view, Qt::Key_Delete);
    QCOMPARE(model->rowCount(), 2);
    QCOMPARE(window.workspace_->up_next_display_ids_.size(), std::size_t{1});
}

} // namespace trackknife::bench

MELODY_QTEST_SHARDED_MAIN(trackknife::bench::BenchMainWindowTest::UpNext)

#include "window_up_next_test.moc"