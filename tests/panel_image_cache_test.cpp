// SPDX-License-Identifier: GPL-3.0-only

#include "bench/panel_image_cache.hpp"

#include <QBuffer>
#include <QImage>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace trackknife::bench {

class PanelImageCacheTest final : public QObject {
    Q_OBJECT

  private slots:
    void fetchesCachesOnDiskAndNegativeCachesFailures();
};

void PanelImageCacheTest::fetchesCachesOnDiskAndNegativeCachesFailures() {
    QImage sample{64, 64, QImage::Format_RGB32};
    sample.fill(QColor{40, 120, 200});
    QByteArray png_bytes;
    {
        QBuffer buf{&png_bytes};
        QVERIFY(buf.open(QIODevice::WriteOnly));
        QVERIFY(sample.save(&buf, "PNG"));
    }

    int ok_hits = 0;
    int missing_hits = 0;
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));
    connect(&server, &QTcpServer::newConnection, &server, [&] {
        while (auto* socket = server.nextPendingConnection()) {
            connect(socket, &QTcpSocket::readyRead, socket, [&, socket] {
                const auto req = socket->readAll();
                if (!req.contains("\r\n\r\n")) {
                    return;
                }
                if (req.startsWith("GET /cover.png ")) {
                    ++ok_hits;
                    const auto header = QByteArrayLiteral("HTTP/1.1 200 OK\r\n"
                                                          "Content-Type: image/png\r\n"
                                                          "Content-Length: ") +
                                        QByteArray::number(png_bytes.size()) +
                                        QByteArrayLiteral("\r\nConnection: close\r\n\r\n");
                    socket->write(header);
                    socket->write(png_bytes);
                } else {
                    ++missing_hits;
                    socket->write("HTTP/1.1 404 Not Found\r\n"
                                  "Content-Length: 0\r\n"
                                  "Connection: close\r\n\r\n");
                }
                socket->disconnectFromHost();
            });
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        }
    });

    QTemporaryDir cache_dir;
    QVERIFY(cache_dir.isValid());
    const auto base_url = QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort());
    const auto cover_url = base_url + QStringLiteral("/cover.png");
    const auto missing_url = base_url + QStringLiteral("/missing.png");

    // 1. Remote fetch populates memory cache and persists to disk.
    {
        PanelImageCache cache{nullptr, cache_dir.path()};
        QImage delivered;
        bool got_callback = false;
        cache.request(cover_url, QSize{32, 32}, false, this, [&](const QImage& img) {
            delivered = img;
            got_callback = true;
        });
        QTRY_VERIFY_WITH_TIMEOUT(got_callback, 5'000);
        QVERIFY(!delivered.isNull());
        QCOMPARE(delivered.size(), QSize(32, 32));
        QCOMPARE(ok_hits, 1);

        // Memory cache serves immediately without hitting network.
        const auto mem = cache.cached(cover_url, QSize{32, 32}, false);
        QVERIFY(mem.has_value() && !mem->isNull());
        QCOMPARE(ok_hits, 1);

        // 404 is negatively cached and does not re-hit server on immediate retry.
        bool missing_done = false;
        QImage missing_img;
        cache.request(missing_url, QSize{32, 32}, false, this, [&](const QImage& img) {
            missing_img = img;
            missing_done = true;
        });
        QTRY_VERIFY_WITH_TIMEOUT(missing_done, 5'000);
        QVERIFY(missing_img.isNull());
        QCOMPARE(missing_hits, 1);

        bool retry_done = false;
        cache.request(missing_url, QSize{32, 32}, false, this,
                      [&](const QImage&) { retry_done = true; });
        QVERIFY(retry_done);
        QCOMPARE(missing_hits, 1);

        // Fallback chain skips the failed primary URL and delivers the valid fallback.
        bool chain_done = false;
        QImage chain_img;
        cache.request(QStringList{missing_url, cover_url}, QSize{32, 32}, false, this,
                      [&](const QImage& img) {
                          chain_img = img;
                          chain_done = true;
                      });
        QTRY_VERIFY_WITH_TIMEOUT(chain_done, 5'000);
        QVERIFY(!chain_img.isNull());
        QCOMPARE(chain_img.size(), QSize(32, 32));
        QCOMPARE(ok_hits, 1);
    }

    // 2. A fresh cache instance pointing at the same disk cache directory serves
    //    the image from disk without hitting the HTTP server again.
    {
        PanelImageCache cold_cache{nullptr, cache_dir.path()};
        QImage from_disk;
        bool got_disk = false;
        cold_cache.request(cover_url, QSize{40, 40}, false, this, [&](const QImage& img) {
            from_disk = img;
            got_disk = true;
        });
        QTRY_VERIFY_WITH_TIMEOUT(got_disk, 5'000);
        QVERIFY(!from_disk.isNull());
        QCOMPARE(from_disk.size(), QSize(40, 40));
        QCOMPARE(ok_hits, 1);
    }

    // 3. Engine-served `melody://artist-image?...` URLs resolve asynchronously via the
    //    injected fetcher and fall back cleanly when the engine returns no bytes.
    {
        PanelImageCache engine_cache{nullptr, cache_dir.path()};
        int engine_hits = 0;
        engine_cache.setEngineImageFetcher(
            [&](const QUrl& url, const int, QObject*, std::function<void(QByteArray)> done) {
                ++engine_hits;
                if (url.toString().contains(QStringLiteral("found"))) {
                    done(png_bytes);
                } else {
                    done({});
                }
            });
        QImage from_engine;
        bool got_engine = false;
        const auto found_url = QStringLiteral("melody://artist-image?artist=found");
        engine_cache.request(found_url, QSize{32, 32}, false, this, [&](const QImage& img) {
            from_engine = img;
            got_engine = true;
        });
        QTRY_VERIFY_WITH_TIMEOUT(got_engine, 5'000);
        QVERIFY(!from_engine.isNull());
        QCOMPARE(from_engine.size(), QSize(32, 32));
        QCOMPARE(engine_hits, 1);

        QImage fell_back;
        bool got_fallback = false;
        engine_cache.request(
            QStringList{QStringLiteral("melody://artist-image?artist=none"), cover_url},
            QSize{32, 32}, false, this, [&](const QImage& img) {
                fell_back = img;
                got_fallback = true;
            });
        QTRY_VERIFY_WITH_TIMEOUT(got_fallback, 5'000);
        QVERIFY(!fell_back.isNull());
        QCOMPARE(engine_hits, 2);
    }
}

} // namespace trackknife::bench

QTEST_MAIN(trackknife::bench::PanelImageCacheTest)

#include "panel_image_cache_test.moc"
