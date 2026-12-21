// SPDX-License-Identifier: GPL-3.0-only

// The window test: Up Next.

#include "bench/up_next_panel.hpp"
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
    auto* panel = window.up_next_;
    auto* view = panel->view();
    const auto* model = qobject_cast<LocalListModel*>(view->model());
    QVERIFY(model);
    const auto order = [model] {
        std::vector<core::StableId> result;
        for (const auto& track : model->rows()) {
            result.push_back(track.entry_id);
        }
        return result;
    };
    const auto original = order();
    QCOMPARE(original.size(), std::size_t{5});
    auto* up = panel->findChild<QAction*>(QStringLiteral("up-next-move-up"));
    auto* down = panel->findChild<QAction*>(QStringLiteral("up-next-move-down"));
    auto* remove = panel->findChild<QAction*>(QStringLiteral("up-next-remove"));
    auto* undo = panel->findChild<QAction*>(QStringLiteral("up-next-undo"));
    QVERIFY(up && down && remove && undo);
    QSignalSpy resets(model, &QAbstractItemModel::modelReset);
    const auto select = [&](std::initializer_list<int> rows) {
        view->selectionModel()->clearSelection();
        for (const auto i : rows)
            view->selectionModel()->select(view->model()->index(i, 0),
                                           QItemSelectionModel::Select | QItemSelectionModel::Rows);
    };
    select({1, 3});
    QVERIFY(up->isEnabled() && down->isEnabled() && remove->isEnabled());
    QCOMPARE(resets.size(), 0);
    panel->editSelection(audio::RequestEdit::drop, 5);
    QCOMPARE(order(),
             (std::vector{original[0], original[2], original[4], original[1], original[3]}));
    QCOMPARE(view->selectionModel()->selectedRows().size(), 2);
    QVERIFY(!down->isEnabled());
    up->trigger();
    QCOMPARE(order(),
             (std::vector{original[0], original[2], original[1], original[3], original[4]}));
    QVERIFY(down->isEnabled());
    const auto moved = order();
    remove->trigger();
    QCOMPARE(order(), (std::vector{original[0], original[2], original[4]}));
    QVERIFY(!remove->isEnabled() && undo->isEnabled());
    undo->trigger();
    QCOMPARE(order(), moved);
    QCOMPARE(resets.size(), 4);
    QVERIFY(!undo->isEnabled());
}

void BenchMainWindowTest::UpNext::upNextEditing() {
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    window.tabs_->setCurrentIndex(0);
    LocalTrackRow row;
    row.raw_path = std::string{"/tmp/raw-"} + char(0xff) + ".flac";
    row.title = "Request";
    window.workspace_->enqueueLocalRequests({row, row});
    QCOMPARE(window.workspace_->playback_.requests.pending().size(), 2U);
    auto* view = window.up_next_->view();
    view->selectRow(0);
    window.up_next_->editSelection(audio::RequestEdit::remove);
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
    QCOMPARE(window.up_next_->view()->model()->rowCount(), 2);
    window.findChild<QAction*>(QStringLiteral("action-show-up-next"))->trigger();
    QTRY_VERIFY(window.up_next_->view()->isVisible());
    window.up_next_->view()->setCurrentIndex(window.up_next_->view()->model()->index(0, 0));
    window.up_next_->view()->setFocus();
    QTRY_VERIFY(window.up_next_->view()->hasFocus());
    QTest::keyClick(window.up_next_->view(), Qt::Key_Delete);
    QTRY_COMPARE(window.up_next_->view()->model()->rowCount(), 1);
    QCOMPARE(model->rowCount(), 3);

    // In the list, the list's row.
    view->setCurrentIndex(model->index(1, 0));
    view->setFocus();
    QTest::keyClick(view, Qt::Key_Delete);
    QCOMPARE(model->rowCount(), 2);
    QCOMPARE(window.up_next_->view()->model()->rowCount(), 1);
}

} // namespace trackknife::bench

MELODY_QTEST_SHARDED_MAIN(trackknife::bench::BenchMainWindowTest::UpNext)

#include "window_up_next_test.moc"