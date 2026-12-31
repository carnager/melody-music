// SPDX-License-Identifier: GPL-3.0-only

#include "workspace/lists_catalog.hpp"

#include "bench/bench_main_window_helpers.hpp"
#include "workspace/workspace.hpp"
#include "workspace/workspace_view.hpp"

#include <QPointer>

#include <algorithm>

namespace trackknife::bench {

ListsCatalog::ListsCatalog(Workspace& work, QObject* parent) : QObject(parent), work_(work) {
    fetch_timer_.setSingleShot(true);
    fetch_timer_.setInterval(150);
    connect(&fetch_timer_, &QTimer::timeout, this, [this] {
        for (const auto& engine : work_.engines_) {
            auto* playback = engine->playback;
            if (playback == nullptr || !playback->active()) {
                engine->lists.reset();
                engine->lists_error = QStringLiteral("Not connected");
                continue;
            }
            const QPointer self{this};
            playback->request(
                QStringLiteral("list.all"), protocol::Json::object(),
                [self, key = engine->key](const core::Result<protocol::Json>& answer) {
                    auto* catalog = self.data();
                    if (catalog == nullptr) {
                        return;
                    }
                    auto* answered = catalog->work_.link(key);
                    if (answered == nullptr) {
                        return;
                    }
                    if (answer) {
                        answered->lists = answer->value("lists", std::vector<protocol::Json>{});
                        answered->lists_error.clear();
                    } else {
                        answered->lists.reset();
                        answered->lists_error = QString::fromStdString(answer.error().message);
                    }
                    catalog->present();
                });
        }
        // The timer's own object, never null; QPointer's null check above is
        // what makes the analyzer think it could be.
        present(); // NOLINT(clang-analyzer-core.CallAndMessage)
    });
}

void ListsCatalog::fetch() { fetch_timer_.start(); }

void ListsCatalog::present() {
    const auto* playing = work_.tabForDocument(work_.playback_.anchors.document);
    groups_.clear();
    for (const auto& engine : work_.engines_) {
        Group group;
        group.engine = engine->key;
        group.name = engine->key.isLocal() ? tr("This computer")
                     : engine->catalogue   ? engine->catalogue->name()
                                           : tr("Remote");
        if (engine->lists) {
            for (const auto& list : *engine->lists) {
                if (list.value("kind", std::string{}) != "saved") {
                    continue;
                }
                const auto id = QString::fromStdString(list.value("id", std::string{}));
                const auto* tab = work_.tabOfPlaylist(engine->key, id);
                group.lists.push_back(List{
                    .id = id,
                    .name = QString::fromStdString(list.value("name", std::string{})),
                    .open = tab != nullptr,
                    .playing =
                        (tab != nullptr && tab == playing) ||
                        (engine->playback != nullptr && engine->playback == work_.transport_ &&
                         engine->playback->state().playlist == id),
                    .tracks = list.value("tracks", -1),
                    .revision = list.value("revision", quint64{}),
                });
            }
        }
        std::ranges::stable_sort(group.lists, [](const auto& left, const auto& right) {
            return QString::localeAwareCompare(left.name, right.name) < 0;
        });
        if (group.lists.empty()) {
            group.note = engine->lists_error.isEmpty()
                             ? tr("No playlists")
                             : tr("No playlists: %1").arg(engine->lists_error);
        }
        groups_.push_back(std::move(group));
    }
    emit changed();
}

void ListsCatalog::open(const EngineKey& engine, const QString& id) {
    work_.openPlaylist(engine, id);
}

void ListsCatalog::create(const EngineKey& engine, const QString& name) {
    auto* playback = work_.playbackOf(engine);
    if (playback == nullptr || name.trimmed().isEmpty()) {
        return;
    }
    const QPointer self{this};
    playback->request(QStringLiteral("list.save"),
                      protocol::Json{{"name", name.trimmed().toStdString()},
                                     {"kind", "saved"},
                                     {"items", protocol::Json::array()}},
                      [self, engine](const core::Result<protocol::Json>& answer) {
                          if (!self) {
                              return;
                          }
                          if (!answer) {
                              self->work_.view()->showMessage(
                                  tr("Could not make the playlist: %1")
                                      .arg(QString::fromStdString(answer.error().message)),
                                  5'000);
                              return;
                          }
                          self->fetch();
                          self->open(engine,
                                     QString::fromStdString(answer->value("id", std::string{})));
                      });
}

quint64 ListsCatalog::revisionOf(const EngineKey& engine, const QString& id) const {
    for (const auto& group : groups_) {
        if (group.engine == engine) {
            if (const auto list = std::ranges::find(group.lists, id, &List::id);
                list != group.lists.end()) {
                return list->revision;
            }
        }
    }
    return 0;
}

void ListsCatalog::rename(const EngineKey& engine, const QString& id, const QString& name) {
    const auto chosen = name.trimmed();
    if (chosen.isEmpty()) {
        return;
    }
    auto* playback = work_.playbackOf(engine);
    if (playback == nullptr) {
        return;
    }
    const QPointer self{this};
    playback->request(QStringLiteral("list.rename"),
                      protocol::Json{{"id", id.toStdString()},
                                     {"name", chosen.toStdString()},
                                     {"revision", revisionOf(engine, id)}},
                      [self, engine, id, chosen](const core::Result<protocol::Json>& answer) {
                          if (!self) {
                              return;
                          }
                          if (!answer) {
                              self->work_.view()->showMessage(
                                  tr("Could not rename the playlist: %1")
                                      .arg(QString::fromStdString(answer.error().message)),
                                  5'000);
                          } else {
                              self->work_.playlistRenamed(engine, id, chosen,
                                                          answer->value("revision", quint64{}));
                          }
                          self->fetch();
                      });
}

void ListsCatalog::remove(const EngineKey& engine, const QString& id) {
    auto* playback = work_.playbackOf(engine);
    if (!playback || !playback->active()) {
        work_.view()->showMessage(tr("Reconnect to delete this playlist."), 5'000);
        return;
    }
    const QPointer self{this};
    playback->request(
        QStringLiteral("list.delete"),
        protocol::Json{{"id", id.toStdString()}, {"revision", revisionOf(engine, id)}},
        [self](const core::Result<protocol::Json>& answer) {
            if (!self) {
                return;
            }
            if (!answer) {
                self->work_.view()->showMessage(
                    tr("Could not delete the playlist: %1")
                        .arg(QString::fromStdString(answer.error().message)),
                    5'000);
            }
            self->fetch();
        });
}

} // namespace trackknife::bench
