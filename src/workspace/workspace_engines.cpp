// SPDX-License-Identifier: GPL-3.0-only

#include "workspace/workspace.hpp"

#include "bench/engine_launcher.hpp"
#include "bench/post_back.hpp"
#include "bench/remote_engines.hpp"
#include "bench/settings_keys.hpp"
#include "workspace/color_scheme.hpp"
#include "workspace/workspace_view.hpp"

#include <QPointer>
#include <QSettings>
#include <QtConcurrent/QtConcurrentRun>

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace trackknife::bench {

QString Workspace::engineName(const EngineKey& engine) const {
    if (engine.isLocal()) {
        return tr("this computer");
    }
    const auto* catalogue = catalogueOf(engine);
    return catalogue != nullptr ? catalogue->name() : tr("the remote");
}

RemoteMount Workspace::mountOf(const EngineLink& engine) const {
    for (const auto& setting : loadRemoteEngines()) {
        if (setting.address == engine.setting.address) {
            return setting.mount();
        }
    }
    return engine.setting.mount();
}

std::vector<std::string> Workspace::rootsOf(const EngineLink& engine) const {
    // Asked now, not remembered: a folder added to its library since it was
    // last asked is part of it.
    std::vector<std::string> roots;
    if (engine.catalogue == nullptr) {
        return roots;
    }
    if (auto known = engine.catalogue->open()->roots()) {
        for (auto& root : *known) {
            roots.push_back(std::move(root.raw_path));
        }
    }
    return roots;
}

// A path as one engine has it, as another has it. This computer
// reaches a remote's music through its mount (RemoteMount); between two
// remotes the way is through this computer's view of both. Empty when the
// file is not reachable there.
std::optional<std::string> Workspace::crossEnginePath(const std::string& path,
                                                      const EngineKey& from,
                                                      const EngineKey& to) const {
    if (from == to) {
        return path;
    }
    // Each engine elsewhere reaches this computer through its own mount.
    std::optional<std::string> here;
    if (from.isLocal()) {
        here = path;
    } else if (const auto* source = link(from); source != nullptr) {
        here = mountOf(*source).to_local(path);
    }
    if (!here || to.isLocal()) {
        return here;
    }
    const auto* target = link(to);
    if (target == nullptr) {
        return std::nullopt;
    }
    return mountOf(*target).to_remote(*here, rootsOf(*target));
}

std::vector<std::string> Workspace::crossEnginePaths(std::vector<std::string> paths,
                                                     const EngineKey& from, const EngineKey& to) {
    std::vector<std::string> crossed;
    crossed.reserve(paths.size());
    for (const auto& path : paths) {
        if (auto translated = crossEnginePath(path, from, to)) {
            crossed.push_back(std::move(*translated));
        }
    }
    if (const auto left = paths.size() - crossed.size(); left > 0U) {
        view_->showMessage(
            !to.isLocal()
                ? QStringLiteral("%1 of %2 tracks are not in %3's library, so it cannot play "
                                 "them; they were left out")
                      .arg(left)
                      .arg(paths.size())
                      .arg(engineName(to))
                : QStringLiteral("%1 of %2 tracks are not reachable on this computer; they were "
                                 "left out. Where the remote's music is mounted here is set in "
                                 "Settings → Engines → Advanced.")
                      .arg(left)
                      .arg(paths.size()),
            10'000);
    }
    return crossed;
}

std::vector<LocalTrackRow> Workspace::crossEngineRows(std::vector<LocalTrackRow> rows,
                                                      const EngineKey& from, const EngineKey& to) {
    std::vector<std::string> paths;
    paths.reserve(rows.size());
    for (const auto& row : rows) {
        paths.push_back(row.raw_path);
    }
    // One message for the whole move, from the path translation; rows are
    // then matched back to their translated paths in order.
    static_cast<void>(crossEnginePaths(paths, from, to));
    std::vector<LocalTrackRow> moved;
    moved.reserve(rows.size());
    for (auto& row : rows) {
        auto translated = crossEnginePath(row.raw_path, from, to);
        if (!translated) {
            continue;
        }
        if (from != to) {
            // What was known of the file on one machine says nothing of its
            // revision on the other.
            row.source_revision.reset();
        }
        row.raw_path = std::move(*translated);
        moved.push_back(std::move(row));
    }
    return moved;
}

void Workspace::renewOutdatedLocalEngine() {
    auto* local = localCatalogue();
    if (local == nullptr || !local->ownEngine()) {
        engine_renewal_pending_ = false;
        return;
    }
    if (engine_renewal_running_) {
        return;
    }
    engine_renewal_running_ = true;
    // What this computer's engine is owed, asked of it and of systemd on a
    // worker: an engine that keeps crashing as it starts answers late, and
    // the window does not wait on it.
    struct Owed final {
        bool hand_over{false};
        bool outdated{false};
    };
    const QPointer self{this};
    static_cast<void>(QtConcurrent::run([self, engine = *local->ownEngine()] {
        Owed owed;
        owed.hand_over = localEngineWantsService(engine);
        owed.outdated = !owed.hand_over && localEngineOutdated(engine);
        postBack(self, [self, owed] {
            self->engine_renewal_running_ = false;
            self->renewLocalEngine(owed.hand_over, owed.outdated);
        });
    }));
}

void Workspace::renewLocalEngine(const bool hand_over, const bool outdated) {
    auto* local = localCatalogue();
    if (local == nullptr || !local->ownEngine()) {
        engine_renewal_pending_ = false;
        return;
    }
    // Started by an older Trackknife, it is handed over to systemd, once;
    // outdated, restarted; and its sharing settings, kept in Settings until
    // now, are handed to it as melodyd.conf settings, once -- unless there
    // are none to hand over.
    QSettings settings;
    const auto sharing = localEngineSharing();
    const bool nothing_shared =
        !sharing.share && !sharing.upnp && sharing.music_root.isEmpty() &&
        sharing.play_for.empty() && sharing.play_for_found &&
        sharing.found_nearby_kbps == SettingsKeys::engine_stream_nearby_default &&
        sharing.found_away_kbps == SettingsKeys::engine_stream_away_default;
    if (nothing_shared) {
        settings.setValue(QLatin1String(SettingsKeys::engine_settings_in_config_key), true);
    }
    const bool unconfigured =
        !settings.value(QLatin1String(SettingsKeys::engine_settings_in_config_key), false).toBool();
    if (!hand_over && !outdated && !unconfigured) {
        engine_renewal_pending_ = false;
        return;
    }
    // Restarting it stops the music, so not while it plays: once it stops.
    if (localPlayback() != nullptr &&
        localPlayback()->state().status == QStringLiteral("playing")) {
        if (!engine_renewal_pending_) {
            view_->showMessage(hand_over ? QStringLiteral("This computer's engine moves to its "
                                                          "service when playback stops")
                                         : QStringLiteral("This computer's engine is out of date; "
                                                          "it restarts when playback stops"),
                               10'000);
        }
        engine_renewal_pending_ = true;
        return;
    }
    engine_renewal_pending_ = false;
    engine_renewal_running_ = true;
    struct Renewed final {
        QString said;
        bool configured{false};
    };
    const QPointer self{this};
    static_cast<void>(QtConcurrent::run([self, engine = *local->ownEngine(), hand_over, outdated,
                                         unconfigured, changes = sharingChanges(sharing, {})] {
        Renewed renewed;
        bool done = true;
        if (hand_over) {
            done = handOverToService(engine).has_value();
            renewed.said = done ? QStringLiteral("This computer's engine now runs as a service "
                                                 "(melodyd.socket)")
                                : QStringLiteral("This computer's engine could not move to its "
                                                 "service: systemctl --user start melodyd.socket");
        } else if (outdated) {
            done = restartLocalEngine(engine).has_value();
            renewed.said = done ? QStringLiteral("This computer's engine was out of date and has "
                                                 "been restarted")
                                : QStringLiteral("This computer's engine is out of date and did "
                                                 "not restart; see its log");
        }
        if (done && unconfigured) {
            if (auto configured = configureLocalEngine(engine, changes)) {
                renewed.configured = true;
            } else {
                renewed.said = QStringLiteral("This computer's engine was not given its "
                                              "settings: %1")
                                   .arg(QString::fromStdString(configured.error().message));
            }
        }
        postBack(self, [self, renewed = std::move(renewed)] {
            self->engine_renewal_running_ = false;
            if (renewed.configured) {
                QSettings{}.setValue(QLatin1String(SettingsKeys::engine_settings_in_config_key),
                                     true);
            }
            if (!renewed.said.isEmpty()) {
                self->view_->showMessage(renewed.said, 8'000);
            }
        });
    }));
}

void Workspace::settingsSaved(const LocalEngineSharing& before) {
    // The colours chosen, at once, in every window.
    ColorSchemes::instance().applyChosen();
    // The AcoustID key is the engines'; a changed one is handed to
    // each engine that does file work (an emptied one makes them forget it).
    // Stage 2: so is whether ratings also go into the files. And
    // the Discogs token.
    const QSettings chosen;
    const auto key = chosen.value(QLatin1String(SettingsKeys::acoustid_client_key))
                         .toString()
                         .trimmed()
                         .toStdString();
    const auto discogs = chosen.value(QLatin1String(SettingsKeys::discogs_token_key))
                             .toString()
                             .trimmed()
                             .toStdString();
    const auto rating_tags =
        chosen.value(QLatin1String(SettingsKeys::ratings_in_tags_key), false).toBool();
    const auto rating_scale =
        chosen.value(QLatin1String(SettingsKeys::rating_tag_scale_key), QStringLiteral("off"))
            .toString()
            .toStdString();
    const auto rating_backup = SettingsKeys::ratingBackupTag();
    for (const auto& engine : engines_) {
        if (engine->does_file_work && engine->file_work) {
            static_cast<void>(
                QtConcurrent::run([workspace = QPointer{this}, work = engine->file_work, key,
                                   discogs, rating_tags, rating_scale, rating_backup] {
                    static_cast<void>(work->set_acoustid_key(key));
                    static_cast<void>(work->set_discogs_token(discogs));
                    static_cast<void>(work->set_rating_tags(rating_tags));
                    static_cast<void>(work->set_rating_scale(rating_scale));
                    static_cast<void>(work->set_rating_backup_tag(rating_backup));
                    // Another scale reads the files' ratings again, untold: they
                    // are asked anew.
                    postBack(workspace, [workspace, work] {
                        for (const auto& candidate : workspace->engines_) {
                            if (candidate->file_work == work) {
                                candidate->ratings.clear();
                            }
                        }
                    });
                }));
        }
    }
    // Engines added, removed or pointed elsewhere, at once.
    syncRemoteEngines();
    // How this computer's engine is shared is its melodyd.conf;
    // a change is handed to it, and it restarts to use it.
    // On a worker: the engine restarts, and Settings closes at once.
    if (const auto now = localEngineSharing();
        now != before && localCatalogue() && localCatalogue()->ownEngine()) {
        view_->showMessage(QStringLiteral("This computer's engine restarts with its new "
                                          "settings\u2026"),
                           0);
        const QPointer self{this};
        static_cast<void>(QtConcurrent::run([self, engine = *localCatalogue()->ownEngine(),
                                             changes = sharingChanges(now, before)] {
            auto configured = configureLocalEngine(engine, changes);
            postBack(self, [self, ok = configured.has_value(),
                            why = configured ? QString{}
                                             : QString::fromStdString(configured.error().message)] {
                if (ok) {
                    QSettings{}.setValue(QLatin1String(SettingsKeys::engine_settings_in_config_key),
                                         true);
                }
                self->view_->showMessage(
                    ok ? QStringLiteral("This computer's engine restarted with its new settings")
                       : QStringLiteral("This computer's engine did not take its new "
                                        "settings: %1")
                             .arg(why),
                    8'000);
            });
        }));
    }
    reloadPlaybackPreferences();
    if (notifier_ != nullptr) {
        notifier_->setBackgroundOnly(
            chosen.value(QStringLiteral("desktop/notifications-background-only"), false).toBool());
    }
}

void Workspace::retireEngines() {
    for (const auto& engine : engines_) {
        if (engine->playback != nullptr) {
            engine->playback->retire();
        }
    }
    if (auto* local = catalogueOf(EngineKey::local())) {
        static_cast<void>(local->stopLocalEngine());
    }
}

} // namespace trackknife::bench
