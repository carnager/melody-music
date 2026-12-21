// SPDX-License-Identifier: GPL-3.0-only

// The window test: the tagger window: apply, undo, cancel, retry and what it reads.

#include "window_test.hpp"

#include "trackknife/core/engine_state.hpp"
#include "trackknife/persistence/list_types.hpp"
#include "workspace/artwork_session.hpp"
#include "workspace/preparation_planning.hpp"
#include "workspace/sources.hpp"
#include "workspace/startup.hpp"
#include "workspace/tab_store.hpp"

#include <QGroupBox>
#include <QMessageBox>
#include <QProgressBar>
#include <QSemaphore>
#include <sqlite3.h>

#include <atomic>

namespace trackknife::bench {

class BenchMainWindowTest::Tagger final : public window_test::Fixture {
    Q_OBJECT

  private slots:
    void committedMetadataRefreshesDuplicatesAndPreservesCueOverlay();
    void aTaggerUndoesItsWriteUntilClosed();
    void metadataApplyCancellationPreservesDraftForFreshPreview();
    void theTaggerOpensOnCachedTagsAndReadsBehind();
    void technicalSummaryFollowsTheSelectionWhileProbing();
    void technicalLimitAppliesToDistinctFiles();
    void closingCancelsAnOutstandingProbe();
    void onlyChangedMediaCanBeRereadAutomatically();
    void coversStayWithTheirAlbum();
    void metadataRetrySkipsSavedFiles_data();
    void metadataRetrySkipsSavedFiles();
    void richMetadataValuesAndIdentitiesSurviveListRestart();
};

void BenchMainWindowTest::Tagger::committedMetadataRefreshesDuplicatesAndPreservesCueOverlay() {
    const std::string source{"/music/shared.flac"};
    const auto field = [](std::string canonical_name, std::string value,
                          const metadata::FieldProvenance provenance) {
        return metadata::MetadataField{
            .canonical_name = canonical_name,
            .native_name = canonical_name,
            .values = {std::move(value)},
            .qualifier = {},
            .provenance = provenance,
        };
    };
    LocalTrackRow whole{
        .raw_path = source,
        .logical_reference = std::nullopt,
        .selection = {},
        .segment = std::nullopt,
        .title = "Old",
        .artist = {},
        .album = "Old album",
        .album_artist = {},
        .date = {},
        .track_number = {},
        .duration_ms = 3'661'000,
        .metadata =
            metadata::MetadataDocument{
                .fields = {field("title", "Old", metadata::FieldProvenance::embedded),
                           field("album", "Old album", metadata::FieldProvenance::embedded)},
                .unsupported_native_objects = {}},
        .source_revision = std::nullopt,
        .probed = true,
    };
    whole.restoreSnapshotFields();
    QVERIFY(!whole.rating_hash.empty());
    QVERIFY(!whole.album_rating_hash.empty());
    auto cue = whole;
    cue.logical_reference = std::string{"cue-v1\0sheet\0track", 18U};
    cue.segment = formats::SampleRange{.start_sample = 0, .end_sample = 44'100};
    cue.title = "CUE title";
    cue.metadata.fields.push_back(field("title", "CUE title", metadata::FieldProvenance::sidecar));
    LocalTrackRow unrelated = whole;
    unrelated.raw_path = "/music/other.flac";
    unrelated.title = "Other";
    unrelated.metadata.fields.front().values = {"Other"};

    LocalListModel model;
    model.replaceRows({whole, cue, unrelated});
    const QPersistentModelIndex playing{model.index(2, 0)};
    const QPersistentModelIndex duplicate{model.index(1, 0)};
    QSignalSpy resets{&model, &QAbstractItemModel::modelReset};
    QSignalSpy changes{&model, &QAbstractItemModel::dataChanged};
    const metadata::MetadataDocument committed{
        .fields = {field("title", "New", metadata::FieldProvenance::embedded),
                   field("album", "New album", metadata::FieldProvenance::embedded),
                   field("year", "2006", metadata::FieldProvenance::embedded),
                   field("track", "04", metadata::FieldProvenance::embedded)},
        .unsupported_native_objects = {},
    };
    const core::LocalSourceRevision revision{.device = 1,
                                             .inode = 2,
                                             .size = 3,
                                             .modification_time_seconds = 4,
                                             .modification_time_nanoseconds = 5};
    const auto refreshed = model.applyReadMetadata({{source, {committed, revision}}});
    QVERIFY(!refreshed.issue);
    QCOMPARE(refreshed.visible, 2U);
    QCOMPARE(model.rows()[0].title, std::string{"New"});
    QCOMPARE(model.rows()[0].album, std::string{"New album"});
    QCOMPARE(model.rows()[0].date, std::string{"2006"});
    QCOMPARE(model.rows()[0].track_number, std::string{"04"});
    QCOMPARE(model.rows()[0].rating_hash, whole.rating_hash);
    QCOMPARE(model.rows()[0].album_rating_hash, whole.album_rating_hash);
    QCOMPARE(model.index(0, local_length_column).data().toString(), QStringLiteral("61:01"));
    QCOMPARE(model.rows()[1].title, std::string{"CUE title"});
    QCOMPARE(model.rows()[1].album, std::string{"New album"});
    QCOMPARE(model.rows()[1].metadata.fields.back().provenance, metadata::FieldProvenance::sidecar);
    QCOMPARE(model.rows()[0].source_revision, std::optional{revision});
    QCOMPARE(model.rows()[2].title, std::string{"Other"});
    QVERIFY(playing.isValid());
    QVERIFY(duplicate.isValid());
    QCOMPARE(playing.row(), 2);
    QCOMPARE(duplicate.row(), 1);
    QCOMPARE(resets.count(), 0);
    QCOMPARE(changes.count(), 1);
    QCOMPARE(changes.front()[0].value<QModelIndex>().row(), 0);
    QCOMPARE(changes.front()[1].value<QModelIndex>().row(), 1);

    model.setCurrentSource(model.source(1), 1);
    const core::LocalSourceRevision relocated_revision{.device = 6,
                                                       .inode = 7,
                                                       .size = 8,
                                                       .modification_time_seconds = 9,
                                                       .modification_time_nanoseconds = 10};
    const std::string relocated{"/archive/shared.flac"};
    const auto relocated_rows =
        model.applyCommittedRelocation(source, relocated, revision, relocated_revision);
    QVERIFY(relocated_rows.has_value());
    QCOMPARE(*relocated_rows, 2U);
    QCOMPARE(model.rows()[0].raw_path, relocated);
    QCOMPARE(model.rows()[1].raw_path, relocated);
    QCOMPARE(model.rows()[0].source_revision, std::optional{relocated_revision});
    QCOMPARE(model.rows()[1].logical_reference, cue.logical_reference);
    QCOMPARE(model.rows()[2].raw_path, std::string{"/music/other.flac"});
    QVERIFY(model.data(model.index(1, 0), ui::track_current_role).toBool());
    QVERIFY(playing.isValid());
    QVERIFY(duplicate.isValid());
    QCOMPARE(resets.count(), 0);

    auto legacy = cue;
    legacy.metadata.fields = {
        field("title", "Flattened CUE", metadata::FieldProvenance::cached_snapshot)};
    model.replaceRows({legacy});
    const auto rejected = model.applyReadMetadata({{source, {committed, revision}}});
    QVERIFY(rejected.issue);
    QCOMPARE(rejected.issue->code, core::ErrorCode::conflict);
    QCOMPARE(model.rows()[0], legacy);
}

// A write from the tagger is undone while it is open; closed, it
// lets go of what it kept, and the engine keeps nothing.
void BenchMainWindowTest::Tagger::aTaggerUndoesItsWriteUntilClosed() {
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto source_path = media.filePath(QStringLiteral("undo-write.flac"));
    QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-flac.b64"), source_path));
    const auto encoded = QFile::encodeName(source_path);
    const std::string raw_path{encoded.constData(), static_cast<std::size_t>(encoded.size())};
    const auto before = metadata::read_local_metadata(raw_path);
    QVERIFY(before.has_value());
    const auto original_title = before->document.effective_values("title");
    const auto database =
        std::filesystem::path{qEnvironmentVariable("MELODY_STATE_DIR").toStdString()} /
        "lists.sqlite";

    BenchMainWindow window;
    window.show();
    window.workspace_->openLocalPaths({raw_path});
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    auto* properties_action = window.findChild<QAction*>(QStringLiteral("action-track-properties"));
    QVERIFY(tabs != nullptr && properties_action != nullptr);
    QTRY_COMPARE(tabs->count(), 1);
    auto* view = qobject_cast<QTableView*>(tabs->currentWidget());
    QVERIFY(view != nullptr);
    auto* list_model = qobject_cast<LocalListModel*>(view->model());
    QVERIFY(list_model != nullptr);
    QTRY_COMPARE_WITH_TIMEOUT(list_model->rowCount(), 1, 5'000);
    QTRY_VERIFY_WITH_TIMEOUT(list_model->rows().front().probed, 5'000);
    // Two occurrences, one physical write. Both must follow the write and undo.
    list_model->appendRows({list_model->rows().front()});
    view->selectAll();
    QTRY_VERIFY_WITH_TIMEOUT(window.localEngine().does_file_work, 10'000);
    QTRY_VERIFY(properties_action->isEnabled());
    properties_action->trigger();
    QPointer<QDialog> properties =
        window.findChild<QDialog*>(QStringLiteral("bench-metadata-properties"));
    QVERIFY(!properties.isNull());
    QTableView* fields = nullptr;
    QTRY_VERIFY((fields = properties->findChild<QTableView*>(
                     QStringLiteral("bench-metadata-fields"))) != nullptr);
    auto* aggregate_model = qobject_cast<MetadataAggregateModel*>(fields->model());
    auto* apply =
        properties->findChild<QPushButton*>(QStringLiteral("bench-metadata-apply-changes"));
    auto* undo = properties->findChild<QPushButton*>(QStringLiteral("bench-metadata-undo-write"));
    QVERIFY(aggregate_model != nullptr && apply != nullptr && undo != nullptr);
    auto* grid = aggregate_model->parent()->findChild<MetadataGridModel*>();
    QVERIFY(grid != nullptr);
    QCOMPARE(grid->selection().item_count(), 2U);
    const auto both_titles = [&](const std::vector<std::string>& values) {
        const auto& selection = grid->selection();
        return selection.item_count() == 2U && grid->patches().empty() &&
               selection.source(0).baseline.effective_values("title") == values &&
               selection.source(1).baseline.effective_values("title") == values;
    };
    QVERIFY(!undo->isVisible());
    const auto write_title = [&](const QString& title) {
        const auto row = aggregate_model->fieldRow(QStringLiteral("title"));
        QVERIFY(row.has_value());
        QVERIFY(aggregate_model->setData(aggregate_model->index(*row, 2), title, Qt::EditRole));
        QTRY_VERIFY(apply->isEnabled());
        QTest::mouseClick(apply, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(undo->isVisible() && undo->isEnabled(), 10'000);
    };

    // Written, and kept to undo: the window stays.
    write_title(QStringLiteral("Written to be undone"));
    QVERIFY(!properties.isNull() && properties->isVisible());
    QCOMPARE(metadata::read_local_metadata(raw_path)->document.effective_values("title"),
             (std::vector<std::string>{"Written to be undone"}));
    QTRY_VERIFY(both_titles({"Written to be undone"}));
    auto* session = properties->findChild<TaggerSession*>();
    QVERIFY(session != nullptr);
    QCOMPARE(session->selectedItems(), (std::vector<std::size_t>{0U, 1U}));
    // Follow the selection at Undo, even though both rows refer to the
    // same physical file and the grid gets a new baseline.
    session->fileSelection()->setCurrentIndex(
        grid->index(1, 0), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    QTRY_COMPARE(aggregate_model->selectedItemCount(), 1U);
    QCOMPARE(engine::kept_undo_copies(database).size(), 1U);

    // Undone: the file as it was, the row too, nothing more to undo.
    QTest::mouseClick(undo, Qt::LeftButton);
    QTRY_VERIFY_WITH_TIMEOUT(!undo->isVisible(), 10'000);
    QCOMPARE(metadata::read_local_metadata(raw_path)->document.effective_values("title"),
             original_title);
    QTRY_COMPARE_WITH_TIMEOUT(list_model->rows().front().title,
                              original_title.empty() ? std::string{} : original_title.front(),
                              5'000);
    QTRY_VERIFY(both_titles(original_title));
    QCOMPARE(session->selectedItems(), (std::vector<std::size_t>{1U}));
    QCOMPARE(session->fileSelection()->currentIndex().row(), 1);
    QCOMPARE(aggregate_model->selectedItemCount(), 1U);
    QCOMPARE(session->selectedItemCount(), 1U);
    QVERIFY(engine::kept_undo_copies(database).empty());

    // Written again and closed: kept no longer.
    write_title(QStringLiteral("Written and kept"));
    QTRY_VERIFY(both_titles({"Written and kept"}));
    QCOMPARE(engine::kept_undo_copies(database).size(), 1U);
    properties->close();
    QTRY_VERIFY(properties.isNull() || !properties->isVisible());
    QTRY_VERIFY_WITH_TIMEOUT(engine::kept_undo_copies(database).empty(), 10'000);
    QCOMPARE(metadata::read_local_metadata(raw_path)->document.effective_values("title"),
             (std::vector<std::string>{"Written and kept"}));
}

void BenchMainWindowTest::Tagger::metadataApplyCancellationPreservesDraftForFreshPreview() {
    QTemporaryDir media;
    QVERIFY(media.isValid());
    std::vector<MetadataPropertiesSource> sources;
    for (int index = 0; index < 3; ++index) {
        const auto path = media.filePath(QStringLiteral("cancel-%1.flac").arg(index));
        QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-flac.b64"), path));
        const auto encoded = QFile::encodeName(path);
        const std::string raw_path{encoded.constData(), static_cast<std::size_t>(encoded.size())};
        const auto read = metadata::read_local_metadata(raw_path);
        QVERIFY(read.has_value());
        sources.push_back(MetadataPropertiesSource{
            .source =
                metadata::StagedMetadataSource{
                    .raw_path = raw_path,
                    .source_revision = read->source_revision,
                    .baseline = read->document,
                },
            .track_label = QStringLiteral("Cancel %1").arg(index),
        });
    }

    std::atomic_size_t admitted{0U};
    std::optional<operations::MetadataApplyResult> observed;
    auto* properties = new MetadataPropertiesDialog(
        sources.size(),
        [sources](const std::size_t index) -> std::optional<MetadataPropertiesSource> {
            return index < sources.size() ? std::optional{sources[index]} : std::nullopt;
        },
        {},
        [&admitted] {
            return MetadataWritePlanApplier{
                [&admitted](const metadata::MetadataWritePlan& plan,
                            const operations::MetadataApplyProgressCallback& progress,
                            const core::CancellationToken& cancellation) {
                    return operations::apply_metadata_write_plan(
                        plan,
                        [&admitted](const metadata::MetadataWritePlanSource& source,
                                    const core::CancellationToken& token)
                            -> core::Result<operations::MetadataCommitResult> {
                            admitted.fetch_add(1U, std::memory_order_relaxed);
                            while (!token.is_cancellation_requested()) {
                                std::this_thread::sleep_for(std::chrono::milliseconds{1});
                            }
                            return std::unexpected(core::Error{
                                .code = core::ErrorCode::cancelled,
                                .message = "cancelled " + source.raw_path,
                                .context = {},
                            });
                        },
                        {}, {}, progress, cancellation,
                        operations::MetadataApplyOptions{.maximum_parallelism = 2U});
                }};
        },
        [&observed](const operations::MetadataApplyResult& result) { observed = result; });
    properties->show();

    QTableView* fields = nullptr;
    QTRY_VERIFY((fields = properties->findChild<QTableView*>(
                     QStringLiteral("bench-metadata-fields"))) != nullptr);
    auto* aggregate_model = qobject_cast<MetadataAggregateModel*>(fields->model());
    auto* preview =
        properties->findChild<QPushButton*>(QStringLiteral("bench-metadata-apply-changes"));
    QVERIFY(aggregate_model != nullptr);
    QVERIFY(preview != nullptr);
    const auto title_row = aggregate_model->fieldRow(QStringLiteral("title"));
    QVERIFY(title_row.has_value());
    QVERIFY(aggregate_model->setData(aggregate_model->index(*title_row, 2),
                                     QStringLiteral("Cancelled batch title"), Qt::EditRole));
    QTRY_VERIFY(preview->isEnabled());
    QTest::mouseClick(preview, Qt::LeftButton);

    auto* stop = properties->findChild<QPushButton*>(QStringLiteral("bench-metadata-apply-stop"));
    QVERIFY(stop != nullptr);
    QTRY_COMPARE(admitted.load(std::memory_order_relaxed), 2U);
    QTest::mouseClick(stop, Qt::LeftButton);

    // Stopped, nothing is saved and the draft is kept to apply again.
    QDialog* feedback = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT((feedback = properties->findChild<QDialog*>(
                                  QStringLiteral("bench-preparation-feedback"))) != nullptr,
                             5'000);
    QVERIFY(observed.has_value());
    QCOMPARE(observed->cancelled_source_count(), 3U);
    feedback->close();
    QTRY_VERIFY(preview->isEnabled());
    QTRY_COMPARE(
        aggregate_model->data(aggregate_model->index(*title_row, 2), Qt::EditRole).toString(),
        QStringLiteral("Cancelled batch title"));
    delete properties;
}

void BenchMainWindowTest::Tagger::theTaggerOpensOnCachedTagsAndReadsBehind() {
    QTemporaryDir media;
    const auto path = media.filePath(QStringLiteral("behind.flac"));
    QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-flac.b64"), path));
    const auto raw_path = QFile::encodeName(path).toStdString();
    auto native = metadata::read_local_metadata(raw_path);
    QVERIFY(native);
    auto cached = native->document;
    for (auto& field : cached.fields) {
        field.native_name = field.canonical_name;
        field.provenance = metadata::FieldProvenance::cached_snapshot;
        if (field.canonical_name == "title") {
            field.values = {"As cached"};
        }
    }
    const metadata::StagedMetadataSource source{.raw_path = raw_path,
                                                .source_revision = {},
                                                .baseline = cached,
                                                .needs_metadata_capture = true};
    // The reads wait until let go, as a slow disk far away would.
    std::promise<void> release;
    auto released = release.get_future().share();
    bool let_go = false;
    const auto go = [&] {
        if (!let_go) {
            let_go = true;
            release.set_value();
        }
    };
    TaggerServices services;
    const auto local = services.tools.access;
    services.tools.access.read_many = [local, released](const std::vector<std::string>& paths,
                                                        const core::CancellationToken& token)
        -> core::Result<std::vector<core::Result<metadata::LocalMetadataRead>>> {
        released.wait();
        std::vector<core::Result<metadata::LocalMetadataRead>> read;
        for (const auto& each : paths) {
            read.push_back(local.read(each, token));
        }
        return read;
    };
    MetadataPropertiesDialog properties{
        1,
        [source](std::size_t) -> std::optional<MetadataPropertiesSource> {
            return MetadataPropertiesSource{.source = source,
                                            .track_label = QStringLiteral("Behind")};
        },
        {},
        std::move(services)};
    // Let go before the dialog is, whatever fails: it waits for its reads.
    const auto always = qScopeGuard(go);
    properties.show();
    MetadataGridModel* grid = nullptr;
    QTRY_VERIFY((grid = properties.findChild<MetadataGridModel*>()) != nullptr);
    auto* session = properties.findChild<TaggerSession*>();
    QVERIFY(session != nullptr);
    // Open before anything is read: the cached tags, provisional.
    QVERIFY(!grid->selection().source(0).source_revision);
    const auto cached_title = grid->selection().field_index("title");
    QVERIFY(cached_title);
    QCOMPARE(grid->selection().cell(0, *cached_title)->values,
             std::vector<std::string>{"As cached"});
    QVERIFY(!session->canTransform());
    QVERIFY(!session->canApply());
    // A value edit is open at once.
    const std::vector<std::size_t> first{0U};
    QVERIFY(grid->replaceFieldValues(first, *cached_title, {"Typed meanwhile"}));

    go();
    QTRY_VERIFY(grid->selection().source(0).source_revision);
    const auto title = grid->selection().field_index("title");
    QVERIFY(title);
    // The file's own title now, not the cached one.
    QCOMPARE(grid->selection().cell(0, *title)->values.front(),
             native->document.first_effective_value("title").value_or(std::string{}));
    const auto* kept = grid->patches().patch(0, *title);
    QVERIFY(kept != nullptr);
    QCOMPARE(kept->values, std::vector<std::string>{"Typed meanwhile"});
    QTRY_VERIFY(session->canTransform());
}

void BenchMainWindowTest::Tagger::technicalSummaryFollowsTheSelectionWhileProbing() {
    auto release = std::make_shared<QSemaphore>();
    auto calls = std::make_shared<std::atomic_int>(0);
    TaggerServices services;
    services.tools.probe =
        [release, calls](const std::string& path,
                         const core::CancellationToken&) -> core::Result<engine::FileTechnicals> {
        ++*calls;
        if (path == "/album.flac") {
            return engine::FileTechnicals{"flac", 44'100, 16, 2, 320'500, 60'000};
        }
        if (path == "/other.mp3") {
            release->acquire();
            return engine::FileTechnicals{"mp3", 48'000, 0, 2, 128'000, 3'600'000};
        }
        return core::fail(core::ErrorCode::io, "unreadable");
    };
    TaggerSession session{5,
                          [](std::size_t item) -> std::optional<MetadataPropertiesSource> {
                              MetadataPropertiesSource source;
                              source.source.raw_path = item < 2    ? "/album.flac"
                                                       : item == 2 ? "/other.mp3"
                                                                   : "/missing";
                              if (item == 0) {
                                  source.audio.range = formats::SampleRange{44'100, 132'300};
                              } else if (item == 1) {
                                  source.audio.range = formats::SampleRange{132'300, std::nullopt};
                              }
                              return source;
                          },
                          {},
                          std::move(services)};
    const auto unblock = qScopeGuard([&] { release->release(); });
    session.start();
    QTRY_COMPARE(calls->load(), 2);
    QVERIFY(session.technical().contains(QStringLiteral("analyzing 2…")));
    const auto select = [&](int first, int last) {
        auto* grid = session.gridModel();
        session.fileSelection()->select(QItemSelection{grid->index(first, 0), grid->index(last, 0)},
                                        QItemSelectionModel::ClearAndSelect |
                                            QItemSelectionModel::Rows);
    };
    select(0, 1);
    // Two seconds in the middle and the final 57 seconds of one physical file.
    const auto album =
        QStringLiteral("2 tracks · FLAC · 44100 Hz · 16 bit · 2 ch · 321 kbit/s · total 0:59");
    QCOMPARE(session.technical(), album);
    QSignalSpy changes{&session, &TaggerSession::technicalChanged};
    release->release();
    QTRY_COMPARE(calls->load(), 3);
    QTRY_COMPARE(session.durationOf(2), std::optional<std::int64_t>{3'600'000});
    QCOMPARE(session.technical(), album);
    QCOMPARE(changes.size(), 0);

    select(0, 2);
    QCOMPARE(session.technical(), QStringLiteral("3 tracks · mixed codecs · mixed rates · 16 bit · "
                                                 "2 ch · mixed bitrates · total 1:00:59"));
    select(2, 2);
    QCOMPARE(session.technical(), QStringLiteral("MP3 · 48000 Hz · 2 ch · 128 kbit/s · 1:00:00"));
    session.fileSelection()->clearSelection();
    QTRY_COMPARE(session.technical(), QStringLiteral("5 tracks · mixed codecs · mixed rates · 16 "
                                                     "bit · 2 ch · mixed bitrates · 1 unreadable"));
    QCOMPARE(calls->load(), 3);
}

void BenchMainWindowTest::Tagger::technicalLimitAppliesToDistinctFiles() {
    auto calls = std::make_shared<std::atomic_int>(0);
    TaggerServices services;
    services.tools.probe = [calls](const std::string&, const core::CancellationToken&) {
        ++*calls;
        return engine::FileTechnicals{"flac", 0, 0, 0, 0, 1'000};
    };
    TaggerSession session{514,
                          [](std::size_t item) -> std::optional<MetadataPropertiesSource> {
                              MetadataPropertiesSource source;
                              source.source.raw_path =
                                  "/music/" + std::to_string(item == 0 ? 1 : item);
                              return source;
                          },
                          {},
                          std::move(services)};
    session.start();
    QTRY_COMPARE(session.technical(), QStringLiteral("514 tracks · FLAC · first 512 files"));
    QCOMPARE(calls->load(), 512);
    session.fileSelection()->select(session.gridModel()->index(0, 0),
                                    QItemSelectionModel::ClearAndSelect |
                                        QItemSelectionModel::Rows);
    QCOMPARE(session.technical(), QStringLiteral("FLAC · 0:01"));
    QCOMPARE(calls->load(), 512);
}

void BenchMainWindowTest::Tagger::closingCancelsAnOutstandingProbe() {
    auto started = std::make_shared<QSemaphore>();
    auto resume = std::make_shared<QSemaphore>();
    auto cancelled = std::make_shared<QSemaphore>();
    TaggerServices services;
    services.tools.probe = [started, resume, cancelled](const auto&,
                                                        const core::CancellationToken& token) {
        started->release();
        if (resume->tryAcquire(1, 5000) && token.is_cancellation_requested()) {
            cancelled->release();
        }
        return engine::FileTechnicals{};
    };
    {
        TaggerSession session{1,
                              [](std::size_t) -> std::optional<MetadataPropertiesSource> {
                                  MetadataPropertiesSource source;
                                  source.source.raw_path = "/pending.flac";
                                  return source;
                              },
                              {},
                              std::move(services)};
        session.start();
        QTRY_VERIFY(started->available() > 0);
    }
    // A worker can take time to see the cancellation. Closing does not wait.
    resume->release();
    QTRY_VERIFY(cancelled->available() > 0);
}

void BenchMainWindowTest::Tagger::onlyChangedMediaCanBeRereadAutomatically() {
    operations::PreparationPlan plan;
    plan.operations.save_tags = true;
    plan.metadata_context_change_count = 1U;
    auto& tags = plan.metadata.emplace();
    auto& source = tags.sources.emplace_back();
    source.raw_path = "/music/changed.flac";
    metadata::MetadataWritePlanIssue changed;
    changed.kind = metadata::MetadataWritePlanIssueKind::source_changed;
    source.issues = {changed, changed};
    source.issues.emplace_back().blocking = false;
    auto review = reviewPreparation(plan);
    QVERIFY(!review.plan);
    QCOMPARE(review.changed.size(), 1U);
    QCOMPARE(review.changed.at(source.raw_path), source.raw_path);

    auto& sidecar = tags.sidecars.emplace_back();
    sidecar.raw_audio_path = "/music/other.flac";
    sidecar.issues.push_back(changed);
    review = reviewPreparation(plan);
    QVERIFY(review.changed.empty());
    QCOMPARE(review.problems.size(), 3U);
    QCOMPARE(review.problems.back().file, QStringLiteral("/music/other.flac"));

    tags.sidecars.clear();
    plan.path_preflight.emplace().issues.emplace_back().blocking = true;
    review = reviewPreparation(plan);
    QVERIFY(review.changed.empty());
    QCOMPARE(review.problems.size(), 3U);
}

void BenchMainWindowTest::Tagger::coversStayWithTheirAlbum() {
    operations::PreparationPlan plan;
    plan.operations.save_tags = true;
    plan.metadata_context_change_count = 2U;
    auto art = std::make_shared<metadata::ArtworkWritePlanSource>();
    art->expected_media_revision.emplace();
    art->observed_media_revision = art->expected_media_revision;
    art->embed = false;
    art->change.kind = metadata::ArtworkWritePlanIntentKind::add;
    art->change.replacement.emplace();
    art->folder_image.emplace().raw_path = "/music/album/cover.jpg";
    auto& tags = plan.metadata.emplace();
    tags.sources.emplace_back().artwork = art;
    tags.sources.emplace_back().artwork = art;
    plan.operations.move_files = true;
    plan.output_paths.emplace().sources.emplace_back();
    auto& paths = plan.path_preflight.emplace();
    paths.plan = *plan.output_paths;
    auto& move = paths.sources.emplace_back();
    move.planned.source_raw_path = "/music/album/track.flac";
    auto review = reviewPreparation(plan);
    QVERIFY(review.plan);
    QCOMPARE(review.covers.size(), 1U);
    QCOMPARE(review.covers.front().front(), QStringLiteral("/music/album/cover.jpg"));

    move.publication = operations::OutputPathPublicationKind::same_filesystem_rename;
    review = reviewPreparation(plan);
    QVERIFY(!review.plan && review.moving_from_cover_folder);
    art->folder_image->raw_path = "/music/sorted/cover.jpg";
    review = reviewPreparation(plan);
    QVERIFY(review.plan);
    QCOMPARE(review.covers.front().front(), QStringLiteral("/music/sorted/cover.jpg"));
}

void BenchMainWindowTest::Tagger::metadataRetrySkipsSavedFiles_data() {
    QTest::addColumn<bool>("change_source");
    QTest::addColumn<bool>("stopped");
    QTest::newRow("failed-then-saved") << false << false;
    QTest::newRow("stopped-then-saved") << false << true;
    QTest::newRow("changed-file-blocked") << true << false;
}

void BenchMainWindowTest::Tagger::metadataRetrySkipsSavedFiles() {
    QFETCH(bool, change_source);
    QFETCH(bool, stopped);
    QTemporaryDir media;
    QVERIFY(media.isValid());
    std::vector<MetadataPropertiesSource> sources;
    std::vector<std::string> paths;
    for (int index = 0; index < 2; ++index) {
        const auto path = media.filePath(QStringLiteral("retry-%1.flac").arg(index));
        QVERIFY(materialize_audio_fixture(QStringLiteral("art-tone-flac.b64"), path));
        paths.push_back(QFile::encodeName(path).toStdString());
        const auto read = metadata::read_local_metadata(paths.back());
        QVERIFY(read.has_value());
        sources.push_back({.source = {.raw_path = paths.back(),
                                      .source_revision = read->source_revision,
                                      .baseline = read->document},
                           .track_label = path});
    }
    QSemaphore finish_second;
    std::vector<metadata::MetadataWritePlan> plans;
    std::array<int, 2> attempts{};
    std::vector<operations::MetadataApplyResult> outcomes;
    const auto database = std::filesystem::path{
        QFile::encodeName(media.filePath(QStringLiteral("retry.sqlite3"))).toStdString()};
    auto* dialog = new MetadataPropertiesDialog(
        sources.size(),
        [sources](std::size_t index) -> std::optional<MetadataPropertiesSource> {
            return sources.at(index);
        },
        {},
        [&, database] {
            return MetadataWritePlanApplier{
                [&, database](const metadata::MetadataWritePlan& plan,
                              const operations::MetadataApplyProgressCallback& progress,
                              const core::CancellationToken& cancellation)
                    -> core::Result<operations::MetadataApplyResult> {
                    plans.push_back(plan);
                    auto journal = persistence::SqliteMetadataOperationJournal::open(database);
                    if (!journal) {
                        return std::unexpected(journal.error());
                    }
                    return operations::apply_metadata_write_plan(
                        plan,
                        [&](const metadata::MetadataWritePlanSource& source,
                            const core::CancellationToken& token)
                            -> core::Result<operations::MetadataCommitResult> {
                            const auto index = source.raw_path == paths[0] ? 0U : 1U;
                            ++attempts[index];
                            if (plans.size() == 3U) {
                                return core::fail(core::ErrorCode::io, "a separate save failed");
                            }
                            if (index == 1U && attempts[index] == 1) {
                                // Leave the first real commit visible in the footer.
                                finish_second.tryAcquire(1, 10000);
                                return std::unexpected(
                                    core::Error{.code = stopped ? core::ErrorCode::cancelled
                                                                : core::ErrorCode::io,
                                                .message = "injected temporary failure",
                                                .context = {}});
                            }
                            return operations::commit_metadata_source(
                                source, *journal,
                                [](const operations::MetadataCommitResult&) -> core::Result<void> {
                                    return {};
                                },
                                token);
                        },
                        {}, {}, progress, cancellation,
                        operations::MetadataApplyOptions{.maximum_parallelism = 1U});
                }};
        },
        [&](const operations::MetadataApplyResult& result) { outcomes.push_back(result); });
    dialog->setArtworkMutationServices([] { return ArtworkWritePlanApplier{}; }, {});
    dialog->show();
    QTableView* files = nullptr;
    QTRY_VERIFY((files = dialog->fileListView()) != nullptr);
    auto* grid = qobject_cast<MetadataGridModel*>(files->model());
    QVERIFY(grid != nullptr);
    const auto title = grid->ensureField(QStringLiteral("TITLE"));
    QVERIFY(title.has_value());
    const std::vector<std::size_t> indexes{0U, 1U};
    QVERIFY(grid->replaceFieldValues(indexes, title->field_index, {"Retried title"}));
    auto* sections = dialog->findChild<QTabWidget*>(QStringLiteral("bench-metadata-sections"));
    QVERIFY(sections != nullptr);
    sections->setCurrentIndex(1);
    auto* covers = dialog->findChild<QTableView*>(QStringLiteral("bench-metadata-artwork-items"));
    QVERIFY(covers != nullptr);
    QTRY_COMPARE(covers->model()->rowCount(), 1); // One cover, one row
    covers->selectAll();
    auto* remove = dialog->findChild<QPushButton*>(QStringLiteral("bench-metadata-artwork-remove"));
    QVERIFY(remove != nullptr);
    QTRY_VERIFY(remove->isEnabled());
    remove->click();
    auto* apply = dialog->findChild<QPushButton*>(QStringLiteral("bench-metadata-apply-changes"));
    QVERIFY(apply != nullptr);
    QTRY_VERIFY(apply->isEnabled());
    apply->click();
    auto* progress =
        dialog->findChild<QProgressBar*>(QStringLiteral("bench-metadata-apply-progress"));
    QVERIFY(progress != nullptr);
    QTRY_COMPARE(progress->value(), 1);
    QCOMPARE(progress->maximum(), 2);
    QVERIFY(progress->isVisible());
    finish_second.release();
    QTRY_COMPARE(outcomes.size(), 1U);
    QTRY_VERIFY(!progress->isVisible());
    QCOMPARE(outcomes.front().committed_source_count(), 1U);
    // A fresh Apply must not try the saved file again at its old revision.
    const auto* artwork = dialog->findChild<ArtworkSession*>();
    QVERIFY(artwork != nullptr);
    const auto pending = artwork->pendingIntents();
    QCOMPARE(pending.size(), 1U);
    QCOMPARE(pending.front().raw_media_path, paths[1]);
    QFile first{QString::fromStdString(paths[0])};
    QVERIFY(first.open(QIODevice::ReadOnly));
    const auto saved_bytes = first.readAll();
    first.close();
    if (change_source) {
        QFile changed{QString::fromStdString(paths[1])};
        QVERIFY(changed.open(QIODevice::Append));
        QCOMPARE(changed.write("external-change"), 15);
        changed.close();
    }
    QPushButton* retry = nullptr;
    QTRY_VERIFY((retry = dialog->findChild<QPushButton*>(
                     QStringLiteral("bench-preparation-retry"))) != nullptr);
    QPointer guard{dialog};
    retry->click();
    QTRY_COMPARE(outcomes.size(), 2U);
    QCOMPARE(plans.size(), 2U);
    QCOMPARE(plans.front().sources.size(), 2U);
    QCOMPARE(plans.back().sources.size(), 1U);
    QVERIFY(plans.back().sources.front() == plans.front().sources.back());
    auto* session = dialog->findChild<TaggerSession*>();
    QVERIFY(session && session->applyCommitted());
    QCOMPARE(attempts[0], 1);
    QCOMPARE(attempts[1], 2);
    QVERIFY(first.open(QIODevice::ReadOnly));
    QCOMPARE(first.readAll(), saved_bytes);
    if (change_source) {
        QCOMPARE(outcomes.back().failed_source_count(), 1U);
        QCOMPARE(outcomes.back().sources.front().issue->code, core::ErrorCode::conflict);
        QVERIFY(!guard.isNull());
        delete dialog;
    } else {
        QCOMPARE(outcomes.back().committed_source_count(), 1U);
        if (stopped) {
            // A retry belongs to the first write. A subsequent Apply has
            // its own result, even while the first write is still undoable.
            QTRY_VERIFY(!session->readingWritten() && session->selectionReady());
            const auto field = grid->ensureField(QStringLiteral("TITLE"));
            QVERIFY(field);
            QVERIFY(grid->replaceFieldValues(indexes, field->field_index, {"New draft"}));
            QTRY_VERIFY(apply->isEnabled());
            apply->click();
            QTRY_COMPARE(outcomes.size(), 3U);
            QCOMPARE(outcomes.back().failed_source_count(), 2U);
            QVERIFY(!session->applyCommitted());
            delete dialog;
        } else {
            QVERIFY(window_test::closeTaggerAfterWrite(guard));
        }
        const auto art = metadata::read_local_artwork_inventory(paths[1]);
        QVERIFY(art && art->items.empty());
        const auto tags = metadata::read_local_metadata(paths[1]);
        QVERIFY(tags.has_value());
        QCOMPARE(tags->document.first_effective_value("title"),
                 std::optional<std::string>{"Retried title"});
    }
}

void BenchMainWindowTest::Tagger::richMetadataValuesAndIdentitiesSurviveListRestart() {
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto fixture_path = media.filePath(QStringLiteral("rich-metadata.flac"));
    QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-flac.b64"), fixture_path));
    const auto encoded = QFile::encodeName(fixture_path);
    const std::string raw_path{encoded.constData(), static_cast<std::size_t>(encoded.size())};

    {
        BenchMainWindow window;
        window.show();
        window.workspace_->openLocalPaths({raw_path});
        auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
        QVERIFY(tabs != nullptr);
        QTRY_COMPARE(tabs->count(), 1);
        auto* model = qobject_cast<LocalListModel*>(
            qobject_cast<QTableView*>(tabs->currentWidget())->model());
        QVERIFY(model != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(model->rowCount(), 1, 5'000);
        QTRY_VERIFY_WITH_TIMEOUT(model->rows().front().probed, 5'000);

        // Simulate a workspace saved by an older merge: FFmpeg's
        // generic `track` projection was cached beside TagLib's authoritative
        // native TRACKNUMBER field. Restart must discard only the redundant
        // stream projection and retain the embedded field.
        auto legacy_rows = model->rows();
        legacy_rows.front().metadata.fields.push_back(metadata::MetadataField{
            .canonical_name = "tracknumber",
            .native_name = "TRACKNUMBER",
            .values = {"3"},
            .qualifier = {},
            .provenance = metadata::FieldProvenance::embedded,
        });
        legacy_rows.front().metadata.fields.push_back(metadata::MetadataField{
            .canonical_name = "track",
            .native_name = "track",
            .values = {"3"},
            .qualifier = {},
            .provenance = metadata::FieldProvenance::stream,
        });
        legacy_rows.front().metadata.fields.push_back(metadata::MetadataField{
            .canonical_name = "album_artist",
            .native_name = "ALBUM_ARTIST",
            .values = {"Independent freeform value"},
            .qualifier = {},
            .provenance = metadata::FieldProvenance::embedded,
        });
        model->replaceRows(std::move(legacy_rows));
        QVERIFY(window.close());
    }

    BenchMainWindow restored;
    restored.show();
    auto* tabs = restored.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    QVERIFY(tabs != nullptr);
    QTRY_COMPARE(tabs->count(), 1);
    auto* model =
        qobject_cast<LocalListModel*>(qobject_cast<QTableView*>(tabs->currentWidget())->model());
    QVERIFY(model != nullptr);
    QTRY_COMPARE(model->rowCount(), 1);
    const auto& row = model->rows().front();
    QCOMPARE(row.artist, std::string{"First Artist"});
    QCOMPARE(row.metadata.effective_values("artist"),
             (std::vector<std::string>{"First Artist", "Second Artist"}));
    QCOMPARE(row.metadata.effective_values("custom_field"),
             (std::vector<std::string>{"first custom value", "second custom value"}));
    QCOMPARE(metadata::project_musicbrainz(row.metadata).release_ids,
             (std::vector<std::string>{"33333333-3333-3333-3333-333333333333"}));
    QCOMPARE(row.metadata.effective_values("tracknumber"), (std::vector<std::string>{"3"}));
    QVERIFY(!row.metadata.effective_native_field("track").has_value());
    const auto freeform_album_artist = row.metadata.effective_native_field("ALBUM_ARTIST");
    QVERIFY(freeform_album_artist.has_value());
    QCOMPARE(freeform_album_artist->values,
             (std::vector<std::string>{"Independent freeform value"}));
    // The snapshot and revision are explicitly stale evidence. The write-plan
    // boundary observes the file again and compares this value before commit;
    // retaining it lets dependent-state replay distinguish an older queued
    // list save from a later external refresh.
    QVERIFY(row.source_revision.has_value());
    QCOMPARE(row.source_revision->size, 2'308U);
}

} // namespace trackknife::bench

MELODY_QTEST_SHARDED_MAIN(trackknife::bench::BenchMainWindowTest::Tagger)

#include "window_tagger_test.moc"
