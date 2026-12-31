// SPDX-License-Identifier: GPL-3.0-only

// The window test: MusicBrainz: identifying, matching and fingerprints.

#include "window_test.hpp"

#include "bench/file_scope_view.hpp"
#include "trackknife/core/engine_state.hpp"
#include "uicommon/library_tree_view.hpp"
#include "workspace/artwork_session.hpp"

#include <QPainter>
#include <QStandardItemModel>

#include <tuple>

namespace trackknife::bench {

class BenchMainWindowTest::MusicBrainz final : public window_test::Fixture {
    Q_OBJECT

  private slots:
    void musicBrainzMatchingHandlesUnequalCounts_data();
    void musicBrainzMatchingHandlesUnequalCounts();
    void aSecondAlbumTakesTheDiscTheFirstLeft();
    void musicBrainzIdentifyStagesChosenVersion_data();
    void musicBrainzIdentifyStagesChosenVersion();
    void musicBrainzIdentifyStepsThroughAlbums();
    void albumsAreIdentifiedAsOne();
    void discogsIsAskedLast();
    void musicBrainzFingerprintScanRanksAndStages();
    void musicBrainzStagesFromCachedSearchMetadata();
    void discogsStagesOverItsOwnTags();
    void identifyFetchesTheCoversOfTheAlbumsApplied();
    void aReleaseIsChosenForACdsTracks();
};

void BenchMainWindowTest::MusicBrainz::musicBrainzMatchingHandlesUnequalCounts_data() {
    QTest::addColumn<int>("file_count");
    QTest::newRow("missing-file") << 1;
    QTest::newRow("extra-file") << 3;
}

void BenchMainWindowTest::MusicBrainz::musicBrainzMatchingHandlesUnequalCounts() {
    QFETCH(int, file_count);
    musicbrainz::Release release{};
    release.id = "2f2ac1b7-1111-4f4f-8f8f-123456789abc";
    release.title = "Two discs";
    for (std::size_t disc = 1; disc <= 2; ++disc) {
        musicbrainz::ReleaseMedium medium{};
        medium.position = disc;
        medium.track_count = 1;
        musicbrainz::ReleaseTrack track{};
        track.position = 1;
        track.title = "Disc " + std::to_string(disc);
        medium.tracks.push_back(track);
        release.media.push_back(medium);
    }
    std::vector<musicbrainz::LocalTrackDescriptor> local(static_cast<std::size_t>(file_count));
    std::vector<QString> paths;
    std::vector<std::size_t> indexes;
    for (int index = 0; index < file_count; ++index) {
        paths.push_back(QStringLiteral("/music/file-%1.flac").arg(index));
        indexes.push_back(static_cast<std::size_t>(index + 10));
    }
    std::optional<metadata::MetadataProposalSet> accepted;
    std::unique_ptr<QWidget> widget{createMusicBrainzTrackMatchWidget(
        release, local, paths, indexes,
        [&accepted](metadata::MetadataProposalSet proposal) { accepted = std::move(proposal); },
        [] {}, nullptr)};
    widget->show();
    auto* board = widget->findChild<QListWidget*>(QStringLiteral("bench-musicbrainz-match-board"));
    auto* up = widget->findChild<QPushButton*>(QStringLiteral("bench-musicbrainz-match-up"));
    auto* down = widget->findChild<QPushButton*>(QStringLiteral("bench-musicbrainz-match-down"));
    auto* stage = widget->findChild<QPushButton*>(QStringLiteral("bench-musicbrainz-match-stage"));
    QVERIFY(board && up && down && stage);
    QTRY_COMPARE(matchRowCount(board), std::max(file_count, 2));
    QCOMPARE(matchTrack(matchRow(board, 0)), QStringLiteral("1.1 · Disc 1"));
    QCOMPARE(matchTrack(matchRow(board, 1)), QStringLiteral("2.1 · Disc 2"));
    if (file_count == 1) {
        QVERIFY(matchRow(board, 1)->text().isEmpty());
        board->setCurrentItem(matchRow(board, 0));
        down->click();
        QVERIFY(matchRow(board, 0)->text().isEmpty());
    } else {
        QVERIFY(matchTrack(matchRow(board, 2)).contains(QStringLiteral("No tags")));
        // The file on no track, put on the second track; the one
        // there goes back to the unmatched files.
        matchClickOnto(board, 2, 1);
        QTRY_COMPARE(matchRow(board, 1)->text(), QStringLiteral("file-2.flac"));
        QCOMPARE(matchRow(board, 2)->text(), QStringLiteral("file-1.flac"));
        QCOMPARE(matchRow(board, 2)->listWidget(), matchLoose(board));
    }
    QCOMPARE(matchTrack(matchRow(board, 1)), QStringLiteral("2.1 · Disc 2"));
    QVERIFY(!accepted);
    stage->click();
    QVERIFY(accepted.has_value());
    QCOMPARE(accepted->items.size(), static_cast<std::size_t>(std::min(file_count, 2)));
    QCOMPARE(accepted->items.back().item_index, file_count == 1 ? 10U : 12U);
}

namespace {

// Two discs of the same two titles: a set whose second disc repeats the
// first, recorded again.
musicbrainz::Release repeatingDiscs() {
    musicbrainz::Release release{};
    release.id = "3f3ac1b7-1111-4f4f-8f8f-123456789abc";
    release.title = "Again";
    for (std::size_t disc = 1; disc <= 2; ++disc) {
        musicbrainz::ReleaseMedium medium{};
        medium.position = disc;
        medium.format = "CD";
        medium.track_count = 2;
        for (std::size_t number = 1; number <= 2; ++number) {
            musicbrainz::ReleaseTrack track{};
            track.position = number;
            track.title = number == 1 ? "One" : "Two";
            track.length_ms = disc == 1 ? 180'000 : 200'000;
            medium.tracks.push_back(track);
        }
        release.media.push_back(medium);
    }
    return release;
}

std::vector<musicbrainz::LocalTrackDescriptor> twoFiles(const std::int64_t length_ms) {
    std::vector<musicbrainz::LocalTrackDescriptor> files(2U);
    files[0].title = "One";
    files[1].title = "Two";
    for (auto& file : files) {
        file.duration_ms = length_ms;
    }
    return files;
}

} // namespace

// One Identify, two albums of the same release -- its discs
// repeating each other, the files split by their tags -- the second pairs
// with the disc the first left.
void BenchMainWindowTest::MusicBrainz::aSecondAlbumTakesTheDiscTheFirstLeft() {
    TrackMatchSession first{repeatingDiscs(),
                            twoFiles(180'000),
                            {QStringLiteral("/a/1.flac"), QStringLiteral("/a/2.flac")},
                            {0U, 1U}};
    QTRY_VERIFY(first.ready());
    QCOMPARE(first.rows()[0].file, QStringLiteral("1.flac"));
    QCOMPARE(first.rows()[1].file, QStringLiteral("2.flac"));
    TrackMatchSession second{repeatingDiscs(),
                             twoFiles(200'000),
                             {QStringLiteral("/b/1.flac"), QStringLiteral("/b/2.flac")},
                             {2U, 3U}};
    second.avoid(first.pairedTracks());
    QTRY_VERIFY(second.ready());
    QVERIFY(second.rows()[0].gap);
    QVERIFY(second.rows()[1].gap);
    QCOMPARE(second.rows()[2].file, QStringLiteral("1.flac"));
    QCOMPARE(second.rows()[3].file, QStringLiteral("2.flac"));
    QCOMPARE(second.rows()[2].disc, 2U);
    QVERIFY(!second.rows()[2].doubtful);
}

void BenchMainWindowTest::MusicBrainz::musicBrainzIdentifyStagesChosenVersion_data() {
    QTest::addColumn<bool>("untagged");
    QTest::newRow("tagged") << false;
    QTest::newRow("untagged-manual-mapping") << true;
}

void BenchMainWindowTest::MusicBrainz::musicBrainzIdentifyStagesChosenVersion() {
    QFETCH(bool, untagged);
    // Its covers are another test's.
    QSettings{}.setValue(QStringLiteral("identify/fetch-covers"), false);
    const auto field = [](std::string name, std::vector<std::string> values) {
        return metadata::MetadataField{
            .canonical_name = metadata::canonicalize_field_name(name),
            .native_name = std::move(name),
            .values = std::move(values),
            .qualifier = {},
            .provenance = metadata::FieldProvenance::embedded,
        };
    };
    const auto make_source = [&field, untagged](const QString& label, const QString& title,
                                                const QString& track_number) {
        return MetadataPropertiesSource{
            .source =
                metadata::StagedMetadataSource{
                    .raw_path = "/music/" + label.toStdString() + ".flac",
                    .source_revision = std::nullopt,
                    .baseline =
                        metadata::MetadataDocument{
                            .fields = untagged ? std::vector<metadata::MetadataField>{}
                                               : std::vector{field("ALBUM", {"Alpha"}),
                                                             field("ARTIST", {"Band"}),
                                                             field("TITLE", {title.toStdString()}),
                                                             field("TRACKNUMBER",
                                                                   {track_number.toStdString()})},
                            .unsupported_native_objects = {},
                        },
                },
            .track_label = label,
        };
    };
    const std::vector sources{
        make_source(untagged ? QStringLiteral("10-second") : QStringLiteral("one"),
                    QStringLiteral("One"), QStringLiteral("1")),
        make_source(untagged ? QStringLiteral("2-first") : QStringLiteral("two"),
                    QStringLiteral("Two"), QStringLiteral("2"))};

    static constexpr auto search_body = R"json({
      "count": 1,
      "releases": [{
        "id": "11111111-2222-3333-4444-555555555555",
        "score": 100, "title": "Alpha", "status": "Official",
        "date": "1999-09-09", "country": "DE", "track-count": 2,
        "artist-credit": [{"name": "Band",
          "artist": {"id": "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee", "name": "Band"}}],
        "release-group": {"id": "99999999-8888-7777-6666-555555555555"},
        "media": [{"format": "CD", "track-count": 2}]
      }]
    })json";
    static constexpr auto lookup_body = R"json({
      "id": "11111111-2222-3333-4444-555555555555",
      "title": "Alpha", "status": "Official", "date": "1999-09-09", "country": "DE",
      "release-group": {"id": "99999999-8888-7777-6666-555555555555"},
      "artist-credit": [{"name": "Band",
        "artist": {"id": "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee", "name": "Band"}}],
      "media": [{"position": 1, "format": "CD", "track-count": 2, "tracks": [
        {"id": "aaaa1111-0000-0000-0000-000000000001", "position": 1, "number": "1",
         "title": "One", "length": 61000,
         "recording": {"id": "bbbb1111-0000-0000-0000-000000000001", "title": "One"}},
        {"id": "aaaa1111-0000-0000-0000-000000000002", "position": 2, "number": "2",
         "title": "Two", "length": 59000,
         "recording": {"id": "bbbb1111-0000-0000-0000-000000000002", "title": "Two"}}
      ]}]
    })json";
    const MusicBrainzLookupService service{
        .fetch =
            [](const QString& url, std::function<void(core::Result<QByteArray>)> completion) {
                if (url.contains(QStringLiteral("?query="))) {
                    completion(QByteArray{search_body});
                    return;
                }
                if (url.contains(QStringLiteral("11111111-2222-3333-4444-555555555555?inc="))) {
                    completion(QByteArray{lookup_body});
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

    auto* properties = new MetadataPropertiesDialog(
        sources.size(),
        [sources](const std::size_t index) -> std::optional<MetadataPropertiesSource> {
            return index < sources.size() ? std::optional{sources[index]} : std::nullopt;
        },
        {}, {}, {}, {}, {}, {}, {}, nullptr, {}, service);
    properties->show();

    QTableView* files = nullptr;
    QTRY_VERIFY((files = properties->fileListView()) != nullptr);
    auto* grid_model = qobject_cast<MetadataGridModel*>(files->model());
    auto* identify = properties->findChild<QPushButton*>(QStringLiteral("bench-metadata-identify"));
    QVERIFY(grid_model != nullptr && identify != nullptr);
    files->selectAll();
    QTRY_VERIFY(identify->isEnabled());
    QTest::mouseClick(identify, Qt::LeftButton);

    QWidget* dialog = nullptr;
    QTRY_VERIFY((dialog = properties->findChild<QWidget*>(
                     QStringLiteral("bench-musicbrainz-identify"))) != nullptr);
    QVERIFY(!dialog->isWindow());
    auto* artist =
        dialog->findChild<QLineEdit*>(QStringLiteral("bench-musicbrainz-identify-artist"));
    auto* album =
        dialog->findChild<QLineEdit*>(QStringLiteral("bench-musicbrainz-identify-release"));
    auto* search =
        dialog->findChild<QPushButton*>(QStringLiteral("bench-musicbrainz-identify-search"));
    auto* results =
        dialog->findChild<QTreeWidget*>(QStringLiteral("bench-musicbrainz-identify-results"));
    auto* use = dialog->findChild<QPushButton*>(QStringLiteral("bench-musicbrainz-identify-apply"));
    QVERIFY(artist && album && search && results && use);
    artist->setText(QStringLiteral("Band"));
    album->setText(QStringLiteral("Alpha"));

    QTest::mouseClick(search, Qt::LeftButton);
    QTRY_COMPARE(results->topLevelItemCount(), 1);
    // The version chosen is previewed beneath it: its pairing, to change
    // there; Apply stages it.
    QTRY_VERIFY(dialog->findChild<QListWidget*>(QStringLiteral("bench-musicbrainz-match-board")) !=
                nullptr);
    if (untagged) {
        auto* board =
            dialog->findChild<QListWidget*>(QStringLiteral("bench-musicbrainz-match-board"));
        auto* sort =
            dialog->findChild<QPushButton*>(QStringLiteral("bench-musicbrainz-match-sort"));
        QVERIFY(board && sort);
        QTRY_COMPARE(matchRowCount(board), 2);
        // Sorted by file name: the second file onto the first track.
        sort->click();
        QVERIFY(matchRow(board, 0)->text().endsWith(QStringLiteral("2-first.flac")));
    }
    QTRY_VERIFY(use->isEnabled());
    QTest::mouseClick(use, Qt::LeftButton);

    // The chosen version stages as one ordinary colored draft transaction.
    QTRY_VERIFY(properties->findChild<QWidget*>(QStringLiteral("bench-musicbrainz-identify")) ==
                nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(grid_model->patches().patch_count() > 0U, 5'000);
    if (untagged) {
        const auto title = grid_model->fieldColumn(QStringLiteral("Title"));
        QVERIFY(title);
        QCOMPARE(grid_model->index(0, *title).data(metadata_cell_values_role).toStringList(),
                 QStringList{QStringLiteral("Two")});
        QCOMPARE(grid_model->index(1, *title).data(metadata_cell_values_role).toStringList(),
                 QStringList{QStringLiteral("One")});
    }
    const auto album_id_column = grid_model->fieldColumn(QStringLiteral("MUSICBRAINZ_ALBUMID"));
    QVERIFY(album_id_column.has_value());
    const auto date_column = grid_model->fieldColumn(QStringLiteral("Date"));
    QVERIFY(date_column.has_value());
    for (int row = 0; row < grid_model->rowCount(); ++row) {
        QCOMPARE(
            grid_model->index(row, *album_id_column).data(metadata_cell_values_role).toStringList(),
            QStringList{QStringLiteral("11111111-2222-3333-4444-555555555555")});
        QCOMPARE(
            grid_model->index(row, *date_column).data(metadata_cell_values_role).toStringList(),
            QStringList{QStringLiteral("1999-09-09")});
    }
    delete properties;
}

// Several albums chosen are identified one at a time; Apply stages every
// album chosen, each its own release's tags for its own files.
void BenchMainWindowTest::MusicBrainz::musicBrainzIdentifyStepsThroughAlbums() {
    const auto field = [](std::string name, std::vector<std::string> values) {
        return metadata::MetadataField{
            .canonical_name = metadata::canonicalize_field_name(name),
            .native_name = std::move(name),
            .values = std::move(values),
            .qualifier = {},
            .provenance = metadata::FieldProvenance::embedded,
        };
    };
    const auto make_source = [&field](const std::string& album, const std::string& title,
                                      const std::string& track, const std::string& release) {
        std::vector fields{field("ALBUM", {album}), field("ARTIST", {"Band"}),
                           field("TITLE", {title}), field("TRACKNUMBER", {track})};
        if (!release.empty()) {
            fields.push_back(field("MUSICBRAINZ_ALBUMID", {release}));
        }
        return MetadataPropertiesSource{
            .source =
                metadata::StagedMetadataSource{
                    .raw_path = "/music/" + album + "/" + track + ".flac",
                    .source_revision = std::nullopt,
                    .baseline = metadata::MetadataDocument{.fields = std::move(fields),
                                                           .unsupported_native_objects = {}},
                },
            .track_label = QString::fromStdString(title),
        };
    };
    const std::string alpha_id = "11111111-2222-3333-4444-555555555555";
    const std::vector sources{
        make_source("Alpha", "One", "1", alpha_id), make_source("Alpha", "Two", "2", alpha_id),
        make_source("Beta", "Three", "1", {}), make_source("Beta", "Four", "2", {})};
    const auto release_body = [](const char* id, const char* title, const char* group,
                                 const char* first, const char* second) {
        return QStringLiteral(R"json({
          "id": "%1", "title": "%2", "status": "Official", "date": "1999-09-09",
          "country": "DE", "release-group": {"id": "%3"},
          "artist-credit": [{"name": "Band",
            "artist": {"id": "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee", "name": "Band"}}],
          "media": [{"position": 1, "format": "CD", "track-count": 2, "tracks": [
            {"id": "aaaa1111-0000-0000-0000-000000000001", "position": 1, "number": "1",
             "title": "%4", "length": 61000,
             "recording": {"id": "bbbb1111-0000-0000-0000-000000000001", "title": "%4"}},
            {"id": "aaaa1111-0000-0000-0000-000000000002", "position": 2, "number": "2",
             "title": "%5", "length": 59000,
             "recording": {"id": "bbbb1111-0000-0000-0000-000000000002", "title": "%5"}}
          ]}]
        })json")
            .arg(QLatin1String{id}, QLatin1String{title}, QLatin1String{group},
                 QLatin1String{first}, QLatin1String{second})
            .toUtf8();
    };
    static constexpr auto beta_search = R"json({
      "count": 1,
      "releases": [{
        "id": "44444444-2222-3333-4444-555555555555",
        "score": 100, "title": "Beta", "status": "Official", "track-count": 2,
        "artist-credit": [{"name": "Band",
          "artist": {"id": "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee", "name": "Band"}}],
        "release-group": {"id": "88888888-8888-7777-6666-555555555555"},
        "media": [{"format": "CD", "track-count": 2}]
      }]
    })json";
    QStringList asked;
    const MusicBrainzLookupService service{
        .fetch =
            [&asked, &release_body](const QString& url,
                                    std::function<void(core::Result<QByteArray>)> completion) {
                const auto plain = QUrl::fromPercentEncoding(url.toUtf8());
                if (plain.contains(QStringLiteral("?query="))) {
                    asked << QStringLiteral("search");
                    completion(plain.contains(QStringLiteral("Beta")) ? QByteArray{beta_search}
                                                                      : QByteArray{});
                    return;
                }
                if (plain.contains(QStringLiteral("release?release-group="))) {
                    asked << QStringLiteral("versions");
                    completion(QByteArray{R"json({"release-count": 0, "releases": []})json"});
                    return;
                }
                if (plain.contains(QStringLiteral("11111111-2222-3333-4444-555555555555?inc="))) {
                    asked << QStringLiteral("alpha");
                    completion(release_body("11111111-2222-3333-4444-555555555555", "Alpha",
                                            "99999999-8888-7777-6666-555555555555", "One", "Two"));
                    return;
                }
                if (plain.contains(QStringLiteral("44444444-2222-3333-4444-555555555555?inc="))) {
                    asked << QStringLiteral("beta");
                    completion(release_body("44444444-2222-3333-4444-555555555555", "Beta",
                                            "88888888-8888-7777-6666-555555555555", "Three",
                                            "Four"));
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

    auto* properties = new MetadataPropertiesDialog(
        sources.size(),
        [sources](const std::size_t index) -> std::optional<MetadataPropertiesSource> {
            return index < sources.size() ? std::optional{sources[index]} : std::nullopt;
        },
        {}, {}, {}, {}, {}, {}, {}, nullptr, {}, service);
    properties->show();
    QTableView* files = nullptr;
    QTRY_VERIFY((files = properties->fileListView()) != nullptr);
    auto* grid_model = qobject_cast<MetadataGridModel*>(files->model());
    auto* identify = properties->findChild<QPushButton*>(QStringLiteral("bench-metadata-identify"));
    QVERIFY(grid_model != nullptr && identify != nullptr);
    files->selectAll();
    QTRY_VERIFY(identify->isEnabled());
    QTest::mouseClick(identify, Qt::LeftButton);
    QWidget* dialog = nullptr;
    QTRY_VERIFY((dialog = properties->findChild<QWidget*>(
                     QStringLiteral("bench-musicbrainz-identify"))) != nullptr);
    QVERIFY(!dialog->isWindow());
    QPointer<QWidget> open = dialog;

    auto* apply =
        dialog->findChild<QPushButton*>(QStringLiteral("bench-musicbrainz-identify-apply"));
    auto* next = dialog->findChild<QPushButton*>(QStringLiteral("bench-musicbrainz-identify-next"));
    QVERIFY(apply != nullptr && next != nullptr);
    // The first album's version chosen, then the second's.
    QTRY_COMPARE(apply->text(), QStringLiteral("Apply 1 album"));
    next->click();
    QTRY_COMPARE(apply->text(), QStringLiteral("Apply 2 albums"));
    QCOMPARE(grid_model->patches().patch_count(), 0U);

    // Applied: both staged, and done.
    apply->click();
    QTRY_VERIFY(open.isNull());
    QCOMPARE(asked.count(QStringLiteral("search")), 1);
    const auto title = grid_model->fieldColumn(QStringLiteral("Album"));
    const auto release = grid_model->fieldColumn(QStringLiteral("MUSICBRAINZ_ALBUMID"));
    QVERIFY(title.has_value() && release.has_value());
    QTRY_COMPARE(grid_model->index(3, *release).data(metadata_cell_values_role).toStringList(),
                 QStringList{QStringLiteral("44444444-2222-3333-4444-555555555555")});
    QCOMPARE(grid_model->index(0, *release).data(metadata_cell_values_role).toStringList(),
             QStringList{QString::fromStdString(alpha_id)});
    QCOMPARE(grid_model->index(2, *title).data(metadata_cell_values_role).toStringList(),
             QStringList{QStringLiteral("Beta")});
    delete properties;
}

// The CDs of a box, each an album by its tags and each disc 1 of itself:
// joined, split and joined again, they are one release, each on its own disc.
void BenchMainWindowTest::MusicBrainz::albumsAreIdentifiedAsOne() {
    QSettings{}.setValue(QStringLiteral("identify/fetch-covers"), false);
    const auto make_source = [](const std::string& album, const std::string& title,
                                const std::string& number) {
        std::vector<metadata::MetadataField> fields;
        for (const auto& [name, value] :
             std::vector<std::pair<std::string, std::string>>{{"ALBUM", album},
                                                              {"ARTIST", "Band"},
                                                              {"TITLE", title},
                                                              {"TRACKNUMBER", number},
                                                              {"DISCNUMBER", "1"}}) {
            fields.push_back(metadata::MetadataField{
                .canonical_name = metadata::canonicalize_field_name(name),
                .native_name = name,
                .values = {value},
                .qualifier = {},
                .provenance = metadata::FieldProvenance::embedded,
            });
        }
        return MetadataPropertiesSource{
            .source =
                metadata::StagedMetadataSource{
                    .raw_path = "/music/The Box/" + album + "/" + number + ".flac",
                    .source_revision = std::nullopt,
                    .baseline = metadata::MetadataDocument{.fields = std::move(fields),
                                                           .unsupported_native_objects = {}},
                },
            .track_label = QString::fromStdString(title),
        };
    };
    // The second disc first.
    const std::vector sources{make_source("Late", "Three", "1"), make_source("Late", "Four", "2"),
                              make_source("Early", "One", "1"), make_source("Early", "Two", "2")};
    static constexpr auto box_search = R"json({
      "count": 1,
      "releases": [{
        "id": "11111111-2222-3333-4444-555555555555",
        "score": 100, "title": "The Box", "status": "Official", "track-count": 4,
        "artist-credit": [{"name": "Band",
          "artist": {"id": "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee", "name": "Band"}}],
        "release-group": {"id": "99999999-8888-7777-6666-555555555555"},
        "media": [{"format": "CD", "track-count": 2}, {"format": "CD", "track-count": 2}]
      }]
    })json";
    static constexpr auto box = R"json({
      "id": "11111111-2222-3333-4444-555555555555", "title": "The Box", "status": "Official",
      "release-group": {"id": "99999999-8888-7777-6666-555555555555"},
      "artist-credit": [{"name": "Band",
        "artist": {"id": "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee", "name": "Band"}}],
      "media": [
        {"position": 1, "format": "CD", "track-count": 2, "tracks": [
          {"id": "aaaa1111-0000-0000-0000-000000000001", "position": 1, "number": "1",
           "title": "One", "recording": {"id": "bbbb1111-0000-0000-0000-000000000001"}},
          {"id": "aaaa1111-0000-0000-0000-000000000002", "position": 2, "number": "2",
           "title": "Two", "recording": {"id": "bbbb1111-0000-0000-0000-000000000002"}}]},
        {"position": 2, "format": "CD", "track-count": 2, "tracks": [
          {"id": "aaaa1111-0000-0000-0000-000000000003", "position": 1, "number": "1",
           "title": "Three", "recording": {"id": "bbbb1111-0000-0000-0000-000000000003"}},
          {"id": "aaaa1111-0000-0000-0000-000000000004", "position": 2, "number": "2",
           "title": "Four", "recording": {"id": "bbbb1111-0000-0000-0000-000000000004"}}]}]
    })json";
    // Only the box is found: neither CD is a release by its own name.
    const MusicBrainzLookupService service{
        .fetch =
            [](const QString& url, std::function<void(core::Result<QByteArray>)> completion) {
                const auto plain = QUrl::fromPercentEncoding(url.toUtf8());
                if (plain.contains(QStringLiteral("?query="))) {
                    completion(plain.contains(QStringLiteral("The Box"))
                                   ? QByteArray{box_search}
                                   : QByteArray{R"json({"count": 0, "releases": []})json"});
                } else if (plain.contains(QStringLiteral("release?release-group="))) {
                    completion(QByteArray{R"json({"release-count": 0, "releases": []})json"});
                } else {
                    completion(QByteArray{box});
                }
            },
        .fingerprint = {},
        .acoustid_lookup = {},
    };
    auto* properties = new MetadataPropertiesDialog(
        sources.size(),
        [sources](const std::size_t index) -> std::optional<MetadataPropertiesSource> {
            return index < sources.size() ? std::optional{sources[index]} : std::nullopt;
        },
        {}, {}, {}, {}, {}, {}, {}, nullptr, {}, service);
    properties->show();
    QTableView* files = nullptr;
    QTRY_VERIFY((files = properties->fileListView()) != nullptr);
    auto* grid_model = qobject_cast<MetadataGridModel*>(files->model());
    auto* identify = properties->findChild<QPushButton*>(QStringLiteral("bench-metadata-identify"));
    QVERIFY(grid_model != nullptr && identify != nullptr);
    files->selectAll();
    QTRY_VERIFY(identify->isEnabled());
    identify->click();
    QWidget* view = nullptr;
    QTRY_VERIFY((view = properties->findChild<QWidget*>(
                     QStringLiteral("bench-musicbrainz-identify"))) != nullptr);
    QPointer<QWidget> open = view;
    auto* albums =
        view->findChild<QTreeWidget*>(QStringLiteral("bench-musicbrainz-identify-albums"));
    auto* join = view->findChild<QPushButton*>(QStringLiteral("bench-musicbrainz-identify-join"));
    auto* apply = view->findChild<QPushButton*>(QStringLiteral("bench-musicbrainz-identify-apply"));
    QVERIFY(albums != nullptr && join != nullptr && apply != nullptr);
    QCOMPARE(albums->topLevelItemCount(), 2);
    // Of all of them, until some are chosen.
    QCOMPARE(join->text(), QStringLiteral("Identify all as one album"));
    QVERIFY(join->isEnabled());

    // The mouse chooses the second as well as the first.
    const auto click = [albums](const int row, const Qt::KeyboardModifiers modifiers) {
        QTest::mouseClick(albums->viewport(), Qt::LeftButton, modifiers,
                          albums->visualItemRect(albums->topLevelItem(row)).center());
    };
    click(0, Qt::NoModifier);
    click(1, Qt::ControlModifier);
    releaseHeldModifiers(albums);
    QCOMPARE(albums->selectedItems().size(), 2);
    QVERIFY(join->isEnabled());
    join->click();
    QCOMPARE(albums->topLevelItemCount(), 1);
    QVERIFY(join->isEnabled());
    join->click();
    QCOMPARE(albums->topLevelItemCount(), 2);
    click(0, Qt::NoModifier);
    QTest::keySequence(albums, QKeySequence::SelectAll);
    releaseHeldModifiers(albums);
    QCOMPARE(albums->selectedItems().size(), 2);
    join->click();
    QCOMPARE(albums->topLevelItemCount(), 1);

    QTRY_VERIFY(apply->isEnabled());
    apply->click();
    QTRY_VERIFY(open.isNull());
    const auto release = grid_model->fieldColumn(QStringLiteral("MUSICBRAINZ_ALBUMID"));
    const auto disc = grid_model->fieldColumn(QStringLiteral("DISCNUMBER"));
    QVERIFY(release.has_value() && disc.has_value());
    const auto discs = QStringList{QStringLiteral("2"), QStringLiteral("2"), QStringLiteral("1"),
                                   QStringLiteral("1")};
    for (int row = 0; row < 4; ++row) {
        QCOMPARE(grid_model->index(row, *release).data(metadata_cell_values_role).toStringList(),
                 QStringList{QStringLiteral("11111111-2222-3333-4444-555555555555")});
        QCOMPARE(grid_model->index(row, *disc).data(metadata_cell_values_role).toStringList(),
                 QStringList{discs[row]});
    }
    delete properties;
}

