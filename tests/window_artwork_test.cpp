// SPDX-License-Identifier: GPL-3.0-only

// The window test: covers: fetched, written, removed and resized.

#include "trackknife/engine/remote_file_work.hpp"
#include "window_test.hpp"

#include "bench/file_scope_view.hpp"
#include "trackknife/core/engine_state.hpp"
#include "trackknife/persistence/list_types.hpp"
#include "uicommon/library_tree_view.hpp"
#include "workspace/artwork_session.hpp"
#include "workspace/startup.hpp"
#include "workspace/tab_store.hpp"

#include <QCheckBox>
#include <QSemaphore>

#include <algorithm>

namespace trackknife::bench {

class BenchMainWindowTest::Artwork final : public window_test::Fixture {
    Q_OBJECT

  private slots:
    void coversAreResizedBeforeTheyTravel();
    void leavingArtworkAndClosingCancelPendingReads();
    void artworkFetchesCoverArtFromArchiveAndAddsFront();
    void closingWaitsForACoverThenCloses();
    void applyIsBackOnceCoversAreFetched_data();
    void applyIsBackOnceCoversAreFetched();
    void coverThumbnailAppliesPolicy_data();
    void coverThumbnailAppliesPolicy();
    void metadataApplyCombinesTagsAndArtwork_data();
    void metadataApplyCombinesTagsAndArtwork();
    void artworkOfAWholeReleaseIsOneRowAndSkipsFilesWithoutCovers();
    void removingEmbeddedCoversKeepsTheOneBesideTheFiles();
};

void BenchMainWindowTest::Artwork::leavingArtworkAndClosingCancelPendingReads() {
    auto started = std::make_shared<QSemaphore>();
    auto resume = std::make_shared<QSemaphore>();
    auto cancelled = std::make_shared<QSemaphore>();
    FileWorkTools tools;
    tools.artwork.inventory = [started, resume, cancelled](const auto&, const auto&,
                                                           const core::CancellationToken& token) {
        started->release();
        if (resume->tryAcquire(1, 5000) && token.is_cancellation_requested()) {
            cancelled->release();
        }
        return metadata::LocalArtworkInventory{};
    };
    {
        ArtworkSession session;
        session.setFileWorkTools(std::move(tools));
        MetadataArtworkScopeSource source;
        source.raw_path = "/pending.flac";
        session.setScope({source});
        session.setActive(true);
        QTRY_COMPARE(started->available(), 1);
        // Same scope, but the cancelled read can no longer supply a preview.
        session.setActive(false);
        session.setActive(true);
        resume->release();
        QTRY_COMPARE(started->available(), 2);
        QCOMPARE(cancelled->available(), 1);
    }
    // A worker still waiting for the engine must not hold up close.
    resume->release();
    QTRY_COMPARE(cancelled->available(), 2);
}

// A cover picked on this computer for an engine's files is resized here, to
// the largest size any destination keeps, before it travels: what the engine
// would shrink anyway is not sent at full size -- an original past the
// engine's line limit could not be sent at all.
void BenchMainWindowTest::Artwork::coversAreResizedBeforeTheyTravel() {
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto path = media.filePath(QStringLiteral("scan.jpg"));
    QImage scan{2000, 1600, QImage::Format_RGB32};
    for (int y = 0; y < scan.height(); ++y) {
        for (int x = 0; x < scan.width(); ++x) {
            scan.setPixel(x, y, qRgb((x * 7) % 256, (y * 13) % 256, ((x + y) * 3) % 256));
        }
    }
    QVERIFY(scan.save(path, "JPEG", 95));
    std::vector<QSize> sent;
    FileWorkTools tools;
    tools.stage = [&sent](const std::span<const unsigned char> bytes)
        -> core::Result<metadata::ArtworkImageFile> {
        QImage arrived;
        arrived.loadFromData(reinterpret_cast<const uchar*>(bytes.data()),
                             static_cast<int>(bytes.size()));
        sent.push_back(arrived.size());
        metadata::ArtworkImageFile there;
        there.raw_path = "/engine/staged.jpg";
        return there;
    };
    const auto send = [&](const metadata::ArtworkStoragePolicy& policy) {
        metadata::ArtworkWritePlanIntent intent;
        intent.kind = metadata::ArtworkWritePlanIntentKind::replace;
        intent.replacement_raw_path = QFile::encodeName(path).toStdString();
        auto staged = stageReplacements({intent}, tools, {}, policy);
        return staged && staged->front().replacement_raw_path == std::string{"/engine/staged.jpg"};
    };
    metadata::ArtworkStoragePolicy policy;
    policy.embed = true;
    policy.write_folder_image = true;
    policy.max_embedded_edge = 500U;
    policy.max_folder_edge = 1000U;
    QCOMPARE(largestCoverEdge(policy), 1000U);
    QVERIFY(send(policy));
    QCOMPARE(sent.back(), QSize(1000, 800));
    // A folder image kept as it is: the original has to travel.
    policy.max_folder_edge = 0U;
    QCOMPARE(largestCoverEdge(policy), 0U);
    QVERIFY(send(policy));
    QCOMPARE(sent.back(), QSize(2000, 1600));
    // Embedded only: the embedded limit.
    policy.write_folder_image = false;
    QVERIFY(send(policy));
    QCOMPARE(sent.back(), QSize(500, 400));

    // Copy to Selection uses the engine's inventory, even when this computer
    // has no file at either path.
    metadata::ArtworkWritePlanIntent copy;
    copy.kind = metadata::ArtworkWritePlanIntentKind::add;
    for (const bool embedded : {true, false}) {
        auto& donor = copy.replacement_donor.emplace();
        donor.raw_path = embedded ? "/engine/song.flac" : "/engine/cover.jpg";
        if (embedded)
            donor.embedded_source_ordinal = 0U;
        copy.replacement_raw_path = donor.raw_path;
        auto staged = stageReplacements({copy}, tools, {}, policy);
        QVERIFY(staged && staged->front() == copy);
    }
    QCOMPARE(sent.size(), 3U);
}

void BenchMainWindowTest::Artwork::metadataApplyCombinesTagsAndArtwork_data() {
    QTest::addColumn<bool>("save_tags");
    QTest::newRow("tags-and-covers") << true;
    QTest::newRow("covers-with-tags-disabled") << false;
}

void BenchMainWindowTest::Artwork::coverThumbnailAppliesPolicy_data() {
    QTest::addColumn<bool>("embed");
    QTest::newRow("embed-and-folder") << true;
    QTest::newRow("folder-only") << false;
}

void BenchMainWindowTest::Artwork::coverThumbnailAppliesPolicy() {
    QFETCH(bool, embed);
    const bool save_tags = false;
    QSettings{}.setValue(QLatin1String(SettingsDialog::artwork_embed_key), embed);
    QSettings{}.setValue(QLatin1String(SettingsDialog::artwork_folder_image_key), true);
    QSettings{}.setValue(QLatin1String(SettingsDialog::artwork_folder_image_name_key),
                         QStringLiteral("folder.jpg"));
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto path = media.filePath(QStringLiteral("album.flac"));
    QVERIFY(materialize_audio_fixture(QStringLiteral("art-tone-flac.b64"), path));
    const auto raw = QFile::encodeName(path).toStdString();
    const auto seed_image = media.filePath(QStringLiteral("seed.jpg"));
    QVERIFY(materialize_audio_fixture(QStringLiteral("external-blue-jpeg.b64"), seed_image));
    const auto initial = metadata::read_local_artwork_inventory(raw);
    QVERIFY(initial.has_value());
    metadata::ArtworkWritePlanIntent seed{.occurrence_index = 0,
                                          .raw_media_path = raw,
                                          .expected_media_revision = initial->media_revision,
                                          .target_ordinal = 0,
                                          .expected_target_fingerprint = {},
                                          .kind = metadata::ArtworkWritePlanIntentKind::add,
                                          .replacement_raw_path =
                                              QFile::encodeName(seed_image).toStdString(),
                                          .added_role = metadata::ArtworkRole::front,
                                          .added_description = {},
                                          .replacement_donor = std::nullopt};
    auto seed_plan = metadata::revalidate_artwork_write_plan({seed});
    auto seed_journal = persistence::SqliteMetadataOperationJournal::open(
        std::filesystem::path{media.filePath(QStringLiteral("seed.sqlite3")).toStdString()});
    QVERIFY(seed_plan && seed_plan->ready() && seed_journal);
    QVERIFY(operations::commit_artwork_source(
        seed_plan->sources.front(), *seed_journal,
        [](const operations::MetadataCommitResult&) -> core::Result<void> { return {}; }));
    const auto before = metadata::read_local_metadata(raw);
    QVERIFY(before.has_value());
    const MetadataPropertiesSource source{.source = {.raw_path = raw,
                                                     .source_revision = before->source_revision,
                                                     .baseline = before->document},
                                          .track_label = QStringLiteral("Combined save")};
    const std::filesystem::path database{
        media.filePath(QStringLiteral("journal.sqlite3")).toStdString()};
    std::optional<operations::MetadataApplyResult> observed;
    auto* dialog = new MetadataPropertiesDialog(
        1, [source](std::size_t) -> std::optional<MetadataPropertiesSource> { return source; }, {},
        [database] {
            return MetadataWritePlanApplier{
                [database](const metadata::MetadataWritePlan& plan,
                           const operations::MetadataApplyProgressCallback& progress,
                           const core::CancellationToken& cancellation)
                    -> core::Result<operations::MetadataApplyResult> {
                    auto journal = persistence::SqliteMetadataOperationJournal::open(database);
                    if (!journal) {
                        return std::unexpected(journal.error());
                    }
                    return operations::apply_metadata_write_plan(
                        plan,
                        [&journal](const metadata::MetadataWritePlanSource& item,
                                   const core::CancellationToken& token) {
                            return operations::commit_metadata_source(
                                item, *journal,
                                [](const operations::MetadataCommitResult&) -> core::Result<void> {
                                    return {};
                                },
                                token);
                        },
                        {}, {}, progress, cancellation);
                }};
        },
        [&observed](const operations::MetadataApplyResult& result) { observed = result; });
    dialog->setArtworkMutationServices([] { return ArtworkWritePlanApplier{}; }, {});
    dialog->show();
    QTableView* files = nullptr;
    QTRY_VERIFY((files = dialog->fileListView()) != nullptr);
    auto* grid = qobject_cast<MetadataGridModel*>(files->model());
    QVERIFY(grid != nullptr);
    const auto title = grid->ensureField(QStringLiteral("TITLE"));
    QVERIFY(title.has_value());
    const std::array items{std::size_t{0}};
    QVERIFY(grid->replaceFieldValues(items, title->field_index, {"One apply"}));
    auto* save_tags_box =
        dialog->findChild<QCheckBox*>(QStringLiteral("bench-preparation-save-tags"));
    QVERIFY(save_tags_box != nullptr);
    save_tags_box->setChecked(save_tags);
    auto* thumbnail = dialog->findChild<CoverThumbnail*>();
    auto* section = dialog->findChild<MetadataArtworkSection*>();
    auto* apply = dialog->findChild<QPushButton*>(QStringLiteral("bench-metadata-apply-changes"));
    QVERIFY(thumbnail && section && apply);
    QTRY_VERIFY(thumbnail->property("cover-editable").toBool());
    QTRY_VERIFY(!thumbnail->pixmap().isNull());
    QImage image(24, 24, QImage::Format_RGB32);
    image.fill(Qt::darkCyan);
    const auto incoming = media.filePath(QStringLiteral("incoming.png"));
    QVERIFY(image.save(incoming));
    QMimeData mime;
    mime.setUrls({QUrl::fromLocalFile(incoming)});
    QDragEnterEvent enter(dragPosition(QPoint(10, 10)), Qt::CopyAction, &mime, Qt::LeftButton,
                          Qt::NoModifier);
    QApplication::sendEvent(thumbnail, &enter);
    QVERIFY(enter.isAccepted());
    QDropEvent drop(QPointF(10, 10), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(thumbnail, &drop);
    QVERIFY(drop.isAccepted());
    auto intents = section->pendingIntents();
    QCOMPARE(intents.size(), embed ? 2U : 1U);
    QCOMPARE(intents.back().kind, metadata::ArtworkWritePlanIntentKind::add);
    QCOMPARE(intents.back().added_role, metadata::ArtworkRole::front);
    // Written as a JPEG, whatever was dropped.
    const auto destination = media.filePath(QStringLiteral("folder.jpg"));
    QVERIFY(!QFile::exists(destination));
    QVERIFY(!observed.has_value());
    QTRY_VERIFY(apply->isEnabled());
    QPointer guard{dialog};
    apply->click();
    QDialog* review = nullptr;
    QTRY_VERIFY((review = dialog->findChild<QDialog*>(
                     QStringLiteral("bench-folder-cover-review"))) != nullptr);
    QVERIFY(!observed.has_value());
    QVERIFY(!QFile::exists(destination));
    auto* review_buttons =
        review->findChild<QDialogButtonBox*>(QStringLiteral("bench-folder-cover-review-buttons"));
    QVERIFY(review_buttons != nullptr);
    QPointer<QDialog> cancelled_review{review};
    review_buttons->button(QDialogButtonBox::Cancel)->click();
    QTRY_VERIFY(cancelled_review.isNull());
    auto* tagger = dialog->findChild<TaggerSession*>();
    QVERIFY(tagger);
    tagger->folderImagesReviewed(true); // A cancelled review no longer owns a plan.
    QVERIFY(!tagger->applyRunning());
    QVERIFY(!QFile::exists(destination));
    QVERIFY(section->hasPendingChanges());
    apply->click();
    QTRY_VERIFY((review = dialog->findChild<QDialog*>(
                     QStringLiteral("bench-folder-cover-review"))) != nullptr);
    review_buttons =
        review->findChild<QDialogButtonBox*>(QStringLiteral("bench-folder-cover-review-buttons"));
    QVERIFY(review_buttons != nullptr);
    review_buttons->button(QDialogButtonBox::Save)->click();
    QTRY_VERIFY_WITH_TIMEOUT(observed.has_value(), 10000);
    QVERIFY2(observed->committed_source_count() == 1U,
             qPrintable(observed->sources.front().issue
                            ? QString::fromStdString(observed->sources.front().issue->message)
                            : QString{}));
    QVERIFY(window_test::closeTaggerAfterWrite(guard));
    const auto after = metadata::read_local_metadata(raw);
    const auto artwork = metadata::read_local_artwork_inventory(raw);
    QVERIFY(after && artwork);
    QVERIFY(QFile::exists(destination));
    auto folder = metadata::read_artwork_image_file(QFile::encodeName(destination).toStdString());
    QVERIFY(folder.has_value());
    const auto embedded = std::ranges::find_if(artwork->items, [](const auto& item) {
        return item.provenance == metadata::ArtworkProvenance::embedded &&
               item.role == metadata::ArtworkRole::front;
    });
    QVERIFY(embedded != artwork->items.end());
    QCOMPARE(embedded->content_fingerprint == folder->content_fingerprint, embed);
    if (!embed)
        QCOMPARE(after->source_revision, before->source_revision);
    QCOMPARE(after->document.effective_values("title"),
             save_tags ? std::vector<std::string>{"One apply"}
                       : before->document.effective_values("title"));
    auto journal = persistence::SqliteMetadataOperationJournal::open(database);
    QVERIFY(journal.has_value());
    const auto backups = journal->load_backups();
    QVERIFY(backups.has_value());
    QCOMPARE(backups->size(), embed ? 2U : 1U);
}

void BenchMainWindowTest::Artwork::metadataApplyCombinesTagsAndArtwork() {
    QFETCH(bool, save_tags);
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto path = media.filePath(QStringLiteral("album.flac"));
    QVERIFY(materialize_audio_fixture(QStringLiteral("art-tone-flac.b64"), path));
    const auto raw = QFile::encodeName(path).toStdString();
    const auto before = metadata::read_local_metadata(raw);
    QVERIFY(before.has_value());
    const MetadataPropertiesSource source{.source = {.raw_path = raw,
                                                     .source_revision = before->source_revision,
                                                     .baseline = before->document},
                                          .track_label = QStringLiteral("Combined save")};
    const std::filesystem::path database{
        media.filePath(QStringLiteral("journal.sqlite3")).toStdString()};
    std::optional<operations::MetadataApplyResult> observed;
    auto* dialog = new MetadataPropertiesDialog(
        1, [source](std::size_t) -> std::optional<MetadataPropertiesSource> { return source; }, {},
        [database] {
            return MetadataWritePlanApplier{
                [database](const metadata::MetadataWritePlan& plan,
                           const operations::MetadataApplyProgressCallback& progress,
                           const core::CancellationToken& cancellation)
                    -> core::Result<operations::MetadataApplyResult> {
                    auto journal = persistence::SqliteMetadataOperationJournal::open(database);
                    if (!journal) {
                        return std::unexpected(journal.error());
                    }
                    return operations::apply_metadata_write_plan(
                        plan,
                        [&journal](const metadata::MetadataWritePlanSource& item,
                                   const core::CancellationToken& token) {
                            return operations::commit_metadata_source(
                                item, *journal,
                                [](const operations::MetadataCommitResult&) -> core::Result<void> {
                                    return {};
                                },
                                token);
                        },
                        {}, {}, progress, cancellation);
                }};
        },
        [&observed](const operations::MetadataApplyResult& result) { observed = result; });
    dialog->setArtworkMutationServices([] { return ArtworkWritePlanApplier{}; }, {});
    dialog->show();
    QTableView* files = nullptr;
    QTRY_VERIFY((files = dialog->fileListView()) != nullptr);
    auto* grid = qobject_cast<MetadataGridModel*>(files->model());
    QVERIFY(grid != nullptr);
    const auto title = grid->ensureField(QStringLiteral("TITLE"));
    QVERIFY(title.has_value());
    const std::array items{std::size_t{0}};
    QVERIFY(grid->replaceFieldValues(items, title->field_index, {"One apply"}));
    auto* save_tags_box =
        dialog->findChild<QCheckBox*>(QStringLiteral("bench-preparation-save-tags"));
    QVERIFY(save_tags_box != nullptr);
    save_tags_box->setChecked(save_tags);
    auto* tabs = dialog->findChild<QTabWidget*>(QStringLiteral("bench-metadata-sections"));
    QVERIFY(tabs != nullptr);
    tabs->setCurrentIndex(1);
    auto* covers = dialog->findChild<QTableView*>(QStringLiteral("bench-metadata-artwork-items"));
    auto* remove = dialog->findChild<QPushButton*>(QStringLiteral("bench-metadata-artwork-remove"));
    auto* apply = dialog->findChild<QPushButton*>(QStringLiteral("bench-metadata-apply-changes"));
    QVERIFY(covers && remove && apply);
    QTRY_COMPARE(covers->model()->rowCount(), 1);
    covers->selectAll();
    QTRY_VERIFY(remove->isEnabled());
    remove->click();
    QVERIFY(!observed.has_value());
    QCOMPARE(metadata::read_local_artwork_inventory(raw)->items.size(), 1U);
    QTRY_VERIFY(apply->isEnabled());
    QPointer guard{dialog};
    auto* session = dialog->findChild<TaggerSession*>();
    QVERIFY(session != nullptr);
    QCOMPARE(session->requestClose(), TaggerSession::CloseAnswer::confirm_artwork);
    apply->click();
    if (save_tags) {
        QCOMPARE(session->requestClose(), TaggerSession::CloseAnswer::wait);
    }
    QTRY_VERIFY_WITH_TIMEOUT(observed.has_value(), 10000);
    QVERIFY2(observed->committed_source_count() == 1U,
             qPrintable(observed->sources.front().issue
                            ? QString::fromStdString(observed->sources.front().issue->message)
                            : QString{}));
    if (save_tags) {
        QTRY_VERIFY(guard.isNull() || !guard->isVisible());
    } else {
        QVERIFY(window_test::closeTaggerAfterWrite(guard));
    }
    const auto after = metadata::read_local_metadata(raw);
    const auto artwork = metadata::read_local_artwork_inventory(raw);
    QVERIFY(after && artwork);
    QVERIFY(artwork->items.empty());
    QCOMPARE(after->document.effective_values("title"),
             save_tags ? std::vector<std::string>{"One apply"}
                       : before->document.effective_values("title"));
    auto journal = persistence::SqliteMetadataOperationJournal::open(database);
    QVERIFY(journal.has_value());
    const auto backups = journal->load_backups();
    QVERIFY(backups.has_value());
    QCOMPARE(backups->size(), 1U);
}
// Closed while covers are being saved, the editor waits for the files to be
// safe -- and then closes by itself, not left open saying it is closing.
void BenchMainWindowTest::Artwork::closingWaitsForACoverThenCloses() {
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto path = media.filePath(QStringLiteral("01.flac"));
    // Tagged with release 33333333-…
    QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-flac.b64"), path));
    const auto encoded = QFile::encodeName(path);
    const std::string raw_path{encoded.constData(), static_cast<std::size_t>(encoded.size())};
    auto read = metadata::read_local_metadata(raw_path);
    QVERIFY(read.has_value());
    const MetadataPropertiesSource source{
        .source = metadata::StagedMetadataSource{.raw_path = raw_path,
                                                 .source_revision = read->source_revision,
                                                 .baseline = read->document},
        .track_label = QStringLiteral("01"),
    };
    QImage cover{16, 16, QImage::Format_ARGB32};
    cover.fill(Qt::darkCyan);
    QByteArray png;
    QBuffer buffer{&png};
    QVERIFY(buffer.open(QIODevice::WriteOnly));
    QVERIFY(cover.save(&buffer, "PNG"));
    buffer.close();
    const MusicBrainzLookupService service{
        .fetch =
            [png](const QString& url, std::function<void(core::Result<QByteArray>)> completion) {
                if (url.startsWith(QStringLiteral("https://coverartarchive.org/release/")) &&
                    url.endsWith(QStringLiteral("/7.png"))) {
                    completion(png);
                    return;
                }
                if (url.startsWith(QStringLiteral("https://coverartarchive.org/release/"))) {
                    completion(QByteArray{R"json({"images": [{"id": 7, "front": true,
                        "approved": true, "types": ["Front"], "image":
                        "https://coverartarchive.org/release/33333333-3333-3333-3333-333333333333/7.png"}]})json"});
                    return;
                }
                completion(std::unexpected(core::Error{.code = core::ErrorCode::invalid_argument,
                                                       .message = "unexpected url",
                                                       .context = {}}));
            },
        .fingerprint = {},
        .acoustid_lookup = {},
    };
    // The save is held until the test lets it go.
    auto released = std::make_shared<std::atomic_bool>(false);
    auto saving = std::make_shared<std::atomic_bool>(false);
    QPointer properties = new MetadataPropertiesDialog(
        1U,
        [source](const std::size_t index) -> std::optional<MetadataPropertiesSource> {
            return index == 0U ? std::optional{source} : std::nullopt;
        },
        {}, {}, {}, {}, {}, {}, {}, nullptr, {}, service);
    properties->setAttribute(Qt::WA_DeleteOnClose);
    properties->setArtworkMutationServices(
        ArtworkWritePlanApplierFactory{[released, saving] {
            return ArtworkWritePlanApplier{
                [released, saving](const metadata::ArtworkWritePlan&,
                                   const operations::MetadataApplyProgressCallback&,
                                   const core::CancellationToken&)
                    -> core::Result<operations::ArtworkApplyResult> {
                    *saving = true;
                    while (!*released) {
                        std::this_thread::sleep_for(std::chrono::milliseconds{10});
                    }
                    return operations::ArtworkApplyResult{};
                }};
        }},
        {});
    properties->show();
    QPushButton* fetch = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT((fetch = properties->findChild<QPushButton*>(
                                  QStringLiteral("bench-metadata-cover-fetch"))) != nullptr &&
                                 fetch->isEnabled(),
                             10'000);
    QTest::mouseClick(fetch, Qt::LeftButton);
    QVERIFY(chooseInCoverPicker(properties, QStringLiteral("Cover Art Archive"),
                                QStringLiteral("Front")));
    QPushButton* save = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT((save = properties->findChild<QPushButton*>(
                                  QStringLiteral("bench-metadata-artwork-save"))) != nullptr &&
                                 save->isEnabled(),
                             10'000);
    QTest::mouseClick(save, Qt::LeftButton);
    QTRY_VERIFY_WITH_TIMEOUT(saving->load(), 10'000);
    QVERIFY(!properties->close());
    QVERIFY(properties->isVisible());
    *released = true;
    QTRY_VERIFY_WITH_TIMEOUT(properties.isNull(), 10'000);
}

void BenchMainWindowTest::Artwork::applyIsBackOnceCoversAreFetched_data() {
    QTest::addColumn<QString>("field");
    QTest::addColumn<QString>("release");
    QTest::addColumn<QByteArray>("listing");
    QTest::addColumn<bool>("staged");
    // Discogs marks none of a release's images as its primary: the first.
    QTest::newRow("discogs without a primary")
        << QStringLiteral("DISCOGS_RELEASE_ID") << QStringLiteral("37918674")
        << QByteArray{R"json({"images": [{"type": "secondary",
               "uri": "https://i.discogs.com/a.png"}]})json"}
        << true;
    // Only a back: none taken, and that is an end to it as well.
    QTest::newRow("an archive with only a back")
        << QStringLiteral("MUSICBRAINZ_ALBUMID")
        << QStringLiteral("2f2ac1b7-1111-4f4f-8f8f-123456789abc")
        << QByteArray{R"json({"images": [{"id": 1, "front": false, "back": true, "approved": true,
               "types": ["Back"], "image":
               "https://coverartarchive.org/release/2f2ac1b7-1111-4f4f-8f8f-123456789abc/1.png"}]})json"}
        << false;
}

