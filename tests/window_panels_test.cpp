// SPDX-License-Identifier: GPL-3.0-only

// The window test: the lyrics panel following the position.

#include "window_test.hpp"

#include "bench/metadata_text_section.hpp"

#include <QPlainTextEdit>

namespace trackknife::bench {

class BenchMainWindowTest::Panels final : public window_test::Fixture {
    Q_OBJECT

  private slots:
    void lyricsPanelFollowsThePosition();
    void lyricsPanelActionsAndTaggerPrefill();
};

// The line being sung is highlighted, carried on between the
// engine's reports while it plays, and a click on a line seeks there.
void BenchMainWindowTest::Panels::lyricsPanelFollowsThePosition() {
    LyricsPanel panel;
    panel.resize(300, 400);
    panel.show();
    auto* lines = panel.findChild<QListWidget*>(QStringLiteral("lyrics-lines"));
    QVERIFY(lines != nullptr);

    metadata::Lyrics synced{
        .source = "sidecar", .synced = true, .lines = {}, .declared_length_ms = {}};
    for (const auto& [time, text] : {std::pair{1'000, "One"}, std::pair{2'000, "Two"},
                                     std::pair{3'000, ""}, std::pair{60'000, "Late"}}) {
        synced.lines.push_back({.time_ms = time, .text = text});
    }
    panel.showLyrics(synced);
    panel.setPosition(500, false);
    QCOMPARE(panel.currentLine(), -1);
    panel.setPosition(1'200, false);
    QCOMPARE(panel.currentLine(), 0);
    // Playing, the same report moves on by itself, refreshed as the
    // window's transport timer does.
    QTRY_VERIFY_WITH_TIMEOUT((panel.setPosition(1'900, true), panel.currentLine() == 1), 2'000);
    // Paused, it stays; a seek far on jumps there.
    panel.setPosition(2'500, false);
    QCOMPARE(panel.currentLine(), 1);
    panel.setPosition(3'100, false);
    QCOMPARE(panel.currentLine(), 2);
    panel.setPosition(61'000, false);
    QCOMPARE(panel.currentLine(), 3);

    // A seek asked for here moves the highlight at once; reports from
    // before it, still on their way, are not believed; one that agrees is.
    panel.seekTo(1'500);
    QCOMPARE(panel.currentLine(), 0);
    panel.setPosition(61'000, false);
    QCOMPARE(panel.currentLine(), 0);
    panel.setPosition(1'550, false);
    QCOMPARE(panel.currentLine(), 0);
    // A seek made elsewhere -- far from what the clock says -- is followed.
    panel.setPosition(2'200, false);
    QCOMPARE(panel.currentLine(), 1);
    // Playing, a report a little behind the clock does not pull it back.
    panel.setPosition(2'000, true);
    QTRY_VERIFY_WITH_TIMEOUT((panel.setPosition(2'000, true), panel.position() >= 2'250), 2'000);
    const auto before_late_report = panel.position();
    panel.setPosition(before_late_report - 200, true);
    QVERIFY(panel.position() >= before_late_report);
    panel.setPosition(0, false);

    QSignalSpy seeks{&panel, &LyricsPanel::seekRequested};
    QTest::mouseClick(lines->viewport(), Qt::LeftButton, {},
                      lines->visualItemRect(lines->item(1)).center());
    QCOMPARE(seeks.size(), 1);
    QCOMPARE(seeks.front().front().toLongLong(), qint64{2'000});

    // Plain lyrics: text, nothing highlighted, a click seeks nowhere.
    panel.showLyrics({.source = "tag:LYRICS",
                      .synced = false,
                      .lines = {{.time_ms = std::nullopt, .text = "Words"}},
                      .declared_length_ms = {}});
    panel.setPosition(5'000, true);
    QCOMPARE(panel.currentLine(), -1);
    QTest::mouseClick(lines->viewport(), Qt::LeftButton, {},
                      lines->visualItemRect(lines->item(0)).center());
    QCOMPARE(seeks.size(), 1);
}

void BenchMainWindowTest::Panels::lyricsPanelActionsAndTaggerPrefill() {
    LyricsPanel panel;
    panel.resize(300, 400);
    panel.show();

    auto* actions_button = panel.findChild<QToolButton*>(QStringLiteral("lyrics-actions"));
    auto* empty_page = panel.findChild<QWidget*>(QStringLiteral("lyrics-no-lyrics"));
    auto* google_button = panel.findChild<QPushButton*>(QStringLiteral("lyrics-search-google"));
    auto* paste_button = panel.findChild<QPushButton*>(QStringLiteral("lyrics-paste"));
    auto* edit_button = panel.findChild<QPushButton*>(QStringLiteral("lyrics-edit-tags"));
    auto* edit_action = panel.findChild<QAction*>(QStringLiteral("lyrics-action-edit-tags"));
    QVERIFY(actions_button != nullptr);
    QVERIFY(empty_page != nullptr);
    QVERIFY(google_button != nullptr);
    QVERIFY(paste_button != nullptr);
    QVERIFY(edit_button != nullptr);
    QVERIFY(edit_action != nullptr);

    // Nothing playing: header actions stay hidden, empty-state buttons stay hidden.
    QVERIFY(!actions_button->isVisible());
    QVERIFY(!empty_page->isVisible());

    // Playing with no lyrics: actions visible and buttons emit their signals.
    panel.setTrackAvailable(true);
    panel.showNoLyrics(QStringLiteral("No lyrics"));
    QVERIFY(actions_button->isVisible());
    QVERIFY(empty_page->isVisible());

    QSignalSpy google_spy{&panel, &LyricsPanel::searchGoogleRequested};
    QSignalSpy paste_spy{&panel, &LyricsPanel::pasteLyricsRequested};
    QSignalSpy edit_spy{&panel, &LyricsPanel::editInTaggerRequested};
    google_button->click();
    paste_button->click();
    edit_button->click();
    QCOMPARE(google_spy.size(), 1);
    QCOMPARE(paste_spy.size(), 1);
    QCOMPARE(edit_spy.size(), 1);

    // Plugin lyrics hide the empty state and offer "Save to tags…"; tag lyrics
    // offer "Edit in tag editor…".
    panel.showLyrics({.source = "plugin:LRCLIB",
                      .synced = false,
                      .lines = {{.time_ms = std::nullopt, .text = "Line"}},
                      .declared_length_ms = {}});
    QVERIFY(!empty_page->isVisible());
    QCOMPARE(edit_action->text(), QStringLiteral("Save to tags\u2026"));

    panel.showLyrics({.source = "tag:LYRICS",
                      .synced = false,
                      .lines = {{.time_ms = std::nullopt, .text = "Line"}},
                      .declared_length_ms = {}});
    QCOMPARE(edit_action->text(), QStringLiteral("Edit in tag editor\u2026"));

    // Opening the tag editor with editLyricsOnceRead adds LYRICS and opens the
    // Text tab beside Artwork with the pre-filled text staged and ready to
    // clean, compare, or edit alongside any other multiline or custom field.
    const auto reader = [](const std::size_t index) -> std::optional<MetadataPropertiesSource> {
        if (index > 1U) {
            return std::nullopt;
        }
        metadata::MetadataDocument doc;
        doc.fields.push_back(metadata::MetadataField{
            .canonical_name = "artist",
            .native_name = "ARTIST",
            .values = {"Alice in Chains"},
            .qualifier = {},
            .provenance = metadata::FieldProvenance::embedded,
        });
        doc.fields.push_back(metadata::MetadataField{
            .canonical_name = "title",
            .native_name = "TITLE",
            .values = {index == 0U ? "Them Bones" : "Dam That River"},
            .qualifier = {},
            .provenance = metadata::FieldProvenance::embedded,
        });
        doc.fields.push_back(metadata::MetadataField{
            .canonical_name = "comment",
            .native_name = "COMMENT",
            .values = {index == 0U ? "Original line 1\nOriginal line 2" : "Second track note"},
            .qualifier = {},
            .provenance = metadata::FieldProvenance::embedded,
        });
        return MetadataPropertiesSource{
            .source =
                metadata::StagedMetadataSource{
                    .raw_path = index == 0U ? "/music/01.flac" : "/music/02.flac",
                    .source_revision = std::nullopt,
                    .baseline = std::move(doc),
                },
            .track_label =
                index == 0U ? QStringLiteral("Them Bones") : QStringLiteral("Dam That River"),
        };
    };
    MetadataPropertiesDialog dialog(1U, reader, Workspace::taggerFields(), TaggerServices{});
    dialog.resize(760, 520);
    dialog.show();
    const auto expected = QStringLiteral("  First line  \n\n\nSecond line  ");
    dialog.editLyricsOnceRead(QStringLiteral("LYRICS"), expected);
    QTabWidget* tabs = nullptr;
    QPlainTextEdit* editor = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT((tabs = dialog.findChild<QTabWidget*>(
                                  QStringLiteral("bench-metadata-sections"))) != nullptr &&
                                 (editor = dialog.findChild<QPlainTextEdit*>(
                                      QStringLiteral("bench-metadata-text-editor"))) != nullptr &&
                                 editor->toPlainText() == expected,
                             5'000);
    QCOMPARE(tabs->tabText(tabs->currentIndex()), QStringLiteral("Text"));

    auto* original =
        dialog.findChild<QPlainTextEdit*>(QStringLiteral("bench-metadata-text-original"));
    auto* clean_btn = dialog.findChild<QPushButton*>(QStringLiteral("bench-metadata-text-clean"));
    auto* compare_btn =
        dialog.findChild<QPushButton*>(QStringLiteral("bench-metadata-text-compare"));
    auto* google_btn = dialog.findChild<QPushButton*>(QStringLiteral("bench-metadata-text-google"));
    QVERIFY(original != nullptr);
    QVERIFY(clean_btn != nullptr);
    QVERIFY(compare_btn != nullptr);
    QVERIFY(google_btn != nullptr);
    QVERIFY(google_btn->isVisible());
    QVERIFY(!original->isVisible());

    // Compare original shows the original viewer; Clean tidies the draft live.
    compare_btn->click();
    QVERIFY(original->isVisible());
    clean_btn->click();
    QCOMPARE(editor->toPlainText(), QStringLiteral("First line\n\nSecond line"));

    auto* fields_view = dialog.findChild<QTableView*>(QStringLiteral("bench-metadata-fields"));
    QVERIFY(fields_view != nullptr);
    const auto lyrics_draft = fields_view->currentIndex();
    QCOMPARE(lyrics_draft.data(metadata_cell_values_role).toStringList(),
             QStringList{QStringLiteral("First line\n\nSecond line")});

    // Switching to Comment via its chip hides the lyrics-only Google button and
    // loads the track's existing multiline comment.
    auto* comment_chip =
        dialog.findChild<QPushButton*>(QStringLiteral("bench-metadata-text-chip-comment"));
    QVERIFY(comment_chip != nullptr);
    comment_chip->click();
    QVERIFY(!google_btn->isVisible());
    QCOMPARE(editor->toPlainText(), QStringLiteral("Original line 1\nOriginal line 2"));

    // Double-clicking a multiline field in Fields jumps back to it on the Text tab.
    tabs->setCurrentIndex(0);
    emit fields_view->doubleClicked(lyrics_draft);
    QCOMPARE(tabs->tabText(tabs->currentIndex()), QStringLiteral("Text"));
    QCOMPARE(editor->toPlainText(), QStringLiteral("First line\n\nSecond line"));

    // Arbitrary custom multiline fields can be created and edited directly in the Text tab.
    auto* text_section =
        dialog.findChild<MetadataTextSection*>(QStringLiteral("bench-metadata-text-section"));
    QVERIFY(text_section != nullptr);
    text_section->selectField(QStringLiteral("MY_NOTES"), QStringLiteral("Custom 1\nCustom 2"));
    QCOMPARE(editor->toPlainText(), QStringLiteral("Custom 1\nCustom 2"));
    QVERIFY(dialog.findChild<QPushButton*>(QStringLiteral("bench-metadata-text-chip-my_notes")) !=
            nullptr);
}

} // namespace trackknife::bench

MELODY_QTEST_SHARDED_MAIN(trackknife::bench::BenchMainWindowTest::Panels)

#include "window_panels_test.moc"