// Three albums MusicBrainz does not have: it is asked for all of them before
// Discogs is, whose answer nothing waits for -- joining them neither. Joined,
// they go by the folder they share; what Discogs says of a search gone by is
// not listed.
void BenchMainWindowTest::MusicBrainz::discogsIsAskedLast() {
    TaggerSession tagger{0U, {}, {}, {}};
    std::vector<TaggerSession::Identify> albums;
    for (const auto* name : {"One", "Two", "Three"}) {
        TaggerSession::Identify album;
        album.artist = QStringLiteral("%1's Band").arg(QLatin1String(name));
        album.release = QLatin1String(name);
        album.local_paths = {
            QStringLiteral("/music/Band - The Box - 2015/%1/1.flac").arg(album.release)};
        album.items = {albums.size()};
        album.descriptors.resize(1U);
        albums.push_back(std::move(album));
    }
    static constexpr auto none = R"json({"count": 0, "releases": []})json";
    static constexpr auto box = R"json({"count": 1, "releases": [{
        "id": "11111111-2222-3333-4444-555555555555", "score": 100, "title": "The Box",
        "track-count": 3}]})json";
    static constexpr auto on_discogs = R"json({"results": [{"id": 7, "type": "release",
        "title": "Band - The Box", "format": ["CD"]}]})json";
    QStringList asked;
    std::vector<std::function<void(core::Result<QByteArray>)>> discogs;
    const MusicBrainzLookupService service{
        .fetch =
            [&](const QString& url, std::function<void(core::Result<QByteArray>)> completion) {
                const auto plain = QUrl::fromPercentEncoding(url.toUtf8());
                if (plain.contains(QStringLiteral("api.discogs.com"))) {
                    asked << QStringLiteral("discogs");
                    discogs.push_back(std::move(completion));
                    return;
                }
                asked << QStringLiteral("musicbrainz");
                completion(QByteArray{
                    plain.contains(QStringLiteral("artist:\"Band\" AND release:\"The Box\""))
                        ? box
                        : none});
            },
        .fingerprint = {},
        .acoustid_lookup = {},
        .discogs = true,
    };
    MultiIdentifySession session{tagger, service, albums};
    session.setCurrent(0U);
    QCOMPARE(asked.count(QStringLiteral("musicbrainz")), 3);
    QCOMPARE(asked.count(QStringLiteral("discogs")), 1);
    QVERIFY(session.album(0U)->canSearch());
    QVERIFY(session.canJoin({0U, 1U, 2U}));

    session.join({0U, 1U, 2U});
    QCOMPARE(session.count(), 1U);
    session.setCurrent(0U);
    auto* joined = session.album(0U);
    QCOMPARE(joined->initialArtist(), QStringLiteral("Band"));
    QCOMPARE(joined->initialRelease(), QStringLiteral("The Box"));
    QCOMPARE(joined->candidates().size(), 1U);
    QCOMPARE(joined->suggested(), 0);

    // Searched again while Discogs has not answered: that answer is dropped.
    QCOMPARE(discogs.size(), 2U);
    joined->search(QStringLiteral("Band"), QStringLiteral("Elsewhere"));
    QCOMPARE(discogs.size(), 3U);
    discogs[1](QByteArray{on_discogs});
    QVERIFY(joined->candidates().empty());
    discogs[2](QByteArray{on_discogs});
    QCOMPARE(joined->candidates().size(), 1U);
    QVERIFY(!joined->discogsToCome());
}

