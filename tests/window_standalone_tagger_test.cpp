// SPDX-License-Identifier: GPL-3.0-only
#include "window_test.hpp"

#include "bench/tagger_launcher.hpp"
#include "trackknife/core/engine_state.hpp"
#include "trackknife/engine/catalogue.hpp"

#include <QDialogButtonBox>
#include <QFutureWatcher>
#include <QListWidget>

namespace trackknife::bench {
namespace {

MetadataPropertiesDialog* visibleEditor(MetadataPropertiesDialog* except = nullptr) {
    for (auto* widget : QApplication::topLevelWidgets()) {
        auto* editor = qobject_cast<MetadataPropertiesDialog*>(widget);
        if (editor && editor != except && editor->isVisible())
            return editor;
    }
    return nullptr;
}

} // namespace

class StandaloneTaggerTest final : public window_test::Fixture {
    Q_OBJECT
  private slots:
    void folderEditsAndUndoesWithoutImporting();
    void editorsKeepTheirOwnSelection();
    void cancelledOpenDoesNotReplaceNextSelection();
    void keepsItsOwnChoicesAndATypedDestination();
};

void StandaloneTaggerTest::folderEditsAndUndoesWithoutImporting() {
    QTemporaryDir media;
    QVERIFY(media.isValid());
    const auto path = media.filePath(QStringLiteral("track.flac"));
    QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-flac.b64"), path));
    const auto raw = QFile::encodeName(path).toStdString();
    const auto original = metadata::read_local_metadata(raw);
    QVERIFY(original);
    PresetService presets{core::presets_database_path()};
    TaggerLauncher launcher{presets};
    launcher.openFiles({QFile::encodeName(media.path()).toStdString()});
    QTRY_VERIFY_WITH_TIMEOUT(visibleEditor(), 10000);
    QPointer<MetadataPropertiesDialog> editor{visibleEditor()};
    QVERIFY(!launcher.isVisible());
    QVERIFY(editor->testAttribute(Qt::WA_QuitOnClose));
    auto* session = editor->findChild<TaggerSession*>();
    QVERIFY(session);
    QTRY_VERIFY(session->ready() && !session->provisional());
    const auto& selection = session->gridModel()->selection();
    QCOMPARE(selection.item_count(), 1U);
    QCOMPARE(selection.source(0).raw_path, raw);
    QVERIFY(selection.source(0).source_revision);
    QCOMPARE(selection.source(0).baseline.effective_values("title"),
             original->document.effective_values("title"));
    auto* model = session->aggregateModel();
    const auto title = model->fieldRow(QStringLiteral("title"));
    QVERIFY(title);
    QVERIFY(model->setData(model->index(*title, 2), QStringLiteral("A standalone write"),
                           Qt::EditRole));
    auto* apply = editor->findChild<QPushButton*>(QStringLiteral("bench-metadata-apply-changes"));
    QVERIFY(apply);
    QTRY_VERIFY(apply->isEnabled());
    apply->click();
    QTRY_VERIFY_WITH_TIMEOUT(session->hasUndoableWrite() && !session->readingWritten(), 10000);
    const auto after = metadata::read_local_metadata(raw);
    QVERIFY(after);
    QCOMPARE(after->document.effective_values("title"),
             (std::vector<std::string>{"A standalone write"}));
    session->undoWrite();
    QTRY_VERIFY_WITH_TIMEOUT(!session->hasUndoableWrite() && !session->readingWritten(), 10000);
    const auto restored = metadata::read_local_metadata(raw);
    QVERIFY(restored);
    QCOMPARE(restored->document.effective_values("title"),
             original->document.effective_values("title"));
    editor->close();
    QTRY_VERIFY(!editor);
    const auto roots = CatalogueSource{}.open()->roots();
    QVERIFY(roots && roots->empty());
}

void StandaloneTaggerTest::editorsKeepTheirOwnSelection() {
    QTemporaryDir media;
    const auto path = media.filePath(QStringLiteral("first.flac"));
    const auto second = media.filePath(QStringLiteral("other.flac"));
    QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-flac.b64"), path));
    QVERIFY(QFile::copy(path, second));
    const auto original = QFile::encodeName(path).toStdString();
#ifdef __APPLE__
    const auto& raw = original;
#else
    const auto raw = original + std::string{"-\xff.flac"};
    std::filesystem::rename(original, raw);
#endif
    PresetService presets{core::presets_database_path()};
    TaggerLauncher launcher{presets};
    launcher.openFiles({raw});
    QTRY_VERIFY(visibleEditor());
    QPointer<MetadataPropertiesDialog> first{visibleEditor()};
    auto* first_session = first->findChild<TaggerSession*>();
    QTRY_VERIFY(first_session && first_session->ready() && !first_session->provisional());
    QCOMPARE(first_session->gridModel()->selection().source(0).raw_path, raw);
    QVERIFY(first_session->gridModel()->selection().source(0).source_revision);
    launcher.openFiles({QFile::encodeName(second).toStdString()});
    QTRY_VERIFY(visibleEditor(first));
    QPointer<MetadataPropertiesDialog> other{visibleEditor(first)};
    auto* session = other->findChild<TaggerSession*>();
    QTRY_VERIFY(session && session->ready() && !session->provisional());
    QCOMPARE(session->gridModel()->selection().source(0).raw_path,
             QFile::encodeName(second).toStdString());
    auto* settings = other->findChild<QPushButton*>(QStringLiteral("tagger-settings"));
    QVERIFY(settings);
    settings->click();
    auto* dialog = other->findChild<SettingsDialog*>();
    QVERIFY(dialog);
    auto* pages = dialog->findChild<QListWidget*>(QStringLiteral("bench-settings-pages"));
    QVERIFY(pages);
    QCOMPARE(pages->count(), 3);
    const auto key = QLatin1String(SettingsKeys::library_engine_key);
    QSettings{}.setValue(key, QStringLiteral("changed-elsewhere"));
    auto* buttons = dialog->findChild<QDialogButtonBox*>(QStringLiteral("bench-settings-buttons"));
    QVERIFY(buttons);
    buttons->button(QDialogButtonBox::Save)->click();
    QCOMPARE(QSettings{}.value(key).toString(), QStringLiteral("changed-elsewhere"));
    other->close();
    QTRY_VERIFY(!other);
    QVERIFY(first->isVisible());
    QCOMPARE(first_session->gridModel()->selection().source(0).raw_path, raw);
    first->close();
    QTRY_VERIFY(!first);
}

void StandaloneTaggerTest::cancelledOpenDoesNotReplaceNextSelection() {
    QTemporaryDir media;
    const auto path = media.filePath(QStringLiteral("second.flac"));
    QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-flac.b64"), path));
    PresetService presets{core::presets_database_path()};
    TaggerLauncher launcher{presets};
    const auto cancelled = media.filePath(QStringLiteral("first.flac"));
    QVERIFY(QFile::copy(path, cancelled));
    launcher.openFiles({cancelled.toStdString()});
    launcher.close();
    launcher.openFiles({path.toStdString()});
    QTRY_VERIFY(visibleEditor());
    QPointer<MetadataPropertiesDialog> editor{visibleEditor()};
    QTRY_VERIFY(launcher.findChildren<QFutureWatcherBase*>().isEmpty());
    auto* session = editor->findChild<TaggerSession*>();
    QTRY_VERIFY(session && session->ready() && !session->provisional());
    QCOMPARE(session->gridModel()->selection().source(0).raw_path, path.toStdString());
    QVERIFY(!visibleEditor(editor));
    editor->close();
    QTRY_VERIFY(!editor);
}

// What Apply was last set to here is not what Melody's own tagger is set to;
// and the folder typed for a move destination is the one saved.
void StandaloneTaggerTest::keepsItsOwnChoicesAndATypedDestination() {
    QTemporaryDir media;
    const auto path = media.filePath(QStringLiteral("track.flac"));
    QVERIFY(materialize_audio_fixture(QStringLiteral("rich-metadata-flac.b64"), path));
    const auto rename = QStringLiteral("properties/actions/rename-files");
    QSettings{}.setValue(rename, true);
    PresetService presets{core::presets_database_path()};
    TaggerLauncher launcher{presets};
    launcher.openFiles({QFile::encodeName(path).toStdString()});
    QTRY_VERIFY(visibleEditor());
    QPointer<MetadataPropertiesDialog> editor{visibleEditor()};
    auto* session = editor->findChild<TaggerSession*>();
    QTRY_VERIFY(session && session->ready() && !session->provisional());
    QVERIFY(!session->renameFiles());
    session->chooseReplayGain(true);
    QVERIFY(QSettings{}.value(QStringLiteral("tagger/actions/replaygain")).toBool());
    QVERIFY(!QSettings{}.contains(QStringLiteral("properties/actions/replaygain")));
    QVERIFY(QSettings{}.value(rename).toBool());

    emit editor->openDestinationsRequested();
    auto* dialog = editor->findChild<SettingsDialog*>();
    QVERIFY(dialog);
    auto* name = dialog->findChild<QLineEdit*>(QStringLiteral("bench-destination-name"));
    auto* root = dialog->findChild<QLineEdit*>(QStringLiteral("bench-destination-root"));
    auto* save = dialog->findChild<QPushButton*>(QStringLiteral("bench-destination-save"));
    QVERIFY(name && root && save);
    QTRY_VERIFY(root->isEnabled());
    name->setText(QStringLiteral("Rips"));
    const auto folder = media.filePath(QStringLiteral("Rips"));
    root->clear();
    QTest::keyClicks(root, folder);
    QCOMPARE(root->text(), folder);
    QVERIFY(save->isEnabled());
    save->click();
    QTRY_COMPARE(session->destinations().size(), 1U);
    QCOMPARE(session->destinations().front().name, QStringLiteral("Rips"));
    session->selectDestination(0);
    QCOMPARE(session->moveFolderStart(), QFile::encodeName(folder).toStdString());
    dialog->close();
    editor->close();
    QTRY_VERIFY(!editor);
    QSettings{}.remove(QStringLiteral("properties/actions"));
    QSettings{}.remove(QStringLiteral("tagger/actions"));
}
} // namespace trackknife::bench

QTEST_MAIN(trackknife::bench::StandaloneTaggerTest)
#include "window_standalone_tagger_test.moc"
