// SPDX-License-Identifier: GPL-3.0-only

// The window test: the library's rows: discs, segments, what the tagger reads, folders opened.

#include "window_test.hpp"

#include "trackknife/core/engine_state.hpp"
#include "trackknife/persistence/list_types.hpp"

#include <fstream>

namespace trackknife::bench {

class BenchMainWindowTest::Library final : public window_test::Fixture {
    Q_OBJECT

  private slots:
    void discsOfAnAlbumAreNamed();
    void cachedRowsAreReadEvenWithARevision();
    void folderDiscoveryAdmitsWave64();
    void cueSheetsExpandIntoPersistentSegmentRows();
};

// OK Computer with its bonus disc read as one album numbered 1 to 12 and
// then 1 to 15 again. Each disc's first row now names it -- but only in an
// album of more than one: a single disc says nothing.
void BenchMainWindowTest::Library::discsOfAnAlbumAreNamed() {
    const auto track = [](const char* album, const char* disc, const char* subtitle,
                          const char* title) {
        LocalTrackRow row;
        row.raw_path = std::string{"/music/"} + album + "/" + disc + "/" + title + ".flac";
        row.title = title;
        row.artist = "Radiohead";
        row.album = album;
        row.date = "1997";
        const auto field = [&row](const char* name, const char* value) {
            if (*value != 0) {
                row.metadata.fields.push_back(
                    metadata::MetadataField{.canonical_name = name,
                                            .native_name = QByteArray{name}.toUpper().toStdString(),
                                            .values = {value},
                                            .qualifier = {},
                                            .provenance = metadata::FieldProvenance::embedded});
            }
        };
        field("discnumber", disc);
        field("discsubtitle", subtitle);
        row.probed = true;
        return row;
    };
    LocalListModel model;
    model.replaceRows({
        track("OK Computer", "1/2", "", "Airbag"),
        track("OK Computer", "1/2", "", "Paranoid Android"),
        track("OK Computer", "02/2", "B-sides", "Polyethylene"),
        track("OK Computer", "02/2", "B-sides", "Pearly"),
        track("The Bends", "1", "", "Planet Telex"),
        track("The Bends", "1", "", "The Bends"),
    });
    const auto disc = [&model](const int row) {
        return model.index(row, 0).data(ui::track_disc_start_role).toString();
    };
    QCOMPARE(disc(0), QStringLiteral("Disc 1"));
    QCOMPARE(disc(1), QString{});
    QCOMPARE(disc(2), QStringLiteral("Disc 2 · B-sides"));
    QCOMPARE(disc(3), QString{});
    QCOMPARE(disc(4), QString{});
    QCOMPARE(disc(5), QString{});
}

// The tagger reads every file again before it writes -- a row the engine
// described, and a row read from the file too, which may have changed since.
void BenchMainWindowTest::Library::cachedRowsAreReadEvenWithARevision() {
    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    auto* tab = window.currentListTab();
    QVERIFY(tab != nullptr);
    persistence::LibraryTrackSnapshot snapshot;
    snapshot.raw_path = "/music/Deaf Radio/01.flac";
    snapshot.facts.fields["musicbrainzalbumid"].push_back({"731084e3", {}});
    auto described = cached_library_row(std::move(snapshot));
    described.source_revision = core::LocalSourceRevision{.device = 1, .inode = 2};
    LocalTrackRow read;
    read.raw_path = "/music/Quicksand/01.flac";
    read.probed = true;
    read.source_revision = core::LocalSourceRevision{.device = 1, .inode = 3};
    read.metadata.fields.push_back(
        metadata::MetadataField{.canonical_name = "musicbrainzalbumid",
                                .native_name = "MUSICBRAINZ_ALBUMID",
                                .values = {"dd034d22"},
                                .qualifier = {},
                                .provenance = metadata::FieldProvenance::embedded});
    LocalTrackRow unread = described;
    unread.raw_path = "/music/Other/01.flac";
    unread.source_revision.reset();
    tab->model->replaceRows({described, read, unread});
    const auto reader = window.workspace_->selectionSourceReader(
        tab->model, {QPersistentModelIndex{tab->model->index(0, 0)},
                     QPersistentModelIndex{tab->model->index(1, 0)},
                     QPersistentModelIndex{tab->model->index(2, 0)}});
    const auto first = reader(0U);
    const auto second = reader(1U);
    const auto third = reader(2U);
    QVERIFY(first && second && third);
    QVERIFY(first->source.needs_metadata_capture && !first->source.source_revision);
    QVERIFY(second->source.needs_metadata_capture && !second->source.source_revision);
    QVERIFY(third->source.needs_metadata_capture && !third->source.source_revision);
}

void BenchMainWindowTest::Library::folderDiscoveryAdmitsWave64() {
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto wave64_path = media.filePath(QStringLiteral("accepted.W64"));
    const auto ignored_path = media.filePath(QStringLiteral("ignored.txt"));
    for (const auto& path : {wave64_path, ignored_path}) {
        QFile file{path};
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("fixture"), 7);
    }
    const auto directory_encoded = QFile::encodeName(media.path());
    const std::string directory_raw{directory_encoded.constData(),
                                    static_cast<std::size_t>(directory_encoded.size())};
    const auto wave64_encoded = QFile::encodeName(wave64_path);
    const std::string wave64_raw{wave64_encoded.constData(),
                                 static_cast<std::size_t>(wave64_encoded.size())};

