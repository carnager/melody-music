// SPDX-License-Identifier: GPL-3.0-only

// The window test: tabs: what acts on which list, moving rows between them and what is kept.

#include "window_test.hpp"

#include "trackknife/core/engine_state.hpp"
#include "trackknife/persistence/list_types.hpp"
#include "uicommon/library_tree_view.hpp"
#include "workspace/artwork_session.hpp"
#include "workspace/sources.hpp"
#include "workspace/startup.hpp"
#include "workspace/tab_store.hpp"

#include <QMessageBox>

namespace trackknife::bench {

class BenchMainWindowTest::Tabs final : public window_test::Fixture {
    Q_OBJECT

  private slots:
    void theTabStoreKeepsWhatItCannotRead();
    void selectionActionsFollowTheActiveTab();
    void tabBarDropsTransferLocalRows();
    void persistsPinnedDuplicatedAndDirtyTabs();
    void theWindowKeepsItsTabsNotTheLists();
};

// Delete and Play act on the tab you are looking at, not on whichever list
// last held a selection.
void BenchMainWindowTest::Tabs::selectionActionsFollowTheActiveTab() {
    BenchMainWindow window;
    window.show();
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    QVERIFY(tabs != nullptr);
    QTRY_VERIFY(!window.workspace_->list_tabs_.empty());
    auto& origin = *window.workspace_->list_tabs_.front();
    LocalTrackRow row;
    row.raw_path = "/one.flac";
    row.title = "One";
    row.probed = true;
    origin.model->replaceRows({row});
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

    // A selection in the list on screen is the one Delete would remove, and
    // one in a list that is not on screen is not.
    origin.view->selectRow(0);
    QVERIFY(other->view->selectionModel()->selectedRows().isEmpty());
    window.refreshSelectionActions();
    QVERIFY(!window.remove_selected_action_->isEnabled());
    tabs->setCurrentWidget(origin.view);
    window.refreshSelectionActions();
    QVERIFY(window.remove_selected_action_->isEnabled());
}

void BenchMainWindowTest::Tabs::tabBarDropsTransferLocalRows() {
    BenchMainWindow window;
    window.show();
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    QTRY_COMPARE(tabs->count(), 1);
    auto* source = qobject_cast<QTableView*>(tabs->widget(0));
    auto* model = qobject_cast<LocalListModel*>(source->model());
    LocalTrackRow row;
    row.raw_path = "/unmounted/track.flac";
    row.probed = true;
    model->appendRows({row, row});
    tabs->setCurrentWidget(source);
    source->selectAll();
    QMimeData mime;
    // Synthetic Qt drop events have no source; supply the real source view to
    // the handler used by the tab-bar event filter.
    const auto send_drop = [&](QTableView* from, const QPoint position,
                               const Qt::KeyboardModifiers modifiers, const bool commit) {
        QDragEnterEvent enter{dragPosition(position), Qt::CopyAction | Qt::MoveAction, &mime,
                              Qt::LeftButton, modifiers};
        window.handleTabTrackDrop(from, &enter, position);
        if (!enter.isAccepted() || !commit)
            return enter.isAccepted();
        QDropEvent drop{QPointF{position}, Qt::CopyAction | Qt::MoveAction, &mime, Qt::LeftButton,
                        modifiers};
        window.handleTabTrackDrop(from, &drop, position);
        return drop.isAccepted() &&
               drop.dropAction() ==
                   (modifiers.testFlag(Qt::ControlModifier) ? Qt::CopyAction : Qt::MoveAction);
    };
    const auto empty_position = [&] {
        return QPoint{tabs->tabBar()->tabRect(tabs->count() - 1).right() + 12,
                      tabs->tabBar()->height() / 2};
    };
    // Onto its own tab is not a transfer.
    QVERIFY(!send_drop(source, tabs->tabBar()->tabRect(0).center(), Qt::NoModifier, true));
    QVERIFY(!send_drop(source, QPoint{20, tabs->tabBar()->height() + 20}, Qt::NoModifier, true));
    QVERIFY(send_drop(source, empty_position(), Qt::ControlModifier, false));
    QCOMPARE(tabs->count(), 1);
    QVERIFY(send_drop(source, empty_position(), Qt::ControlModifier, true));
    QCOMPARE(tabs->count(), 2);
    QCOMPARE(model->rowCount(), 2);
    auto* copied_view = qobject_cast<QTableView*>(tabs->currentWidget());
    auto* copied = qobject_cast<LocalListModel*>(copied_view->model());
    QCOMPARE(copied->rowCount(), 2);
    QCOMPARE(copied->rows()[0].raw_path, row.raw_path);
    QVERIFY(send_drop(source, empty_position(), Qt::NoModifier, true));
    QCOMPARE(tabs->count(), 3);
    QCOMPARE(model->rowCount(), 0);
    auto* moved_view = qobject_cast<QTableView*>(tabs->currentWidget());
    QCOMPARE(moved_view->model()->rowCount(), 2);
    moved_view->selectAll();
    QVERIFY(send_drop(moved_view, tabs->tabBar()->tabRect(tabs->indexOf(copied_view)).center(),
                      Qt::NoModifier, true));
    QCOMPARE(tabs->count(), 3);
    QCOMPARE(copied->rowCount(), 4);
    QCOMPARE(moved_view->model()->rowCount(), 0);
}

// The window keeps which lists it has open, and a cache of their
// rows -- not the lists, which are their engine's. A tab whose engine is
// away opens from its cache, and one whose cache is gone from its engine.
void BenchMainWindowTest::Tabs::theWindowKeepsItsTabsNotTheLists() {
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto path = media.filePath(QStringLiteral("kept.wav"));
    write_wave(path, wave_sample_rate / 10U);
    const auto raw_path = QFile::encodeName(path).toStdString();
    const auto kept_id = core::StableId::random();
    const auto scratch_id = core::StableId::random();
    QVERIFY(!TabStore::hasState());
    {
        BenchMainWindow window;
        window.show();
        QTRY_VERIFY(window.workspace_->lists_restored_);
        persistence::ListItem item;
        item.source_reference = raw_path;
        item.duration_ms = 100;
        item.fields.push_back({.name = "title", .value = "Seeded"});
        auto* kept = window.workspace_->addList(
            persistence::ListDocument{.id = kept_id,
                                      .kind = persistence::ListKind::saved,
                                      .name = "Kept",
                                      .pinned = true,
                                      .dirty = false,
                                      .items = {item},
                                      .engine = {}},
            false);
        QVERIFY(kept != nullptr);
        QCOMPARE(kept->model->rows().front().title, std::string{"Seeded"});
        QVERIFY(window.workspace_->addList(
                    persistence::ListDocument{.id = scratch_id,
                                              .kind = persistence::ListKind::scratch,
                                              .name = "Scratch",
                                              .pinned = false,
                                              .dirty = false,
                                              .items = {},
                                              .engine = {}},
                    false) != nullptr);
        window.workspace_->persistNow(true);
        QVERIFY(TabStore::hasState());
        // A saved list is its engine's.
        auto other = protocol::Client::connect(protocol::Endpoint{
            .socket = engine_.socket().toStdString(), .host = {}, .port = 0, .token = {}});
        QVERIFY(other.has_value());
        QTRY_VERIFY_WITH_TIMEOUT(
            (*other)->call("list.get", protocol::Json{{"id", kept_id.to_string()}}).has_value(),
            5'000);
        (*other)->close();
        QVERIFY(window.close());
    }
    {
        BenchMainWindow window;
        window.show();
        QTRY_VERIFY(window.workspace_->lists_restored_);
        auto* kept = window.workspace_->tabForDocument(QString::fromStdString(kept_id.to_string()));
        QVERIFY(kept != nullptr);
        QCOMPARE(kept->document.name, std::string{"Kept"});
        QVERIFY(kept->document.pinned);
        QCOMPARE(kept->model->rowCount(), 1);
        QVERIFY(window.close());
    }
    // The engine away: the tab opens from its cache.
    engine_.stop();
    {
        BenchMainWindow window;
        window.show();
        QTRY_VERIFY(window.workspace_->lists_restored_);
        auto* kept = window.workspace_->tabForDocument(QString::fromStdString(kept_id.to_string()));
        QVERIFY(kept != nullptr);
        QCOMPARE(kept->model->rowCount(), 1);
        QCOMPARE(kept->model->rows().front().title, std::string{"Seeded"});
        QVERIFY(window.close());
    }
    QVERIFY2(engine_.start(), engine_.log().constData());

    // The cache gone: the tab is its engine's list again once it answers.
    QDir{QStandardPaths::writableLocation(QStandardPaths::CacheLocation)}.removeRecursively();
    {
        BenchMainWindow window;
        window.show();
        QTRY_VERIFY(window.workspace_->lists_restored_);
        auto* kept = window.workspace_->tabForDocument(QString::fromStdString(kept_id.to_string()));
        QVERIFY(kept != nullptr);
        QCOMPARE(kept->document.name, std::string{"Kept"});
        QTRY_COMPARE_WITH_TIMEOUT(kept->model->rowCount(), 1, 5'000);
        QCOMPARE(kept->model->rows().front().raw_path, raw_path);
        QVERIFY(window.close());
    }
}

void BenchMainWindowTest::Tabs::persistsPinnedDuplicatedAndDirtyTabs() {
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto path = media.filePath(QStringLiteral("tab-state.wav"));
    write_wave(path, wave_sample_rate / 10U);
    const auto encoded = QFile::encodeName(path);
    const std::string raw_path{encoded.constData(), static_cast<std::size_t>(encoded.size())};

    {
        BenchMainWindow window;
        window.show();
        auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
        auto* duplicate = window.findChild<QAction*>(QStringLiteral("action-duplicate-tab"));
        auto* pin = window.findChild<QAction*>(QStringLiteral("action-pin-tab"));
        auto* save = window.findChild<QAction*>(QStringLiteral("action-save-list"));
        auto* close = window.findChild<QAction*>(QStringLiteral("action-close-tab"));
        QVERIFY(tabs && duplicate && pin && save && close);
        QTRY_COMPARE(tabs->count(), 1);

        window.workspace_->openLocalPaths({raw_path});
        auto* source = qobject_cast<QTableView*>(tabs->currentWidget());
        QVERIFY(source != nullptr);
        QTRY_COMPARE(source->model()->rowCount(), 1);
        QTRY_VERIFY(tabs->tabText(tabs->indexOf(source)).endsWith(QStringLiteral(" *")));

        pin->trigger();
        QVERIFY(pin->isChecked());
        QVERIFY(!close->isEnabled());

        duplicate->trigger();
        QCOMPARE(tabs->count(), 2);
        auto* copied = qobject_cast<QTableView*>(tabs->currentWidget());
        QVERIFY(copied != nullptr);
        QCOMPARE(copied->model()->rowCount(), 1);
        const auto copied_index = tabs->indexOf(copied);

        QTimer::singleShot(0, [] {
            if (auto* dialog = qobject_cast<QInputDialog*>(QApplication::activeModalWidget())) {
                dialog->setTextValue(QStringLiteral("Saved copy"));
                dialog->accept();
            }
        });
        save->trigger();
        QTRY_COMPARE(tabs->tabText(copied_index), QStringLiteral("Saved copy"));

        // A later edit makes the explicitly saved list dirty again. Closing
        // must offer discard and honor both answers.
        window.workspace_->openLocalPaths({raw_path});
        QTRY_COMPARE(copied->model()->rowCount(), 2);
        QTRY_VERIFY(tabs->tabText(copied_index).endsWith(QStringLiteral(" *")));
        bool declined = false;
        QTimer::singleShot(0, [&declined] {
            if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                box->done(QMessageBox::No);
                declined = true;
            }
        });
        close->trigger();
        QTRY_VERIFY(declined);
        QCOMPARE(tabs->count(), 2);
        QTimer::singleShot(0, [] {
            if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                box->done(QMessageBox::Yes);
            }
        });
        close->trigger();
        QTRY_COMPARE(tabs->count(), 1);
        QCOMPARE(tabs->currentWidget(), source);
        QVERIFY(pin->isChecked());
        QVERIFY(window.close());
    }

    BenchMainWindow restored;
    restored.show();
    auto* tabs = restored.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    QVERIFY(tabs != nullptr);
    QTRY_COMPARE(tabs->count(), 1);
    auto* tab = restored.currentListTab();
    QVERIFY(tab != nullptr);
    QVERIFY(tab->document.pinned && tab->document.dirty);
    QCOMPARE(tab->model->rowCount(), 1);
}

// A tab's rows are its only copy now: kept with the window's data,
// and a file that cannot be read set aside and said -- never taken for an
// empty tab.
void BenchMainWindowTest::Tabs::theTabStoreKeepsWhatItCannotRead() {
    QDir{TabStore::defaultDirectory()}.removeRecursively();
    const auto id = core::StableId::random();
    persistence::ListItem item;
    item.source_reference = "/music/kept.flac";
    TabStore store;
    QCOMPARE(store.directory(), TabStore::defaultDirectory());
    store.writeRows(persistence::ListDocument{.id = id,
                                              .kind = persistence::ListKind::scratch,
                                              .name = "Kept",
                                              .pinned = false,
                                              .dirty = false,
                                              .items = {item},
                                              .engine = {}});
    store.flush();
    const auto kept = store.readRows(id);
    QVERIFY(kept.has_value() && kept->items.size() == 1U &&
            kept->items.front().source_reference == "/music/kept.flac");
    QVERIFY(store.takeUnreadable().empty());

    // Damaged: set aside, named, and nothing read.
    const auto broken = core::StableId::random();
    const auto broken_path = TabStore::defaultDirectory() + QStringLiteral("/") +
                             QString::fromStdString(broken.to_string()) +
                             QStringLiteral(".tabcache");
    {
        QFile file{broken_path};
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("not a tab at all");
    }
    QVERIFY(!store.readRows(broken).has_value());
    QVERIFY(!QFile::exists(broken_path));
    const auto unreadable = store.takeUnreadable();
    QCOMPARE(unreadable.size(), std::size_t{1});
    QVERIFY(unreadable.front().startsWith(broken_path + QStringLiteral(".unreadable-")));
    QVERIFY(QFile::exists(unreadable.front()));
    // A tab with no file is just that: nothing set aside.
    QVERIFY(!store.readRows(core::StableId::random()).has_value());
    QVERIFY(store.takeUnreadable().empty());

    // Backed up and restored with the rest, the tabs restored over set aside.
    QTemporaryDir backup;
    QVERIFY(backup.isValid());
    QVERIFY(store.copyTo(backup.filePath(QStringLiteral("w.tabs"))));
    QVERIFY(QFile::exists(backup.filePath(QStringLiteral("w.tabs/") +
                                          QString::fromStdString(id.to_string()) +
                                          QStringLiteral(".tabcache"))));
    QDir{TabStore::defaultDirectory()}.removeRecursively();
    QVERIFY(TabStore::restoreFrom(backup.filePath(QStringLiteral("w.tabs"))));
    QVERIFY(QFile::exists(TabStore::defaultDirectory() + QStringLiteral("/") +
                          QString::fromStdString(id.to_string()) + QStringLiteral(".tabcache")));
    QDir{TabStore::defaultDirectory()}.removeRecursively();
}

} // namespace trackknife::bench

MELODY_QTEST_SHARDED_MAIN(trackknife::bench::BenchMainWindowTest::Tabs)

#include "window_tabs_test.moc"
