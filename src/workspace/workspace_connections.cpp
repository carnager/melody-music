// SPDX-License-Identifier: GPL-3.0-only

// The engines the workspace reaches -- this computer's,
// always, and those configured in Settings -- connected, followed as they
// come and go, and let go of. Nothing here reads the remote files: what they
// are comes from the engine that has them.

#include "bench/desktop_notifier.hpp"
#include "bench/engine_list_sync.hpp"
#include "trackknife/engine/catalogue.hpp"
#include "trackknife/engine/remote_file_work.hpp"
#include "uicommon/debug_log.hpp"
#include "workspace/library_browser.hpp"
#include "workspace/output_choices.hpp"
#include "workspace/plugin_triggers.hpp"
#include "workspace/workspace.hpp"

#include "workspace/file_opening.hpp"

#include "bench/bench_main_window_helpers.hpp"
#include "bench/post_back.hpp"
#include "bench/remote_engines.hpp"
#include "bench/settings_keys.hpp"
#include "workspace/workspace_view.hpp"

#include <QPointer>
#include <QSettings>
#include <QTimer>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

namespace trackknife::bench {

void Workspace::connectPlaybackNotices(EnginePlayback& playback) {
    connect(&playback, &EnginePlayback::failed, this, [this](const QString& message) {
        view_->showMessage(QStringLiteral("Engine: %1").arg(message), 8'000);
    });
    connect(&playback, &EnginePlayback::outputSwitched, this,
            [this](const QString& from, const QString& to) {
                view_->showMessage(from.isEmpty()
                                       ? tr("Playing on %1").arg(to)
                                       : tr("%1 is offline. Playing on %2 instead.").arg(from, to),
                                   5'000);
            });
    connect(&playback, &EnginePlayback::outputNeeded, this, [this, source = &playback] {
        if (transport_ == source) {
            view_->showMessage(tr("Choose an available speaker to play on."), 5'000);
            view_->showOutputMenu();
        }
    });
    // An engine too old, or of another protocol, said plainly.
    connect(&playback, &EnginePlayback::versionNotice, this,
            [this](const QString& message) { view_->showMessage(message, 15'000); });
}

void Workspace::connectLocalEngine() {
    // Built once, before anything that needs a catalogue: the panel, the
    // search dialog and auto queues all take this rather than a path.
    localEngine().catalogue = std::make_unique<CatalogueSource>(CatalogueSource::Role::local);
    // Its own connection: the engine serves one connection in order, so a
    // transport command behind a library query would wait for it.
    localEngine().playback = new EnginePlayback(*localEngine().catalogue, this);
    connectPlaybackNotices(*localEngine().playback);
    watchFileWork(localEngine());
    watchTogether(localEngine());
    followContinuations(localEngine());
    transport_ = localPlayback();
    connect(localPlayback(), &EnginePlayback::changed, this, [this] {
        followIfStartedElsewhere(localPlayback());
        if (transport_ == localPlayback()) {
            view_->refreshTransport();
        }
        // An outdated engine left alone while it played is renewed once it
        // has stopped.
        if (engine_renewal_pending_ &&
            localPlayback()->state().status != QStringLiteral("playing")) {
            QTimer::singleShot(0, this, [this] { renewOutdatedLocalEngine(); });
        }
    });
    connect(localPlayback(), &EnginePlayback::ratingChanged, this,
            [this](const QString& hash, const unsigned rating) {
                adoptEngineRating(EngineKey::local(), hash, rating);
            });
    connect(localPlayback(), &EnginePlayback::listened, this,
            [this](const std::string& raw_path) { adoptListen(EngineKey::local(), raw_path); });
    connect(localPlayback(), &EnginePlayback::catalogueChanged, this,
            [this](const std::vector<std::string>& paths, const std::vector<std::string>& albums,
                   const bool everything) {
                adoptLibraryChange(EngineKey::local(), paths, albums, everything);
            });
    connect(localPlayback(), &EnginePlayback::albumsAdded, this,
            [this](const std::vector<AlbumArrival>& albums) {
                if (libraryKey().isLocal()) {
                    triggers_->albumsAdded(albums);
                }
            });
    connect(localPlayback(), &EnginePlayback::artistImageChanged, this,
            [this](const QString& artist) {
                if (auto* found = link(EngineKey::local()); found != nullptr && found->browser) {
                    found->browser->artistImageChanged(artist);
                }
            });
    connect(localPlayback(), &EnginePlayback::artistImagesFetching, this,
            [this](const engine::ArtistImageFetch& state) {
                if (auto* found = link(EngineKey::local()); found != nullptr && found->browser) {
                    found->browser->artistImagesFetching(state);
                }
            });
    list_sync_ = new EngineListSync(
        [this](const core::StableId& id) {
            const auto* tab = tabForDocument(id);
            return tab ? std::optional{engineItemsOf(*tab)} : std::nullopt;
        },
        this);
    list_sync_->setEngine(EngineKey::local(), localPlayback());
    connect(list_sync_, &EngineListSync::adopted, this, &Workspace::adoptEngineList);
    connect(list_sync_, &EngineListSync::synchronized, this, [this](const QString& id) {
        if (auto* tab = tabForDocument(id)) {
            tab->document.dirty = false;
            schedulePersist();
        }
    });
    connect(list_sync_, &EngineListSync::wantsSave, this, &Workspace::schedulePersist);
    connect(localPlayback(), &EnginePlayback::listChanged, this,
            [this](const QString& id, const quint64 revision, const bool deleted) {
                list_sync_->listChanged(localPlayback(), id, revision, deleted);
                if (deleted) {
                    playlistDeleted(EngineKey::local(), id);
                }
                view_->engineListsChanged();
            });
    loadPendingRelocations();
    connect(localPlayback(), &EnginePlayback::connected, this, [this] {
        // A new engine, or this one restarted: compared again, and given its
        // lists -- and any moves it missed.
        list_sync_->reconnected(localPlayback());
        for (const auto& tab : list_tabs_) {
            if (EngineKey::of(tab->document).isLocal()) {
                tab->model->askUnansweredFacts();
            }
        }
        flushEngineRelocations();
        view_->engineListsChanged();
        QTimer::singleShot(0, this, [this] { renewOutdatedLocalEngine(); });
        // What it is doing now is not news; a start after this is.
        rememberEngineState(localPlayback());
        if (transport_ != localPlayback()) {
            return;
        }
        // A reconnection is a new engine as far as it is concerned: it knows
        // none of this window's settings, and it may already be playing.
        applyLocalPlaybackModes();
        reattachToEngine();
    });
    if (localPlayback()->active()) {
        QTimer::singleShot(0, this, [this] { renewOutdatedLocalEngine(); });
        // An engine starts with its own defaults and has never heard of this
        // window's settings, so they are handed over the moment the connection
        // exists. This runs after the transport is built, which is why sending
        // them there reached nothing and the first track played with no gain
        // applied until a mode was toggled.
        applyLocalPlaybackModes();
    }
}

// An engine elsewhere has said who it is. Known until now by a
// placeholder, its address, its lists and everything kept for it take its
// id. Known by another id, the
// address now leads to another engine: its link takes the new id, and the
// lists of the one it led to before stay that engine's.
void Workspace::adoptEngineIdentity(EngineLink& engine) {
    auto* remote = &engine;
    if (remote->catalogue == nullptr) {
        return;
    }
    // Shown by the name it goes by, in Settings among the rest.
    if (const auto name = remote->catalogue->name(); name != remote->setting.address) {
        remote->setting.name = name;
        rememberEngineName(remote->setting.address, name);
    }
    const auto id = remote->catalogue->engineId();
    if (id.isEmpty() || id == remote->key.text()) {
        return;
    }
    const auto from = remote->key;
    const auto to = EngineKey::fromText(id);
    const bool lists_follow = from.text().startsWith(QStringLiteral("address:"));
    remote->key = to;
    remote->setting.id = id;
    rememberEngineId(remote->setting.address, id);
    if (!lists_follow) {
        if (list_sync_ != nullptr) {
            list_sync_->setEngine(from, nullptr);
            list_sync_->setEngine(to, remote->playback);
        }
        view_->engineRekeyed(*remote, from, false);
        return;
    }
    for (auto& tab : list_tabs_) {
        if (EngineKey::of(tab->document) == from) {
            tab->document.engine = to.stored();
        }
    }
    if (detached_playback_ && EngineKey::of(detached_playback_->document) == from) {
        detached_playback_->document.engine = to.stored();
    }
    if (list_sync_ != nullptr) {
        list_sync_->rekey(from, to);
    }
    if (up_next_engine_ == from) {
        up_next_engine_ = to;
    }
    if (outputs_->output_choices_engine_ == from) {
        outputs_->output_choices_engine_ = to;
    }
    view_->engineRekeyed(*remote, from, true);
    schedulePersist();
}

void Workspace::syncRemoteEngines() {
    const auto wanted = loadRemoteEngines();
    const auto listed = [&wanted](const EngineLink& engine) {
        return std::ranges::any_of(wanted, [&engine](const RemoteEngineSetting& setting) {
            return setting.address == engine.setting.address &&
                   sharedEnginePassword() == engine.password;
        });
    };
    std::vector<EngineKey> gone;
    for (const auto& engine : engines_) {
        if (!engine->key.isLocal() && !listed(*engine)) {
            gone.push_back(engine->key);
        }
    }
    for (const auto& key : gone) {
        disconnectEngine(key);
    }
    for (const auto& setting : wanted) {
        const bool connected = std::ranges::any_of(engines_, [&setting](const auto& engine) {
            return !engine->key.isLocal() && engine->setting.address == setting.address;
        });
        if (!connected) {
            connectRemoteEngine(setting);
        }
    }
    view_->enginesSynced();
    view_->engineListsChanged();
}

void Workspace::disconnectEngine(const EngineKey& key) {
    const auto found =
        std::ranges::find(engines_, key, [](const auto& engine) { return engine->key; });
    if (found == engines_.end() || key.isLocal()) {
        return;
    }
    auto& engine = **found;
    // Nothing is to follow or play it any more.
    if (transport_ == engine.playback) {
        transport_ = localPlayback();
        playback_.anchors = {};
        playback_.row = -1;
        view_->refreshTransport();
    }
    if (list_sync_ != nullptr) {
        list_sync_->setEngine(key, nullptr);
    }
    // The connection first -- it waits for what it has in hand -- then what
    // shows it, then the catalogue both of them read through.
    if (engine.playback != nullptr) {
        engine.playback->retire();
        disconnect(engine.playback, nullptr, this, nullptr);
        delete engine.playback;
        engine.playback = nullptr;
    }
    view_->engineRemoving(engine);
    engines_.erase(found);
    view_->engineRemoved();
    view_->refreshTransport();
}

void Workspace::connectRemoteEngine(const RemoteEngineSetting& setting) {
    auto added = std::make_unique<EngineLink>();
    // By the id it gave when last reached; until it has been, by
    // its address.
    added->key = !setting.id.isEmpty()
                     ? EngineKey::fromText(setting.id)
                     : EngineKey::fromText(QStringLiteral("address:") + setting.address);
    added->setting = setting;
    added->password = sharedEnginePassword();
    added->catalogue = std::make_unique<CatalogueSource>(setting.address, added->password);
    if (!added->catalogue->configured()) {
        return;
    }
    added->playback = new EnginePlayback(*added->catalogue, this);
    connectPlaybackNotices(*added->playback);
    auto* link = added.get();
    engines_.push_back(std::move(added));
    watchFileWork(*link);
    watchTogether(*link);
    if (list_sync_ != nullptr) {
        list_sync_->setEngine(link->key, link->playback);
        connect(link->playback, &EnginePlayback::listChanged, this,
                [this, link](const QString& id, const quint64 revision, const bool deleted) {
                    list_sync_->listChanged(link->playback, id, revision, deleted);
                    if (deleted) {
                        playlistDeleted(link->key, id);
                    }
                    view_->engineListsChanged();
                });
        connect(link->playback, &EnginePlayback::connected, this, [this, link] {
            list_sync_->reconnected(link->playback);
            flushEngineRelocations();
            view_->engineListsChanged();
        });
    }
    connect(link->playback, &EnginePlayback::changed, this, [this, link] {
        followIfStartedElsewhere(link->playback);
        if (transport_ == link->playback) {
            view_->refreshTransport();
        }
    });
    followContinuations(*link);
    connect(link->playback, &EnginePlayback::ratingChanged, this,
            [this, link](const QString& hash, const unsigned rating) {
                adoptEngineRating(link->key, hash, rating);
            });
    connect(link->playback, &EnginePlayback::listened, this,
            [this, link](const std::string& raw_path) { adoptListen(link->key, raw_path); });
    connect(link->playback, &EnginePlayback::catalogueChanged, this,
            [this, link](const std::vector<std::string>& paths,
                         const std::vector<std::string>& albums, const bool everything) {
                adoptLibraryChange(link->key, paths, albums, everything);
            });
    connect(link->playback, &EnginePlayback::albumsAdded, this,
            [this, link](const std::vector<AlbumArrival>& albums) {
                if (libraryKey() == link->key) {
                    triggers_->albumsAdded(albums);
                }
            });
    connect(link->playback, &EnginePlayback::artistImageChanged, this,
            [this, link](const QString& artist) {
                if (auto* found = link->browser ? link : this->link(link->key);
                    found != nullptr && found->browser) {
                    found->browser->artistImageChanged(artist);
                }
            });
    connect(link->playback, &EnginePlayback::artistImagesFetching, this,
            [this, link](const engine::ArtistImageFetch& state) {
                if (auto* found = link->browser ? link : this->link(link->key);
                    found != nullptr && found->browser) {
                    found->browser->artistImagesFetching(state);
                }
            });
    const auto attached = [this, link] {
        // What it is doing now is not news; a start after this is.
        rememberEngineState(link->playback);
        // Connected, the remote says what it is called: what shows it says
        // that rather than its address (an engine too old to say keeps it).
        static_cast<void>(link->catalogue->open());
        adoptEngineIdentity(*link);
        // Reached, it keeps its own ReplayGain: shown when it is
        // the one playing, never set by connecting.
        view_->engineAttached(*link);
        // The remote tabs were restored before there was a remote to ask for
        // their covers and missing tags -- or while it was away: they ask now.
        for (auto& tab : list_tabs_) {
            if (EngineKey::of(tab->document) == link->key) {
                enqueueUnprobedRows(*tab);
                syncArtwork(*tab);
                tab->model->askUnansweredFacts();
            }
        }
        refreshRatings();
        // Its Up Next is its own -- what was added while this
        // window was away, or before it restarted, is taken, not overwritten.
        if (link->playback == transport_) {
            engine_requests_revision_.reset();
            engine_requests_.reset();
        }
        // Reached again, it may have only what it plays open: that will do.
        if (std::ranges::none_of(list_tabs_, [link](const auto& tab) {
                return EngineKey::of(tab->document) == link->key;
            })) {
            static_cast<void>(engineTab(*link));
        }
        // Music the remote was already playing is followed, unless this
        // computer is playing: then that is what the transport shows, and
        // the remote waits until one of its tabs is played.
        const auto remote = link->playback->state();
        const bool local_idle = localPlayback() == nullptr ||
                                localPlayback()->state().status == QStringLiteral("stopped");
        if (!remote.entry.isEmpty() && local_idle && transport_ != link->playback) {
            followPlayback(link->playback);
        }
        if (transport_ == link->playback) {
            reattachToEngine();
            // Connected now: its controls are offered.
            view_->refreshLocalPlaybackControls();
        }
    };
    connect(link->playback, &EnginePlayback::connected, this, attached);
    if (link->playback->active()) {
        attached();
    } else {
        // Still offered, so a remote that is down now has its tab to come
        // back to.
        static_cast<void>(engineTab(*link));
    }
    view_->engineConnected(*link);
}

void Workspace::adoptListen(const EngineKey& engine, const std::string& raw_path) {
    for (const auto& tab : list_tabs_) {
        if (EngineKey::of(tab->document) == engine) {
            tab->model->forgetHistory({raw_path});
        }
    }
}

void Workspace::loadListFacts(ListTab& tab) {
    loadListFacts(*tab.model, EngineKey::of(tab.document));
}

void Workspace::loadListFacts(LocalListModel& model, const EngineKey& engine) {
    loadListTechnicals(model, engine);
    auto requests = model.takeHistoryRequests();
    if (requests.empty()) {
        return;
    }
    std::vector<core::StableId> entries;
    std::vector<persistence::LibraryHistorySource> sources;
    entries.reserve(requests.size());
    sources.reserve(requests.size());
    for (auto& request : requests) {
        entries.push_back(request.entry);
        sources.push_back(std::move(request.source));
    }
    auto* catalogues = catalogueOf(engine);
    if (catalogues == nullptr) {
        model.historyUnavailable(entries);
        return;
    }
    // Asked of the list's engine, off the window's thread.
    QtConcurrent::run([catalogue = catalogues->openDeferred(), sources = std::move(sources)] {
        return catalogue->history_facts(sources);
    })
        .then(this, [loaded = QPointer{&model}, entries = std::move(entries)](
                        core::Result<std::vector<std::array<std::int64_t, 6>>> history) {
            // Its list closed meanwhile.
            if (loaded == nullptr) {
                return;
            }
            if (history) {
                loaded->applyHistory(entries, *history);
            } else {
                loaded->historyUnavailable(entries);
            }
        });
}

void Workspace::loadListTechnicals(LocalListModel& model, const EngineKey& engine) {
    auto requests = model.takeTechnicalsRequests();
    if (requests.empty()) {
        return;
    }
    std::vector<core::StableId> entries;
    std::vector<std::string> paths;
    entries.reserve(requests.size());
    paths.reserve(requests.size());
    for (auto& request : requests) {
        entries.push_back(request.entry);
        paths.push_back(std::move(request.raw_path));
    }
    auto* catalogues = catalogueOf(engine);
    if (catalogues == nullptr) {
        model.applyTechnicals(entries, {});
        return;
    }
    QtConcurrent::run([catalogue = catalogues->openDeferred(), paths = std::move(paths)] {
        return list_technicals(*catalogue, paths);
    })
        .then(
            this,
            [loaded = QPointer{&model}, entries = std::move(entries)](
                const core::Result<std::vector<std::optional<LocalTrackTechnicals>>>& technicals) {
                // Its list closed meanwhile.
                if (loaded != nullptr) {
                    loaded->applyTechnicals(
                        entries, technicals ? *technicals
                                            : std::vector<std::optional<LocalTrackTechnicals>>{});
                }
            });
}

void Workspace::adoptLibraryChange(const EngineKey& engine, const std::vector<std::string>& paths,
                                   const std::vector<std::string>& albums, const bool everything) {
    qCDebug(tkDebug) << "library: an engine says" << paths.size() << "files and" << albums.size()
                     << "albums changed" << (everything ? "-- everything" : "");
    if (auto* found = link(engine); found != nullptr && found->browser) {
        found->browser->applyChanges(albums, everything);
    }
    if (engine == libraryKey()) {
        triggers_->libraryChanged();
    }
    // A file read again may have brought a rating in its tags,
    // which its engine does not tell as one.
    forgetRatings(engine, paths, everything);
    // Its lists' rows at those paths -- or under them, a folder --
    // looked at again: gone, or back; and what the files now hold, asked of
    // the engine, so a tag changed anywhere shows in every list, and the
    // tagger never takes a row's old file for the file there now.
    const RawPathsAt at{paths};
    for (const auto& tab : list_tabs_) {
        if (EngineKey::of(tab->document) != engine) {
            continue;
        }
        const auto id = QString::fromStdString(tab->document.id.to_string());
        if (auto entries = tab->model->entriesAt(paths, everything); !entries.empty()) {
            describeEngineEntries(*tab, std::move(entries));
        }
        // A cover may have appeared since the list cached a miss. The
        // album group can stay the same even when the file has changed.
        bool retry_covers = false;
        std::vector<std::string> touched;
        for (const auto& row : tab->model->rows()) {
            if (!everything && !at.covers(row.raw_path)) {
                continue;
            }
            if (!everything) {
                touched.push_back(row.raw_path);
            }
            const auto key = LocalListModel::groupKeyOf(row);
            if (const auto cached = covers_.cached(key); cached && cached->isNull()) {
                covers_.forget(key);
                retry_covers = true;
            }
        }
        if (retry_covers) {
            syncArtwork(*tab);
        }
        if (everything) {
            scheduleMissingCheck(id);
        }
        if (!touched.empty()) {
            checkMissing(id, std::move(touched));
        }
    }
}

void Workspace::scheduleMissingCheck(const QString& document_id) {
    missing_pending_.insert(document_id);
    if (missing_scheduled_) {
        return;
    }
    missing_scheduled_ = true;
    // Rows come in bursts -- a list filled, an album dropped -- asked once.
    QTimer::singleShot(300, this, [this] {
        missing_scheduled_ = false;
        const auto pending = std::exchange(missing_pending_, {});
        for (const auto& id : pending) {
            auto* tab = tabForDocument(id);
            if (tab == nullptr) {
                continue;
            }
            std::vector<std::string> paths;
            for (const auto& row : tab->model->rows()) {
                paths.push_back(row.raw_path);
            }
            checkMissing(id, std::move(paths));
        }
    });
}

void Workspace::checkMissing(const QString& document_id, std::vector<std::string> paths) {
    auto* tab = tabForDocument(document_id);
    if (tab == nullptr || paths.empty()) {
        return;
    }
    std::ranges::sort(paths);
    paths.erase(std::ranges::unique(paths).begin(), paths.end());
    std::erase_if(paths, [](const std::string& path) { return path.empty(); });
    // Its engine looks, where the files are; one that cannot is not asked.
    const auto work = fileWorkOf(EngineKey::of(tab->document));
    if (!work || paths.empty()) {
        return;
    }
    // A tab is the window's own, and no engine moves its rows for
    // it; a file gone since -- moved while the window was closed, or by
    // another -- is looked for in the engine's move journal, by the revision
    // the row was seen at, and the row follows it.
    std::unordered_map<std::string, core::LocalSourceRevision> seen;
    for (const auto& row : tab->model->rows()) {
        if (row.source_revision) {
            seen.emplace(row.raw_path, *row.source_revision);
        }
    }
    const bool resolves = playbackOf(EngineKey::of(tab->document)) != nullptr;
    const QPointer self{this};
    static_cast<void>(QtConcurrent::run(
        [self, work, document_id, paths = std::move(paths), seen = std::move(seen), resolves] {
            auto missing = work->missing(paths);
            std::vector<std::pair<std::string, core::LocalSourceRevision>> asked;
            std::vector<std::optional<engine::RemoteFileWork::Moved>> moved;
            if (missing && resolves) {
                for (const auto& gone : *missing) {
                    if (const auto at = seen.find(gone); at != seen.end()) {
                        asked.emplace_back(gone, at->second);
                    }
                }
                if (!asked.empty()) {
                    if (auto resolved = work->resolve_moves(asked)) {
                        moved = std::move(*resolved);
                    }
                }
            }
            postBack(self, [self, document_id, paths, missing = std::move(missing),
                            asked = std::move(asked), moved = std::move(moved)] {
                if (!missing) {
                    return;
                }
                auto* found = self->tabForDocument(document_id);
                if (found == nullptr) {
                    return;
                }
                std::vector<std::string> still_missing = *missing;
                bool followed = false;
                for (std::size_t index = 0; index < moved.size() && index < asked.size(); ++index) {
                    if (!moved[index]) {
                        continue;
                    }
                    if (found->model->applyCommittedRelocation(
                            asked[index].first, moved[index]->raw_path, asked[index].second,
                            moved[index]->revision)) {
                        std::erase(still_missing, asked[index].first);
                        followed = true;
                        // Moved by a write, perhaps of its tags too: read
                        // where it is now.
                        self->readRowsAgain(moved[index]->raw_path);
                    }
                }
                found->model->setMissing(paths, still_missing);
                if (followed) {
                    self->schedulePersist();
                }
            });
        }));
}

void Workspace::adoptEngineRating(const EngineKey& engine, const QString& hash,
                                  const unsigned rating) {
    const QHash<QString, unsigned> ratings{{hash, rating}};
    if (auto* found = link(engine); found != nullptr) {
        found->ratings.insert_or_assign(hash.toStdString(), rating);
    }
    for (const auto& tab : list_tabs_) {
        if (EngineKey::of(tab->document) == engine) {
            tab->model->applyRatings(ratings);
        }
    }
    view_->engineRatingsChanged(engine, ratings);
}

void Workspace::watchTogether(EngineLink& link) {
    if (link.playback == nullptr) {
        return;
    }
    struct Seen {
        QStringList listeners;
        QString role;
    };
    auto seen = std::make_shared<Seen>();
    connect(link.playback, &EnginePlayback::togetherChanged, this,
            [this, seen](const QStringList& listeners, const QString& role) {
                // Only within one room: whoever was there on joining is no news.
                if (!role.isEmpty() && role == seen->role) {
                    QStringList said;
                    for (const auto& name : listeners) {
                        if (!seen->listeners.contains(name)) {
                            said << QStringLiteral("%1 is listening along").arg(name);
                        }
                    }
                    for (const auto& name : seen->listeners) {
                        if (!listeners.contains(name)) {
                            said << QStringLiteral("%1 left").arg(name);
                        }
                    }
                    if (!said.isEmpty()) {
                        const auto text = said.join(QStringLiteral("; "));
                        view_->showMessage(text, 8'000);
                        if (notifier_ != nullptr) {
                            notifier_->announce(QStringLiteral("Listen together"), text);
                        }
                    }
                }
                seen->listeners = listeners;
                seen->role = role;
                view_->listeningRoomChanged();
            });
}

void configureTaggerLookups(engine::RemoteFileWork& work, bool include_cleared) {
    // Connecting leaves unconfigured keys alone. Saving an empty key must
    // also clear the old value on the engine.
    const QSettings chosen;
    const auto send = [&](const char* setting, auto method) {
        const auto key = QLatin1String(setting);
        const auto value = chosen.value(key).toString().trimmed();
        if (!value.isEmpty() || (include_cleared && chosen.contains(key)))
            static_cast<void>((work.*method)(value.toStdString()));
    };
    send(SettingsKeys::acoustid_client_key, &engine::RemoteFileWork::set_acoustid_key);
    send(SettingsKeys::discogs_token_key, &engine::RemoteFileWork::set_discogs_token);
    send(SettingsKeys::fanart_api_key, &engine::RemoteFileWork::set_fanart_key);
    send(SettingsKeys::musicbrainz_server_key, &engine::RemoteFileWork::set_musicbrainz_server);
    if (chosen.contains(QLatin1String(SettingsKeys::artist_image_fetch_key)) ||
        chosen.contains(QLatin1String(SettingsKeys::artist_image_store_key)) ||
        chosen.contains(QLatin1String(SettingsKeys::artist_image_location_key))) {
        static_cast<void>(work.set_artist_images(
            chosen.value(QLatin1String(SettingsKeys::artist_image_fetch_key), true).toBool(),
            chosen.value(QLatin1String(SettingsKeys::artist_image_store_key), false).toBool(),
            chosen
                .value(QLatin1String(SettingsKeys::artist_image_location_key),
                       QStringLiteral("artist-folder"))
                .toString()
                .toStdString()));
    }
}

std::vector<EngineInterruption> interruptedFiles(const protocol::Json& answer) {
    std::vector<EngineInterruption> interrupted;
    for (const auto& entry : answer.value("interrupted", protocol::Json::array())) {
        auto id = core::StableId::parse(entry.value("id", std::string{}));
        auto path = protocol::decode_raw_path(entry.value("path", std::string{}));
        if (!id || !path) {
            continue;
        }
        const auto message = entry.find("message");
        const bool has_message = message != entry.end() && message->is_string();
        // A move names where it was going, as this window's
        // own interrupted moves do.
        std::optional<std::string> target;
        if (const auto encoded = entry.value("target", std::string{}); !encoded.empty()) {
            if (auto decoded = protocol::decode_raw_path(encoded)) {
                target = std::move(*decoded);
            }
        }
        QString detail;
        if (has_message) {
            detail = QString::fromStdString(message->get<std::string>());
        } else if (target) {
            detail = QStringLiteral("An interrupted move could not be finished or "
                                    "safely rolled back");
        } else {
            detail = QStringLiteral("An interrupted tag write could not be "
                                    "finished or safely rolled back; the file "
                                    "was left untouched");
        }
        if (target) {
            detail += QStringLiteral(" · planned target %1")
                          .arg(QString::fromStdString(core::display_raw_path(*target)));
        }
        interrupted.push_back(EngineInterruption{.id = *id,
                                                 .raw_path = std::move(*path),
                                                 .detail = std::move(detail),
                                                 .move = target.has_value()});
    }
    return interrupted;
}

void Workspace::watchFileWork(EngineLink& link) {
    if (link.playback == nullptr) {
        return;
    }
    const auto probe = [this, &link] {
        if (!link.catalogue || !link.catalogue->endpoint()) {
            return;
        }
        // A fresh connection each time the engine connects: one restarted as
        // a newer engine is asked again, not remembered as it was.
        auto work = std::make_shared<engine::RemoteFileWork>(*link.catalogue->endpoint());
        link.file_work = work;
        link.does_file_work = false;
        const QPointer workspace{this};
        static_cast<void>(QtConcurrent::run([workspace, work] {
            const bool does = work->reached();
            std::optional<std::string> outbox;
            std::vector<EngineInterruption> interrupted;
            std::size_t recovered = 0U;
            if (does) {
                configureTaggerLookups(*work);
                const QSettings chosen;
                // Once chosen in Settings, whether ratings go into the files
                // is the same on every engine this window reaches.
                if (chosen.contains(QLatin1String(SettingsKeys::ratings_in_tags_key))) {
                    static_cast<void>(work->set_rating_tags(
                        chosen.value(QLatin1String(SettingsKeys::ratings_in_tags_key)).toBool()));
                }
                if (chosen.contains(QLatin1String(SettingsKeys::rating_tag_scale_key))) {
                    static_cast<void>(work->set_rating_scale(
                        chosen.value(QLatin1String(SettingsKeys::rating_tag_scale_key))
                            .toString()
                            .toStdString()));
                }
                if (chosen.contains(QLatin1String(SettingsKeys::rating_backup_key))) {
                    static_cast<void>(work->set_rating_backup_tag(SettingsKeys::ratingBackupTag()));
                }
                if (auto named = work->outbox()) {
                    outbox = std::move(*named);
                }
                if (auto answer = work->interrupted()) {
                    // What it finished or rolled back at its start, itself.
                    recovered = answer->value("recovered", std::size_t{0U});
                    interrupted = interruptedFiles(*answer);
                }
            }
            postBack(workspace, [workspace, work, does, recovered, outbox = std::move(outbox),
                                 interrupted = std::move(interrupted)] {
                if (!workspace) {
                    return;
                }
                if (recovered > 0U) {
                    workspace->view_->showMessage(
                        QStringLiteral("Recovered %1 interrupted file operation%2")
                            .arg(recovered)
                            .arg(recovered == 1U ? QString{} : QStringLiteral("s")),
                        5'000);
                }
                for (const auto& reported : interrupted) {
                    if (std::ranges::none_of(
                            workspace->engine_interruptions_,
                            [&reported](const auto& known) { return known.id == reported.id; })) {
                        workspace->engine_interruptions_.push_back(reported);
                    }
                }
                workspace->view_->engineInterruptionsChanged(!interrupted.empty());
                // By the connection, not the key: an engine's key changes
                // when it first says its id.
                for (const auto& candidate : workspace->engines_) {
                    if (candidate->file_work == work) {
                        candidate->does_file_work = does;
                        candidate->outbox = outbox;
                        if (candidate->key.isLocal()) {
                            workspace->makeOutboxFolders();
                        }
                        // A scale handed over may have read the
                        // files' ratings again, untold: asked anew.
                        if (does) {
                            candidate->ratings.clear();
                        }
                    }
                }
                // What was opened before this computer's engine
                // was reached.
                workspace->opening_->openNext();
            });
        }));
    };
    connect(link.playback, &EnginePlayback::connected, this, probe);
    if (link.playback->active()) {
        probe();
    }
}

namespace {

constexpr auto pending_relocations_key = "lists/pending-relocations";

} // namespace

void Workspace::queueEngineRelocation(const std::string& from, const std::string& to) {
    if (from.empty() || to.empty() || from == to) {
        return;
    }
    pending_relocations_.push_back(PendingRelocation{.from = from, .to = to, .done = {}});
    storePendingRelocations();
    flushEngineRelocations();
}

void Workspace::storePendingRelocations() const {
    auto pending = protocol::Json::array();
    for (const auto& move : pending_relocations_) {
        pending.push_back(protocol::Json{{"from", protocol::encode_raw_path(move.from)},
                                         {"to", protocol::encode_raw_path(move.to)},
                                         {"done", [&move] {
                                              auto done = protocol::Json::array();
                                              for (const auto& engine : move.done) {
                                                  done.push_back(engine.toStdString());
                                              }
                                              return done;
                                          }()}});
    }
    QSettings settings;
    if (pending_relocations_.empty()) {
        settings.remove(QLatin1String(pending_relocations_key));
    } else {
        settings.setValue(QLatin1String(pending_relocations_key),
                          QString::fromStdString(pending.dump()));
    }
}

void Workspace::loadPendingRelocations() {
    const auto stored =
        QSettings{}.value(QLatin1String(pending_relocations_key)).toString().toStdString();
    const auto parsed = protocol::Json::parse(stored, nullptr, false);
    if (!parsed.is_array()) {
        return;
    }
    for (const auto& move : parsed) {
        auto from = protocol::decode_raw_path(move.value("from", std::string{}));
        auto to = protocol::decode_raw_path(move.value("to", std::string{}));
        if (from && to) {
            PendingRelocation pending{.from = std::move(*from), .to = std::move(*to), .done = {}};
            for (const auto& engine : move.value("done", protocol::Json::array())) {
                if (engine.is_string()) {
                    pending.done.insert(QString::fromStdString(engine.get<std::string>()));
                }
            }
            pending_relocations_.push_back(std::move(pending));
        }
    }
}

void Workspace::flushEngineRelocations() {
    // A move here is this computer's engine's to follow: another engine's
    // lists hold its own files, not this computer's.
    const auto path_for = [](const EngineLink& engine) {
        return
            [local = engine.key.isLocal()](const std::string& path) -> std::optional<std::string> {
                return local ? std::optional{path} : std::nullopt;
            };
    };
    for (auto& move : pending_relocations_) {
        for (const auto& engine : engines_) {
            const auto mapped = path_for(*engine);
            if (!engine->key.isLocal() && !mapped(move.from) && !mapped(move.to)) {
                move.done.insert(engine->key.text());
            }
        }
    }
    // Done once every engine this window reaches has it.
    const auto finished = [this](const PendingRelocation& move) {
        return std::ranges::all_of(
            engines_, [&move](const auto& engine) { return move.doneFor(engine->key); });
    };
    std::erase_if(pending_relocations_, finished);
    storePendingRelocations();
    for (const auto& engine : engines_) {
        auto* playback = engine->playback;
        if (playback == nullptr || !playback->active() || engine->relocating) {
            continue;
        }
        const auto mapped = path_for(*engine);
        auto moves = protocol::Json::array();
        std::vector<std::pair<std::string, std::string>> sent;
        for (const auto& move : pending_relocations_) {
            if (move.doneFor(engine->key)) {
                continue;
            }
            const auto from = mapped(move.from);
            const auto to = mapped(move.to);
            if (!from || !to) {
                continue;
            }
            moves.push_back(protocol::Json{{"from", protocol::encode_raw_path(*from)},
                                           {"to", protocol::encode_raw_path(*to)}});
            sent.emplace_back(move.from, move.to);
        }
        if (sent.empty()) {
            continue;
        }
        engine->relocating = true;
        playback->request(
            QStringLiteral("list.relocate"), protocol::Json{{"moves", std::move(moves)}},
            [this, key = engine->key, sent, finished](const core::Result<protocol::Json>& answer) {
                if (auto* relocated = link(key); relocated != nullptr) {
                    relocated->relocating = false;
                }
                if (!answer) {
                    return;
                }
                for (auto& move : pending_relocations_) {
                    if (std::ranges::find(sent, std::pair{move.from, move.to}) != sent.end()) {
                        move.done.insert(key.text());
                    }
                }
                std::erase_if(pending_relocations_, finished);
                storePendingRelocations();
                flushEngineRelocations();
            });
    }
}

} // namespace trackknife::bench
