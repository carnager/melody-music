// SPDX-License-Identifier: GPL-3.0-only
#include "bench/lastfm_service.hpp"
#include <QFile>
#include <QJsonDocument>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QUrlQuery>
using namespace trackknife::bench;

class LastFmServiceTest final : public QObject {
    Q_OBJECT
  private slots:
    void accountAndPersistence();
};
void LastFmServiceTest::accountAndPersistence() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = directory.filePath("lastfm.json");
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    QUrl endpoint(QStringLiteral("http://127.0.0.1:%1/").arg(server.serverPort()));
    QList<QUrlQuery> requests;
    bool approved = false;
    connect(&server, &QTcpServer::newConnection, this, [&] {
        while (server.hasPendingConnections()) {
            auto* socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            connect(socket, &QTcpSocket::readyRead, socket, [&, socket] {
                auto bytes = socket->property("request").toByteArray() + socket->readAll();
                socket->setProperty("request", bytes);
                const auto split = bytes.indexOf("\r\n\r\n");
                if (split < 0)
                    return;
                int length = 0;
                for (const auto& line : bytes.left(split).split('\n'))
                    if (line.toLower().startsWith("content-length:"))
                        length = line.mid(15).trimmed().toInt();
                if (bytes.size() < split + 4 + length || socket->property("done").toBool())
                    return;
                socket->setProperty("done", true);
                const auto request_line = bytes.left(bytes.indexOf("\r\n")).split(' ');
                const auto get = request_line[0] == "GET";
                QUrlQuery query = get ? QUrlQuery(QUrl::fromEncoded(request_line[1]))
                                      : QUrlQuery(QString::fromUtf8(bytes.mid(split + 4, length)));
                requests.append(query);
                QMap<QString, QString> params;
                for (const auto& pair : query.queryItems(QUrl::FullyDecoded))
                    params.insert(pair.first, pair.second);
                const auto method = params.value("method");
                if (method == "track.getInfo") {
                    QVERIFY(get);
                    QVERIFY(!params.contains("sk"));
                    QVERIFY(!params.contains("api_sig"));
                    QCOMPARE(params.value("username"), QStringLiteral("listener"));
                    QCOMPARE(params.value("artist"), QStringLiteral("Björk & A"));
                    QCOMPARE(params.value("track"), QStringLiteral("A + B"));
                } else {
                    QVERIFY(!get);
                    QCOMPARE(params.value("api_sig").toLatin1(),
                             lastFmSignature(params, QString(32, 'b')));
                }
                QByteArray response = "{}";
                if (method == "auth.getToken")
                    response = R"({"token":"TOKEN"})";
                if (method == "auth.getSession")
                    response =
                        approved ? QByteArray(R"({"session":{"name":"listener","key":"SESSION"}})")
                                 : QByteArray(R"({"error":14})");
                if (method == "track.getInfo")
                    response = R"({"track":{"userloved":"1"}})";
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: "
                              "close\r\nContent-Length: " +
                              QByteArray::number(response.size()) + "\r\n\r\n" + response);
                socket->disconnectFromHost();
            });
        }
    });
    {
        LastFmService service(path, nullptr, endpoint);
        QSignalSpy spy(&service, &LastFmService::completed);
        service.execute("begin", {QString(32, 'a'), QString(32, 'b')});
        QTRY_COMPARE(spy.size(), 1);
        QCOMPARE(spy.last()[2].toString(), QString{});
        QVERIFY(spy.last()[1].toJsonObject().value("url").toString().contains("TOKEN"));
        service.execute("finish");
        QTRY_COMPARE(spy.size(), 2);
        QCOMPARE(spy.last()[2].toString(), QString{});
        QVERIFY(spy.last()[1].toJsonObject().value("authorization_pending").toBool());
        spy.removeLast();
        approved = true;
        service.execute("finish");
        QTRY_COMPARE(spy.size(), 2);
        QCOMPARE(spy.last()[2].toString(), QString{});
        QVERIFY(spy.last()[1].toJsonObject().value("connected").toBool());
        service.execute("begin");
        QTRY_COMPARE(spy.size(), 3);
        QCOMPARE(spy.last()[2].toString(), QString{});
        QVERIFY(spy.last()[1].toJsonObject().value("credentials_saved").toBool());
        QVERIFY(spy.last()[1].toJsonObject().value("authorization_pending").toBool());
        spy.removeLast();
        service.execute("finish");
        QTRY_COMPARE(spy.size(), 3);
        QCOMPARE(spy.last()[2].toString(), QString{});
        QVERIFY(!spy.last()[1].toJsonObject().value("authorization_pending").toBool());
        service.execute("love", {QStringLiteral("Björk & A"), "A + B"});
        QTRY_COMPARE(spy.size(), 4);
        QCOMPARE(spy.last()[2].toString(), QString{});
        QCOMPARE(requests.last().queryItemValue("track", QUrl::FullyDecoded),
                 QStringLiteral("A + B"));
        service.execute("info", {QStringLiteral("Björk & A"), "A + B"});
        QTRY_COMPARE(spy.size(), 5);
        QVERIFY(spy.last()[1].toJsonObject().value("loved").toBool());
        const auto status = QJsonDocument(spy.last()[1].toJsonObject()).toJson();
        QVERIFY(!status.contains("SESSION"));
        QVERIFY(!status.contains(QByteArray(32, 'b')));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(!(file.permissions() & (QFileDevice::ReadGroup | QFileDevice::ReadOther)));
        service.execute("library-only", {"1"});
        QTRY_COMPARE(spy.size(), 6);
        QVERIFY(spy.last()[1].toJsonObject().value("library_only").toBool());
    }
    {
        LastFmService service(path, nullptr, endpoint);
        QSignalSpy spy(&service, &LastFmService::completed);
        service.execute("status");
        QTRY_COMPARE(spy.size(), 1);
        // Kept across a restart: the account and the preference.
        QVERIFY(spy.last()[1].toJsonObject().value("connected").toBool());
        QVERIFY(spy.last()[1].toJsonObject().value("library_only").toBool());
        service.execute("session");
        QTRY_COMPARE(spy.size(), 2);
        QCOMPARE(spy.last()[1].toJsonObject().value("session_key").toString(),
                 QStringLiteral("SESSION"));
        service.execute("disconnect");
        QTRY_COMPARE(spy.size(), 3);
        QVERIFY(!spy.last()[1].toJsonObject().value("connected").toBool());
        QVERIFY2(spy.last()[1].toJsonObject().value("library_only").toBool(),
                 "the choice is the user's, not the account's");
    }
}
QTEST_GUILESS_MAIN(LastFmServiceTest)
#include "lastfm_service_test.moc"
