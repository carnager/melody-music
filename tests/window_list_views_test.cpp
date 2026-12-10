// SPDX-License-Identifier: GPL-3.0-only

// The window test: list views: expression columns, groups, sorting and listening history.

#include "window_test.hpp"

#include "trackknife/core/engine_state.hpp"
#include "trackknife/persistence/list_types.hpp"
#include "workspace/artwork_session.hpp"
#include "workspace/sources.hpp"
#include "workspace/startup.hpp"
#include "workspace/tab_store.hpp"

#include <QCheckBox>
#include <QGroupBox>
#include <QMessageBox>
#include <sqlite3.h>

namespace trackknife::bench {

class BenchMainWindowTest::ListViews final : public window_test::Fixture {
    Q_OBJECT

  private slots:
    void listViewsShowExpressionsGroupAndSort();
    void builtinColumnsShowTheirExpressions();
    void listViewsReadListeningHistory();
};

// A list view of the user's own -- an expression column, rows
// grouped by an expression with a header and subgroups of their own -- and a
// header click sorting the list by a column, again the other way. Changing
// a shipped view makes a copy, which the list is then drawn by.
void BenchMainWindowTest::ListViews::listViewsShowExpressionsGroupAndSort() {
    auto by_label = *lists::shipped_list_view(lists::columns_view_id);
    by_label.id = "view-test";
    by_label.name = "By label";
    by_label.builtin = false;
    by_label.columns.push_back({.id = "expression-1",
                                .visible = true,
                                .title = "Label",
                                .display = "%label%",
                                .sort = {},
                                .alignment = lists::ColumnAlignment::right,
                                .expands = false,
                                .style = {},
                                .second_line = {},
                                .width = 0});
    by_label.grouping = lists::ViewGrouping::expression;
    by_label.group_key = "%label%";
    by_label.group_title = "%label%";
    by_label.group_details = "%group_tracks% tracks";
    by_label.subgroup = lists::ViewSubgroup{.key = "%discnumber%", .label = "Disc %discnumber%"};
    QVERIFY(saveCustomListViews({by_label}).has_value());

    const auto row = [](const char* title, const char* label, const char* disc) {
        LocalTrackRow made;
        made.raw_path = std::string{"/music/"} + title + ".flac";
        made.title = title;
        made.artist = "Artist";
        made.duration_ms = 60'000;
        for (const auto& [name, value] : {std::pair{"TITLE", title}, std::pair{"LABEL", label},
                                          std::pair{"DISCNUMBER", disc}}) {
            made.metadata.fields.push_back(
                {.canonical_name = metadata::canonicalize_field_name(name),
                 .native_name = name,
                 .values = {value},
                 .qualifier = {},
                 .provenance = metadata::FieldProvenance::embedded});
        }
        made.probed = true;
        return made;
    };
    {
        BenchMainWindow window;
        window.show();
        auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
        QTRY_COMPARE(tabs->count(), 1);
        auto* view = static_cast<ui::QueueTableView*>(tabs->currentWidget());
        auto* model = qobject_cast<LocalListModel*>(view->model());
        QVERIFY(model != nullptr);
        model->appendRows({row("Beta", "Warp", "1"), row("alpha", "Warp", "2"),
                           row("Gamma", "Warp", "2"), row("Delta", "Interscope", "1")});
        window.chooseListView(QStringLiteral("view-test"));

        const auto label = model->columnOf(QStringLiteral("expression-1"));
        QTRY_COMPARE(model->index(0, label).data().toString(), QStringLiteral("Warp"));
        QCOMPARE(model->index(3, label).data().toString(), QStringLiteral("Interscope"));

        // Grouped by label once every row is known.
        QTRY_VERIFY(model->expressionGroupsReady());
        const auto starts = [model] {
            QList<bool> found;
            for (int at = 0; at < model->rowCount(); ++at) {
                found << model->index(at, 0).data(ui::track_album_group_start_role).toBool();
            }
            return found;
        };
        QCOMPARE(starts(), (QList<bool>{true, false, false, true}));
        QTRY_COMPARE(model->index(0, 0).data(ui::track_group_title_role).toString(),
                     QStringLiteral("Warp"));
        QCOMPARE(model->index(0, 0).data(ui::track_group_details_role).toString(),
                 QStringLiteral("3 tracks"));
        QCOMPARE(model->index(0, 0).data(ui::track_disc_start_role).toString(),
                 QStringLiteral("Disc 1"));
        QCOMPARE(model->index(1, 0).data(ui::track_disc_start_role).toString(),
                 QStringLiteral("Disc 2"));
        QCOMPARE(model->index(2, 0).data(ui::track_disc_start_role).toString(), QString{});
        // One disc only: nothing to tell apart.
        QCOMPARE(model->index(3, 0).data(ui::track_disc_start_role).toString(), QString{});

        const auto titles = [model] {
            QStringList found;
            for (int at = 0; at < model->rowCount(); ++at) {
                found << model->index(at, local_title_column).data().toString();
            }
            return found;
        };
        // A click on Title sorts the list by it -- natural, case ignored --
        // as an edit that can be undone; again, the other way.
        emit view->horizontalHeader()->sectionClicked(local_title_column);
        QTRY_COMPARE(titles(), (QStringList{QStringLiteral("alpha"), QStringLiteral("Beta"),
                                            QStringLiteral("Delta"), QStringLiteral("Gamma")}));
        QVERIFY(model->canUndo());
        // Groups follow the list's order.
        QTRY_COMPARE(starts(), (QList<bool>{true, false, true, true}));
        emit view->horizontalHeader()->sectionClicked(local_title_column);
        QTRY_COMPARE(titles(), (QStringList{QStringLiteral("Gamma"), QStringLiteral("Delta"),
                                            QStringLiteral("Beta"), QStringLiteral("alpha")}));
        // The Label column sorts by what it shows.
        emit view->horizontalHeader()->sectionClicked(label);
        QTRY_COMPARE(model->index(0, label).data().toString(), QStringLiteral("Interscope"));

        // A shipped view is not changed: hiding one of its columns makes a
        // copy, which the list is drawn by.
        window.chooseListView(QStringLiteral("plain-columns"));
        QCOMPARE(model->columnCount(), local_column_count);
        QVERIFY(!view->isColumnHidden(local_date_column));
        window.setTrackColumnVisible(QStringLiteral("date"), false);
        auto* tab = window.currentListTab();
        const auto customised = tab->view_layout.view;
        QVERIFY(customised.startsWith(QStringLiteral("view-")));
        QVERIFY(findListView(customised).has_value());
        QVERIFY(view->isColumnHidden(local_date_column));
        QVERIFY(lists::shipped_list_view(lists::columns_view_id)->columns ==
                findListView(QStringLiteral("plain-columns"))->columns);
        QVERIFY(window.close());
    }
}

// A view that reads listening history has the list's history
// fetched from its engine before its rows are shown; what arrives is read by
// its expressions, and a listen the engine records is fetched again.
void BenchMainWindowTest::ListViews::listViewsReadListeningHistory() {
    auto plays = *lists::shipped_list_view(lists::columns_view_id);
    plays.id = "view-plays";
    plays.name = "Plays";
    plays.builtin = false;
    plays.columns.push_back({.id = "expression-1",
                             .visible = true,
                             .title = "Plays",
                             .display = "$if(%playcount%,%playcount% plays,none)",
                             .sort = {},
                             .alignment = lists::ColumnAlignment::left,
                             .expands = false,
                             .style = {},
                             .second_line = {},
                             .width = 0});
    QVERIFY(saveCustomListViews({plays}).has_value());
    BenchMainWindow window;
    window.show();
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    QTRY_COMPARE(tabs->count(), 1);
    auto* model =
        qobject_cast<LocalListModel*>(static_cast<QTableView*>(tabs->currentWidget())->model());
    LocalTrackRow played;
    played.raw_path = "/music/played.flac";
    played.title = "Played";
    played.probed = true;
    model->appendRows({played});
    QSignalSpy wanted{model, &LocalListModel::historyWanted};
    window.chooseListView(QStringLiteral("view-plays"));
    const auto column = model->columnOf(QStringLiteral("expression-1"));
    // Asked of the engine, which knows no listens of it: none.
    QTRY_VERIFY(wanted.count() > 0);
    QTRY_COMPARE(model->index(0, column).data().toString(), QStringLiteral("none"));
    QVERIFY(model->rows().front().history_loaded);

    // History that says otherwise is read by the expression.
    model->forgetHistory({played.raw_path});
    const auto requests = model->takeHistoryRequests();
    QCOMPARE(requests.size(), 1U);
    QCOMPARE(requests.front().source.source.source_reference, played.raw_path);
    model->applyHistory({requests.front().entry},
                        {std::array<std::int64_t, 6>{7, 1'700'000'000'000, 2, 9, -1, -1}});
    QTRY_COMPARE(model->index(0, column).data().toString(), QStringLiteral("7 plays"));

    // A listen recorded: asked again, and the engine's answer shown.
    window.workspace_->adoptListen(EngineKey::local(), played.raw_path);
    QTRY_COMPARE(model->index(0, column).data().toString(), QStringLiteral("none"));
    QVERIFY(window.close());
}

// A built-in column shows an expression of the view's -- plain
// columns' number and year are theirs.
void BenchMainWindowTest::ListViews::builtinColumnsShowTheirExpressions() {
    BenchMainWindow window;
    window.show();
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    QTRY_COMPARE(tabs->count(), 1);
    auto* model =
        qobject_cast<LocalListModel*>(static_cast<QTableView*>(tabs->currentWidget())->model());
    LocalTrackRow row;
    row.raw_path = "/music/one.flac";
    row.title = "La Femme d'Argent";
    row.artist = "Air";
    row.album = "Moon Safari";
    row.track_number = "3";
    row.date = "1998-01-16";
    row.duration_ms = 429'000;
    row.probed = true;
    model->appendRows({row});
    window.chooseListView(QStringLiteral("plain-columns"));
    QTRY_COMPARE(model->index(0, local_track_number_column).data().toString(),
                 QStringLiteral("03"));
    QCOMPARE(model->index(0, local_date_column).data().toString(), QStringLiteral("1998"));
    QCOMPARE(model->index(0, local_artist_column).data().toString(), QStringLiteral("Air"));
    QVERIFY(window.close());
}

} // namespace trackknife::bench

MELODY_QTEST_SHARDED_MAIN(trackknife::bench::BenchMainWindowTest::ListViews)

#include "window_list_views_test.moc"