// Apply waits for the covers Identify fetches, and is back whatever came of it.
void BenchMainWindowTest::Artwork::applyIsBackOnceCoversAreFetched() {
    QFETCH(const QString, field);
    QFETCH(const QString, release);
    QFETCH(const QByteArray, listing);
    QFETCH(const bool, staged);
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto path = media.filePath(QStringLiteral("01.flac"));
    QVERIFY(materialize_audio_fixture(QStringLiteral("art-tone-flac.b64"), path));
    const auto raw_path = QFile::encodeName(path).toStdString();
    auto read = metadata::read_local_metadata(raw_path);
    QVERIFY(read.has_value());
    const MetadataPropertiesSource source{
        .source = metadata::StagedMetadataSource{.raw_path = raw_path,
                                                 .source_revision = read->source_revision,
                                                 .baseline = read->document},
        .track_label = QStringLiteral("01"),
    };
    QImage cover{16, 16, QImage::Format_ARGB32};
    cover.fill(Qt::darkCyan);
    QByteArray png;
    QBuffer buffer{&png};
    QVERIFY(buffer.open(QIODevice::WriteOnly));
    QVERIFY(cover.save(&buffer, "PNG"));
    const MusicBrainzLookupService service{
        .fetch =
            [png, listing, release](const QString& url,
                                    std::function<void(core::Result<QByteArray>)> completion) {
                if (url.endsWith(QStringLiteral(".png"))) {
                    completion(png);
                } else if (url.section(QLatin1Char('?'), 0, 0).endsWith(release) &&
                           !url.contains(QStringLiteral("url-rels"))) {
                    completion(listing);
                } else {
                    completion(std::unexpected(core::Error{.code = core::ErrorCode::not_found,
                                                           .message = "nothing there",
                                                           .context = {}}));
                }
            },
        .fingerprint = {},
        .acoustid_lookup = {},
    };
    const auto properties = std::make_unique<MetadataPropertiesDialog>(
        1U,
        [source](const std::size_t index) -> std::optional<MetadataPropertiesSource> {
            return index == 0U ? std::optional{source} : std::nullopt;
        },
        std::span<const std::string_view>{}, MetadataWritePlanApplierFactory{},
        MetadataApplyObserver{}, MetadataTransformationStore{}, OutputProfileStore{},
        FilePublicationPlanApplierFactory{}, FilePublicationApplyObserver{}, nullptr,
        MetadataDialogLayoutStore{}, service);
    properties->setArtworkMutationServices(
        ArtworkWritePlanApplierFactory{[] { return ArtworkWritePlanApplier{}; }}, {});
    properties->show();
    QTableView* fields = nullptr;
    QTRY_VERIFY((fields = properties->findChild<QTableView*>(
                     QStringLiteral("bench-metadata-fields"))) != nullptr);
    auto* aggregate = qobject_cast<MetadataAggregateModel*>(fields->model());
    const auto row = aggregate->ensureField(field);
    QVERIFY(row.has_value());
    QVERIFY(aggregate->setData(aggregate->index(*row, 2), release, Qt::EditRole));
    auto* session = properties->findChild<TaggerSession*>();
    auto* artwork = properties->findChild<ArtworkSession*>();
    QVERIFY(session != nullptr && artwork != nullptr);
    QTRY_VERIFY(session->canApply());
    QSignalSpy fetched{session, &TaggerSession::coversFetched};
    session->fetchCovers({{0U}});
    QVERIFY(!session->canApply());
    QTRY_COMPARE_WITH_TIMEOUT(fetched.count(), 1, 10'000);
    QCOMPARE(fetched.front().at(0).value<std::size_t>(), staged ? 1U : 0U);
    QVERIFY(session->canApply());
    QCOMPARE(artwork->hasPendingChanges(), staged);
    QVERIFY(std::ranges::all_of(artwork->pendingIntents(), [](const auto& intent) {
        return intent.kind != metadata::ArtworkWritePlanIntentKind::add ||
               intent.added_role == metadata::ArtworkRole::front;
    }));
}

// A cover fetched for a staged release is written by the engine holding the
// file, as Melody writes covers; the tags staged meanwhile survive it and are
// written after it, on the file's new revision.
void BenchMainWindowTest::Artwork::artworkFetchesCoverArtFromArchiveAndAddsFront() {
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto media_path = media.filePath(QStringLiteral("cover-fetch.flac"));
    QVERIFY(materialize_audio_fixture(QStringLiteral("art-tone-flac.b64"), media_path));
    const auto encoded = QFile::encodeName(media_path);
    const std::string raw_path{encoded.constData(), static_cast<std::size_t>(encoded.size())};
    auto read = metadata::read_local_metadata(raw_path);
    QVERIFY(read.has_value());
    const auto release_id = QStringLiteral("2f2ac1b7-1111-4f4f-8f8f-123456789abc");
    const MetadataPropertiesSource source{
        .source =
            metadata::StagedMetadataSource{
                .raw_path = raw_path,
                .source_revision = read->source_revision,
                .baseline = read->document,
            },
        .track_label = QStringLiteral("Cover fetch fixture"),
    };

    QImage cover{16, 16, QImage::Format_ARGB32};
    cover.fill(Qt::darkCyan);
    QByteArray png_bytes;
    QBuffer png_buffer{&png_bytes};
    QVERIFY(png_buffer.open(QIODevice::WriteOnly));
    QVERIFY(cover.save(&png_buffer, "PNG"));
    png_buffer.close();
    static constexpr auto listing_text = R"json({
      "images": [{"id": 42, "front": true, "approved": true, "types": ["Front"],
        "image":
          "http://coverartarchive.org/release/2f2ac1b7-1111-4f4f-8f8f-123456789abc/42.png"}]
    })json";
    const QByteArray listing_body{listing_text};
    int fetches = 0;
    const MusicBrainzLookupService service{
        .fetch =
            [&fetches, listing_body, png_bytes, release_id](
                const QString& url, std::function<void(core::Result<QByteArray>)> completion) {
                ++fetches;
                if (url == QStringLiteral("https://coverartarchive.org/release/") + release_id) {
                    completion(listing_body);
                    return;
                }
                // The listing carried an http URL; the fetch must be the
                // https upgrade.
                if (url == QStringLiteral("https://coverartarchive.org/release/"
                                          "2f2ac1b7-1111-4f4f-8f8f-123456789abc/42.png")) {
                    completion(png_bytes);
                    return;
                }
                completion(std::unexpected(core::Error{
                    .code = core::ErrorCode::invalid_argument,
                    .message = "unexpected url",
                    .context = {},
                }));
            },
        .fingerprint = {},
        .acoustid_lookup = {},
    };

    std::optional<operations::ArtworkApplyResult> observed;
    std::optional<operations::MetadataApplyResult> tags_observed;
    const auto work = std::make_shared<engine::RemoteFileWork>(
        protocol::Endpoint{.socket = QFile::encodeName(engine_.socket()).toStdString(),
                           .host = {},
                           .port = 0,
                           .token = {}});
    auto* properties = new MetadataPropertiesDialog(
        1U,
        [source](const std::size_t index) -> std::optional<MetadataPropertiesSource> {
            return index == 0U ? std::optional{source} : std::nullopt;
        },
        {}, MetadataWritePlanApplierFactory{[work] {
            return MetadataWritePlanApplier{
                [work](const metadata::MetadataWritePlan& plan,
                       const operations::MetadataApplyProgressCallback& progress,
                       const core::CancellationToken& cancellation) {
                    return work->apply(plan, progress, cancellation);
                }};
        }},
        [&tags_observed](const operations::MetadataApplyResult& result) { tags_observed = result; },
        {}, {}, {}, {}, nullptr, {}, service, engineFileWorkTools(work));
    properties->setArtworkMutationServices(
        ArtworkWritePlanApplierFactory{[work] {
            return ArtworkWritePlanApplier{
                [work](const metadata::ArtworkWritePlan& plan,
                       const operations::MetadataApplyProgressCallback& progress,
                       const core::CancellationToken& cancellation) {
                    return work->artwork_apply(plan, progress, cancellation);
                }};
        }},
        [&observed](const operations::ArtworkApplyResult& result) { observed = result; });
    properties->show();

    QTabWidget* sections = nullptr;
    QTRY_VERIFY((sections = properties->findChild<QTabWidget*>(
                     QStringLiteral("bench-metadata-sections"))) != nullptr);
    auto* files = properties->fileListView();
    QVERIFY(files != nullptr);
    auto* grid = qobject_cast<MetadataGridModel*>(files->model());
    QVERIFY(grid != nullptr);
    // Stage the same provider preview used by Identify, including a new
    // release ID. The cover must be fetchable before these tags are saved.
    const metadata::MetadataProposalSet proposals{
        .provider_name = "MusicBrainz",
        .provider_detail = "Matched release",
        .items = {{.item_index = 0U,
                   .fields = {{.canonical_field =
                                   metadata::canonicalize_field_name("MUSICBRAINZ_ALBUMID"),
                               .display_field = "MUSICBRAINZ_ALBUMID",
                               .values = {release_id.toStdString()},
                               .confidence = 1.0,
                               .rationale = "Matched release"},
                              {.canonical_field = "title",
                               .display_field = "TITLE",
                               .values = {"Identified title"},
                               .confidence = 1.0,
                               .rationale = "Matched track"}},
                   .artwork = {}}}};
    const auto proposal =
        metadata::metadata_proposal_preview(grid->selection(), grid->patches(), proposals, 0.5);
    QVERIFY(proposal.has_value());
    QVERIFY(grid->stageTransformation(*proposal, {QStringLiteral("MusicBrainz")}));
    const auto draft = grid->patches();
    files->selectAll();
    sections->setCurrentIndex(0);
    auto* items =
        properties->findChild<QTableView*>(QStringLiteral("bench-metadata-artwork-items"));
    auto* fetch = properties->findChild<QPushButton*>(QStringLiteral("bench-metadata-cover-fetch"));
    QVERIFY(items != nullptr && fetch != nullptr);
    QTRY_COMPARE_WITH_TIMEOUT(items->model()->rowCount(), 1, 5'000);

    QTRY_VERIFY(fetch->isEnabled());
    QTest::mouseClick(fetch, Qt::LeftButton);
    QVERIFY(chooseInCoverPicker(properties, QStringLiteral("Cover Art Archive"),
                                QStringLiteral("Front")));
    auto* save = properties->findChild<QPushButton*>(QStringLiteral("bench-metadata-artwork-save"));
    QVERIFY(save != nullptr);
    QTRY_VERIFY(save->isEnabled());
    QVERIFY(!observed.has_value());
    QTest::mouseClick(save, Qt::LeftButton);
    QTRY_VERIFY_WITH_TIMEOUT(observed.has_value(), 10'000);
    const auto apply_issue = observed->sources.front().issue
                                 ? QString::fromStdString(observed->sources.front().issue->message)
                                 : QStringLiteral("no per-source issue");
    QVERIFY2(observed->committed_source_count() == 1U, qPrintable(apply_issue));
    QCOMPARE(fetches, 2);
    QTRY_COMPARE_WITH_TIMEOUT(items->model()->rowCount(), 2, 5'000);
    const auto inventory = metadata::read_local_artwork_inventory(raw_path);
    QVERIFY(inventory.has_value());
    QCOMPARE(inventory->items.size(), 2U);
    const auto added = std::ranges::find_if(inventory->items, [](const auto& item) {
        return item.role == metadata::ArtworkRole::front;
    });
    QVERIFY(added != inventory->items.end());
    // The archive's PNG written as Melody writes covers.
    QCOMPARE(added->mime_type, std::string{"image/jpeg"});
    QCOMPARE(added->provenance, metadata::ArtworkProvenance::embedded);
    // The staged tags survive the cover's save, on the file's new revision.
    QCOMPARE(grid->selection().source(0).source_revision,
             std::optional{observed->sources.front().commit->published_revision});
    QVERIFY(std::ranges::equal(grid->patches().ordered(), draft.ordered()));

    auto* apply =
        properties->findChild<QPushButton*>(QStringLiteral("bench-metadata-apply-changes"));
    QVERIFY(apply != nullptr);
    QTRY_VERIFY(apply->isEnabled());
    QPointer guard{properties};
    QTest::mouseClick(apply, Qt::LeftButton);
    QTRY_VERIFY_WITH_TIMEOUT(tags_observed.has_value(), 5'000);
    QCOMPARE(tags_observed->committed_source_count(), 1U);
    QVERIFY(window_test::closeTaggerAfterWrite(guard));
    const auto tagged = metadata::read_local_metadata(raw_path);
    QVERIFY(tagged.has_value());
    QCOMPARE(tagged->document.effective_values("title"),
             (std::vector<std::string>{"Identified title"}));
    QCOMPARE(tagged->document.effective_values("MUSICBRAINZ_ALBUMID"),
             (std::vector<std::string>{release_id.toStdString()}));
    const auto tagged_artwork = metadata::read_local_artwork_inventory(raw_path);
    QVERIFY(tagged_artwork.has_value());
    QCOMPARE(tagged_artwork->items.size(), inventory->items.size());
    for (std::size_t index = 0U; index < inventory->items.size(); ++index) {
        QCOMPARE(tagged_artwork->items[index].content_fingerprint,
                 inventory->items[index].content_fingerprint);
    }
}

// A release of 99 tracks -- a CD with short silent ones -- is
// not too many files for its covers, the cover every file carries is one row,
// and a file that cannot hold a cover is skipped instead of blocking the rest.
void BenchMainWindowTest::Artwork::artworkOfAWholeReleaseIsOneRowAndSkipsFilesWithoutCovers() {
    QTemporaryDir media;
    QVERIFY(media.isValid());
    constexpr std::size_t flac_count = 99U;
    std::vector<MetadataArtworkScopeSource> scope;
    const auto add_source = [&scope](const QString& path) {
        const auto encoded = QFile::encodeName(path);
        const std::string raw_path{encoded.constData(), static_cast<std::size_t>(encoded.size())};
        const auto revision = core::observe_local_source_revision(raw_path);
        QVERIFY(revision.has_value());
        const auto index = scope.size();
        scope.push_back(MetadataArtworkScopeSource{
            .raw_path = raw_path,
            .captured_revision = *revision,
            .label = QFileInfo{path}.fileName(),
            .occurrence_indexes = {index},
            .occurrence_count = 1U,
            .captured_revision_consistent = true,
        });
    };
    for (std::size_t index = 0U; index < flac_count; ++index) {
        const auto path =
            media.filePath(QStringLiteral("%1.flac").arg(index + 1U, 2, 10, QLatin1Char('0')));
        QVERIFY(materialize_audio_fixture(QStringLiteral("art-tone-flac.b64"), path));
        add_source(path);
    }
    const auto wav_path = media.filePath(QStringLiteral("silence.wav"));
    QVERIFY(materialize_audio_fixture(QStringLiteral("rf64-tone-wav.b64"), wav_path));
    add_source(wav_path);
    const auto wav_raw = scope.back().raw_path;
    QTemporaryDir images;
    QVERIFY(images.isValid());
    const auto cover_path = images.filePath(QStringLiteral("front.jpg"));
    QVERIFY(materialize_audio_fixture(QStringLiteral("external-blue-jpeg.b64"), cover_path));

    ArtworkSession session;
    session.setMutationServices([] { return ArtworkWritePlanApplier{}; }, {});
    session.setScope(std::move(scope));
    session.setActive(true);
    QTRY_VERIFY_WITH_TIMEOUT(session.status().contains(QStringLiteral("across 100 files")), 20'000);

    // The fixture's one embedded picture, the same in all 99 files.
    QCOMPARE(session.items()->rowCount(), 1);
    QCOMPARE(session.issues()->rowCount(), 1);
    QVERIFY(session.frontEditable());

    session.stageFrontCover(cover_path);
    const auto intents = session.pendingIntents();
    QCOMPARE(intents.size(), flac_count);
    QVERIFY(std::ranges::all_of(intents, [&wav_raw](const auto& intent) {
        return intent.kind == metadata::ArtworkWritePlanIntentKind::add &&
               intent.raw_media_path != wav_raw;
    }));

    // Selecting the row reaches the picture in every file that holds it.
    session.discardPendingChanges();
    session.itemSelection()->select(session.items()->index(0, 0),
                                    QItemSelectionModel::Select | QItemSelectionModel::Rows);
    session.removeSelected();
    QCOMPARE(session.pendingIntents().size(), flac_count);
}

// Removing every embedded cover, with the image beside the file selected too,
// removes those -- by the engine holding the file -- and leaves the image
// beside it where it is.
void BenchMainWindowTest::Artwork::removingEmbeddedCoversKeepsTheOneBesideTheFiles() {
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto media_path = media.filePath(QStringLiteral("artwork-remove.flac"));
    const auto cover_path = media.filePath(QStringLiteral("cover.jpg"));
    QVERIFY(materialize_audio_fixture(QStringLiteral("art-tone-flac.b64"), media_path));
    QVERIFY(materialize_audio_fixture(QStringLiteral("external-blue-jpeg.b64"), cover_path));
    const auto encoded = QFile::encodeName(media_path);
    const std::string raw_path{encoded.constData(), static_cast<std::size_t>(encoded.size())};
    const auto initial = metadata::read_local_artwork_inventory(raw_path);
    QVERIFY(initial.has_value());
    // A second embedded picture of the same role.
    const metadata::ArtworkWritePlanIntent duplicate_role{
        .occurrence_index = 0,
        .raw_media_path = raw_path,
        .expected_media_revision = initial->media_revision,
        .target_ordinal = 0,
        .expected_target_fingerprint = {},
        .kind = metadata::ArtworkWritePlanIntentKind::add,
        .replacement_raw_path = QFile::encodeName(cover_path).toStdString(),
        .added_role = initial->items.front().role,
        .added_description = {},
        .replacement_donor = std::nullopt};
    const auto seed_plan = metadata::revalidate_artwork_write_plan({duplicate_role});
    QVERIFY(seed_plan && seed_plan->ready());
    auto seed_journal = persistence::SqliteMetadataOperationJournal::open(
        std::filesystem::path{media.filePath(QStringLiteral("seed.sqlite3")).toStdString()});
    QVERIFY(seed_journal.has_value());
    QVERIFY(operations::commit_artwork_source(
                seed_plan->sources.front(), *seed_journal,
                [](const operations::MetadataCommitResult&) -> core::Result<void> { return {}; })
                .has_value());
    const auto read = metadata::read_local_metadata(raw_path);
    QVERIFY(read.has_value());
    const MetadataPropertiesSource source{
        .source =
            metadata::StagedMetadataSource{
                .raw_path = raw_path,
                .source_revision = read->source_revision,
                .baseline = read->document,
            },
        .track_label = QStringLiteral("Artwork remove fixture"),
    };
    std::optional<operations::ArtworkApplyResult> observed;
    const auto work = std::make_shared<engine::RemoteFileWork>(
        protocol::Endpoint{.socket = QFile::encodeName(engine_.socket()).toStdString(),
                           .host = {},
                           .port = 0,
                           .token = {}});
    auto* properties = new MetadataPropertiesDialog(
        1U,
        [source](const std::size_t index) -> std::optional<MetadataPropertiesSource> {
            return index == 0U ? std::optional{source} : std::nullopt;
        },
        {}, {}, {}, {}, {}, {}, {}, nullptr, {}, {}, engineFileWorkTools(work));
    properties->setArtworkMutationServices(
        ArtworkWritePlanApplierFactory{[work] {
            return ArtworkWritePlanApplier{
                [work](const metadata::ArtworkWritePlan& plan,
                       const operations::MetadataApplyProgressCallback& progress,
                       const core::CancellationToken& cancellation) {
                    return work->artwork_apply(plan, progress, cancellation);
                }};
        }},
        [&observed](const operations::ArtworkApplyResult& result) { observed = result; });
    properties->show();

    QTabWidget* sections = nullptr;
    QTRY_VERIFY((sections = properties->findChild<QTabWidget*>(
                     QStringLiteral("bench-metadata-sections"))) != nullptr);
    sections->setCurrentIndex(1);
    auto* items =
        properties->findChild<QTableView*>(QStringLiteral("bench-metadata-artwork-items"));
    auto* remove =
        properties->findChild<QPushButton*>(QStringLiteral("bench-metadata-artwork-remove"));
    auto* save = properties->findChild<QPushButton*>(QStringLiteral("bench-metadata-artwork-save"));
    QVERIFY(items && remove && save);
    QTRY_COMPARE_WITH_TIMEOUT(items->model()->rowCount(), 3, 5'000);
    items->selectAll(); // Including an external image must not block embedded removal.
    QTRY_VERIFY(remove->isEnabled());
    QTest::mouseClick(remove, Qt::LeftButton);
    // Staged until Save artwork.
    QCOMPARE(metadata::read_local_artwork_inventory(raw_path)->items.size(), 3U);
    QTRY_VERIFY(save->isEnabled());
    QTest::mouseClick(save, Qt::LeftButton);
    QTRY_VERIFY_WITH_TIMEOUT(observed.has_value(), 10'000);
    const auto apply_issue = observed->sources.front().issue
                                 ? QString::fromStdString(observed->sources.front().issue->message)
                                 : QStringLiteral("no per-source issue");
    QVERIFY2(observed->committed_source_count() == 1U, qPrintable(apply_issue));
    const auto inventory = metadata::read_local_artwork_inventory(raw_path);
    QVERIFY(inventory.has_value());
    QCOMPARE(inventory->items.size(), 1U);
    QCOMPARE(inventory->items.front().provenance, metadata::ArtworkProvenance::external);
    QVERIFY(QFile::exists(cover_path));

    QPointer guard{properties};
    properties->close();
    QTRY_VERIFY(guard.isNull());
}

} // namespace trackknife::bench

MELODY_QTEST_SHARDED_MAIN(trackknife::bench::BenchMainWindowTest::Artwork)

#include "window_artwork_test.moc"
