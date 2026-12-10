// SPDX-License-Identifier: GPL-3.0-only

// The window test: the lyrics panel following the position.

#include "window_test.hpp"

namespace trackknife::bench {

class BenchMainWindowTest::Panels final : public window_test::Fixture {
    Q_OBJECT

  private slots:
    void lyricsPanelFollowsThePosition();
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

} // namespace trackknife::bench

MELODY_QTEST_SHARDED_MAIN(trackknife::bench::BenchMainWindowTest::Panels)

#include "window_panels_test.moc"