void BenchMainWindowTest::MusicBrainz::musicBrainzFingerprintScanRanksAndStages() {
    const auto field = [](std::string name, std::vector<std::string> values) {
        return metadata::MetadataField{
            .canonical_name = metadata::canonicalize_field_name(name),
            .native_name = std::move(name),
            .values = std::move(values),
            .qualifier = {},
            .provenance = metadata::FieldProvenance::embedded,
        };
    };
    // Only titles and track numbers — the fingerprint path must work with
    // no album, artist, or MusicBrainz tags at all.
    const auto make_source = [&field](const QString& label, const QString& title,
                                      const QString& track_number) {
        return MetadataPropertiesSource{
            .source =
                metadata::StagedMetadataSource{
                    .raw_path = "/music/" + label.toStdString() + ".flac",
                    .source_revision = std::nullopt,
                    .baseline =
                        metadata::MetadataDocument{
                            .fields = {field("TITLE", {title.toStdString()}),
                                       field("TRACKNUMBER", {track_number.toStdString()})},
                            .unsupported_native_objects = {},
                        },
                },
            .track_label = label,
        };
    };
    const std::vector sources{
        make_source(QStringLiteral("one"), QStringLiteral("One"), QStringLiteral("1")),
        make_source(QStringLiteral("two"), QStringLiteral("Two"), QStringLiteral("2"))};

    static constexpr auto lookup_body = R"json({
      "id": "11111111-2222-3333-4444-555555555555",
      "title": "Alpha", "status": "Official", "date": "1999-09-09", "country": "DE",
      "release-group": {"id": "99999999-8888-7777-6666-555555555555"},
      "artist-credit": [{"name": "Band",
        "artist": {"id": "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee", "name": "Band"}}],
      "media": [{"position": 1, "format": "CD", "track-count": 2, "tracks": [
        {"id": "aaaa1111-0000-0000-0000-000000000001", "position": 1, "number": "1",
         "title": "One", "length": 61000,
         "recording": {"id": "bbbb1111-0000-0000-0000-000000000001", "title": "One"}},
        {"id": "aaaa1111-0000-0000-0000-000000000002", "position": 2, "number": "2",
         "title": "Two", "length": 59000,
         "recording": {"id": "bbbb1111-0000-0000-0000-000000000002", "title": "Two"}}
      ]}]
    })json";
    static constexpr auto acoustid_one = R"json({
      "status": "ok",
      "results": [{"id": "x", "score": 0.98, "recordings": [
        {"id": "bbbb1111-0000-0000-0000-000000000001",
         "releases": [{"id": "11111111-2222-3333-4444-555555555555"}]}]}]
    })json";
    static constexpr auto acoustid_two = R"json({
      "status": "ok",
      "results": [{"id": "y", "score": 0.97, "recordings": [
        {"id": "bbbb1111-0000-0000-0000-000000000002",
         "releases": [{"id": "11111111-2222-3333-4444-555555555555"},
                      {"id": "22222222-2222-3333-4444-555555555555"}]}]}]
    })json";
    int fingerprints = 0;
    int lookups = 0;
    const MusicBrainzLookupService service{
        .fetch =
            [](const QString& url, std::function<void(core::Result<QByteArray>)> completion) {
                if (url.contains(QStringLiteral("11111111-2222-3333-4444-555555555555?inc="))) {
                    completion(QByteArray{lookup_body});
                    return;
                }
                completion(std::unexpected(core::Error{
                    .code = core::ErrorCode::not_found,
                    .message = "no such release",
                    .context = {},
                }));
            },
        .fingerprint =
            [&fingerprints](const QString& file_path,
                            std::function<void(core::Result<AcoustIdFingerprint>)> completion) {
                ++fingerprints;
                completion(AcoustIdFingerprint{
                    .duration_seconds = file_path.contains(QStringLiteral("one")) ? 61U : 59U,
                    .fingerprint = QStringLiteral("AQAD-fake-") + file_path,
                });
            },
        .acoustid_lookup =
            [&lookups](const AcoustIdFingerprint& fingerprint,
                       std::function<void(core::Result<QByteArray>)> completion) {
                ++lookups;
                completion(QByteArray{fingerprint.fingerprint.contains(QStringLiteral("one"))
                                          ? acoustid_one
                                          : acoustid_two});
            },
    };

    auto* properties = new MetadataPropertiesDialog(
        sources.size(),
        [sources](const std::size_t index) -> std::optional<MetadataPropertiesSource> {
            return index < sources.size() ? std::optional{sources[index]} : std::nullopt;
        },
        {}, {}, {}, {}, {}, {}, {}, nullptr, {}, service);
    properties->show();

    QTableView* files = nullptr;
    QTRY_VERIFY((files = properties->fileListView()) != nullptr);
    auto* grid_model = qobject_cast<MetadataGridModel*>(files->model());
    auto* identify = properties->findChild<QPushButton*>(QStringLiteral("bench-metadata-identify"));
    QVERIFY(grid_model != nullptr);
    QVERIFY(identify != nullptr);
    files->selectAll();
    QTRY_VERIFY(identify->isEnabled());
    QTest::mouseClick(identify, Qt::LeftButton);

    QWidget* dialog = nullptr;
    QTRY_VERIFY((dialog = properties->findChild<QWidget*>(
                     QStringLiteral("bench-musicbrainz-identify"))) != nullptr);
    QVERIFY(!dialog->isWindow());
    auto* scan = dialog->findChild<QPushButton*>(QStringLiteral("bench-musicbrainz-identify-scan"));
    auto* results =
        dialog->findChild<QTreeWidget*>(QStringLiteral("bench-musicbrainz-identify-results"));
    auto* use = dialog->findChild<QPushButton*>(QStringLiteral("bench-musicbrainz-identify-apply"));
    QVERIFY(scan != nullptr && scan->isEnabled());
    QVERIFY(results != nullptr);
    QVERIFY(use != nullptr);
    QTest::mouseClick(scan, Qt::LeftButton);

    // Both files fingerprinted and looked up; the release both matched
    // ranks first with its coverage shown, and the unloadable second
    // candidate drops out instead of blocking.
    QTRY_COMPARE(results->topLevelItemCount(), 1);
    QCOMPARE(fingerprints, 2);
    QCOMPARE(lookups, 2);

    QTRY_VERIFY(use->isEnabled());
    QTest::mouseClick(use, Qt::LeftButton);
    QTRY_VERIFY(properties->findChild<QWidget*>(QStringLiteral("bench-musicbrainz-identify")) ==
                nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(grid_model->patches().patch_count() > 0U, 5'000);
    const auto album_column = grid_model->fieldColumn(QStringLiteral("Album"));
    QVERIFY(album_column.has_value());
    QCOMPARE(grid_model->index(0, *album_column).data(metadata_cell_values_role).toStringList(),
             QStringList{QStringLiteral("Alpha")});
    delete properties;
}

void BenchMainWindowTest::MusicBrainz::musicBrainzStagesFromCachedSearchMetadata() {
    QTemporaryDir media;
    const auto path = media.filePath(QStringLiteral("cached-release.flac"));
    QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-flac.b64"), path));
    auto native = metadata::read_local_metadata(QFile::encodeName(path).toStdString());
    QVERIFY(native && native->document.first_effective_value("musicbrainzworkid"));
    auto cached = native->document;
    for (auto& field : cached.fields) {
        // The library index retains canonical names, not native tag spellings.
        field.native_name = field.canonical_name;
        field.provenance = metadata::FieldProvenance::cached_snapshot;
    }
    metadata::StagedMetadataSource source{.raw_path = QFile::encodeName(path).toStdString(),
                                          .source_revision = {},
                                          .baseline = cached,
                                          .needs_metadata_capture = true};
    const metadata::MetadataProposalSet proposals{
        .provider_name = "MusicBrainz",
        .provider_detail = "Matched release",
        .items = {{.item_index = 0,
                   .fields = {{.canonical_field = "musicbrainzworkid",
                               .display_field = "MUSICBRAINZ_WORKID",
                               .values = {"11111111-2222-3333-4444-555555555555"},
                               .confidence = 1.0,
                               .rationale = "Matched recording"}},
                   .artwork = {}}}};
    // Staged once the file itself is read, not refused as changed since the
    // cached tags.
    MetadataPropertiesDialog properties{
        1,
        [source](std::size_t) -> std::optional<MetadataPropertiesSource> {
            return MetadataPropertiesSource{.source = source,
                                            .track_label = QStringLiteral("Cached")};
        },
        {},
        {},
        {}};
    properties.show();
    MetadataGridModel* grid = nullptr;
    QTRY_VERIFY((grid = properties.findChild<MetadataGridModel*>()) != nullptr);
    // Shown on the cached tags first, then on the file's own.
    QTRY_VERIFY(grid->selection().source(0).source_revision);
    const auto preview =
        metadata::metadata_proposal_preview(grid->selection(), grid->patches(), proposals, 0.5);
    QVERIFY(preview);
    QVERIFY(grid->stageTransformation(*preview, {QStringLiteral("MusicBrainz")}));
    QCOMPARE(grid->patches().patch_count(), 1U);
    QVERIFY(grid->undo());
    QCOMPARE(grid->patches().patch_count(), 0U);
}

// Files tagged from Discogs before are identified there again: their
// DISCOGS_RELEASE_ID is replaced, the draft not refused as changed.
void BenchMainWindowTest::MusicBrainz::discogsStagesOverItsOwnTags() {
    auto selection = metadata::StagedMetadataSelection::create(
        {{.raw_path = "/music/1.flac",
          .source_revision = {},
          .baseline = {.fields = {{.canonical_name = "discogs_release_id",
                                   .native_name = "DISCOGS_RELEASE_ID",
                                   .values = {"1"},
                                   .qualifier = {}}},
                       .unsupported_native_objects = {}}}});
    QVERIFY(selection);
    MetadataGridModel grid{std::move(*selection), {QStringLiteral("One")}};
    const auto fields = grid.selection().field_count();
    const metadata::MetadataProposalSet proposals{
        .provider_name = "Discogs",
        .provider_detail = {},
        .items = {{.item_index = 0,
                   .fields = {{.canonical_field = "discogsreleaseid",
                               .display_field = "DISCOGS_RELEASE_ID",
                               .values = {"2"},
                               .confidence = 1.0,
                               .rationale = {}}},
                   .artwork = {}}}};
    const auto preview =
        metadata::metadata_proposal_preview(grid.selection(), grid.patches(), proposals, 0.5);
    QVERIFY(preview);
    QVERIFY(grid.previewStillApplies(*preview));
    QVERIFY(grid.stageTransformation(*preview, {QStringLiteral("Discogs")}));
    QCOMPARE(grid.patches().patch_count(), 1U);
    // The file's own field, no second one beside it.
    QCOMPARE(grid.selection().field_count(), fields);
}

// With Fetch covers ticked, each album Identify applies has its
// release's front cover from the Cover Art Archive staged, as Fetch cover…
// stages one chosen: each album's for its own files.
void BenchMainWindowTest::MusicBrainz::identifyFetchesTheCoversOfTheAlbumsApplied() {
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto alpha_id = QStringLiteral("11111111-2222-3333-4444-555555555555");
    const auto beta_id = QStringLiteral("44444444-2222-3333-4444-555555555555");
    const auto field = [](std::string name, std::vector<std::string> values) {
        return metadata::MetadataField{
            .canonical_name = metadata::canonicalize_field_name(name),
            .native_name = std::move(name),
            .values = std::move(values),
            .qualifier = {},
            .provenance = metadata::FieldProvenance::embedded,
        };
    };
    std::vector<MetadataPropertiesSource> sources;
    for (const auto& [album, release] : {std::pair{std::string{"Alpha"}, alpha_id.toStdString()},
                                         std::pair{std::string{"Beta"}, std::string{}}}) {
        QVERIFY(QDir{media.path()}.mkpath(QString::fromStdString(album)));
        const auto path = media.filePath(QString::fromStdString(album + "/01.flac"));
        QVERIFY(materialize_audio_fixture(QStringLiteral("art-tone-flac.b64"), path));
        const auto encoded = QFile::encodeName(path);
        const std::string raw_path{encoded.constData(), static_cast<std::size_t>(encoded.size())};
        auto read = metadata::read_local_metadata(raw_path);
        QVERIFY(read.has_value());
        auto document = read->document;
        std::erase_if(document.fields, [](const metadata::MetadataField& each) {
            return each.canonical_name == "ALBUM" || each.canonical_name == "ARTIST" ||
                   each.canonical_name == "ALBUMARTIST" || each.canonical_name == "TITLE" ||
                   each.canonical_name == "TRACKNUMBER" ||
                   each.canonical_name == "MUSICBRAINZ_ALBUMID";
        });
        document.fields.push_back(field("ALBUM", {album}));
        document.fields.push_back(field("ARTIST", {"Band"}));
        document.fields.push_back(field("TITLE", {"One"}));
        document.fields.push_back(field("TRACKNUMBER", {"1"}));
        if (!release.empty()) {
            document.fields.push_back(field("MUSICBRAINZ_ALBUMID", {release}));
        }
        sources.push_back(MetadataPropertiesSource{
            .source = metadata::StagedMetadataSource{.raw_path = raw_path,
                                                     .source_revision = read->source_revision,
                                                     .baseline = std::move(document)},
            .track_label = QString::fromStdString(album),
        });
    }
    QImage cover{16, 16, QImage::Format_ARGB32};
    cover.fill(Qt::darkCyan);
    QByteArray png;
    QBuffer buffer{&png};
    QVERIFY(buffer.open(QIODevice::WriteOnly));
    QVERIFY(cover.save(&buffer, "PNG"));
    buffer.close();
    const auto release_body = [](const QString& id, const char* title, const char* group) {
        return QStringLiteral(R"json({
          "id": "%1", "title": "%2", "status": "Official", "date": "1999-09-09",
          "country": "DE", "release-group": {"id": "%3"},
          "artist-credit": [{"name": "Band",
            "artist": {"id": "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee", "name": "Band"}}],
          "media": [{"position": 1, "format": "CD", "track-count": 1, "tracks": [
            {"id": "aaaa1111-0000-0000-0000-000000000001", "position": 1, "number": "1",
             "title": "One",
             "recording": {"id": "bbbb1111-0000-0000-0000-000000000001", "title": "One"}}
          ]}]
        })json")
            .arg(id, QLatin1String{title}, QLatin1String{group})
            .toUtf8();
    };
    // Beta has nothing in the archive; its links name a Bandcamp
    // album page, whose cover is fetched instead. Alpha's release
    // has nothing either, and no Bandcamp page; another release of its album
    // has a cover, which the archive gives for the release group.
    const auto listing = [] { return QByteArray{R"json({"images": []})json"}; };
    const auto alpha_group = QStringLiteral("99999999-8888-7777-6666-555555555555");
    const auto other_release = QStringLiteral("77777777-2222-3333-4444-555555555555");
    QStringList covers_asked;
    QStringList bandcamp_asked;
    QStringList groups_asked;
    const MusicBrainzLookupService service{
        .fetch =
            [&](const QString& url, std::function<void(core::Result<QByteArray>)> completion) {
                const auto plain = QUrl::fromPercentEncoding(url.toUtf8());
                if (plain.contains(QStringLiteral("?query="))) {
                    completion(QStringLiteral(R"json({"count": 1, "releases": [{
                        "id": "%1", "score": 100, "title": "Beta", "status": "Official",
                        "track-count": 1,
                        "artist-credit": [{"name": "Band", "artist": {
                          "id": "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee", "name": "Band"}}],
                        "release-group": {"id": "88888888-8888-7777-6666-555555555555"},
                        "media": [{"format": "CD", "track-count": 1}]}]})json")
                                   .arg(beta_id)
                                   .toUtf8());
                    return;
                }
                if (plain.contains(QStringLiteral("release?release-group="))) {
                    completion(QByteArray{R"json({"release-count": 0, "releases": []})json"});
                    return;
                }
                if (plain.contains(beta_id + QStringLiteral("?inc=url-rels"))) {
                    completion(QByteArray{R"json({"id": "x", "relations": [
                        {"type": "purchase for download",
                         "url": {"resource": "http://band.bandcamp.com/album/beta"}}],
                        "release-group": {"id": "88888888-8888-7777-6666-555555555555"}})json"});
                    return;
                }
                if (plain.contains(alpha_id + QStringLiteral("?inc=url-rels"))) {
                    completion(QStringLiteral(R"json({"id": "%1", "relations": [],
                        "release-group": {"id": "%2"}})json")
                                   .arg(alpha_id, alpha_group)
                                   .toUtf8());
                    return;
                }
                if (plain.startsWith(
                        QStringLiteral("https://coverartarchive.org/release-group/"))) {
                    groups_asked << plain.section(QLatin1Char('/'), -1);
                    completion(QStringLiteral(R"json({"images": [{"id": 9, "front": true,
                        "approved": true, "types": ["Front"],
                        "image": "http://coverartarchive.org/release/%1/9.png"}],
                        "release": "https://musicbrainz.org/release/%1"})json")
                                   .arg(other_release)
                                   .toUtf8());
                    return;
                }
                if (plain == QStringLiteral("https://coverartarchive.org/release/") +
                                 other_release + QStringLiteral("/9.png")) {
                    completion(png);
                    return;
                }
                if (plain == QStringLiteral("https://band.bandcamp.com/album/beta")) {
                    bandcamp_asked << plain;
                    completion(
                        QByteArray{R"(<html><head><meta property="og:image" )"
                                   R"(content="https://f4.bcbits.com/img/a0123456789_5.jpg">)"
                                   R"(</head></html>)"});
                    return;
                }
                if (plain == QStringLiteral("https://f4.bcbits.com/img/a0123456789_10.jpg")) {
                    bandcamp_asked << plain;
                    completion(png);
                    return;
                }
                for (const auto& [id, title, group] :
                     {std::tuple{alpha_id, "Alpha", "99999999-8888-7777-6666-555555555555"},
                      std::tuple{beta_id, "Beta", "88888888-8888-7777-6666-555555555555"}}) {
                    if (plain.contains(id + QStringLiteral("?inc="))) {
                        completion(release_body(id, title, group));
                        return;
                    }
                    if (plain == QStringLiteral("https://coverartarchive.org/release/") + id) {
                        covers_asked << title;
                        completion(listing());
                        return;
                    }
                }
                completion(std::unexpected(core::Error{.code = core::ErrorCode::invalid_argument,
                                                       .message = "unexpected url",
                                                       .context = {}}));
            },
        .fingerprint = {},
        .acoustid_lookup = {},
    };
    const auto database_path =
        std::filesystem::path{media.filePath(QStringLiteral("cover.sqlite3")).toStdString()};
    auto* properties = new MetadataPropertiesDialog(
        sources.size(),
        [sources](const std::size_t index) -> std::optional<MetadataPropertiesSource> {
            return index < sources.size() ? std::optional{sources[index]} : std::nullopt;
        },
        {}, {}, {}, {}, {}, {}, {}, nullptr, {}, service);
    properties->setArtworkMutationServices(
        ArtworkWritePlanApplierFactory{[database_path] {
            return ArtworkWritePlanApplier{
                [database_path](const metadata::ArtworkWritePlan& plan,
                                const operations::MetadataApplyProgressCallback& progress,
                                const core::CancellationToken& cancellation)
                    -> core::Result<operations::ArtworkApplyResult> {
                    auto opened = persistence::SqliteMetadataOperationJournal::open(database_path);
                    if (!opened) {
                        return std::unexpected(std::move(opened.error()));
                    }
                    auto journal = std::move(*opened);
                    return operations::apply_artwork_write_plan(
                        plan,
                        [&journal](const metadata::ArtworkWritePlanSource& source_plan,
                                   const core::CancellationToken& source_cancellation) {
                            return operations::commit_artwork_source(
                                source_plan, journal,
                                [](const operations::MetadataCommitResult&) -> core::Result<void> {
                                    return {};
                                },
                                source_cancellation);
                        },
                        progress, cancellation, operations::MetadataApplyOptions{});
                }};
        }},
        {});
    properties->show();
    QTableView* files = nullptr;
    QTRY_VERIFY((files = properties->fileListView()) != nullptr);
    auto* grid = qobject_cast<MetadataGridModel*>(files->model());
    auto* identify = properties->findChild<QPushButton*>(QStringLiteral("bench-metadata-identify"));
    QVERIFY(grid != nullptr && identify != nullptr);
    files->selectAll();
    QTRY_VERIFY_WITH_TIMEOUT(identify->isEnabled(), 10'000);
    QTest::mouseClick(identify, Qt::LeftButton);
    QWidget* dialog = nullptr;
    QTRY_VERIFY((dialog = properties->findChild<QWidget*>(
                     QStringLiteral("bench-musicbrainz-identify"))) != nullptr);
    QVERIFY(!dialog->isWindow());
    QPointer<QWidget> open = dialog;
    auto* fetch =
        dialog->findChild<QCheckBox*>(QStringLiteral("bench-musicbrainz-identify-fetch-covers"));
    auto* apply =
        dialog->findChild<QPushButton*>(QStringLiteral("bench-musicbrainz-identify-apply"));
    auto* next = dialog->findChild<QPushButton*>(QStringLiteral("bench-musicbrainz-identify-next"));
    QVERIFY(fetch != nullptr && apply != nullptr && next != nullptr);
    QVERIFY(fetch->isChecked());
    auto* tagger = properties->findChild<TaggerSession*>();
    QVERIFY(tagger != nullptr);
    bool saw_fetch = false;
    connect(tagger, &TaggerSession::changed, properties, [tagger, &saw_fetch] {
        if (tagger->fetchingCovers()) {
            saw_fetch = true;
            QVERIFY(!tagger->canApply());
        }
    });
    // Both albums seen, each previewed.
    QTRY_COMPARE_WITH_TIMEOUT(apply->text(), QStringLiteral("Apply 1 album"), 10'000);
    next->click();
    QTRY_COMPARE_WITH_TIMEOUT(apply->text(), QStringLiteral("Apply 2 albums"), 10'000);
    apply->click();
    QTRY_VERIFY_WITH_TIMEOUT(open.isNull(), 10'000);
    // Their covers, each staged for its own album's file.
    auto* artwork = properties->findChild<ArtworkSession*>();
    QVERIFY(artwork != nullptr);
    const auto covered = [artwork] {
        std::set<std::string> paths;
        for (const auto& intent : artwork->pendingIntents()) {
            if (intent.kind == metadata::ArtworkWritePlanIntentKind::add &&
                intent.added_role == metadata::ArtworkRole::front) {
                paths.insert(intent.raw_media_path);
            }
        }
        return paths;
    };
    QTRY_COMPARE_WITH_TIMEOUT(covered().size(), std::size_t{2U}, 20'000);
    QVERIFY(saw_fetch);
    QTRY_VERIFY(tagger->canApply());
    QVERIFY(covered().contains(sources[0].source.raw_path));
    QVERIFY(covered().contains(sources[1].source.raw_path));
    QCOMPARE(covers_asked.size(), 2);
    // Alpha's from another release of its album -- asked only for Alpha:
    // Beta's own Bandcamp page came first.
    QCOMPARE(groups_asked, QStringList{alpha_group});
    // Beta's from Bandcamp, at 1200 pixels.
    QCOMPARE(bandcamp_asked,
             (QStringList{QStringLiteral("https://band.bandcamp.com/album/beta"),
                          QStringLiteral("https://f4.bcbits.com/img/a0123456789_10.jpg")}));
    delete properties;
}

// Identify for tracks that are no files yet -- a CD's, for a plugin: the
// release named looked up, the tracks paired with it, and Choose giving the
// release and the disc of it they are on: here its second.
void BenchMainWindowTest::MusicBrainz::aReleaseIsChosenForACdsTracks() {
    static constexpr auto release_body = R"json({
      "id": "11111111-2222-3333-4444-555555555555", "title": "Set", "status": "Official",
      "date": "2008", "country": "XW",
      "artist-credit": [{"name": "Band",
        "artist": {"id": "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee", "name": "Band"}}],
      "media": [
        {"position": 1, "format": "Digital Media", "track-count": 2, "tracks": [
          {"id": "aaaa1111-0000-0000-0000-000000000001", "position": 1, "number": "1",
           "title": "One", "length": 300000,
           "recording": {"id": "bbbb1111-0000-0000-0000-000000000001", "title": "One"}},
          {"id": "aaaa1111-0000-0000-0000-000000000002", "position": 2, "number": "2",
           "title": "Two", "length": 280000,
           "recording": {"id": "bbbb1111-0000-0000-0000-000000000002", "title": "Two"}}]},
        {"position": 2, "format": "Digital Media", "track-count": 2, "tracks": [
          {"id": "aaaa1111-0000-0000-0000-000000000003", "position": 1, "number": "1",
           "title": "Three", "length": 61000,
           "recording": {"id": "bbbb1111-0000-0000-0000-000000000003", "title": "Three"}},
          {"id": "aaaa1111-0000-0000-0000-000000000004", "position": 2, "number": "2",
           "title": "Four", "length": 59000,
           "recording": {"id": "bbbb1111-0000-0000-0000-000000000004", "title": "Four"}}]}]
    })json";
    const MusicBrainzLookupService service{
        .fetch =
            [](const QString& url, std::function<void(core::Result<QByteArray>)> completion) {
                if (url.contains(QStringLiteral("11111111-2222-3333-4444-555555555555?inc="))) {
                    completion(QByteArray{release_body});
                    return;
                }
                completion(std::unexpected(core::Error{
                    .code = core::ErrorCode::not_found, .message = "no such page", .context = {}}));
            },
        .fingerprint = {},
        .acoustid_lookup = {},
    };
    DiscForIdentify disc{.artist = QStringLiteral("Band"),
                         .album = QStringLiteral("Set"),
                         .release = QStringLiteral("11111111-2222-3333-4444-555555555555"),
                         .tracks = {},
                         .labels = {QStringLiteral("Track 1"), QStringLiteral("Track 2")}};
    for (const auto& [number, title, length] :
         {std::tuple{1U, "Three", 61'000}, std::tuple{2U, "Four", 59'000}}) {
        disc.tracks.push_back(musicbrainz::LocalTrackDescriptor{.title = title,
                                                                .artist = "Band",
                                                                .album = "Set",
                                                                .track_number = number,
                                                                .disc_number = std::nullopt,
                                                                .duration_ms = length});
    }
    std::optional<ChosenRelease> chosen;
    QWidget parent;
    auto* dialog = createReleaseChooserDialog(
        service, std::move(disc), [&chosen](const ChosenRelease& release) { chosen = release; },
        &parent);
    dialog->show();
    auto* choose = dialog->findChild<QPushButton*>(QStringLiteral("bench-release-chooser-choose"));
    QVERIFY(choose != nullptr);
    QTRY_VERIFY(choose->isEnabled());
    QTest::mouseClick(choose, Qt::LeftButton);
    QVERIFY(chosen.has_value());
    QCOMPARE(chosen->release_id, QStringLiteral("11111111-2222-3333-4444-555555555555"));
    QCOMPARE(chosen->medium, 2U);
}

} // namespace trackknife::bench

MELODY_QTEST_SHARDED_MAIN(trackknife::bench::BenchMainWindowTest::MusicBrainz)

#include "window_musicbrainz_test.moc"
