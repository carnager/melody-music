// SPDX-License-Identifier: GPL-3.0-only

// The window test: file work: renames, moves, preparation and recovery.

#include "trackknife/engine/remote_file_work.hpp"
#include "trackknife/persistence/saved_transformation.hpp"
#include "window_test.hpp"

#include "trackknife/core/engine_state.hpp"
#include "trackknife/persistence/list_repository.hpp"
#include "workspace/artwork_session.hpp"
#include "workspace/sources.hpp"

#include <QGroupBox>
#include <QMessageBox>
#include <sqlite3.h>

namespace trackknife::bench {

class BenchMainWindowTest::FileWork final : public window_test::Fixture {
    Q_OBJECT

  private slots:
    void metadataRenameMovesTheFileAndItsRow();
    void aMovedAlbumGetsItsFolderCoverWhereItMoved();
    void listRowsFollowChangedFiles();
    void pathOnlyPreparationUsesActualTagsAndAppliesReviewedPlan();
    void namingLayoutsAreMelodys();
    void applyMovesIntoAChosenFolder();
    void metadataStartupPresentsReconciliation();
    void filePublicationStartupPresentsReconciliation();
    void combinedPublicationStartupRecoversMetadataAndPath();
};

// An album moved with a folder cover staged -- its old cover
// travels along and is replaced by the new one in the folder it moved to,
// the old folder emptied; undone, the old cover is back where it was.
void BenchMainWindowTest::FileWork::aMovedAlbumGetsItsFolderCoverWhereItMoved() {
    QSettings{}.setValue(QLatin1String(SettingsDialog::artwork_embed_key), true);
    QSettings{}.setValue(QLatin1String(SettingsDialog::artwork_folder_image_key), true);
    QSettings{}.setValue(QLatin1String(SettingsDialog::artwork_folder_image_name_key),
                         QStringLiteral("cover.jpg"));
    QTemporaryDir media;
    QVERIFY(media.isValid());
    QVERIFY(QDir{media.path()}.mkpath(QStringLiteral("Old")));
    QVERIFY(QDir{media.path()}.mkpath(QStringLiteral("Sorted")));
    const auto staging = media.filePath(QStringLiteral("Old/staging.flac"));
    QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-flac.b64"), staging));
    const auto read = metadata::read_local_metadata(QFile::encodeName(staging).toStdString());
    QVERIFY(read.has_value());
    const auto title = QString::fromStdString(read->document.effective_values("title").front());
    const auto source_path =
        media.filePath(QStringLiteral("Old/") + title + QStringLiteral(".flac"));
    QVERIFY(QFile::rename(staging, source_path));
    const auto raw_path = QFile::encodeName(source_path).toStdString();
    QImage old_cover{30, 30, QImage::Format_RGB32};
    old_cover.fill(Qt::red);
    QVERIFY(old_cover.save(media.filePath(QStringLiteral("Old/cover.jpg")), "JPEG"));
    const auto picked_file = media.filePath(QStringLiteral("picked.png"));
    QImage picked{40, 40, QImage::Format_RGB32};
    picked.fill(Qt::yellow);
    QVERIFY(picked.save(picked_file, "PNG"));
    const auto colour_of = [](const QString& path) { return QImage{path}.pixelColor(10, 10); };

    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    bool layout_saved = false;
    window.workspace_->preset_service_->saveOutputLayoutProfile(
        persistence::SavedOutputLayoutProfile{
            .id = core::StableId::random(),
            .profile =
                operations::OutputLayoutProfile{
                    .schema_version = 1U,
                    .name = "Moved",
                    .dialect = {},
                    .relative_directory_expression = "Album",
                    .basename_expression = "%title%",
                    .sanitization_policy = {"linux", 1U},
                },
        },
        [&layout_saved](const QString& error) { layout_saved = error.isEmpty(); });
    QTRY_VERIFY(layout_saved);
    window.workspace_->openLocalPaths({raw_path});
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    auto* properties_action = window.findChild<QAction*>(QStringLiteral("action-track-properties"));
    QVERIFY(tabs != nullptr && properties_action != nullptr);
    QTRY_COMPARE(tabs->count(), 1);
    auto* view = qobject_cast<QTableView*>(tabs->currentWidget());
    auto* list_model = qobject_cast<LocalListModel*>(view->model());
    QTRY_COMPARE_WITH_TIMEOUT(list_model->rowCount(), 1, 5'000);
    QTRY_VERIFY_WITH_TIMEOUT(list_model->rows().front().probed, 5'000);
    view->selectionModel()->select(list_model->index(0, 0),
                                   QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    QTRY_VERIFY(properties_action->isEnabled());
    QTRY_VERIFY_WITH_TIMEOUT(window.localEngine().does_file_work, 10'000);
    properties_action->trigger();
    auto* properties = window.findChild<QDialog*>(QStringLiteral("bench-metadata-properties"));
    QVERIFY(properties != nullptr);
    TaggerSession* session = nullptr;
    ArtworkSession* artwork = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT((session = properties->findChild<TaggerSession*>()) != nullptr &&
                                 (artwork = properties->findChild<ArtworkSession*>()) != nullptr,
                             10'000);
    auto* apply =
        properties->findChild<QPushButton*>(QStringLiteral("bench-metadata-apply-changes"));
    auto* status = properties->findChild<QLabel*>(QStringLiteral("bench-metadata-read-only"));
    QVERIFY(apply && status);
    QTRY_VERIFY_WITH_TIMEOUT(session->renameAvailable(), 10'000);
    session->chooseMoveFolder(
        QFile::encodeName(media.filePath(QStringLiteral("Sorted"))).toStdString());
    QTRY_VERIFY_WITH_TIMEOUT(session->moveAvailable(), 10'000);
    session->chooseMove(true);
    artwork->setActive(true);
    QTRY_VERIFY_WITH_TIMEOUT(artwork->canAdd(), 10'000);
    artwork->add(picked_file, 0);
    QTRY_VERIFY_WITH_TIMEOUT(artwork->hasPendingChanges(), 10'000);
    QTRY_VERIFY(apply->isEnabled());
    QTest::mouseClick(apply, Qt::LeftButton);
    QDialog* review = nullptr;
    QTRY_VERIFY2_WITH_TIMEOUT((review = properties->findChild<QDialog*>(
                                   QStringLiteral("bench-folder-cover-review"))) != nullptr,
                              qPrintable(status->text()), 15'000);
    review->findChild<QDialogButtonBox*>(QStringLiteral("bench-folder-cover-review-buttons"))
        ->button(QDialogButtonBox::Save)
        ->click();
    const auto moved =
        media.filePath(QStringLiteral("Sorted/Album/") + title + QStringLiteral(".flac"));
    const auto cover = media.filePath(QStringLiteral("Sorted/Album/cover.jpg"));
    QTRY_VERIFY2_WITH_TIMEOUT(QFile::exists(moved), qPrintable(status->text()), 15'000);
    QTRY_VERIFY2_WITH_TIMEOUT(QFile::exists(cover) && colour_of(cover).green() > 200 &&
                                  colour_of(cover).red() > 200,
                              qPrintable(status->text()), 10'000);
    // Nothing of the album left where it was: the file it moved from is kept
    // hidden, to undo the move while the tagger is open.
    QVERIFY(QDir{media.filePath(QStringLiteral("Old"))}
                .entryList(QDir::AllEntries | QDir::NoDotAndDotDot)
                .isEmpty());
    // Undone: the album back, with its own cover.
    QTRY_VERIFY_WITH_TIMEOUT(session->canUndoWrite(), 10'000);
    session->undoWrite();
    QTRY_VERIFY2_WITH_TIMEOUT(QFile::exists(source_path), qPrintable(status->text()), 15'000);
    const auto old_back = media.filePath(QStringLiteral("Old/cover.jpg"));
    QTRY_VERIFY2_WITH_TIMEOUT(QFile::exists(old_back) && colour_of(old_back).red() > 200 &&
                                  colour_of(old_back).green() < 60,
                              qPrintable(status->text()), 10'000);
    QPointer guard{properties};
    QVERIFY(window_test::closeTaggerAfterWrite(guard));
}

void BenchMainWindowTest::FileWork::metadataRenameMovesTheFileAndItsRow() {
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto source_path = media.filePath(QStringLiteral("rename-me.flac"));
    QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-flac.b64"), source_path));
    const auto encoded = QFile::encodeName(source_path);
    const std::string raw_path{encoded.constData(), static_cast<std::size_t>(encoded.size())};

    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    bool layout_saved = false;
    window.workspace_->preset_service_->saveOutputLayoutProfile(
        persistence::SavedOutputLayoutProfile{
            .id = core::StableId::random(),
            .profile =
                operations::OutputLayoutProfile{
                    .schema_version = 1U,
                    .name = "By title",
                    .dialect = {},
                    .relative_directory_expression = {},
                    .basename_expression = "%title%",
                    .sanitization_policy = {"linux", 1U},
                },
        },
        [&layout_saved](const QString& error) { layout_saved = error.isEmpty(); });
    QTRY_VERIFY(layout_saved);
    window.workspace_->openLocalPaths({raw_path});
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    auto* properties_action = window.findChild<QAction*>(QStringLiteral("action-track-properties"));
    QVERIFY(tabs != nullptr && properties_action != nullptr);
    QTRY_COMPARE(tabs->count(), 1);
    auto* view = qobject_cast<QTableView*>(tabs->currentWidget());
    auto* list_model = qobject_cast<LocalListModel*>(view->model());
    QVERIFY(list_model != nullptr);
    QTRY_COMPARE_WITH_TIMEOUT(list_model->rowCount(), 1, 5'000);
    QTRY_VERIFY_WITH_TIMEOUT(list_model->rows().front().probed, 5'000);
    view->selectionModel()->select(list_model->index(0, 0),
                                   QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    QTRY_VERIFY(properties_action->isEnabled());
    QTRY_VERIFY_WITH_TIMEOUT(window.localEngine().does_file_work, 10'000);
    properties_action->trigger();

    auto* properties = window.findChild<QDialog*>(QStringLiteral("bench-metadata-properties"));
    QVERIFY(properties != nullptr);
    QTableView* fields = nullptr;
    QTRY_VERIFY((fields = properties->findChild<QTableView*>(
                     QStringLiteral("bench-metadata-fields"))) != nullptr);
    auto* aggregate_model = qobject_cast<MetadataAggregateModel*>(fields->model());
    auto* rename_files =
        properties->findChild<QCheckBox*>(QStringLiteral("bench-preparation-rename-files"));
    auto* preview =
        properties->findChild<QPushButton*>(QStringLiteral("bench-metadata-apply-changes"));
    QVERIFY(aggregate_model && rename_files && preview);
    QTRY_VERIFY(rename_files->isEnabled());
    const auto title_row = aggregate_model->fieldRow(QStringLiteral("title"));
    QVERIFY(title_row.has_value());
    QVERIFY(aggregate_model->setData(aggregate_model->index(*title_row, 2),
                                     QStringLiteral("Renamed by title"), Qt::EditRole));
    rename_files->setChecked(true);
    QTRY_VERIFY(preview->isEnabled());
    QTest::mouseClick(preview, Qt::LeftButton);

    // The row follows the file to its new name, which the new title made.
    const auto target = media.filePath(QStringLiteral("Renamed by title.flac"));
    const auto target_raw = QFile::encodeName(target).toStdString();
    QTRY_COMPARE_WITH_TIMEOUT(list_model->rows().front().raw_path, target_raw, 10'000);
    // The row reads its new tags from the file a moment after.
    QTRY_COMPARE_WITH_TIMEOUT(list_model->rows().front().title, std::string{"Renamed by title"},
                              5'000);
    QVERIFY(!QFile::exists(source_path));
    const auto reread = metadata::read_local_metadata(target_raw);
    QVERIFY(reread.has_value());
    QCOMPARE(reread->document.effective_values("title"),
             (std::vector<std::string>{"Renamed by title"}));
    QVERIFY(window_test::closeTaggerAfterWrite(window));
}

// The rows a change names -- at its paths, or under a folder of
// them -- are described again, a CUE track by its sheet and not; and a row
// described again after a rename, naming the file as written, still follows
// the file to its new name.
void BenchMainWindowTest::FileWork::listRowsFollowChangedFiles() {
    LocalListModel model;
    const auto row = [](const char* path) {
        LocalTrackRow track;
        track.raw_path = path;
        track.probed = true;
        return track;
    };
    auto cue = row("/music/A/live.flac");
    cue.segment = formats::SampleRange{.start_sample = 0, .end_sample = 100};
    model.replaceRows({row("/music/A/01.flac"), row("/music/A/02.flac"), row("/music/B/01.flac"),
                       row("/music/AB/01.flac"), cue});
    const auto ids = [&model](const std::vector<core::StableId>& entries) {
        std::vector<std::string> paths;
        for (const auto& entry : entries) {
            for (const auto& track : model.rows()) {
                if (track.entry_id == entry) {
                    paths.push_back(track.raw_path);
                }
            }
        }
        return paths;
    };
    QCOMPARE(ids(model.entriesAt({"/music/A/02.flac"}, false)),
             (std::vector<std::string>{"/music/A/02.flac"}));
    QCOMPARE(ids(model.entriesAt({"/music/A"}, false)),
             (std::vector<std::string>{"/music/A/01.flac", "/music/A/02.flac"}));
    QCOMPARE(model.entriesAt({}, true).size(), std::size_t{4U});

    const core::LocalSourceRevision before{.device = 1, .inode = 10};
    const core::LocalSourceRevision written{.device = 1, .inode = 11};
    auto described = row("/music/old.flac");
    described.source_revision = written;
    model.replaceRows({described});
    const auto moved =
        model.applyCommittedRelocation("/music/old.flac", "/music/new.flac", before, written);
    QVERIFY(moved && *moved == 1U);
    QCOMPARE(model.rows().front().raw_path, std::string{"/music/new.flac"});
    auto other = row("/music/old.flac");
    other.source_revision = core::LocalSourceRevision{.device = 1, .inode = 99};
    model.replaceRows({other});
    QVERIFY(!model.applyCommittedRelocation("/music/old.flac", "/music/new.flac", before, written));
}

void BenchMainWindowTest::FileWork::pathOnlyPreparationUsesActualTagsAndAppliesReviewedPlan() {
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto path = media.filePath(QStringLiteral("before.flac"));
    QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-flac.b64"), path));
    const auto encoded = QFile::encodeName(path);
    const std::string raw_path{encoded.constData(), static_cast<std::size_t>(encoded.size())};
    const auto read = metadata::read_local_metadata(raw_path);
    QVERIFY(read.has_value());
    const auto actual_title = read->document.first_effective_value("title");
    QVERIFY(actual_title.has_value());
    const MetadataPropertiesSource source{
        .source =
            metadata::StagedMetadataSource{
                .raw_path = raw_path,
                .source_revision = read->source_revision,
                .baseline = read->document,
            },
        .track_label = QStringLiteral("Path fixture"),
    };
    const std::vector layouts{persistence::SavedOutputLayoutProfile{
        .id = core::StableId::random(),
        .profile =
            operations::OutputLayoutProfile{
                .schema_version = 1U,
                .name = "Draft title",
                .dialect = {},
                .relative_directory_expression = {},
                .basename_expression = "%title%",
                .sanitization_policy = {"linux", 1U},
            },
    }};
    OutputProfileStore output_store{
        .load = [layouts](
                    OutputProfileStore::LoadCompletion completion) { completion(layouts, {}, {}); },
        .save_layout = {},
        .remove_layout = {},
        .save_destination = {},
        .remove_destination = {},
        .destinations_on = {},
        .destinations_key = {},
        .places = {},
    };
    const std::vector automatic_chains{persistence::SavedMetadataTransformationChain{
        .id = core::StableId::random(),
        .chain =
            metadata::MetadataTransformationChain{
                .schema_version = 1U,
                .name = "Synthetic path title",
                .actions = {metadata::MetadataFormatValueAction{
                    .target_field = "title", .dialect = {}, .source = "Synthetic path title"}},
            },
        .automatic = true,
    }};
    MetadataTransformationStore transformation_store{
        .load =
            [automatic_chains](MetadataTransformationStore::LoadCompletion completion) {
                completion(automatic_chains, {});
            },
        .save = {},
        .remove = {},
    };
    std::optional<operations::FilePublicationApplyResult> observed;
    std::string reviewed_target;
    auto* properties = new MetadataPropertiesDialog(
        1U,
        [source](const std::size_t index) -> std::optional<MetadataPropertiesSource> {
            return index == 0U ? std::optional{source} : std::nullopt;
        },
        {}, {}, {}, transformation_store, output_store,
        [&reviewed_target] {
            return FilePublicationPlanApplier{
                [&reviewed_target](const operations::PreparationPlan& plan,
                                   const operations::FilePublicationApplyProgressCallback& progress,
                                   const core::CancellationToken&)
                    -> core::Result<operations::FilePublicationApplyResult> {
                    if (!plan.path_preflight || plan.path_preflight->sources.size() != 1U) {
                        return std::unexpected(core::Error{
                            .code = core::ErrorCode::invariant,
                            .message = "Expected one reviewed path",
                            .context = {},
                        });
                    }
                    const auto& preflight = *plan.path_preflight;
                    const auto& checked_source = preflight.sources.front();
                    reviewed_target = checked_source.planned.target_raw_path;
                    if (progress) {
                        progress(operations::FilePublicationApplyProgress{
                            .source_index = 0U,
                            .source_raw_path = checked_source.planned.source_raw_path,
                            .target_raw_path = checked_source.planned.target_raw_path,
                            .publication = checked_source.publication,
                            .state = operations::FilePublicationApplySourceState::committed,
                            .completed_sources = 1U,
                            .total_sources = 1U,
                            .issue = std::nullopt,
                        });
                    }
                    auto commit = operations::FilePublicationCommitResult{
                        .journal_id = core::StableId::random(),
                        .source_raw_path = checked_source.planned.source_raw_path,
                        .target_raw_path = checked_source.planned.target_raw_path,
                        .source_revision = checked_source.planned.source_revision,
                        .target_revision = checked_source.observed_revision,
                        .occurrence_indexes = checked_source.planned.item_indexes,
                        .notes = {},
                    };
                    return operations::FilePublicationApplyResult{
                        .sources = {operations::FilePublicationApplySourceResult{
                            .source_index = 0U,
                            .source_raw_path = checked_source.planned.source_raw_path,
                            .target_raw_path = checked_source.planned.target_raw_path,
                            .publication = checked_source.publication,
                            .state = operations::FilePublicationApplySourceState::committed,
                            .commit = std::move(commit),
                            .metadata_commit = std::nullopt,
                            .folder_image_commit = std::nullopt,
                            .published_metadata = std::nullopt,
                            .issue = std::nullopt,
                        }},
                        .cancellation_requested = false,
                    };
                }};
        },
        [&observed](const operations::FilePublicationApplyResult& result) { observed = result; });
    properties->show();
    // Success auto-closes the WA_DeleteOnClose dialog; only a pointer
    // guarded from the start may observe that.
    const QPointer<MetadataPropertiesDialog> closed_guard{properties};

    QTableView* fields = nullptr;
    QTRY_VERIFY((fields = properties->findChild<QTableView*>(
                     QStringLiteral("bench-metadata-fields"))) != nullptr);
    auto* aggregate_model = qobject_cast<MetadataAggregateModel*>(fields->model());
    auto* save_tags =
        properties->findChild<QCheckBox*>(QStringLiteral("bench-preparation-save-tags"));
    auto* rename_files =
        properties->findChild<QCheckBox*>(QStringLiteral("bench-preparation-rename-files"));
    auto* preview =
        properties->findChild<QPushButton*>(QStringLiteral("bench-metadata-apply-changes"));
    QVERIFY(aggregate_model && save_tags && rename_files && preview);
    QTRY_VERIFY(rename_files->isEnabled());
    QListWidget* automatic_list = nullptr;
    QTRY_VERIFY((automatic_list = properties->findChild<QListWidget*>(
                     QStringLiteral("bench-metadata-transformation-list"))) != nullptr);
    QTRY_COMPARE(automatic_list->count(), 1);
    QCOMPARE(automatic_list->item(0)->checkState(), Qt::Checked);
    const auto title_row = aggregate_model->fieldRow(QStringLiteral("title"));
    QVERIFY(title_row.has_value());
    QVERIFY(aggregate_model->setData(aggregate_model->index(*title_row, 2),
                                     QStringLiteral("Draft path title"), Qt::EditRole));
    save_tags->setChecked(false);
    rename_files->setChecked(true);
    QTRY_VERIFY(preview->isEnabled());
    QTest::mouseClick(preview, Qt::LeftButton);

    // Direct apply: the checked plan runs immediately. The applier receives the
    // preflighted path derived strictly from the file's actual tags — never the
    // unsaved draft or the automatic script output.
    QTRY_VERIFY_WITH_TIMEOUT(observed.has_value(), 5'000);
    QCOMPARE(observed->committed_source_count(), 1U);
    const auto expected_target =
        media.filePath(QString::fromStdString(*actual_title) + QStringLiteral(".flac"));
    QVERIFY(!expected_target.endsWith(QStringLiteral("/Draft path title.flac")));
    QVERIFY(!expected_target.endsWith(QStringLiteral("/Synthetic path title.flac")));
    QCOMPARE(QString::fromStdString(reviewed_target), expected_target);
    QVERIFY(window_test::closeTaggerAfterWrite(closed_guard));
}

// Naming layouts are Melody's -- kept in its presets, which
// melody-cli shares on this computer -- and no engine is handed a copy.
void BenchMainWindowTest::FileWork::namingLayoutsAreMelodys() {
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY_WITH_TIMEOUT(window.localEngine().does_file_work, 10'000);
    const auto kept = [] {
        std::vector<std::string> found;
        auto presets = persistence::ListRepository::open(core::presets_database_path());
        if (auto layouts = presets ? presets->load_output_layout_profiles()
                                   : decltype(presets->load_output_layout_profiles()){}) {
            for (const auto& layout : *layouts) {
                found.push_back(layout.profile.name);
            }
        }
        return found;
    };
    const auto id = core::StableId::random();
    bool saved = false;
    window.workspace_->buildOutputProfileStore().save_layout(
        persistence::SavedOutputLayoutProfile{
            .id = id,
            .profile = operations::OutputLayoutProfile{.schema_version = 1U,
                                                       .name = "Mine",
                                                       .dialect = {},
                                                       .relative_directory_expression = "%artist%",
                                                       .basename_expression = "%title%",
                                                       .sanitization_policy = {"linux", 1U}},
        },
        [&saved](const QString& error) { saved = error.isEmpty(); });
    QTRY_VERIFY(saved);
    QTRY_VERIFY_WITH_TIMEOUT(std::ranges::contains(kept(), std::string{"Mine"}), 5'000);
    for (const auto& load : {window.workspace_->convertProfiles(),
                             window.workspace_->buildOutputProfileStore().load}) {
        bool loaded = false;
        load([&](auto layouts, auto, const QString& error) {
            loaded = error.isEmpty() &&
                     std::ranges::contains(layouts, id, &persistence::SavedOutputLayoutProfile::id);
        });
        QTRY_VERIFY(loaded);
    }
    // The engine keeps none: there is nothing to ask it for.
    auto client = protocol::Client::connect(protocol::Endpoint{
        .socket = engine_.socket().toStdString(), .host = {}, .port = 0, .token = {}});
    QVERIFY(client.has_value());
    QVERIFY(!(*client)->call("layouts.list").has_value());
    (*client)->close();
    bool removed = false;
    window.workspace_->buildOutputProfileStore().remove_layout(
        id, [&removed](const QString& error) { removed = error.isEmpty(); });
    QTRY_VERIFY(removed);
    QTRY_VERIFY_WITH_TIMEOUT(!std::ranges::contains(kept(), std::string{"Mine"}), 5'000);
}

void BenchMainWindowTest::FileWork::applyMovesIntoAChosenFolder() {
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto work = std::make_shared<engine::RemoteFileWork>(
        protocol::Endpoint{.socket = QFile::encodeName(engine_.socket()).toStdString(),
                           .host = {},
                           .port = 0,
                           .token = {}});
    const auto path = media.filePath(QStringLiteral("in/Artist/Album/one.flac"));
    QVERIFY(QDir{}.mkpath(media.filePath(QStringLiteral("in/Artist/Album"))));
    QVERIFY(QDir{}.mkpath(media.filePath(QStringLiteral("chosen"))));
    QVERIFY(materialize_audio_fixture(QStringLiteral("tagged-tone-flac.b64"), path));
    const auto raw_path = QFile::encodeName(path).toStdString();
    const auto read = metadata::read_local_metadata(raw_path);
    QVERIFY(read.has_value());
    const MetadataPropertiesSource source{
        .source = metadata::StagedMetadataSource{.raw_path = raw_path,
                                                 .source_revision = read->source_revision,
                                                 .baseline = read->document},
        .track_label = {},
    };
    const std::vector layouts{persistence::SavedOutputLayoutProfile{
        .id = core::StableId::random(),
        .profile = operations::OutputLayoutProfile{.schema_version = 1U,
                                                   .name = "Artist folders",
                                                   .dialect = {},
                                                   .relative_directory_expression = "%artist%",
                                                   .basename_expression = "%title%",
                                                   .sanitization_policy = {"linux", 1U}}}};
    auto* properties = new MetadataPropertiesDialog(
        1U,
        [source](const std::size_t index) -> std::optional<MetadataPropertiesSource> {
            return index == 0U ? std::optional{source} : std::nullopt;
        },
        {},
        TaggerServices{
            .plan_applier_factory = {},
            .apply_observer = {},
            .transformation_store =
                MetadataTransformationStore{.load = [](MetadataTransformationStore::LoadCompletion
                                                           completion) { completion({}, {}); },
                                            .save = {},
                                            .remove = {}},
            .output_profile_store =
                OutputProfileStore{.load =
                                       [layouts](OutputProfileStore::LoadCompletion completion) {
                                           completion(layouts, {}, {});
                                       },
                                   .save_layout = {},
                                   .remove_layout = {},
                                   .save_destination = {},
                                   .remove_destination = {},
                                   .destinations_on = {},
                                   .destinations_key = QStringLiteral("chosen-folder-test"),
                                   .places = {}},
            .file_plan_applier_factory =
                [work] {
                    return FilePublicationPlanApplier{
                        [work](const operations::PreparationPlan& plan,
                               const operations::FilePublicationApplyProgressCallback& progress,
                               const core::CancellationToken& cancellation) {
                            return work->publish(plan, progress, cancellation, true);
                        }};
                },
            .file_apply_observer = {},
            .layout_store = {},
            .musicbrainz = {},
            .tools = engineFileWorkTools(work),
            .library_elsewhere = {},
            .undo =
                [work](std::vector<operations::UndoRequest> requests,
                       const core::CancellationToken& cancellation) {
                    return work->undo(requests, {}, cancellation);
                },
            .release_undo =
                [work](std::vector<operations::UndoRequest> requests, std::vector<std::string>) {
                    static_cast<void>(work->release_undo_copies(requests));
                },
            .folder_tops = [work](std::vector<std::string> folders,
                                  auto done) { done(work->folder_tops(folders)); },
        });
    const QPointer<MetadataPropertiesDialog> guard{properties};
    properties->setProperty("trackknife-move-folder",
                            QFile::encodeName(media.filePath(QStringLiteral("chosen"))));
    properties->show();
    auto* tagger = properties->findChild<TaggerSession*>();
    auto* destinations =
        properties->findChild<QComboBox*>(QStringLiteral("bench-destination-profile"));
    // "Choose folder…" picks the folder set above.
    QTRY_COMPARE(destinations->count(), 1);
    destinations->setCurrentIndex(0);
    QTRY_COMPARE(destinations->count(), 2);
    QCOMPARE(tagger->destinationIndex(), 0);
    tagger->chooseRename(true);
    tagger->chooseMove(true);
    QTRY_VERIFY(tagger->moveFiles() && tagger->canApply());
    // Emptied folders go up to the one chosen beside the move.
    properties->findChild<QToolButton*>(QStringLiteral("bench-metadata-actions"))->click();
    auto* popover =
        properties->findChild<QFrame*>(QStringLiteral("bench-metadata-actions-popover"));
    QVERIFY(popover != nullptr);
    auto* tops = popover->findChild<QComboBox*>(QStringLiteral("bench-actions-folder-top"));
    QTRY_VERIFY(tops->isEnabled());
    QCOMPARE(tops->currentText(), QStringLiteral("Only “Album”"));
    QCOMPARE(tops->itemText(1), QStringLiteral("None, keep “Album”"));
    const auto below =
        tops->findText(QStringLiteral("Below %1").arg(media.filePath(QStringLiteral("in"))));
    QVERIFY(below > 0);
    emit tops->activated(below);
    QCOMPARE(tops->currentIndex(), below);
    popover->close();
    properties->findChild<QPushButton*>(QStringLiteral("bench-metadata-apply-changes"))->click();
    QVERIFY(window_test::closeTaggerAfterWrite(guard));
    const auto moved =
        media.filePath(QStringLiteral("chosen/Trackknife Project/Fixture Tone.flac"));
    QVERIFY2(QFile::exists(moved), qPrintable(moved));
    QVERIFY(!QFile::exists(media.filePath(QStringLiteral("in/Artist"))));
    QVERIFY(QFile::exists(media.filePath(QStringLiteral("in/.nodelete"))));
    QSettings{}.remove(QStringLiteral("properties/actions"));
}

void BenchMainWindowTest::FileWork::metadataStartupPresentsReconciliation() {
    const auto base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QVERIFY(QDir().mkpath(base));
    const auto database_path = std::filesystem::path{
        QFile::encodeName(base + QStringLiteral("/lists.sqlite")).toStdString()};
    {
        auto journal = persistence::SqliteMetadataOperationJournal::open(database_path);
        QVERIFY(journal.has_value());
        const auto id = core::StableId::random();
        const core::LocalSourceRevision revision{.device = 1,
                                                 .inode = 2,
                                                 .size = 3,
                                                 .modification_time_seconds = 4,
                                                 .modification_time_nanoseconds = 5};
        const operations::MetadataOperationJournalRecord record{
            .id = id,
            .state = operations::MetadataOperationJournalState::planned,
            .source_raw_path = "/music/needs-attention.flac",
            .prepared_raw_path = "/music/.trackknife-prepared",
            .backup_raw_path = "/music/.trackknife-backup",
            .expected_revision = revision,
            .prepared_revision = std::nullopt,
            .published_revision = std::nullopt,
            .occurrence_indexes = {0U},
            .content_kind = operations::MetadataOperationContentKind::text_fields,
            .changes = {operations::MetadataOperationJournalChange{
                .field_index = 0U,
                .canonical_name = "title",
                .property_name = "TITLE",
                .original_present = true,
                .original_values = {"Old"},
                .kind = metadata::StagedMetadataPatchKind::replace_values,
                .planned_values = {"New"},
                .item_indexes = {0U},
                .exact_native_name = std::nullopt,
            }},
            .artwork = std::nullopt,
            .failure = std::nullopt,
        };
        QVERIFY(journal->create(record));
        QVERIFY(journal->transition(
            id, operations::MetadataOperationJournalTransition{
                    .expected_state = operations::MetadataOperationJournalState::planned,
                    .state = operations::MetadataOperationJournalState::needs_reconciliation,
                    .prepared_revision = std::nullopt,
                    .published_revision = std::nullopt,
                    .failure = core::Error{.code = core::ErrorCode::conflict,
                                           .message = "Ambiguous source identity",
                                           .context = {}},
                }));
    }

    {
        BenchMainWindow window;
        window.show();
        QTRY_VERIFY(!window.property("trackknife-metadata-operation-running").toBool());
        QTRY_COMPARE(window.property("trackknife-metadata-reconciliation-count").toULongLong(),
                     1ULL);
        QDialog* dialog = nullptr;
        QTRY_VERIFY((dialog = window.findChild<QDialog*>(
                         QStringLiteral("bench-preparation-feedback"))) != nullptr);
        auto* table =
            dialog->findChild<QTreeWidget*>(QStringLiteral("bench-preparation-feedback-table"));
        QVERIFY(table != nullptr);
        QCOMPARE(table->topLevelItemCount(), 1);
        QVERIFY(
            table->topLevelItem(0)->text(1).contains(QStringLiteral("Ambiguous source identity")));
        dialog->close();
        QTRY_VERIFY(window.findChild<QDialog*>(QStringLiteral("bench-preparation-feedback")) ==
                    nullptr);
    }

    // A presented incident is acknowledged and does not reopen on later starts.
    BenchMainWindow second;
    second.show();
    QTRY_VERIFY(!second.property("trackknife-metadata-operation-running").toBool());
    QTRY_COMPARE(second.property("trackknife-metadata-reconciliation-count").toULongLong(), 1ULL);
    QVERIFY(second.findChild<QDialog*>(QStringLiteral("bench-preparation-feedback")) == nullptr);
}

void BenchMainWindowTest::FileWork::filePublicationStartupPresentsReconciliation() {
    const auto base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QVERIFY(QDir().mkpath(base));
    const auto database_path = std::filesystem::path{
        QFile::encodeName(base + QStringLiteral("/lists.sqlite")).toStdString()};
    {
        auto journal = persistence::SqliteFilePublicationJournal::open(database_path);
        QVERIFY(journal.has_value());
        const auto id = core::StableId::random();
        const core::LocalSourceRevision revision{.device = 1U,
                                                 .inode = 2U,
                                                 .size = 3U,
                                                 .modification_time_seconds = 4,
                                                 .modification_time_nanoseconds = 5};
        const operations::FilePublicationJournalRecord record{
            .id = id,
            .state = operations::FilePublicationJournalState::planned,
            .publication = operations::OutputPathPublicationKind::same_filesystem_rename,
            .source_raw_path = "/music/original.flac",
            .target_raw_path = "/music/renamed.flac",
            .prepared_raw_path = {},
            .expected_source_revision = revision,
            .prepared_revision = std::nullopt,
            .target_revision = std::nullopt,
            .occurrence_indexes = {0U},
            .planned_missing_directory_raw_paths = {},
            .reverses_journal_id = std::nullopt,
            .failure = std::nullopt,
        };
        QVERIFY(journal->create(record));
        QVERIFY(journal->transition(
            id, operations::FilePublicationJournalTransition{
                    .expected_state = operations::FilePublicationJournalState::planned,
                    .state = operations::FilePublicationJournalState::needs_reconciliation,
                    .prepared_revision = std::nullopt,
                    .target_revision = std::nullopt,
                    .failure = core::Error{.code = core::ErrorCode::conflict,
                                           .message = "Ambiguous rename topology",
                                           .context = {}},
                }));
    }

    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(!window.property("trackknife-metadata-operation-running").toBool());
    QTRY_COMPARE(window.property("trackknife-metadata-reconciliation-count").toULongLong(), 0ULL);
    QTRY_COMPARE(window.property("trackknife-file-reconciliation-count").toULongLong(), 1ULL);
    QDialog* dialog = nullptr;
    QTRY_VERIFY((dialog = window.findChild<QDialog*>(
                     QStringLiteral("bench-preparation-feedback"))) != nullptr);
    auto* table =
        dialog->findChild<QTreeWidget*>(QStringLiteral("bench-preparation-feedback-table"));
    QVERIFY(table != nullptr);
    QCOMPARE(table->topLevelItemCount(), 1);
    QCOMPARE(table->topLevelItem(0)->text(0), QStringLiteral("/music/original.flac"));
    QVERIFY(table->topLevelItem(0)->text(1).contains(QStringLiteral("Ambiguous rename topology")));
    QVERIFY(table->topLevelItem(0)->text(1).contains(QStringLiteral("/music/renamed.flac")));
}

void BenchMainWindowTest::FileWork::combinedPublicationStartupRecoversMetadataAndPath() {
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto source_path = media.filePath(QStringLiteral("combined-recovery-source.flac"));
    const auto target_path = media.filePath(QStringLiteral("combined-recovery-target.flac"));
    QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-flac.b64"), source_path));
    const auto source_encoded = QFile::encodeName(source_path);
    const auto target_encoded = QFile::encodeName(target_path);
    const std::string source_raw{source_encoded.constData(),
                                 static_cast<std::size_t>(source_encoded.size())};
    const std::string target_raw{target_encoded.constData(),
                                 static_cast<std::size_t>(target_encoded.size())};
    const auto source_read = metadata::read_local_metadata(source_raw);
    QVERIFY(source_read.has_value());
    auto selection = metadata::StagedMetadataSelection::create({metadata::StagedMetadataSource{
        .raw_path = source_raw,
        .source_revision = source_read->source_revision,
        .baseline = source_read->document,
    }});
    QVERIFY(selection.has_value());
    const auto title = selection->field_index("title");
    QVERIFY(title.has_value());
    metadata::StagedMetadataPatchSet patches;
    QVERIFY(patches.replace_values(*selection, 0U, *title, {"Recovered combined title"}));
    const auto write_plan = metadata::revalidate_metadata_write_plan(*selection, patches);
    QVERIFY(write_plan && write_plan->ready() && write_plan->sources.size() == 1U);

    const auto base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QVERIFY(QDir().mkpath(base));
    const auto database_path = std::filesystem::path{
        QFile::encodeName(base + QStringLiteral("/lists.sqlite")).toStdString()};
    const auto operation_id = core::StableId::random();
    // A tab kept by the window, of the file at its revision before the move.
    const auto tab_id = core::StableId::random();
    {
        BenchMainWindow window;
        window.show();
        QTRY_VERIFY(window.workspace_->lists_restored_);
        persistence::ListItem item;
        item.source_reference = source_raw;
        item.source_revision = source_read->source_revision;
        auto* tab = window.workspace_->addList(
            persistence::ListDocument{.id = tab_id,
                                      .kind = persistence::ListKind::scratch,
                                      .name = "Combined recovery",
                                      .pinned = false,
                                      .dirty = false,
                                      .items = {item},
                                      .engine = {}},
            true);
        QVERIFY(tab != nullptr);
        window.workspace_->persistNow(true);
        QVERIFY(window.close());
    }
    {
        auto repository = persistence::ListRepository::open(database_path);
        QVERIFY(repository.has_value());
        const auto prepared =
            metadata::prepare_flac_metadata_write_copy(write_plan->sources.front(), target_raw);
        QVERIFY(prepared.has_value());
        auto journal = persistence::SqliteFilePublicationJournal::open(database_path);
        QVERIFY(journal.has_value());
        const auto prepared_raw =
            operations::file_publication_prepared_path(target_path.toStdString(), operation_id)
                .native();
        QVERIFY(journal->create(operations::FilePublicationJournalRecord{
            .id = operation_id,
            .state = operations::FilePublicationJournalState::planned,
            .publication = operations::OutputPathPublicationKind::same_filesystem_rename,
            .content = operations::FilePublicationContentKind::prepared_destination_artifact,
            .source_raw_path = source_raw,
            .target_raw_path = target_raw,
            .prepared_raw_path = prepared_raw,
            .expected_source_revision = source_read->source_revision,
            .prepared_revision = std::nullopt,
            .target_revision = std::nullopt,
            .occurrence_indexes = {0U},
            .planned_missing_directory_raw_paths = {},
            .reverses_journal_id = std::nullopt,
            .failure = std::nullopt,
        }));
        QVERIFY(journal->transition(
            operation_id, operations::FilePublicationJournalTransition{
                              .expected_state = operations::FilePublicationJournalState::planned,
                              .state = operations::FilePublicationJournalState::target_prepared,
                              .prepared_revision = prepared->prepared_revision,
                              .target_revision = std::nullopt,
                              .failure = std::nullopt,
                          }));
        QVERIFY(journal->transition(
            operation_id,
            operations::FilePublicationJournalTransition{
                .expected_state = operations::FilePublicationJournalState::target_prepared,
                .state = operations::FilePublicationJournalState::target_published,
                .prepared_revision = prepared->prepared_revision,
                .target_revision = prepared->prepared_revision,
                .failure = std::nullopt,
            }));
    }
    // The engine recovers its journal when it starts, as after the
    // crash this stands for.
    engine_.stop();
    QVERIFY2(engine_.start(), engine_.log().constData());

    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    QTRY_VERIFY_WITH_TIMEOUT(!window.property("trackknife-metadata-operation-running").toBool(),
                             5'000);
    auto* tab = window.workspace_->tabForDocument(QString::fromStdString(tab_id.to_string()));
    QVERIFY(tab != nullptr);
    auto* list_model = tab->model;
    QVERIFY(list_model != nullptr);
    QTRY_COMPARE(list_model->rowCount(), 1);
    QTRY_COMPARE(list_model->rows().front().raw_path, target_raw);
    QTRY_COMPARE(list_model->rows().front().title, std::string{"Recovered combined title"});
    QVERIFY(!QFile::exists(source_path));
    QVERIFY(QFile::exists(target_path));

    // Successful recovery is silent: no attention window, no history surface.
    QVERIFY(window.findChild<QDialog*>(QStringLiteral("bench-preparation-feedback")) == nullptr);
    QCOMPARE(window.property("trackknife-file-reconciliation-count").toULongLong(), 0ULL);
}

} // namespace trackknife::bench

MELODY_QTEST_SHARDED_MAIN(trackknife::bench::BenchMainWindowTest::FileWork)

#include "window_file_work_test.moc"
