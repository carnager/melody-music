// SPDX-License-Identifier: GPL-3.0-only

#include "bench/panel_image_cache.hpp"

#include <QBuffer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QImageReader>
#include <QMetaObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUrl>

#include <algorithm>
#include <memory>
#include <utility>

namespace trackknife::bench {
namespace {

constexpr qsizetype max_cache_kib = 48 * 1024;
constexpr int max_concurrent_fetches = 4;
constexpr int fetch_timeout_ms = 15'000;
constexpr qint64 max_remote_bytes = 16LL * 1024 * 1024;
constexpr auto negative_cache_ttl = std::chrono::minutes{5};

[[nodiscard]] QImage readScaledImage(QImageReader& reader, const QSize& target_size,
                                     const bool expand) {
    reader.setAutoTransform(true);
    if (target_size.isValid()) {
        if (const auto size = reader.size(); size.isValid()) {
            if (expand) {
                reader.setScaledSize(size.scaled(target_size, Qt::KeepAspectRatioByExpanding));
            } else if (size.width() > target_size.width() || size.height() > target_size.height()) {
                reader.setScaledSize(size.scaled(target_size, Qt::KeepAspectRatio));
            }
        }
    }
    return reader.read();
}

[[nodiscard]] QImage decodeLocalImage(const QString& path, const QSize& target_size,
                                      const bool expand) {
    QImageReader reader{path};
    return readScaledImage(reader, target_size, expand);
}

[[nodiscard]] QImage decodeBytesImage(const QByteArray& data, const QSize& target_size,
                                      const bool expand) {
    QBuffer buffer;
    buffer.setData(data);
    if (!buffer.open(QIODevice::ReadOnly)) {
        return {};
    }
    QImageReader reader{&buffer};
    return readScaledImage(reader, target_size, expand);
}

void writeDiskCache(const QString& dir_path, const QString& file_path, const QByteArray& bytes) {
    if (dir_path.isEmpty() || file_path.isEmpty() || bytes.isEmpty()) {
        return;
    }
    if (!QDir{}.mkpath(dir_path)) {
        return;
    }
    QSaveFile file{file_path};
    if (!file.open(QIODevice::WriteOnly)) {
        return;
    }
    if (file.write(bytes) != bytes.size()) {
        file.cancelWriting();
        return;
    }
    file.commit();
}

} // namespace

PanelImageCache& PanelImageCache::instance() {
    static QPointer<PanelImageCache> shared;
    if (shared.isNull()) {
        shared = new PanelImageCache(QCoreApplication::instance());
    }
    return *shared;
}

PanelImageCache::PanelImageCache(QObject* parent, QString disk_cache_dir)
    : QObject(parent),
      disk_cache_dir_(
          disk_cache_dir.isEmpty()
              ? QDir{QStandardPaths::writableLocation(QStandardPaths::CacheLocation)}.filePath(
                    QStringLiteral("panel-images"))
              : std::move(disk_cache_dir)),
      cache_(max_cache_kib) {
    pool_.setMaxThreadCount(2);
}

PanelImageCache::~PanelImageCache() {
    for (auto* reply : findChildren<QNetworkReply*>()) {
        reply->abort();
    }
    pool_.clear();
    pool_.waitForDone();
}

QString PanelImageCache::cacheKey(const QString& source, const QSize& target_size,
                                  const bool expand) const {
    // A previous fetch can still finish after a replacement. Its answer
    // must not fill the new request or its cache entry.
    const auto key = source.startsWith(QStringLiteral("melody://artist-image?"))
                         ? source + QLatin1Char('|') + QString::number(artist_revision_)
                         : source;
    return QStringLiteral("%1|%2x%3|%4")
        .arg(key)
        .arg(target_size.width())
        .arg(target_size.height())
        .arg(expand ? 1 : 0);
}

bool PanelImageCache::isRemoteUrl(const QString& source) {
    return source.startsWith(QStringLiteral("https://")) ||
           source.startsWith(QStringLiteral("http://"));
}

bool PanelImageCache::isEngineUrl(const QString& source) {
    return source.startsWith(QStringLiteral("melody://"));
}

void PanelImageCache::setEngineImageFetcher(EngineImageFetcher fetcher) {
    engine_fetcher_ = std::move(fetcher);
}

QString PanelImageCache::diskCachePath(const QString& url) const {
    const auto hash = QCryptographicHash::hash(url.toUtf8(), QCryptographicHash::Sha256).toHex();
    return QDir{disk_cache_dir_}.filePath(QString::fromLatin1(hash));
}

bool PanelImageCache::hasLiveWaiters(const QString& key) const {
    const auto found = inflight_.constFind(key);
    if (found == inflight_.constEnd()) {
        return false;
    }
    return std::ranges::any_of(*found, [](const Waiter& w) { return !w.receiver.isNull(); });
}

std::optional<QImage> PanelImageCache::cached(const QString& source, const QSize& target_size,
                                              const bool expand) const {
    if (const auto* image = cache_.object(cacheKey(source, target_size, expand))) {
        return *image;
    }
    return std::nullopt;
}

void PanelImageCache::request(const QString& source, const QSize& target_size, const bool expand,
                              QObject* receiver, std::function<void(const QImage&)> callback) {
    if (source.isEmpty() || receiver == nullptr || !callback) {
        return;
    }
    const auto key = cacheKey(source, target_size, expand);
    if (const auto* image = cache_.object(key)) {
        callback(*image);
        return;
    }
    const bool engine = isEngineUrl(source);
    const bool remote = isRemoteUrl(source);
    if (remote) {
        if (const auto failed = failed_remote_.constFind(source);
            failed != failed_remote_.constEnd()) {
            if (std::chrono::steady_clock::now() - *failed < negative_cache_ttl) {
                callback(QImage{});
                return;
            }
            failed_remote_.erase(failed);
        }
    }
    auto& waiters = inflight_[key];
    const bool first = waiters.empty();
    waiters.push_back(Waiter{.receiver = receiver, .callback = std::move(callback)});
    if (!first) {
        return;
    }
    if (engine) {
        if (!engine_fetcher_) {
            deliver(key, QImage{}, false);
            return;
        }
        const int max_edge =
            target_size.isValid() ? std::max(target_size.width(), target_size.height()) : 0;
        engine_fetcher_(QUrl{source}, max_edge, this,
                        [this, key, target_size, expand](const QByteArray& bytes) {
                            if (bytes.isEmpty()) {
                                deliver(key, QImage{}, false);
                                return;
                            }
                            pool_.start([this, key, bytes, target_size, expand] {
                                const auto image = decodeBytesImage(bytes, target_size, expand);
                                QMetaObject::invokeMethod(
                                    this, [this, key, image] { deliver(key, image, false); },
                                    Qt::QueuedConnection);
                            });
                        });
        return;
    }
    if (!remote) {
        pool_.start([this, key, source, target_size, expand] {
            const auto image = decodeLocalImage(source, target_size, expand);
            QMetaObject::invokeMethod(
                this, [this, key, image] { deliver(key, image, false); }, Qt::QueuedConnection);
        });
        return;
    }
    if (remote_inflight_.contains(source) || remote_queued_.contains(source)) {
        remote_waiters_[source].push_back(
            RemoteVariant{.key = key, .target_size = target_size, .expand = expand});
        return;
    }
    const auto cached_path = diskCachePath(source);
    pool_.start([this, key, source, cached_path, target_size, expand] {
        const auto image = decodeLocalImage(cached_path, target_size, expand);
        QMetaObject::invokeMethod(
            this,
            [this, key, source, target_size, expand, image] {
                if (!image.isNull()) {
                    deliver(key, image, false);
                    return;
                }
                enqueueRemoteFetch(
                    source,
                    RemoteVariant{.key = key, .target_size = target_size, .expand = expand});
            },
            Qt::QueuedConnection);
    });
}

void PanelImageCache::request(const QStringList& sources, const QSize& target_size,
                              const bool expand, QObject* receiver,
                              std::function<void(const QImage&)> callback) {
    if (receiver == nullptr || !callback) {
        return;
    }
    QStringList valid;
    for (const auto& source : sources) {
        if (!source.isEmpty() && !valid.contains(source)) {
            valid.push_back(source);
        }
    }
    if (valid.isEmpty()) {
        return;
    }
    if (valid.size() == 1) {
        request(valid.front(), target_size, expand, receiver, std::move(callback));
        return;
    }
    auto attempt = std::make_shared<std::function<void(qsizetype)>>();
    const QPointer<QObject> guard{receiver};
    *attempt = [this, valid = std::move(valid), target_size, expand, guard,
                callback = std::move(callback),
                weak = std::weak_ptr{attempt}](const qsizetype index) {
        if (guard.isNull()) {
            return;
        }
        request(valid.at(index), target_size, expand, guard.data(),
                [guard, index, count = valid.size(), callback,
                 next = weak.lock()](const QImage& image) {
                    if (guard.isNull()) {
                        return;
                    }
                    if (!image.isNull() || index + 1 >= count || !next) {
                        callback(image);
                        return;
                    }
                    (*next)(index + 1);
                });
    };
    (*attempt)(0);
}

void PanelImageCache::enqueueRemoteFetch(const QString& url, const RemoteVariant& variant) {
    if (!hasLiveWaiters(variant.key)) {
        inflight_.remove(variant.key);
        return;
    }
    remote_waiters_[url].push_back(variant);
    if (!remote_inflight_.contains(url) && !remote_queued_.contains(url)) {
        remote_queued_.insert(url);
        remote_queue_.push_back(url);
    }
    pumpRemoteFetches();
}

void PanelImageCache::pumpRemoteFetches() {
    while (active_fetches_ < max_concurrent_fetches && !remote_queue_.empty()) {
        const auto url = std::move(remote_queue_.front());
        remote_queue_.pop_front();
        remote_queued_.remove(url);
        const auto variants = remote_waiters_.value(url);
        const bool needed = std::ranges::any_of(
            variants, [this](const RemoteVariant& v) { return hasLiveWaiters(v.key); });
        if (!needed) {
            for (const auto& variant : variants) {
                inflight_.remove(variant.key);
            }
            remote_waiters_.remove(url);
            continue;
        }
        remote_inflight_.insert(url);
        ++active_fetches_;

        QNetworkRequest request{QUrl{url}};
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                             QNetworkRequest::NoLessSafeRedirectPolicy);
        request.setHeader(QNetworkRequest::UserAgentHeader,
                          QStringLiteral("Melody/0.1 (https://github.com/carnager/melody-music)"));
        request.setTransferTimeout(fetch_timeout_ms);

        auto* reply = network_.get(request);
        connect(reply, &QNetworkReply::finished, this, [this, reply, url] {
            --active_fetches_;
            remote_inflight_.remove(url);
            const auto pending_variants = remote_waiters_.take(url);
            const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const bool ok = reply->error() == QNetworkReply::NoError &&
                            (status == 0 || (status >= 200 && status < 300));
            const QByteArray bytes = ok ? reply->read(max_remote_bytes + 1) : QByteArray{};
            reply->deleteLater();
            pumpRemoteFetches();

            if (!ok || bytes.isEmpty() || bytes.size() > max_remote_bytes) {
                failed_remote_.insert(url, std::chrono::steady_clock::now());
                for (const auto& variant : pending_variants) {
                    deliver(variant.key, QImage{}, false);
                }
                return;
            }
            const auto dir_path = disk_cache_dir_;
            const auto file_path = diskCachePath(url);
            pool_.start([this, url, dir_path, file_path, bytes, pending_variants] {
                std::vector<std::pair<QString, QImage>> decoded;
                decoded.reserve(pending_variants.size());
                bool any_valid = false;
                for (const auto& variant : pending_variants) {
                    auto image = decodeBytesImage(bytes, variant.target_size, variant.expand);
                    if (!image.isNull()) {
                        any_valid = true;
                    }
                    decoded.emplace_back(variant.key, std::move(image));
                }
                if (any_valid) {
                    writeDiskCache(dir_path, file_path, bytes);
                }
                QMetaObject::invokeMethod(
                    this,
                    [this, url, any_valid, decoded = std::move(decoded)] {
                        if (!any_valid) {
                            failed_remote_.insert(url, std::chrono::steady_clock::now());
                        }
                        for (const auto& [key, image] : decoded) {
                            deliver(key, image, false);
                        }
                    },
                    Qt::QueuedConnection);
            });
        });
    }
}

void PanelImageCache::invalidateArtist(const QString& artist) {
    ++artist_revision_;
    emit artistImageChanged(artist);
}

void PanelImageCache::clear() {
    cache_.clear();
    failed_remote_.clear();
}

void PanelImageCache::deliver(const QString& key, const QImage& image, const bool cache_empty) {
    if (!image.isNull() || cache_empty) {
        const auto kib = std::max<qsizetype>(1, image.sizeInBytes() / 1024);
        cache_.insert(key, new QImage(image), kib);
    }
    const auto waiters = inflight_.take(key);
    for (const auto& waiter : waiters) {
        if (!waiter.receiver.isNull() && waiter.callback) {
            waiter.callback(image);
        }
    }
}

} // namespace trackknife::bench
