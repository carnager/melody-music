// SPDX-License-Identifier: GPL-3.0-only

#include "uicommon/track_view_layout.hpp"

#include <QTest>

namespace trackknife::ui {

class TrackViewLayoutTest final : public QObject {
    Q_OBJECT

  private slots:
    void roundTripsPresentationAndColumns();
    void appendsNewlyRegisteredColumnsHidden();
    void rejectsInvalidLayouts_data();
    void rejectsInvalidLayouts();
};

void TrackViewLayoutTest::roundTripsPresentationAndColumns() {
    const TrackViewLayout expected{
        .schema_version = track_view_layout_schema_version,
        .presentation = TrackViewPresentation::albums_side_artwork,
        .columns = {{.id = QStringLiteral("artwork"), .width = 118, .visible = true},
                    {.id = QStringLiteral("artist"), .width = 190, .visible = true},
                    {.id = QStringLiteral("title"), .width = 280, .visible = true},
                    {.id = QStringLiteral("date"), .width = 72, .visible = false},
                    // An expression column's id is its view's own.
                    {.id = QStringLiteral("expression-1"), .width = 140, .visible = true}},
        .view = QStringLiteral("view-1"),
        .arranged = true,
        // Folded groups by key, an album's with its separators.
        .collapsed = {QStringLiteral("Artist") + QChar::Null + QStringLiteral("Album"),
                      QStringLiteral("Label")},
    };
    QString error;
    const auto decoded =
        deserializeTrackViewLayout(serializeTrackViewLayout(expected),
                                   {QStringLiteral("artwork"), QStringLiteral("artist"),
                                    QStringLiteral("title"), QStringLiteral("date")},
                                   &error);
    QVERIFY2(decoded.has_value(), qPrintable(error));
    QCOMPARE(*decoded, expected);
}

void TrackViewLayoutTest::appendsNewlyRegisteredColumnsHidden() {
    // A layout saved before a column was registered migrates by
    // appending the new column hidden instead of falling back wholesale.
    QString error;
    const auto decoded = deserializeTrackViewLayout(
        QByteArray{R"({"schema":3,"presentation":"plain-columns","view":"plain-columns",)"
                   R"("columns":[{"id":"artist","width":100,"visible":true}]})"},
        {QStringLiteral("artist"), QStringLiteral("rating"), QStringLiteral("play-count"),
         QStringLiteral("last-played")},
        &error);
    QVERIFY2(decoded.has_value(), qPrintable(error));
    QCOMPARE(decoded->columns.size(), 4U);
    QCOMPARE(decoded->columns[1].id, QStringLiteral("rating"));
    QCOMPARE(decoded->columns[2].id, QStringLiteral("play-count"));
    QCOMPARE(decoded->columns[3].id, QStringLiteral("last-played"));
    for (std::size_t n = 1; n < decoded->columns.size(); ++n)
        QVERIFY(!decoded->columns[n].visible);
}

void TrackViewLayoutTest::rejectsInvalidLayouts_data() {
    QTest::addColumn<QByteArray>("json");
    const auto layout = [](const char* rest) {
        return QByteArray{R"({"schema":3,"presentation":"plain-columns","view":"plain-columns",)"} +
               rest;
    };
    QTest::newRow("malformed") << QByteArray{"{"};
    QTest::newRow("older") << QByteArray{
        R"({"schema":2,"presentation":"plain-columns","columns":[{"id":"artist","width":100,"visible":true}]})"};
    QTest::newRow("future") << QByteArray{
        R"({"schema":4,"presentation":"plain-columns","view":"plain-columns","columns":[]})"};
    QTest::newRow("no-view") << QByteArray{
        R"({"schema":3,"presentation":"plain-columns","columns":[{"id":"artist","width":100,"visible":true}]})"};
    QTest::newRow("unknown-presentation")
        << QByteArray{R"({"schema":3,"presentation":"tiles","view":"plain-columns","columns":[]})"};
    QTest::newRow("duplicate-column") << layout(
        R"("columns":[{"id":"artist","width":100,"visible":true},{"id":"artist","width":100,"visible":true}]})");
    QTest::newRow("fractional-width") << layout(
        R"("columns":[{"id":"artist","width":100.5,"visible":true},{"id":"title","width":100,"visible":true}]})");
    QTest::newRow("narrow-column") << layout(
        R"("columns":[{"id":"artist","width":1,"visible":true},{"id":"title","width":100,"visible":true}]})");
    QTest::newRow("all-hidden") << layout(
        R"("columns":[{"id":"artist","width":100,"visible":false},{"id":"title","width":100,"visible":false}]})");
}

void TrackViewLayoutTest::rejectsInvalidLayouts() {
    QFETCH(QByteArray, json);
    QString error;
    const auto decoded = deserializeTrackViewLayout(
        json, {QStringLiteral("artist"), QStringLiteral("title")}, &error);
    QVERIFY(!decoded.has_value());
    QVERIFY(!error.isEmpty());
}

} // namespace trackknife::ui

QTEST_APPLESS_MAIN(trackknife::ui::TrackViewLayoutTest)

#include "track_view_layout_test.moc"
