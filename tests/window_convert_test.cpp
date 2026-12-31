// SPDX-License-Identifier: GPL-3.0-only

// The window test: converting files.

#include "trackknife/convert/preset.hpp"
#include "trackknife/core/engine_state.hpp"
#include "trackknife/formats/probe.hpp"
#include "trackknife/metadata/flac_mapping.hpp"
#include "window_test.hpp"

#include "uicommon/library_tree_view.hpp"
#include "workspace/artwork_session.hpp"

namespace trackknife::bench {

class BenchMainWindowTest::Convert final : public window_test::Fixture {
    Q_OBJECT

  private slots:
    void ffmpegEncoderIsTheTagTagLibCallsEncoding();
    void convertDialogPlansAndConvertsSelection();
    void convertDialogFetchesFilesItCannotReach();
    void filesAlreadyLossyAreSaidAndCopiedOrLeftOut();
    void theTaggerConvertsBesideBeforeTheRest();
    void coversStagedFollowTheConvertedFiles();
    void aCueSheetsTracksBecomeFiles();
    void onlyLosslessTracksAreSplitUnasked();
    void whatIsConvertedIsPutInPlaceOnlyByApply();
};

void BenchMainWindowTest::Convert::ffmpegEncoderIsTheTagTagLibCallsEncoding() {
    // An MP3 converted by FFmpeg: TagLib reads its TSSE frame as ENCODING,
    // FFmpeg reports the same tag as "encoder". It is one tag, and must not
    // come back as a second, stream-only field that no edit can touch.
    metadata::MetadataDocument document;
    document.fields.push_back(
        metadata::MetadataField{.canonical_name = "encoding",
                                .native_name = "ENCODING",
                                .values = {"Lavf61.5.101"},
                                .qualifier = {},
                                .provenance = metadata::FieldProvenance::embedded});
    document.fields.push_back(
        metadata::MetadataField{.canonical_name = "encoder",
                                .native_name = "encoder",
                                .values = {"Lavf61.5.101", "Lavc61.11"},
                                .qualifier = {},
                                .provenance = metadata::FieldProvenance::stream});
    remove_shadowed_probed_metadata(document);
    QCOMPARE(document.fields.size(), std::size_t{1});
    QCOMPARE(document.fields.front().canonical_name, std::string{"encoding"});
    QCOMPARE(metadata::stream_tag_alias("ENCODER"), std::optional<std::string_view>{"encoding"});
}

void BenchMainWindowTest::Convert::convertDialogPlansAndConvertsSelection() {
    QTemporaryDir media;
    QTemporaryDir destination;
    QVERIFY(media.isValid());
    QVERIFY(destination.isValid());
    const auto loud_path = media.filePath(QStringLiteral("loud.wav"));
    const auto quiet_path = media.filePath(QStringLiteral("quiet.wav"));
    write_sine_wav_fixture(loud_path, 0.8);
    write_sine_wav_fixture(quiet_path, 0.2);

    const auto field = [](std::string name, std::vector<std::string> values) {
        return metadata::MetadataField{
            .canonical_name = metadata::canonicalize_field_name(name),
            .native_name = std::move(name),
            .values = std::move(values),
            .qualifier = {},
            .provenance = metadata::FieldProvenance::embedded,
        };
    };
    const auto make_item = [&field](const QString& path, const QString& title,
                                    const QString& track) {
        const auto encoded = QFile::encodeName(path);
        return ConvertDialogItem{
            .raw_path = std::string{encoded.constData(), static_cast<std::size_t>(encoded.size())},
            .selection = {},
            .segment = {},
            .source_revision = {},
            .metadata =
                metadata::MetadataDocument{
                    .fields = {field("TITLE", {title.toStdString()}),
                               field("ALBUM", {"Converted Album"}),
                               field("TRACKNUMBER", {track.toStdString()})},
                    .unsupported_native_objects = {},
                },
            .label = title,
            .fetch = {},
        };
    };
    auto* dialog =
        new ConvertDialog({make_item(loud_path, QStringLiteral("Loud"), QStringLiteral("01")),
                           make_item(quiet_path, QStringLiteral("Quiet"), QStringLiteral("02"))},
                          [](auto completion) { completion({}, {}, QString{}); }, {});
    dialog->show();

    auto* preset = dialog->findChild<QComboBox*>(QStringLiteral("bench-convert-preset"));
    auto* root = dialog->findChild<QLineEdit*>(QStringLiteral("bench-convert-destination"));
    auto* directories =
        dialog->findChild<QLineEdit*>(QStringLiteral("bench-convert-directory-expression"));
    auto* names =
        dialog->findChild<QLineEdit*>(QStringLiteral("bench-convert-basename-expression"));
    auto* preview = dialog->findChild<QTreeWidget*>(QStringLiteral("bench-convert-preview"));
    auto* run = dialog->findChild<QPushButton*>(QStringLiteral("bench-convert-run"));
    auto* status = dialog->findChild<QLabel*>(QStringLiteral("bench-convert-status"));
    auto* channels = dialog->findChild<QComboBox*>(QStringLiteral("bench-convert-channels"));
    auto* gain_mode = dialog->findChild<QComboBox*>(QStringLiteral("bench-convert-gain"));
    auto* mirror = dialog->findChild<QCheckBox*>(QStringLiteral("bench-convert-mirror"));
    QVERIFY(preset && root && directories && names && preview && run && status && channels &&
            gain_mode && mirror);
    // Processing choices restore from persisted settings; this test's items
    // carry no ReplayGain, so pin the gain policy off explicitly.
    channels->setCurrentIndex(channels->findData(0));
    gain_mode->setCurrentIndex(gain_mode->findData(0));
    mirror->setChecked(false);
    preset->setCurrentIndex(preset->findData(QStringLiteral("opus-192")));
    root->setText(destination.path());
    directories->setText(QStringLiteral("%album%"));
    names->setText(QStringLiteral("%tracknumber% - %title%"));
    QTRY_VERIFY(preview->topLevelItemCount() > 0 &&
                preview->topLevelItem(0)->text(2) ==
                    QStringLiteral("Converted Album/01 - Loud.opus"));
    QCOMPARE(preview->topLevelItemCount(), 2);
    QCOMPARE(preview->topLevelItem(1)->text(2), QStringLiteral("Converted Album/02 - Quiet.opus"));
    QTRY_VERIFY(run->isEnabled());

    QTest::mouseClick(run, Qt::LeftButton);
    QTRY_VERIFY_WITH_TIMEOUT(status->text().startsWith(QStringLiteral("Converted 2 of 2 files.")),
                             15'000);
    const auto album_dir = QDir{destination.path()}.filePath(QStringLiteral("Converted Album"));
    QVERIFY(QFileInfo::exists(album_dir + QStringLiteral("/01 - Loud.opus")));
    QVERIFY(QFileInfo::exists(album_dir + QStringLiteral("/02 - Quiet.opus")));
    const auto encoded = QFile::encodeName(album_dir + QStringLiteral("/02 - Quiet.opus"));
    const auto reread = metadata::read_local_metadata(
        std::string{encoded.constData(), static_cast<std::size_t>(encoded.size())});
    QVERIFY(reread.has_value());
    QCOMPARE(reread->document.first_effective_value("title"), std::optional<std::string>{"Quiet"});
    delete dialog;
}

// A file of an engine elsewhere is fetched first and
// converted from the copy; the preview and the output are as for any file.
void BenchMainWindowTest::Convert::convertDialogFetchesFilesItCannotReach() {
    QTemporaryDir media;
    QTemporaryDir destination;
    QVERIFY(media.isValid());
    QVERIFY(destination.isValid());
    const auto original = media.filePath(QStringLiteral("original.wav"));
    write_sine_wav_fixture(original, 0.5);
    std::vector<std::filesystem::path> fetched_to;
    ConvertDialogItem item{
        .raw_path = "/srv/elsewhere/Album/fetched.wav",
        .selection = {},
        .segment = {},
        .source_revision = std::nullopt,
        .metadata =
            metadata::MetadataDocument{
                .fields = {metadata::MetadataField{.canonical_name = "title",
                                                   .native_name = "TITLE",
                                                   .values = {"Fetched"},
                                                   .qualifier = {},
                                                   .provenance =
                                                       metadata::FieldProvenance::embedded}},
                .unsupported_native_objects = {},
            },
        .label = QStringLiteral("Fetched"),
        .fetch = [&fetched_to, original](const std::filesystem::path& to,
                                         const core::CancellationToken&) -> core::Result<void> {
            fetched_to.push_back(to);
            std::error_code copied;
            std::filesystem::copy_file(QFile::encodeName(original).toStdString(), to, copied);
            if (copied) {
                return std::unexpected(core::Error{
                    .code = core::ErrorCode::io, .message = copied.message(), .context = {}});
            }
            return {};
        }};
    auto* dialog = new ConvertDialog({std::move(item)},
                                     [](auto completion) { completion({}, {}, QString{}); }, {});
    dialog->show();
    auto* preset = dialog->findChild<QComboBox*>(QStringLiteral("bench-convert-preset"));
    auto* root = dialog->findChild<QLineEdit*>(QStringLiteral("bench-convert-destination"));
    auto* directories =
        dialog->findChild<QLineEdit*>(QStringLiteral("bench-convert-directory-expression"));
    auto* names =
        dialog->findChild<QLineEdit*>(QStringLiteral("bench-convert-basename-expression"));
    auto* mirror = dialog->findChild<QCheckBox*>(QStringLiteral("bench-convert-mirror"));
    auto* gain_mode = dialog->findChild<QComboBox*>(QStringLiteral("bench-convert-gain"));
    auto* preview = dialog->findChild<QTreeWidget*>(QStringLiteral("bench-convert-preview"));
    auto* run = dialog->findChild<QPushButton*>(QStringLiteral("bench-convert-run"));
    auto* status = dialog->findChild<QLabel*>(QStringLiteral("bench-convert-status"));
    QVERIFY(preset != nullptr && root != nullptr && directories != nullptr && names != nullptr &&
            mirror != nullptr && gain_mode != nullptr && preview != nullptr && run != nullptr &&
            status != nullptr);
    mirror->setChecked(false);
    gain_mode->setCurrentIndex(gain_mode->findData(0));
    preset->setCurrentIndex(preset->findData(QStringLiteral("flac")));
    root->setText(destination.path());
    directories->setText({});
    names->setText(QStringLiteral("%title%"));
    // Planned from what the engine knows of it, before anything is fetched.
    QTRY_VERIFY(preview->topLevelItemCount() > 0 &&
                preview->topLevelItem(0)->text(2) == QStringLiteral("Fetched.flac"));
    QVERIFY(fetched_to.empty());
    QTRY_VERIFY(run->isEnabled());
    QTest::mouseClick(run, Qt::LeftButton);
    QTRY_VERIFY_WITH_TIMEOUT(status->text().startsWith(QStringLiteral("Converted 1 of 1 files.")),
                             15'000);
    QCOMPARE(fetched_to.size(), 1U);
    QCOMPARE(fetched_to.front().filename().string(), std::string{"fetched.wav"});
    QVERIFY(QFileInfo::exists(QDir{destination.path()}.filePath(QStringLiteral("Fetched.flac"))));
    // The copy goes once converted.
    QVERIFY(!std::filesystem::exists(fetched_to.front()));
    delete dialog;
}

// A selection of both kinds: what is lossy is counted and comes first, and is
// converted, copied or left out as chosen -- a track of a larger file never
// copied. A format the list does not know is asked for before anything runs.
void BenchMainWindowTest::Convert::filesAlreadyLossyAreSaidAndCopiedOrLeftOut() {
    QTemporaryDir media;
    QTemporaryDir destination;
    QVERIFY(media.isValid() && destination.isValid());
    const auto wav = media.filePath(QStringLiteral("loud.wav"));
    write_sine_wav_fixture(wav, 0.5);
    // Copied by its bytes, never decoded: they need not be an MP3's.
    const auto mp3 = media.filePath(QStringLiteral("old.mp3"));
    const QByteArray bytes(3 * 1024 * 1024 + 17, 'x');
    QFile file{mp3};
    QVERIFY(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size());
    file.close();
    const auto item = [](const QString& path, const char* title, std::string codec) {
        return ConvertDialogItem{
            .raw_path = QFile::encodeName(path).toStdString(),
            .selection = {},
            .segment = {},
            .source_revision = {},
            .metadata = {.fields = {metadata::MetadataField{
                             .canonical_name = "title",
                             .native_name = "TITLE",
                             .values = {title},
                             .qualifier = {},
                             .provenance = metadata::FieldProvenance::embedded}},
                         .unsupported_native_objects = {}},
            .label = QLatin1String(title),
            .fetch = {},
            .codec = std::move(codec)};
    };
    auto asked = item(mp3, "Old", {});
    asked.probe = [](const core::CancellationToken&) -> core::Result<engine::FileTechnicals> {
        return engine::FileTechnicals{.codec = "mp3", .sample_rate = 44'100, .bit_rate = 320'000};
    };
    auto part = item(mp3, "Part", "mp3");
    part.bit_rate = 192'000;
    part.segment = formats::SampleRange{};

    QSettings{}.remove(QStringLiteral("convert/already-lossy"));
    ConvertJob job{{item(wav, "Loud", "pcm_s16le"), asked, part}};
    job.setMirror(false);
    job.selectPreset(QStringLiteral("opus-192"));
    job.setDirectoryExpression({}, true);
    job.setBasenameExpression(QStringLiteral("%title%"), true);
    job.setDestination(destination.path(), true);
    QVERIFY(!job.canRun());
    QTRY_VERIFY(job.canRun());
    QCOMPARE(job.lossyWarning(), QStringLiteral("2 of 3 files are already lossy."));
    using Row = ConvertJob::PreviewRow;
    const auto opus = job.presets()[static_cast<std::size_t>(job.presetIndex())].name;
    QCOMPARE(job.preview().size(), 3U);
    QVERIFY(job.preview()[0] == (Row{.now = QStringLiteral("MP3 320"),
                                     .becomes = opus,
                                     .file = QStringLiteral("Old.opus"),
                                     .now_colour = lists::codec_colour("mp3"),
                                     .becomes_colour = lists::codec_colour("opus"),
                                     .left_out = false}));
    QCOMPARE(job.preview()[2].file, QStringLiteral("Loud.opus"));
    QCOMPARE(job.runLabel(), QStringLiteral("Convert 3 files"));

    job.setLossyChoice(ConvertJob::LossyChoice::leave_out);
    QCOMPARE(job.runLabel(), QStringLiteral("Convert 1 file"));
    QVERIFY(job.preview()[0].left_out && job.preview()[1].left_out && !job.preview()[2].left_out);

    job.setLossyChoice(ConvertJob::LossyChoice::copy);
    QCOMPARE(job.runLabel(), QStringLiteral("Convert 2, copy 1"));
    QCOMPARE(job.preview()[0].file, QStringLiteral("Old.mp3"));
    QCOMPARE(job.preview()[1].file, QStringLiteral("Part.opus"));
    job.run();
    QTRY_VERIFY_WITH_TIMEOUT(!job.running(), 15'000);
    // The part's bytes are no audio: it fails alone.
    QCOMPARE(job.status(), QStringLiteral("Converted 1 and copied 1 of 3 files. 1 failed."));
    QFile copy{destination.filePath(QStringLiteral("Old.mp3"))};
    QVERIFY(copy.open(QIODevice::ReadOnly));
    QCOMPARE(copy.readAll(), bytes);
    // What is there already is never replaced.
    QVERIFY(!convert::copy_audio_file(QFile::encodeName(wav).toStdString(),
                                      QFile::encodeName(copy.fileName()).toStdString()));
    QCOMPARE(QDir{destination.path()}.entryList(QDir::Files | QDir::Hidden, QDir::Name),
             (QStringList{QStringLiteral("Loud.opus"), QStringLiteral("Old.mp3")}));
    // The choice is remembered.
    QCOMPARE(ConvertJob{{}}.lossyChoice(), ConvertJob::LossyChoice::copy);
    QSettings{}.remove(QStringLiteral("convert/already-lossy"));
}

// Convert in the tagger's Actions, with a preset of Melody's.
// The engine holding the file converts it in a folder of its own; the editor
// holds what was made, the draft is written to that, and it ends beside the
// original, which is left as it is.
void BenchMainWindowTest::Convert::theTaggerConvertsBesideBeforeTheRest() {
    QSettings{}.setValue(QStringLiteral("properties/actions/rename-files"), false);
    QSettings{}.setValue(QStringLiteral("properties/actions/move-files"), false);
    QSettings{}.setValue(QStringLiteral("properties/actions/replaygain"), false);
    QSettings{}.setValue(QStringLiteral("properties/actions/convert"), false);
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto source_path = media.filePath(QStringLiteral("tune.flac"));
    QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-flac.b64"), source_path));
    const auto raw_path = QFile::encodeName(source_path).toStdString();
    const auto original = metadata::read_local_metadata(raw_path);
    QVERIFY(original.has_value());

    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    auto flac = *convert::find_encoder_preset("flac");
    flac.id = core::StableId::random().to_string();
    flac.display_name = "FLAC 16/44";
    flac.sample_rate_cap = 44'100;
    flac.target_bit_depth = 16;
    bool saved = false;
    window.workspace_->preset_service_->saveEncoderPreset(
        persistence::SavedEncoderPreset{.id = *core::StableId::parse(flac.id), .preset = flac},
        [&saved](const QString& error) { saved = error.isEmpty(); });
    QTRY_VERIFY(saved);
    window.workspace_->openLocalPaths({raw_path});
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    QTRY_COMPARE(tabs->count(), 1);
    auto* view = qobject_cast<QTableView*>(tabs->currentWidget());
    auto* list_model = qobject_cast<LocalListModel*>(view->model());
    QTRY_COMPARE_WITH_TIMEOUT(list_model->rowCount(), 1, 5'000);
    view->selectionModel()->select(list_model->index(0, 0),
                                   QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    QTRY_VERIFY_WITH_TIMEOUT(window.localEngine().does_file_work, 10'000);
    window.findChild<QAction*>(QStringLiteral("action-track-properties"))->trigger();
    auto* properties = window.findChild<QDialog*>(QStringLiteral("bench-metadata-properties"));
    QVERIFY(properties != nullptr);
    QTableView* fields = nullptr;
    QTRY_VERIFY((fields = properties->findChild<QTableView*>(
                     QStringLiteral("bench-metadata-fields"))) != nullptr);
    auto* aggregate = qobject_cast<MetadataAggregateModel*>(fields->model());
    QVERIFY(aggregate != nullptr);
    const auto title_row = aggregate->fieldRow(QStringLiteral("title"));
    QVERIFY(title_row.has_value());
    QVERIFY(aggregate->setData(aggregate->index(*title_row, 2), QStringLiteral("Made smaller"),
                               Qt::EditRole));

    QTest::mouseClick(properties->findChild<QToolButton*>(QStringLiteral("bench-metadata-actions")),
                      Qt::LeftButton);
    QFrame* popover = nullptr;
    QTRY_VERIFY((popover = properties->findChild<QFrame*>(
                     QStringLiteral("bench-metadata-actions-popover"))) != nullptr);
    auto* convert_choice = popover->findChild<QCheckBox*>(QStringLiteral("bench-actions-convert"));
    auto* presets = popover->findChild<QComboBox*>(QStringLiteral("bench-actions-encoder-preset"));
    QVERIFY(convert_choice != nullptr && presets != nullptr);
    QTRY_VERIFY(presets->findText(QStringLiteral("FLAC 16/44")) >= 0);
    convert_choice->click();
    const auto index = presets->findText(QStringLiteral("FLAC 16/44"));
    presets->setCurrentIndex(index);
    emit presets->activated(index);
    popover->close();

    auto* apply =
        properties->findChild<QPushButton*>(QStringLiteral("bench-metadata-apply-changes"));
    QTRY_VERIFY(apply->isEnabled());
    QTest::mouseClick(apply, Qt::LeftButton);

    const auto made_path = media.filePath(QStringLiteral("tune (FLAC 16-44).flac"));
    const auto made_raw = QFile::encodeName(made_path).toStdString();
    QVERIFY(window_test::closeTaggerAfterWrite(window, 30'000));
    const auto made = metadata::read_local_metadata(made_raw);
    QVERIFY(made.has_value());
    QCOMPARE(made->document.effective_values("title"), (std::vector<std::string>{"Made smaller"}));
    const auto probed = formats::probe_local_media(made_raw);
    QVERIFY(probed && probed->best_audio_stream);
    const auto& stream =
        probed->audio_streams[static_cast<std::size_t>(*probed->best_audio_stream)];
    QCOMPARE(stream.sample_format, std::string{"s16"});
    QVERIFY(stream.sample_rate <= 44'100);
    // The original is as it was: its tags not written, still there.
    const auto kept = metadata::read_local_metadata(raw_path);
    QVERIFY(kept.has_value());
    QCOMPARE(kept->document.effective_values("title"),
             original->document.effective_values("title"));
}

// Convert with a new front cover staged, then rename and move: the cover goes
// into the file made; the original keeps its tags and its picture.
void BenchMainWindowTest::Convert::coversStagedFollowTheConvertedFiles() {
    for (const auto* action : {"rename-files", "move-files", "replaygain", "convert"}) {
        QSettings{}.setValue(QStringLiteral("properties/actions/") + QLatin1String(action), false);
    }
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto source_path = media.filePath(QStringLiteral("tune.flac"));
    QVERIFY(materialize_audio_fixture(QStringLiteral("art-tone-flac.b64"), source_path));
    const auto raw_path = QFile::encodeName(source_path).toStdString();
    QFile source{source_path};
    QVERIFY(source.open(QIODevice::ReadOnly));
    const auto original = source.readAll();
    source.close();
    const auto picked = media.filePath(QStringLiteral("picked.png"));
    QImage cover{40, 40, QImage::Format_RGB32};
    cover.fill(Qt::yellow);
    QVERIFY(cover.save(picked, "PNG"));

    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    bool saved = false;
    window.workspace_->preset_service_->saveOutputLayoutProfile(
        persistence::SavedOutputLayoutProfile{
            .id = core::StableId::random(),
            .profile = operations::OutputLayoutProfile{.schema_version = 1U,
                                                       .name = "Converted",
                                                       .dialect = {},
                                                       .relative_directory_expression = "Album",
                                                       .basename_expression = "%title%",
                                                       .sanitization_policy = {"linux", 1U}}},
        [&saved](const QString& error) { saved = error.isEmpty(); });
    QTRY_VERIFY(saved);
    window.workspace_->openLocalPaths({raw_path});
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    QTRY_COMPARE(tabs->count(), 1);
    auto* view = qobject_cast<QTableView*>(tabs->currentWidget());
    QTRY_COMPARE_WITH_TIMEOUT(view->model()->rowCount(), 1, 5'000);
    view->selectionModel()->select(view->model()->index(0, 0),
                                   QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    QTRY_VERIFY_WITH_TIMEOUT(window.localEngine().does_file_work, 10'000);
    window.findChild<QAction*>(QStringLiteral("action-track-properties"))->trigger();
    auto* properties = window.findChild<QDialog*>(QStringLiteral("bench-metadata-properties"));
    QVERIFY(properties != nullptr);
    TaggerSession* session = nullptr;
    ArtworkSession* artwork = nullptr;
    QTableView* fields = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT((session = properties->findChild<TaggerSession*>()) != nullptr &&
                                 (artwork = properties->findChild<ArtworkSession*>()) != nullptr &&
                                 (fields = properties->findChild<QTableView*>(
                                      QStringLiteral("bench-metadata-fields"))) != nullptr &&
                                 session->convertAvailable(),
                             10'000);
    auto* aggregate = qobject_cast<MetadataAggregateModel*>(fields->model());
    const auto title = aggregate->ensureField(QStringLiteral("title"));
    QVERIFY(title.has_value());
    QVERIFY(aggregate->setData(aggregate->index(*title, 2), QStringLiteral("Made"), Qt::EditRole));
    QTRY_VERIFY_WITH_TIMEOUT(session->renameAvailable(), 10'000);
    session->chooseMoveFolder(
        QFile::encodeName(media.filePath(QStringLiteral("Sorted"))).toStdString());
    QVERIFY(QDir{media.path()}.mkpath(QStringLiteral("Sorted")));
    QTRY_VERIFY_WITH_TIMEOUT(session->moveAvailable(), 10'000);
    session->chooseRename(true);
    session->chooseMove(true);
    session->chooseConvert(true);
    const auto presets = session->encoderPresets();
    const auto flac =
        std::ranges::find(presets, QStringLiteral("flac"), &TaggerSession::Choice::id);
    QVERIFY(flac != presets.end());
    session->selectEncoderPreset(static_cast<int>(std::distance(presets.begin(), flac)));
    artwork->setActive(true);
    QTRY_VERIFY_WITH_TIMEOUT(artwork->canAdd(), 10'000);
    artwork->stageFrontCover(picked);
    QVERIFY(artwork->hasPendingChanges());
    QTRY_VERIFY(session->canApply());
    session->startWritePlan();

    const auto moved = media.filePath(QStringLiteral("Sorted/Album/Made.flac"));
    QTRY_VERIFY2_WITH_TIMEOUT(QFile::exists(moved) && !session->applyRunning(),
                              qPrintable(session->status()), 30'000);
    QTRY_VERIFY(!artwork->hasPendingChanges());
    QVERIFY(window_test::closeTaggerAfterWrite(window, 30'000));
    const auto moved_raw = QFile::encodeName(moved).toStdString();
    const auto made = metadata::read_local_metadata(moved_raw);
    QVERIFY(made.has_value());
    QCOMPARE(made->document.effective_values("title"), (std::vector<std::string>{"Made"}));
    const auto pictures = metadata::read_local_artwork_inventory(moved_raw);
    QVERIFY(pictures.has_value());
    const auto fronts = std::ranges::count_if(pictures->items, [](const auto& item) {
        return item.role == metadata::ArtworkRole::front && item.width == 40U;
    });
    QCOMPARE(fronts, 1);
    QVERIFY(source.open(QIODevice::ReadOnly));
    QCOMPARE(source.readAll(), original);
}

// One file and its CUE sheet, tagged and moved in one Apply: each track is a
// file of its own with its own edits, and the disc stays as it was.
void BenchMainWindowTest::Convert::aCueSheetsTracksBecomeFiles() {
    for (const auto* action : {"rename-files", "move-files", "replaygain", "convert"}) {
        QSettings{}.setValue(QStringLiteral("properties/actions/") + QLatin1String(action), false);
    }
    QSettings{}.remove(QStringLiteral("properties/actions/split"));
    QSettings{}.remove(QStringLiteral("properties/actions/split-preset"));
    // Convert's is another choice.
    QSettings{}.setValue(QStringLiteral("properties/actions/convert-preset"),
                         QStringLiteral("opus-192"));
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto disc = media.filePath(QStringLiteral("disc.wav"));
    window_test::write_sine_wav_fixture(disc, 0.8, 0.2);
    const auto sheet = media.filePath(QStringLiteral("disc.cue"));
    {
        QFile cue{sheet};
        QVERIFY(cue.open(QIODevice::WriteOnly));
        cue.write("TITLE \"CD 07\"\nPERFORMER \"Trio\"\nFILE \"disc.wav\" WAVE\n"
                  "TRACK 01 AUDIO\nTITLE \"Loud\"\nINDEX 01 00:00:00\n"
                  "TRACK 02 AUDIO\nTITLE \"Quiet\"\nINDEX 01 00:01:00\n");
    }
    const auto bytes = [](const QString& path) {
        QFile file{path};
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
    };
    const auto disc_before = bytes(disc);
    const auto sheet_before = bytes(sheet);

    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    bool saved = false;
    window.workspace_->preset_service_->saveOutputLayoutProfile(
        persistence::SavedOutputLayoutProfile{
            .id = core::StableId::random(),
            .profile =
                operations::OutputLayoutProfile{.schema_version = 1U,
                                                .name = "By album",
                                                .dialect = {},
                                                .relative_directory_expression = "%album%",
                                                .basename_expression = "%tracknumber% %title%",
                                                .sanitization_policy = {"linux", 1U}}},
        [&saved](const QString& error) { saved = error.isEmpty(); });
    QTRY_VERIFY(saved);
    window.workspace_->openLocalPaths({QFile::encodeName(sheet).toStdString()});
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    QTRY_COMPARE(tabs->count(), 1);
    auto* view = qobject_cast<QTableView*>(tabs->currentWidget());
    QTRY_COMPARE_WITH_TIMEOUT(view->model()->rowCount(), 2, 5'000);
    view->selectAll();
    QTRY_VERIFY_WITH_TIMEOUT(window.localEngine().does_file_work, 10'000);
    window.findChild<QAction*>(QStringLiteral("action-track-properties"))->trigger();
    auto* properties = window.findChild<MetadataPropertiesDialog*>();
    QVERIFY(properties != nullptr);
    TaggerSession* session = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT((session = properties->findChild<TaggerSession*>()) != nullptr &&
                                 properties->fileListView() != nullptr &&
                                 session->convertAvailable() && session->renameAvailable(),
                             10'000);
    auto* grid = qobject_cast<MetadataGridModel*>(properties->fileListView()->model());
    QVERIFY(grid != nullptr);
    auto* fields = properties->findChild<QTableView*>(QStringLiteral("bench-metadata-fields"));
    QVERIFY(fields != nullptr);
    auto* aggregate = qobject_cast<MetadataAggregateModel*>(fields->model());
    // The selection settles a moment after it is made: the value replaced says
    // that the row meant is the one chosen.
    const auto retitle = [&](const int row, const QString& from, const QString& to) {
        properties->fileListView()->selectRow(row);
        const auto title = aggregate->ensureField(QStringLiteral("Title"));
        return title && QTest::qWaitFor([&] {
                   return aggregate->index(*title, 1).data().toString() == from;
               }) &&
               aggregate->setData(aggregate->index(*title, 2), to, Qt::EditRole);
    };
    QVERIFY(retitle(0, QStringLiteral("Loud"), QStringLiteral("First")));
    QVERIFY(retitle(1, QStringLiteral("Quiet"), QStringLiteral("Second")));
    properties->fileListView()->selectAll();
    QTRY_COMPARE(aggregate->selectedItemCount(), 2U);
    const auto album = aggregate->ensureField(QStringLiteral("Album"));
    QVERIFY(album && aggregate->setData(aggregate->index(*album, 2), QStringLiteral("The Box"),
                                        Qt::EditRole));
    QVERIFY(QDir{media.path()}.mkpath(QStringLiteral("Sorted")));
    session->chooseMoveFolder(
        QFile::encodeName(media.filePath(QStringLiteral("Sorted"))).toStdString());
    QTRY_VERIFY_WITH_TIMEOUT(session->moveAvailable(), 10'000);
    session->chooseRename(true);
    session->chooseMove(true);
    // Split unasked, to FLAC.
    QTRY_VERIFY(session->convertOnApply());
    QVERIFY(session->applySummary().contains(QStringLiteral("split")));
    QCOMPARE(
        session->encoderPresets().at(static_cast<std::size_t>(session->encoderPresetIndex())).id,
        QStringLiteral("flac"));
    // Not split, they have no file to rename: said, and nothing done.
    session->chooseConvert(false);
    QTRY_VERIFY(session->canApply());
    session->startWritePlan();
    QVERIFY2(session->status().contains(QStringLiteral("Split into one file per track")),
             qPrintable(session->status()));
    QVERIFY(session->canApply());
    session->chooseConvert(true);
    QTRY_VERIFY(session->canApply());
    session->startWritePlan();

    const auto folder = media.filePath(QStringLiteral("Sorted/The Box/"));
    QTRY_VERIFY2_WITH_TIMEOUT(session->canUndoWrite(), qPrintable(session->status()), 30'000);
    QCOMPARE(QDir{folder}.entryList(QDir::Files, QDir::Name),
             (QStringList{QStringLiteral("01 First.flac"), QStringLiteral("02 Second.flac")}));
    const auto made = metadata::read_local_metadata(
        QFile::encodeName(folder + QStringLiteral("02 Second.flac")).toStdString());
    QVERIFY(made.has_value());
    QCOMPARE(made->document.effective_values("title"), (std::vector<std::string>{"Second"}));
    QCOMPARE(made->document.effective_values("artist"), (std::vector<std::string>{"Trio"}));
    // The rows are of the files made: edited again, only one of them changes.
    QVERIFY(!grid->selection().source(1U).logical_track);
    QVERIFY(retitle(0, QStringLiteral("First"), QStringLiteral("Opening")));
    session->chooseRename(false);
    session->chooseMove(false);
    QTRY_VERIFY(session->canApply());
    session->startWritePlan();
    QTRY_COMPARE_WITH_TIMEOUT(
        metadata::read_local_metadata(
            QFile::encodeName(folder + QStringLiteral("01 First.flac")).toStdString())
            ->document.effective_values("title"),
        (std::vector<std::string>{"Opening"}), 10'000);
    QVERIFY(window_test::closeTaggerAfterWrite(window, 30'000));
    QCOMPARE(bytes(disc), disc_before);
    QCOMPARE(bytes(sheet), sheet_before);
}

// A sheet's tracks are split unasked where FLAC keeps what they are; turned off
// or on for the others, that is not remembered.
void BenchMainWindowTest::Convert::onlyLosslessTracksAreSplitUnasked() {
    QSettings{}.remove(QStringLiteral("properties/actions"));
    struct Case {
        const char* codec;
        bool part;
        bool splits;
    };
    for (const auto& [codec, part, splits] :
         {Case{"flac", true, true}, Case{"mp3", true, false}, Case{"dsd_lsbf_planar", true, false},
          Case{"", true, false}, Case{"flac", false, false}}) {
        TaggerServices services;
        services.convert = [](auto&&...) -> core::Result<engine::ConvertedFiles> {
            return engine::ConvertedFiles{};
        };
        services.tools.probe = [codec](const std::string&, const core::CancellationToken&) {
            return core::Result<engine::FileTechnicals>{engine::FileTechnicals{.codec = codec}};
        };
        // The last of them a whole file in the last case: Convert, for all.
        TaggerSession session{
            2U,
            [part](const std::size_t index) -> std::optional<MetadataPropertiesSource> {
                MetadataPropertiesSource track;
                track.source.raw_path = index == 0U ? "/music/disc.flac" : "/music/other.flac";
                if (index == 0U || part) {
                    track.audio.range = formats::SampleRange{};
                }
                return track;
            },
            {},
            std::move(services)};
        session.start();
        QTRY_VERIFY(session.convertAvailable());
        QCOMPARE(session.convertText(), part ? QStringLiteral("Split into one file per track")
                                             : QStringLiteral("Convert"));
        QTRY_VERIFY(session.technical().contains(QStringLiteral("2 tracks")) &&
                    !session.technical().contains(QStringLiteral("analyzing")));
        QCOMPARE(session.convertOnApply(), splits);
        if (!splits && part) {
            session.chooseConvert(true);
            QVERIFY(session.convertOnApply());
            session.chooseConvert(false);
            QVERIFY(QSettings{}.value(QStringLiteral("properties/actions/split")).toBool());
        }
        QVERIFY(!QSettings{}.value(QStringLiteral("properties/actions/convert")).toBool());
    }
}

// Two discs with a file of one name, converted with a folder cover staged. An
// Apply that is refused leaves nothing beside the originals and can be made
// again; undone, what was made leaves the music too, and closing drops it.
void BenchMainWindowTest::Convert::whatIsConvertedIsPutInPlaceOnlyByApply() {
    for (const auto* action : {"rename-files", "move-files", "replaygain", "convert"}) {
        QSettings{}.setValue(QStringLiteral("properties/actions/") + QLatin1String(action), false);
    }
    QSettings{}.setValue(QLatin1String(SettingsKeys::artwork_folder_image_key), true);
    const auto restore = qScopeGuard(
        [] { QSettings{}.remove(QLatin1String(SettingsKeys::artwork_folder_image_key)); });
    QTemporaryDir media;
    QVERIFY(media.isValid());
    std::vector<std::string> originals;
    for (const auto* disc : {"Disc 1", "Disc 2"}) {
        QVERIFY(QDir{media.path()}.mkpath(QLatin1String(disc)));
        const auto path = media.filePath(QLatin1String(disc) + QStringLiteral("/tune.flac"));
        QVERIFY(materialize_audio_fixture(QStringLiteral("art-tone-flac.b64"), path));
        originals.push_back(QFile::encodeName(path).toStdString());
    }
    const auto save_cover = [](const QString& path, const QColor& colour) {
        QImage cover{40, 40, QImage::Format_RGB32};
        cover.fill(colour);
        return cover.save(path);
    };
    const auto is_blue = [](const QString& path) {
        return QImage{path}.pixelColor(5, 5).blue() > 128;
    };
    const auto picked = media.filePath(QStringLiteral("picked.png"));
    QVERIFY(save_cover(picked, Qt::yellow));
    // The folder covers there are replaced. A file is in the way of the name
    // the layout gives.
    for (const auto* disc : {"Disc 1", "Disc 2"}) {
        QVERIFY(save_cover(media.filePath(QLatin1String(disc) + QStringLiteral("/cover.jpg")),
                           Qt::blue));
    }
    QFile in_the_way{media.filePath(QStringLiteral("Disc 2/taken.flac"))};
    QVERIFY(in_the_way.open(QIODevice::WriteOnly));
    in_the_way.close();
    const auto files_in = [&media](const QString& disc) {
        return QDir{media.filePath(disc)}.entryList(QDir::Files | QDir::Hidden, QDir::Name);
    };
    const auto disc_1 = files_in(QStringLiteral("Disc 1"));
    const auto disc_2 = files_in(QStringLiteral("Disc 2"));
    const auto held = [] {
        std::error_code none;
        const auto folder = core::engine_state_directory() / "converted";
        return std::filesystem::exists(folder, none) && !std::filesystem::is_empty(folder, none);
    };

    BenchMainWindow window;
    window.show();
    QTRY_VERIFY(window.workspace_->lists_restored_);
    bool saved = false;
    window.workspace_->preset_service_->saveOutputLayoutProfile(
        persistence::SavedOutputLayoutProfile{
            .id = core::StableId::random(),
            .profile = operations::OutputLayoutProfile{.schema_version = 1U,
                                                       .name = "In the way",
                                                       .dialect = {},
                                                       .relative_directory_expression = {},
                                                       .basename_expression = "taken",
                                                       .sanitization_policy = {"linux", 1U}}},
        [&saved](const QString& error) { saved = error.isEmpty(); });
    QTRY_VERIFY(saved);
    window.workspace_->openLocalPaths(originals);
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("bench-tabs"));
    QTRY_COMPARE(tabs->count(), 1);
    auto* view = qobject_cast<QTableView*>(tabs->currentWidget());
    QTRY_COMPARE_WITH_TIMEOUT(view->model()->rowCount(), 2, 5'000);
    view->selectAll();
    QTRY_VERIFY_WITH_TIMEOUT(window.localEngine().does_file_work, 10'000);
    window.findChild<QAction*>(QStringLiteral("action-track-properties"))->trigger();
    auto* properties = window.findChild<QDialog*>(QStringLiteral("bench-metadata-properties"));
    QVERIFY(properties != nullptr);
    TaggerSession* session = nullptr;
    ArtworkSession* artwork = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT((session = properties->findChild<TaggerSession*>()) != nullptr &&
                                 (artwork = properties->findChild<ArtworkSession*>()) != nullptr &&
                                 session->convertAvailable() && session->renameAvailable(),
                             10'000);
    session->chooseRename(true);
    session->chooseConvert(true);
    const auto presets = session->encoderPresets();
    const auto flac =
        std::ranges::find(presets, QStringLiteral("flac"), &TaggerSession::Choice::id);
    QVERIFY(flac != presets.end());
    session->selectEncoderPreset(static_cast<int>(std::distance(presets.begin(), flac)));
    artwork->setActive(true);
    QTRY_VERIFY_WITH_TIMEOUT(artwork->canAdd(), 10'000);
    artwork->stageFrontCover(picked);
    QTRY_VERIFY(session->canApply());
    session->startWritePlan();

    QDialog* feedback = nullptr;
    QTRY_VERIFY2_WITH_TIMEOUT((feedback = properties->findChild<QDialog*>(
                                   QStringLiteral("bench-preparation-feedback"))) != nullptr,
                              qPrintable(session->status()), 30'000);
    feedback->close();
    QCOMPARE(files_in(QStringLiteral("Disc 1")), disc_1);
    QCOMPARE(files_in(QStringLiteral("Disc 2")), disc_2);
    QVERIFY(held());

    // Again, under the names they have.
    session->chooseRename(false);
    QTRY_VERIFY(session->canApply());
    session->startWritePlan();
    QDialogButtonBox* review = nullptr;
    QTRY_VERIFY2_WITH_TIMEOUT((review = properties->findChild<QDialogButtonBox*>(
                                   QStringLiteral("bench-folder-cover-review-buttons"))) != nullptr,
                              qPrintable(session->status()), 10'000);
    review->button(QDialogButtonBox::Save)->click();
    QTRY_VERIFY2_WITH_TIMEOUT(session->canUndoWrite(), qPrintable(session->status()), 10'000);
    const auto name = QStringLiteral("tune (%1).flac").arg(flac->name);
    for (const auto* disc : {"Disc 1", "Disc 2"}) {
        const auto folder = media.filePath(QLatin1String(disc));
        const auto made = metadata::read_local_artwork_inventory(
            QFile::encodeName(folder + QLatin1Char('/') + name).toStdString());
        QVERIFY(made.has_value());
        QVERIFY(std::ranges::any_of(made->items, [](const auto& item) {
            return item.role == metadata::ArtworkRole::front && item.width == 40U;
        }));
        QVERIFY(QFile::exists(folder + QStringLiteral("/cover.jpg")));
        QVERIFY(!is_blue(folder + QStringLiteral("/cover.jpg")));
    }

    session->undoWrite();
    QTRY_VERIFY_WITH_TIMEOUT(!session->undoingWrite() && !session->readingWritten(), 10'000);
    QCOMPARE(files_in(QStringLiteral("Disc 1")), disc_1);
    QCOMPARE(files_in(QStringLiteral("Disc 2")), disc_2);
    QVERIFY(is_blue(media.filePath(QStringLiteral("Disc 1/cover.jpg"))));
    QVERIFY(held());
    // And once more: what was undone is still there to put in place.
    QTRY_VERIFY(session->canApply());
    session->startWritePlan();
    const auto placed = media.filePath(QStringLiteral("Disc 2/") + name);
    QTRY_VERIFY2_WITH_TIMEOUT(QFile::exists(placed), qPrintable(session->status()), 10'000);
    QVERIFY(window_test::closeTaggerAfterWrite(window, 30'000));
    QTRY_VERIFY_WITH_TIMEOUT(!held(), 10'000);
    QVERIFY(QFile::exists(placed));
    QVERIFY(QFile::exists(QFile::decodeName(QByteArray::fromStdString(originals.front()))));
}

} // namespace trackknife::bench

MELODY_QTEST_SHARDED_MAIN(trackknife::bench::BenchMainWindowTest::Convert)

#include "window_convert_test.moc"
