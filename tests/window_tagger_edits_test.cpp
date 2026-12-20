// SPDX-License-Identifier: GPL-3.0-only

// The window test: the tagger's edits: fields, patterns, transformations, selections.

#include "window_test.hpp"

#include "bench/file_scope_view.hpp"
#include "trackknife/core/engine_state.hpp"
#include "trackknife/persistence/saved_transformation.hpp"
#include "workspace/artwork_session.hpp"
#include "workspace/script_session.hpp"
#include "workspace/startup.hpp"
#include "workspace/tab_store.hpp"

namespace trackknife::bench {

class BenchMainWindowTest::TaggerEdits final : public window_test::Fixture {
    Q_OBJECT

  private slots:
    void metadataGridDisplaysUnicodePaths();
    void metadataGridReusesExactNativeFieldWithoutInvalidIndexes();
    void metadataCapturePatternSavesReloadsAndStagesAllFields();
    void firstRawScriptPreviewsAndStagesOnlyValidEdits();
    void automaticScriptsStageOnOpen();
    void metadataPropertiesFileSelectionDrivesIndividualAndBulkEdits();
};

void BenchMainWindowTest::TaggerEdits::metadataGridDisplaysUnicodePaths() {
    const std::vector<std::pair<std::string, QString>> cases{
        {"/music/Sangue Cássia/02-Lótus.flac",
         QStringLiteral("/music/Sangue Cássia/02-Lótus.flac")},
        {"/music/日本語/🎵.flac", QStringLiteral("/music/日本語/🎵.flac")},
        {"/music/Pétalas-" + std::string(1, static_cast<char>(0xFF)) + ".flac",
         QStringLiteral("/music/Pétalas-\\xFF.flac")},
        {"/music/\n\\xFF.flac", QStringLiteral("/music/\\x0A\\\\xFF.flac")},
        {"/music/" + std::string{"\xE2\x82"}, QStringLiteral("/music/\\xE2\\x82")},
        {"/music/" + std::string{"\xC0\xAF"}, QStringLiteral("/music/\\xC0\\xAF")},
        {"/music/\u202E.flac", QStringLiteral("/music/\\xE2\\x80\\xAE.flac")},
    };
    for (const auto& [raw_path, expected] : cases) {
        auto selection = metadata::StagedMetadataSelection::create({metadata::StagedMetadataSource{
            .raw_path = raw_path, .source_revision = std::nullopt, .baseline = {}}});
        QVERIFY(selection.has_value());
        MetadataGridModel grid{std::move(*selection), {}};
        QCOMPARE(grid.data(grid.index(0, 0), Qt::DisplayRole).toString(), expected);
        QCOMPARE(grid.data(grid.index(0, 0), Qt::ToolTipRole).toString(), expected);
        QCOMPARE(grid.trackLabel(0), expected);
    }
}

void BenchMainWindowTest::TaggerEdits::metadataGridReusesExactNativeFieldWithoutInvalidIndexes() {
    std::vector<metadata::StagedMetadataSource> sources;
    sources.reserve(20U);
    for (std::size_t item = 0U; item < 20U; ++item) {
        metadata::MetadataDocument document;
        document.fields.reserve(39U);
        for (std::size_t field = 0U; field < 39U; ++field) {
            const auto name = field == 38U ? std::string{"TEST"} : "FIELD_" + std::to_string(field);
            document.fields.push_back(metadata::MetadataField{
                .canonical_name = metadata::canonicalize_field_name(name),
                .native_name = name,
                .values = {"value"},
                .qualifier = {},
                .provenance = metadata::FieldProvenance::embedded,
            });
        }
        sources.push_back(metadata::StagedMetadataSource{
            .raw_path = "/music/" + std::to_string(item) + ".flac",
            .source_revision = std::nullopt,
            .baseline = std::move(document),
        });
    }
    auto selection = metadata::StagedMetadataSelection::create(std::move(sources));
    QVERIFY(selection.has_value());
    QCOMPARE(selection->item_count(), std::size_t{20U});
    QCOMPARE(selection->field_count(), std::size_t{39U});

    MetadataGridModel grid{std::move(*selection), {}};
    MetadataAggregateModel aggregate{&grid};
    QTableView view;
    view.setModel(&grid);
    view.setCurrentIndex(grid.index(19, 39));
    QPersistentModelIndex current{view.currentIndex()};
    QVERIFY(current.isValid());

    QSignalSpy about_to_insert{&grid, &QAbstractItemModel::columnsAboutToBeInserted};
    QSignalSpy inserted_columns{&grid, &QAbstractItemModel::columnsInserted};
    const auto inserted = aggregate.ensureField(QStringLiteral("test"));
    QVERIFY(inserted.has_value());
    QCOMPARE(*inserted, 38);
    QCOMPARE(grid.rowCount(), 20);
    QCOMPARE(grid.columnCount(), 40);
    QCOMPARE(aggregate.rowCount(), 39);
    QCOMPARE(about_to_insert.count(), 0);
    QCOMPARE(inserted_columns.count(), 0);
    QVERIFY(current.isValid());
    QCOMPARE(current.row(), 19);
    QCOMPARE(current.column(), 39);
}

void BenchMainWindowTest::TaggerEdits::metadataCapturePatternSavesReloadsAndStagesAllFields() {
    const MetadataPropertiesSource source{
        .source =
            metadata::StagedMetadataSource{
                .raw_path = "/library/Alpha/Album/03. Song.flac",
                .source_revision = std::nullopt,
                .baseline = metadata::MetadataDocument{},
            },
        .track_label = QStringLiteral("Capture fixture"),
    };
    std::vector<persistence::SavedMetadataTransformationChain> saved_chains;
    MetadataTransformationStore store{
        .load =
            [&saved_chains](MetadataTransformationStore::LoadCompletion completion) {
                completion(saved_chains, {});
            },
        .save =
            [&saved_chains](persistence::SavedMetadataTransformationChain chain,
                            MetadataTransformationStore::Completion completion) {
                const auto found = std::ranges::find(
                    saved_chains, chain.id, &persistence::SavedMetadataTransformationChain::id);
                if (found == saved_chains.end()) {
                    saved_chains.push_back(std::move(chain));
                } else {
                    *found = std::move(chain);
                }
                completion({});
            },
        .remove = {},
    };
    auto* properties = new MetadataPropertiesDialog(
        1U,
        [source](const std::size_t index) -> std::optional<MetadataPropertiesSource> {
            return index == 0U ? std::optional{source} : std::nullopt;
        },
        {}, {}, {}, store);
    properties->show();
    auto* transform =
        properties->findChild<QPushButton*>(QStringLiteral("bench-metadata-transform"));
    QTableView* files = nullptr;
    QTRY_VERIFY((files = properties->fileListView()) != nullptr);
    auto* grid_model = qobject_cast<MetadataGridModel*>(files->model());
    QVERIFY(transform != nullptr);
    QVERIFY(grid_model != nullptr);
    QTRY_VERIFY(transform->isEnabled());
    QTest::mouseClick(transform, Qt::LeftButton);

    QDialog* dialog = nullptr;
    QTRY_VERIFY((dialog = properties->findChild<QDialog*>(
                     QStringLiteral("bench-metadata-transformation"))) != nullptr);
    auto* kind =
        dialog->findChild<QComboBox*>(QStringLiteral("bench-metadata-transformation-kind"));
    auto* source_kind = dialog->findChild<QComboBox*>(
        QStringLiteral("bench-metadata-transformation-capture-source"));
    auto* input =
        dialog->findChild<QLineEdit*>(QStringLiteral("bench-metadata-transformation-input"));
    auto* add =
        dialog->findChild<QPushButton*>(QStringLiteral("bench-metadata-transformation-add"));
    auto* steps =
        dialog->findChild<QListWidget*>(QStringLiteral("bench-metadata-transformation-steps"));
    auto* save_as = dialog->findChild<QPushButton*>(
        QStringLiteral("bench-metadata-transformation-save-as-new"));
    QVERIFY(kind != nullptr);
    QVERIFY(source_kind != nullptr);
    QVERIFY(input != nullptr);
    QVERIFY(add != nullptr);
    QVERIFY(steps != nullptr);
    QVERIFY(save_as != nullptr);
    kind->setCurrentIndex(kind->findText(QStringLiteral("Capture fields with tkcapture-1")));
    source_kind->setCurrentIndex(0);
    input->setText(QStringLiteral("%artist%/%album%/%tracknumber%. %title%"));
    QTest::mouseClick(add, Qt::LeftButton);
    QCOMPARE(steps->count(), 1);
    QVERIFY(steps->item(0)->text().contains(QStringLiteral("Capture filename with")));
    QTest::mouseClick(save_as, Qt::LeftButton);
    QCOMPARE(saved_chains.size(), std::size_t{1U});
    const auto* saved_capture = std::get_if<metadata::MetadataCaptureValuesAction>(
        &saved_chains.front().chain.actions.front());
    QVERIFY(saved_capture != nullptr);
    QCOMPARE(saved_capture->pattern, std::string{"%artist%/%album%/%tracknumber%. %title%"});

    dialog->close();
    QTRY_VERIFY(properties->findChild<QDialog*>(QStringLiteral("bench-metadata-transformation")) ==
                nullptr);
    auto* script_list =
        properties->findChild<QListWidget*>(QStringLiteral("bench-metadata-transformation-list"));
    QVERIFY(script_list != nullptr);
    QTRY_COMPARE(script_list->count(), 1);
    script_list->setCurrentRow(0);
    QTRY_VERIFY(transform->isEnabled());
    QTest::mouseClick(transform, Qt::LeftButton);
    QTRY_VERIFY((dialog = properties->findChild<QDialog*>(
                     QStringLiteral("bench-metadata-transformation"))) != nullptr);
    steps = dialog->findChild<QListWidget*>(QStringLiteral("bench-metadata-transformation-steps"));
    auto* stage =
        dialog->findChild<QPushButton*>(QStringLiteral("bench-metadata-transformation-stage"));
    auto* table =
        dialog->findChild<QTreeView*>(QStringLiteral("bench-metadata-transformation-table"));
    QVERIFY(steps != nullptr);
    QVERIFY(stage != nullptr);
    QVERIFY(table != nullptr);
    QCOMPARE(steps->count(), 1);
    QTRY_VERIFY_WITH_TIMEOUT(table->model() != nullptr, 5'000);
    QCOMPARE(table->model()->rowCount(), 4);
    QStringList fields;
    for (auto row = 0; row < table->model()->rowCount(); ++row) {
        fields.push_back(table->model()->index(row, 0).data().toString().toCaseFolded());
    }
    QCOMPARE(fields, (QStringList{QStringLiteral("artist"), QStringLiteral("album"),
                                  QStringLiteral("tracknumber"), QStringLiteral("title")}));
    QVERIFY(stage->isEnabled());
    QTest::mouseClick(stage, Qt::LeftButton);
    QTRY_VERIFY(properties->findChild<QDialog*>(QStringLiteral("bench-metadata-transformation")) ==
                nullptr);
    QCOMPARE(grid_model->patches().patch_count(), std::size_t{4U});
    const auto artist = grid_model->fieldColumn(QStringLiteral("artist"));
    const auto album = grid_model->fieldColumn(QStringLiteral("album"));
    const auto track = grid_model->fieldColumn(QStringLiteral("tracknumber"));
    const auto title = grid_model->fieldColumn(QStringLiteral("title"));
    QVERIFY(artist && album && track && title);
    QCOMPARE(grid_model->index(0, *artist).data(metadata_cell_values_role).toStringList(),
             QStringList{QStringLiteral("Alpha")});
    QCOMPARE(grid_model->index(0, *album).data(metadata_cell_values_role).toStringList(),
             QStringList{QStringLiteral("Album")});
    QCOMPARE(grid_model->index(0, *track).data(metadata_cell_values_role).toStringList(),
             QStringList{QStringLiteral("03")});
    QCOMPARE(grid_model->index(0, *title).data(metadata_cell_values_role).toStringList(),
             QStringList{QStringLiteral("Song")});
    delete properties;
}

void BenchMainWindowTest::TaggerEdits::firstRawScriptPreviewsAndStagesOnlyValidEdits() {
    auto selection = metadata::StagedMetadataSelection::create({metadata::StagedMetadataSource{
        .raw_path = "/music/one.flac", .source_revision = std::nullopt, .baseline = {}}});
    QVERIFY(selection);
    std::vector<std::string> staged;
    ScriptSession session{
        std::make_shared<const metadata::StagedMetadataSelection>(std::move(*selection)),
        metadata::StagedMetadataPatchSet{},
        {0U},
        {QStringLiteral("one.flac")},
        [&](const auto& preview) {
            for (const auto& cell : preview.cells) {
                if (cell.after) {
                    staged.insert(staged.end(), cell.after->begin(), cell.after->end());
                }
            }
            return true;
        },
        {}};
    QVERIFY(!session.unsaved());
    session.setRawSource(QStringLiteral("$set(TITLE,First)"));
    QVERIFY(session.unsaved());
    QCOMPARE(session.steps().size(), 1);
    QTRY_VERIFY_WITH_TIMEOUT(session.canStage(), 3000);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = directory.filePath(QStringLiteral("script.tbtags.json"));
    session.exportNative(path);
    QTRY_VERIFY(session.editing());
    QVERIFY(QFile::exists(path));
    session.setRawSource(QStringLiteral("$set("));
    QVERIFY(!session.canExport());
    QVERIFY(!session.canStage());
    session.stage();
    QVERIFY(staged.empty());
    session.importNative(path);
    QTRY_VERIFY_WITH_TIMEOUT(session.canStage(), 3000);
    QVERIFY(session.unsaved());
    QVERIFY(session.rawSource().contains(QStringLiteral("First")));
    session.setRawSource(QStringLiteral("$set(TITLE,Second)"));
    QTRY_VERIFY_WITH_TIMEOUT(session.canStage(), 3000);
    session.stage();
    QCOMPARE(staged, std::vector<std::string>{"Second"});
}

void BenchMainWindowTest::TaggerEdits::automaticScriptsStageOnOpen() {
    const auto field = [](std::string name, std::vector<std::string> values) {
        return metadata::MetadataField{
            .canonical_name = metadata::canonicalize_field_name(name),
            .native_name = std::move(name),
            .values = std::move(values),
            .qualifier = {},
            .provenance = metadata::FieldProvenance::embedded,
        };
    };
    const MetadataPropertiesSource source{
        .source =
            metadata::StagedMetadataSource{
                .raw_path = "/music/open-stage.flac",
                .source_revision = std::nullopt,
                .baseline =
                    metadata::MetadataDocument{
                        .fields = {field("TITLE", {"Song"}), field("ARTIST", {"Band"}),
                                   field("TOTALTRACKS", {"9"})},
                        .unsupported_native_objects = {},
                    },
            },
        .track_label = QStringLiteral("Open staging fixture"),
    };
    std::vector<persistence::SavedMetadataTransformationChain> saved_chains{
        persistence::SavedMetadataTransformationChain{
            .id = core::StableId::random(),
            .chain =
                metadata::MetadataTransformationChain{
                    .schema_version = 1U,
                    .name = "Library cleanup",
                    .actions = {metadata::MetadataRemoveFieldAction{
                        .target_field = "totaltracks",
                        .match_mode = metadata::MetadataFieldMatchMode::logical,
                    }},
                },
            .automatic = true,
        }};
    MetadataTransformationStore transformation_store{
        .load =
            [&saved_chains](MetadataTransformationStore::LoadCompletion completion) {
                completion(saved_chains, {});
            },
        .save = [](persistence::SavedMetadataTransformationChain,
                   MetadataTransformationStore::Completion completion) { completion({}); },
        .remove = [](core::StableId,
                     MetadataTransformationStore::Completion completion) { completion({}); },
    };
    auto* properties = new MetadataPropertiesDialog(
        1U,
        [source](const std::size_t index) -> std::optional<MetadataPropertiesSource> {
            return index == 0U ? std::optional{source} : std::nullopt;
        },
        {}, {}, {}, transformation_store);
    properties->show();

    // Picard-style: the automatic script's edits appear as ordinary colored
    // drafts the moment the files load — the grid is the write, no hidden
    // apply-time pass remains.
    QTableView* files = nullptr;
    QTRY_VERIFY((files = properties->fileListView()) != nullptr);
    auto* grid_model = qobject_cast<MetadataGridModel*>(files->model());
    auto* undo = properties->findChild<QPushButton*>(QStringLiteral("bench-metadata-undo"));
    QVERIFY(grid_model != nullptr && undo != nullptr);
    QTRY_COMPARE_WITH_TIMEOUT(grid_model->patches().patch_count(), std::size_t{1U}, 5'000);
    const auto totals_column = grid_model->fieldColumn(QStringLiteral("Total Tracks"));
    QVERIFY(totals_column.has_value());
    const auto* patch =
        grid_model->patches().patch(0U, static_cast<std::size_t>(*totals_column) - 1U);
    QVERIFY(patch != nullptr);
    QCOMPARE(patch->kind, metadata::StagedMetadataPatchKind::remove_field);

    // The staging is one ordinary undoable transaction the user can reject.
    QTRY_VERIFY(undo->isEnabled());
    QTest::mouseClick(undo, Qt::LeftButton);
    QCOMPARE(grid_model->patches().patch_count(), std::size_t{0U});

    QPointer guard{properties};
    properties->close();
    QTRY_VERIFY(guard.isNull());
}

void BenchMainWindowTest::TaggerEdits::
    metadataPropertiesFileSelectionDrivesIndividualAndBulkEdits() {
    // An edit reaches the files checked in the list, and only those.
    QTemporaryDir media;
    QVERIFY(media.isValid());
    std::vector<MetadataPropertiesSource> sources;
    for (const auto& fixture :
         {QStringLiteral("rich-metadata-flac.b64"), QStringLiteral("tagged-tone-flac.b64")}) {
        const auto path = media.filePath(fixture + QStringLiteral(".flac"));
        QVERIFY(materialize_audio_fixture(fixture, path));
        const auto raw = QFile::encodeName(path).toStdString();
        const auto read = metadata::read_local_metadata(raw);
        QVERIFY(read.has_value());
        sources.push_back(MetadataPropertiesSource{
            .source = {.raw_path = raw,
                       .source_revision = read->source_revision,
                       .baseline = read->document},
            .track_label = fixture,
        });
    }
    auto dialog = std::make_unique<MetadataPropertiesDialog>(
        sources.size(),
        [sources](const std::size_t index) -> std::optional<MetadataPropertiesSource> {
            return index < sources.size() ? std::optional{sources[index]} : std::nullopt;
        },
        std::span<const std::string_view>{}, MetadataWritePlanApplierFactory{},
        MetadataApplyObserver{});
    dialog->show();
    QTableView* fields = nullptr;
    QTRY_VERIFY((fields = dialog->findChild<QTableView*>(
                     QStringLiteral("bench-metadata-fields"))) != nullptr);
    auto* files = dialog->fileListView();
    auto* model = qobject_cast<MetadataAggregateModel*>(fields->model());
    auto* grid = qobject_cast<MetadataGridModel*>(files->model());
    QVERIFY(model && grid);
    auto* session = dialog->findChild<TaggerSession*>();
    QVERIFY(session != nullptr);
    QTRY_VERIFY(session->ready() && session->canStageProposals());
    QTRY_VERIFY(model->summaryReady() && model->draftPreviewReady());
    const auto title_row = model->fieldRow(QStringLiteral("title"));
    const auto album_row = model->fieldRow(QStringLiteral("album"));
    const auto title_column = grid->fieldColumn(QStringLiteral("title"));
    const auto album_column = grid->fieldColumn(QStringLiteral("album"));
    QVERIFY(title_row && album_row && title_column && album_column);

    // One file checked: the edit is that file's alone.
    files->selectionModel()->select(grid->index(0, 0), QItemSelectionModel::ClearAndSelect |
                                                           QItemSelectionModel::Rows);
    QTRY_COMPARE(model->selectedItemCount(), 1U);
    QTRY_VERIFY(model->summaryReady());
    QVERIFY(model->setData(model->index(*title_row, 2), QStringLiteral("One file"), Qt::EditRole));
    QCOMPARE(grid->index(0, *title_column).data(metadata_cell_values_role).toStringList(),
             (QStringList{QStringLiteral("One file")}));
    QVERIFY(grid->index(0, *title_column).data(metadata_cell_staged_role).toBool());
    QVERIFY(!grid->index(1, *title_column).data(metadata_cell_staged_role).toBool());

    // Both checked: the edit is both files'.
    files->selectAll();
    QTRY_COMPARE(model->selectedItemCount(), 2U);
    QTRY_VERIFY(model->summaryReady());
    QVERIFY(
        model->setData(model->index(*album_row, 2), QStringLiteral("Both files"), Qt::EditRole));
    for (int row = 0; row < 2; ++row) {
        QCOMPARE(grid->index(row, *album_column).data(metadata_cell_values_role).toStringList(),
                 (QStringList{QStringLiteral("Both files")}));
    }
    // The single file's title edit is untouched by the bulk one.
    QVERIFY(!grid->index(1, *title_column).data(metadata_cell_staged_role).toBool());
}

} // namespace trackknife::bench

MELODY_QTEST_SHARDED_MAIN(trackknife::bench::BenchMainWindowTest::TaggerEdits)

#include "window_tagger_edits_test.moc"
