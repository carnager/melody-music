// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include <QByteArray>
#include <QCache>
#include <QHash>
#include <QImage>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QThreadPool>
#include <QUrl>

#include <chrono>
#include <deque>
#include <functional>
#include <optional>
#include <vector>

namespace trackknife::bench {

// Decodes plugin panel images off the UI thread on a bounded pool, caches
// recently decoded images in memory, and fetches remote http/https images with
// bounded concurrency and a persistent disk cache.
class PanelImageCache final : public QObject {
    Q_OBJECT

  public:
    static PanelImageCache& instance();

    explicit PanelImageCache(QObject* parent = nullptr, QString disk_cache_dir = {});
    ~PanelImageCache() override;
    PanelImageCache(const PanelImageCache&) = delete;
    PanelImageCache& operator=(const PanelImageCache&) = delete;

    // Look up an already-decoded image in memory; nullopt on cache miss.
    [[nodiscard]] std::optional<QImage> cached(const QString& source, const QSize& target_size,
                                               bool expand = false) const;

    // Decode `source` (absolute file path or http/https URL) off the UI thread,
    // or deliver immediately if cached. `callback` runs on the UI thread if
    // `receiver` is still alive.
    void request(const QString& source, const QSize& target_size, bool expand, QObject* receiver,
                 std::function<void(const QImage&)> callback);

    // Try each source in `sources` in order until one decodes to a non-null
    // image or all fail. Delivers the first valid image (or a null QImage if
    // every candidate fails) on the UI thread while `receiver` is alive.
    void request(const QStringList& sources, const QSize& target_size, bool expand,
                 QObject* receiver, std::function<void(const QImage&)> callback);

    // Resolves engine-served image URLs such as `melody://artist-image?...`.
    // Must invoke `done` on the UI thread (with empty bytes when unavailable).
    using EngineImageFetcher = std::function<void(const QUrl& url, int max_edge, QObject* receiver,
                                                  std::function<void(QByteArray)> done)>;
    void setEngineImageFetcher(EngineImageFetcher fetcher);

    void clear();
    void invalidateArtist(const QString& artist);

  signals:
    void artistImageChanged(const QString& artist);

  private:
    struct Waiter {
        QPointer<QObject> receiver;
        std::function<void(const QImage&)> callback;
    };
    struct RemoteVariant {
        QString key;
        QSize target_size;
        bool expand{false};
    };

    [[nodiscard]] QString cacheKey(const QString& source, const QSize& target_size,
                                   bool expand) const;
    quint64 artist_revision_{0};
    [[nodiscard]] static bool isRemoteUrl(const QString& source);
    [[nodiscard]] static bool isEngineUrl(const QString& source);
    [[nodiscard]] QString diskCachePath(const QString& url) const;
    [[nodiscard]] bool hasLiveWaiters(const QString& key) const;
    void enqueueRemoteFetch(const QString& url, const RemoteVariant& variant);
    void pumpRemoteFetches();
    void deliver(const QString& key, const QImage& image, bool cache_empty);

    QString disk_cache_dir_;
    QCache<QString, QImage> cache_;
    QHash<QString, std::vector<Waiter>> inflight_;
    QHash<QString, std::vector<RemoteVariant>> remote_waiters_;
    QHash<QString, std::chrono::steady_clock::time_point> failed_remote_;
    std::deque<QString> remote_queue_;
    QSet<QString> remote_queued_;
    QSet<QString> remote_inflight_;
    int active_fetches_{0};
    QNetworkAccessManager network_;
    QThreadPool pool_;
    EngineImageFetcher engine_fetcher_;
};

} // namespace trackknife::bench
