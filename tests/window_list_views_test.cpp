// SPDX-License-Identifier: GPL-3.0-only

// The window test: list views: expression columns, groups, sorting and listening history.

#include "window_test.hpp"

#include "trackknife/core/engine_state.hpp"
#include "trackknife/persistence/list_types.hpp"
#include "workspace/artwork_session.hpp"
#include "workspace/search_session.hpp"
#include "workspace/sources.hpp"
#include "workspace/startup.hpp"
#include "workspace/tab_store.hpp"

#include <QCheckBox>
#include <QGroupBox>
#include <QInputDialog>
#include <QMessageBox>
#include <sqlite3.h>

namespace trackknife::bench {

class BenchMainWindowTest::ListViews final : public window_test::Fixture {
    Q_OBJECT

  private slots:
    void listViewsShowExpressionsGroupAndSort();
    void builtinColumnsShowTheirExpressions();
    void listViewsReadListeningHistory();
    void aTabKeepsItsOwnArrangement();
    void layoutsAreMadeAndRemovedInTheirWindow();
    void aKeptListAsksWhatItsFilesAre();
};

// A list view of the user's own -- an expression column, rows
// grouped by an expression with a header and subgroups of their own -- and a
// header click sorting the list by a column, again the other way.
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

        // A hidden column is hidden in this tab: its layout stays as it is,
        // and nothing is made of it.
        window.chooseListView(QStringLiteral("plain-columns"));
        QCOMPARE(model->columnCount(), local_column_count);
        QVERIFY(!view->isColumnHidden(local_date_column));
        window.setTrackColumnVisible(QStringLiteral("date"), false);
        auto* tab = window.currentListTab();
        QCOMPARE(tab->view_layout.view, QStringLiteral("plain-columns"));
        QVERIFY(tab->view_layout.arranged);
        QVERIFY(view->isColumnHidden(local_date_column));
        QCOMPARE(customListViews()->size(), std::size_t{1});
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
    QSignalSpy wanted{model, &LocalListModel::factsWanted};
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

// Columns moved or hidden belong to their tab. They become a layout only when
// the user says so, by a name no other has, and go when the layout is chosen
// again.
void BenchMainWindowTest::ListViews::aTabKeepsItsOwnArrangement() {
    BenchMainWindow window;
    window.show();
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    QTRY_COMPARE(tabs->count(), 1);
    auto* first = window.currentListTab();
    auto* second = window.workspace_->duplicateList(*first);
    QVERIFY(second != nullptr);
    const auto choose = [&](ListTab* tab, const QString& id) {
        tabs->setCurrentWidget(tab->view);
        window.chooseListView(id);
    };
    const auto action = [&window](const char* name) {
        return window.findChild<QAction*>(QString::fromLatin1(name));
    };
    choose(second, QStringLiteral("plain-columns"));
    choose(first, QStringLiteral("plain-columns"));
    QVERIFY(!action("action-save-layout-as")->isVisible());

    // Moved by its header, in this tab alone.
    auto* header = first->view->horizontalHeader();
    const auto place = header->visualIndex(local_length_column);
    header->moveSection(place, 1);
    QVERIFY(first->view_layout.arranged);
    QVERIFY(!second->view_layout.arranged);
    QCOMPARE(second->view->horizontalHeader()->visualIndex(local_length_column), place);
    QVERIFY(customListViews()->empty());
    QVERIFY(action("action-save-layout-as")->isVisible());
    QVERIFY(action("action-back-to-layout")->isVisible());
    // A shipped layout is not saved to.
    QVERIFY(!action("action-save-layout")->isVisible());

    // What is stored of the tab brings it back so.
    const auto stored = ui::serializeTrackViewLayout(window.captureTrackViewLayout(*first));
    const auto read = ui::deserializeTrackViewLayout(stored, trackColumnIds());
    QVERIFY(read.has_value());
    const auto definition = *findListView(QStringLiteral("plain-columns"));
    QCOMPARE(Workspace::trackViewLayoutFor(definition, read->columns, read->arranged).columns,
             first->view_layout.columns);

    // Put back by hand, it is the layout again.
    header->moveSection(1, place);
    QVERIFY(!first->view_layout.arranged);

    window.setTrackColumnVisible(QStringLiteral("date"), false);
    action("action-back-to-layout")->trigger();
    QVERIFY(!first->view_layout.arranged);
    QVERIFY(!first->view->isColumnHidden(local_date_column));

    // Saved as a layout: a taken name is asked for again.
    window.setTrackColumnVisible(QStringLiteral("date"), false);
    const auto answer = [&window](const QString& name) {
        QInputDialog* prompt = nullptr;
        for (auto* found : window.findChildren<QInputDialog*>()) {
            if (found->isVisible()) {
                prompt = found;
            }
        }
        if (prompt == nullptr) {
            return false;
        }
        prompt->setTextValue(name);
        prompt->accept();
        return true;
    };
    action("action-save-layout-as")->trigger();
    QVERIFY(answer(QString::fromStdString(definition.name).toUpper()));
    QVERIFY(customListViews()->empty());
    QVERIFY(answer(QStringLiteral("Mine")));
    QCOMPARE(customListViews()->size(), std::size_t{1});
    const auto mine = QString::fromStdString(customListViews()->front().id);
    QCOMPARE(first->view_layout.view, mine);
    QVERIFY(!first->view_layout.arranged);
    QVERIFY(first->view->isColumnHidden(local_date_column));

    // Saved to the user's own layout, every tab of it follows -- but for one
    // with an arrangement of its own.
    choose(second, mine);
    auto* third = window.workspace_->duplicateList(*first);
    choose(third, mine);
    window.setTrackColumnVisible(QStringLiteral("album"), false);
    tabs->setCurrentWidget(first->view);
    window.setTrackColumnVisible(QStringLiteral("date"), true);
    QVERIFY(second->view->isColumnHidden(local_date_column));
    QVERIFY(action("action-save-layout")->isVisible());
    action("action-save-layout")->trigger();
    QVERIFY(!first->view_layout.arranged);
    QVERIFY(!second->view->isColumnHidden(local_date_column));
    QVERIFY(third->view->isColumnHidden(local_date_column));
    QVERIFY(third->view->isColumnHidden(local_album_column));
    QVERIFY(window.close());
}

void BenchMainWindowTest::ListViews::layoutsAreMadeAndRemovedInTheirWindow() {
    BenchMainWindow window;
    window.show();
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    QTRY_COMPARE(tabs->count(), 1);
    auto* tab = window.currentListTab();
    window.chooseListView(QStringLiteral("codecs"));
    QCOMPARE(tab->view_layout.view, QStringLiteral("codecs"));
    ListLayoutsDialog* dialog = nullptr;
    const auto open = [&] {
        window.manageListLayouts();
        dialog = nullptr;
        for (auto* found : window.findChildren<ListLayoutsDialog*>()) {
            if (found->isVisible()) {
                dialog = found;
            }
        }
        return dialog != nullptr;
    };
    const auto button = [&dialog](const char* name) {
        return dialog->findChild<QPushButton*>(QString::fromLatin1(name));
    };
    const auto name = [&dialog] {
        return dialog->findChild<QLineEdit*>(QStringLiteral("bench-list-view-name"));
    };

    // A shipped layout is shown, not changed.
    QVERIFY(open());
    QCOMPARE(name()->text(), QStringLiteral("Codecs"));
    QVERIFY(name()->isReadOnly());
    QVERIFY(!button("list-layouts-remove")->isEnabled());
    QVERIFY(!button("list-layouts-save")->isEnabled());
    QVERIFY(!button("bench-list-view-add-column")->isEnabled());

    // A copy is the user's, by a name of its own.
    button("list-layouts-copy")->click();
    QCOMPARE(name()->text(), QStringLiteral("Codecs (copy)"));
    QVERIFY(!name()->isReadOnly());
    QVERIFY(button("list-layouts-remove")->isEnabled());
    name()->clear();
    QTest::keyClicks(name(), QStringLiteral("codecs"));
    QVERIFY(!button("list-layouts-save")->isEnabled());
    QTest::keyClicks(name(), QStringLiteral(" of mine"));
    QVERIFY(button("list-layouts-save")->isEnabled());
    QVERIFY(customListViews()->empty());
    button("list-layouts-use")->click();
    QCOMPARE(customListViews()->size(), std::size_t{1});
    QCOMPARE(customListViews()->front().name, std::string{"codecs of mine"});
    const auto made = QString::fromStdString(customListViews()->front().id);
    QCOMPARE(tab->view_layout.view, made);

    // Made the default, once saved.
    QVERIFY(open());
    QVERIFY(button("list-layouts-default")->isEnabled());
    button("list-layouts-default")->click();
    QVERIFY(!button("list-layouts-default")->isEnabled());
    QCOMPARE(newListsViewId(), default_list_view_id);
    button("list-layouts-save")->click();
    QCOMPARE(newListsViewId(), made);

    // Removed only when the user says so, as a tab uses it; and only saved
    // when the window is.
    QVERIFY(open());
    QCOMPARE(name()->text(), QStringLiteral("codecs of mine"));
    const auto confirm = [&](const QMessageBox::StandardButton with) {
        button("list-layouts-remove")->click();
        auto* box = dialog->findChild<QMessageBox*>(QStringLiteral("list-layouts-confirm-remove"));
        if (box == nullptr) {
            return false;
        }
        const bool counted = box->text().contains(QStringLiteral("1 tab"));
        box->button(with)->click();
        delete box;
        return counted;
    };
    QVERIFY(confirm(QMessageBox::No));
    QCOMPARE(name()->text(), QStringLiteral("codecs of mine"));
    QVERIFY(confirm(QMessageBox::Yes));
    QVERIFY(name()->text() != QStringLiteral("codecs of mine"));
    dialog->reject();
    QCOMPARE(customListViews()->size(), std::size_t{1});

    QVERIFY(open());
    QVERIFY(confirm(QMessageBox::Yes));
    button("list-layouts-save")->click();
    QVERIFY(customListViews()->empty());
    QCOMPARE(newListsViewId(), default_list_view_id);
    QCOMPARE(tab->view_layout.view, default_list_view_id);
    QVERIFY(window.close());
}

// A list kept from the last session has its tags and not its files' codecs: a
// layout that shows them asks its engine, and so does a search of the tab.
void BenchMainWindowTest::ListViews::aKeptListAsksWhatItsFilesAre() {
    QTemporaryDir media;
    const auto path = media.filePath(QStringLiteral("tune.flac"));
    QVERIFY(window_test::materialize_audio_fixture(QStringLiteral("art-tone-flac.b64"), path));
    const auto shows_codec = [](BenchMainWindow& window) {
        const auto* model = window.currentListTab()->model;
        return model->rowCount() == 1 &&
               model->index(0, model->columnOf(QStringLiteral("codec"))).data().toString() ==
                   QStringLiteral("flac");
    };
    {
        BenchMainWindow window;
        window.show();
        QTRY_VERIFY(window.workspace_->lists_restored_);
        window.workspace_->openLocalPaths({QFile::encodeName(path).toStdString()});
        QTRY_VERIFY(window.currentListTab() != nullptr &&
                    window.currentListTab()->model->rowCount() == 1);
        window.chooseListView(QStringLiteral("codecs"));
        QTRY_VERIFY(shows_codec(window));
        QVERIFY(window.close());
    }
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    for (const auto& tab : window.workspace_->list_tabs_) {
        if (tab->model->rowCount() == 1) {
            tabs->setCurrentWidget(tab->view);
        }
    }
    QTRY_VERIFY(shows_codec(window));

    LocalTrackRow row;
    row.raw_path = QFile::encodeName(path).toStdString();
    row.title = "Tune";
    auto* catalogue = window.workspace_->catalogueOf(EngineKey::local());
    SearchSession session{*catalogue, *window.workspace_->preset_service_, EngineKey::local(),
                          [&row, catalogue] {
                              return SearchSession::TabSnapshot{
                                  {}, {row}, EngineKey::local(), catalogue->openDeferred()};
                          }};
    session.setScope(1);
    session.setQueryMode(true);
    session.setText(QStringLiteral("codec IS lossless"));
    QTRY_COMPARE(session.results().size(), std::size_t{1});
    session.setText(QStringLiteral("codec IS lossy"));
    QTRY_VERIFY(session.results().empty());
    QVERIFY(window.close());
}

} // namespace trackknife::bench

MELODY_QTEST_SHARDED_MAIN(trackknife::bench::BenchMainWindowTest::ListViews)

#include "window_list_views_test.moc"