    BenchMainWindow window;
    window.show();
    window.workspace_->openLocalPaths({directory_raw});
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    QTRY_COMPARE(tabs->count(), 1);
    auto* model =
        qobject_cast<LocalListModel*>(qobject_cast<QTableView*>(tabs->currentWidget())->model());
    QVERIFY(model != nullptr);
    QTRY_COMPARE(model->rowCount(), 1);
    QCOMPARE(model->rawPath(0), wave64_raw);
}

void BenchMainWindowTest::Library::cueSheetsExpandIntoPersistentSegmentRows() {
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto wave_path = media.filePath(QStringLiteral("disc.wav"));
    const auto cue_path = media.filePath(QStringLiteral("album.cue"));
    write_wave(wave_path, wave_sample_rate * 2U);
    {
        std::ofstream cue{QFile::encodeName(cue_path).toStdString(), std::ios::binary};
        cue << "REM DATE 2026\n"
               "PERFORMER \"Cue Artist\"\n"
               "TITLE \"Cue Album\"\n"
               "FILE \"disc.wav\" WAVE\n"
               "TRACK 01 AUDIO\n"
               "TITLE \"First Cue Track\"\n"
               "INDEX 01 00:00:00\n"
               "TRACK 02 AUDIO\n"
               "TITLE \"Second Cue Track\"\n"
               "INDEX 01 00:01:00\n";
    }
    const auto folder_encoded = QFile::encodeName(media.path());
    const std::string raw_folder{folder_encoded.constData(),
                                 static_cast<std::size_t>(folder_encoded.size())};
    const auto canonical_wave =
        std::filesystem::canonical(
            std::filesystem::path{QFile::encodeName(wave_path).toStdString()})
            .native();

    {
        BenchMainWindow window;
        window.show();
        window.workspace_->openLocalPaths({raw_folder});
        auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
        QTRY_COMPARE(tabs->count(), 1);
        auto* model = qobject_cast<LocalListModel*>(
            qobject_cast<QTableView*>(tabs->currentWidget())->model());
        QVERIFY(model != nullptr);
        // The referenced disc.wav is represented by its two cue tracks, not
        // by an additional whole-file row from the same folder scan.
        QTRY_COMPARE_WITH_TIMEOUT(model->rowCount(), 2, 5'000);
        const auto& rows = model->rows();
        QCOMPARE(rows[0].raw_path, canonical_wave);
        QCOMPARE(rows[1].raw_path, canonical_wave);
        QVERIFY(rows[0].logical_reference.has_value());
        QVERIFY(rows[0].logical_reference != rows[1].logical_reference);
        QVERIFY(rows[0].segment.has_value() && rows[1].segment.has_value());
        QCOMPARE(rows[0].segment->start_sample, 0);
        QCOMPARE(rows[0].segment->end_sample, std::optional<std::int64_t>{44'100});
        QCOMPARE(rows[1].segment->start_sample, 44'100);
        QCOMPARE(rows[1].segment->end_sample, std::optional<std::int64_t>{88'200});
        QCOMPARE(rows[0].title, std::string{"First Cue Track"});
        QCOMPARE(rows[1].title, std::string{"Second Cue Track"});
        QCOMPARE(rows[0].album, std::string{"Cue Album"});
        QVERIFY(window.close());
    }

    BenchMainWindow restored;
    restored.show();
    auto* tabs = restored.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    QTRY_COMPARE(tabs->count(), 1);
    auto* model =
        qobject_cast<LocalListModel*>(qobject_cast<QTableView*>(tabs->currentWidget())->model());
    QVERIFY(model != nullptr);
    QTRY_COMPARE(model->rowCount(), 2);
    QVERIFY(model->rows()[0].segment.has_value());
    QCOMPARE(model->rows()[0].segment->end_sample, std::optional<std::int64_t>{44'100});
    QVERIFY(model->rows()[1].logical_reference.has_value());
    QCOMPARE(model->rows()[0].metadata.first_effective_value("title"),
             std::optional<std::string>{"First Cue Track"});
    QCOMPARE(model->rows()[1].title, std::string{"Second Cue Track"});
}

} // namespace trackknife::bench

MELODY_QTEST_SHARDED_MAIN(trackknife::bench::BenchMainWindowTest::Library)

#include "window_library_test.moc"
