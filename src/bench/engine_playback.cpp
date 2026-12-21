// SPDX-License-Identifier: GPL-3.0-only

#include "bench/engine_playback.hpp"
#include "bench/catalogue_source.hpp"

#include "bench/list_requests.hpp"
#include "trackknife/engine/playback_methods.hpp"
#include "trackknife/formats/cue_sheet.hpp"
#include "trackknife/output/source_wire.hpp"
#include "trackknife/protocol/message.hpp"
#include "trackknife/protocol/version.hpp"

#include <QMetaObject>
#include <QPointer>
#include <QtConcurrent/QtConcurrentRun>

#include <utility>

namespace trackknife::bench {

EnginePlayback::EnginePlayback(const CatalogueSource& catalogues, QObject* parent)
    : QObject(parent) {
    pool_.setMaxThreadCount(1);
    // Whenever an engine is named, even one not answering yet: the reconnect
    // below is how a window started before its engine catches up.
    if (!catalogues.endpoint()) {
        return;
    }
    endpoint_ = *catalogues.endpoint();
    if (const auto& own = catalogues.ownEngine()) {
        // An engine this workspace started is started again if it
        // stops, rather than waited for -- nothing else is going to. On the
        // worker: starting it waits on systemctl and on the engine.
        revive_ = [engine = *own] { return connectLocalEngine(engine).has_value(); };
    }
    if (endpoint_.tcp()) {
        connectInBackground();
    } else if (open()) {
        // Answered later, on this thread: whoever connects to this object
        // once it is made hears them.
        refreshDynamicRules();
        refreshContinuations();
    }

    // An engine is a separate process with its own lifetime: it can be
    // restarted, or started after the window. Without this the only way back
    // is to restart the window.
    // $MELODY_ENGINE_RETRY_MS, for tests, else three seconds.
    reconnect_timer_ = new QTimer(this);
    bool number = false;
    const auto retry = qEnvironmentVariableIntValue("MELODY_ENGINE_RETRY_MS", &number);
    reconnect_timer_->setInterval(number && retry > 0 ? retry : 3'000);
    connect(reconnect_timer_, &QTimer::timeout, this, [this] { maintain(); });
    reconnect_timer_->start();

    position_timer_ = new QTimer(this);
    position_timer_->setInterval(500);
    connect(position_timer_, &QTimer::timeout, this, [this] {
        const auto status = state().status;
        if (status != QStringLiteral("playing") && status != QStringLiteral("loading")) {
            return;
        }
        send(QStringLiteral("playback.state"), protocol::Json::object());
    });
    position_timer_->start();
}

bool EnginePlayback::open() {
    client_ = handshake();
    return client_ != nullptr;
}

std::unique_ptr<protocol::Client> EnginePlayback::handshake() {
    auto connected = protocol::Client::connect(endpoint_);
    if (!connected) {
        return nullptr;
    }
    auto client = std::move(*connected);
    // Decided once, on connecting. An engine of another protocol
    // is not used; one that is older is, and said so.
    if (auto info = client->call("engine.info")) {
        const auto peer = protocol::peer_version(*info);
        engine_level_.store(peer.level);
        // One that cannot open its database says why, and is not used.
        const auto problem = protocol::displayable_text(info->value("problem", std::string{}));
        auto said = !problem.empty()
                        ? problem
                        : protocol::compatibility_message(
                              peer, protocol::displayable_text(info->value("name", std::string{})),
                              "Melody");
        bool tell = false;
        {
            const std::lock_guard guard{mutex_};
            tell = said != version_said_;
            version_said_ = said;
        }
        if (tell && !said.empty()) {
            const QPointer self{this};
            QMetaObject::invokeMethod(
                this,
                [self, message = QString::fromStdString(said)] {
                    if (self) {
                        emit self->versionNotice(message);
                    }
                },
                Qt::QueuedConnection);
        }
        if (!problem.empty() ||
            protocol::compatibility(peer) == protocol::Compatibility::incompatible) {
            client->close();
            return nullptr;
        }
    }
    {
        const std::lock_guard guard{mutex_};
        sequence_ = 0;
    }

    const QPointer self{this};
    client->on_event([self, this](const protocol::Event& event) {
        // Parsed here, on the reader thread, so the signal carries nothing
        // that needs decoding on the UI thread.
        if (event.name == "catalogue.listened") {
            auto raw = protocol::decode_raw_path(event.data.value("path", std::string{}));
            if (self && raw) {
                QMetaObject::invokeMethod(
                    self,
                    [self, path = std::move(*raw)] {
                        if (self) {
                            emit self->listened(path);
                        }
                    },
                    Qt::QueuedConnection);
            }
            return;
        }
        // The room this engine listens in -- who is there.
        if (event.name == "together.changed") {
            QStringList listeners;
            for (const auto& name : event.data.value("listeners", protocol::Json::array())) {
                if (name.is_string()) {
                    listeners << QString::fromStdString(name.get<std::string>());
                }
            }
            const auto role = QString::fromStdString(event.data.value("role", std::string{}));
            if (self) {
                QMetaObject::invokeMethod(
                    self,
                    [self, listeners, role] {
                        if (self) {
                            emit self->togetherChanged(listeners, role);
                        }
                    },
                    Qt::QueuedConnection);
            }
            return;
        }
        if (event.name == "catalogue.rating_changed") {
            const auto hash = QString::fromStdString(event.data.value("hash", std::string{}));
            const auto rating = event.data.value("rating", 0U);
            if (self && !hash.isEmpty()) {
                QMetaObject::invokeMethod(
                    self,
                    [self, hash, rating] {
                        if (self) {
                            emit self->ratingChanged(hash, rating);
                        }
                    },
                    Qt::QueuedConnection);
            }
            return;
        }
        if (event.name == "catalogue.changed") {
            const auto decoded = [&event](const char* key) {
                std::vector<std::string> values;
                for (const auto& value : event.data.value(key, protocol::Json::array())) {
                    if (value.is_string()) {
                        if (auto raw = protocol::decode_raw_path(value.get<std::string>())) {
                            values.push_back(std::move(*raw));
                        }
                    }
                }
                return values;
            };
            auto paths = decoded("paths");
            auto albums = decoded("albums");
            const bool everything = event.data.value("everything", false);
            if (self) {
                QMetaObject::invokeMethod(
                    self,
                    [self, paths = std::move(paths), albums = std::move(albums), everything] {
                        if (self) {
                            emit self->catalogueChanged(paths, albums, everything);
                        }
                    },
                    Qt::QueuedConnection);
            }
            return;
        }
        if (event.name == "artist_image.changed") {
            const auto artist = QString::fromStdString(event.data.value("artist", std::string{}));
            if (self && !artist.isEmpty()) {
                QMetaObject::invokeMethod(
                    self,
                    [self, artist] {
                        if (self) {
                            emit self->artistImageChanged(artist);
                        }
                    },
                    Qt::QueuedConnection);
            }
            return;
        }
        if (event.name == "catalogue.albums_added") {
            const auto raw = [](const protocol::Json& from, const char* key) {
                auto decoded = protocol::decode_raw_path(from.value(key, std::string{}));
                return decoded ? std::move(*decoded) : std::string{};
            };
            std::vector<AlbumArrival> albums;
            for (const auto& album : event.data.value("albums", protocol::Json::array())) {
                if (!album.is_object()) {
                    continue;
                }
                AlbumArrival arrival{.artist = album.value("artist", std::string{}),
                                     .album = album.value("album", std::string{}),
                                     .date = album.value("date", std::string{}),
                                     .folder = raw(album, "folder"),
                                     .paths = {}};
                for (const auto& path : album.value("paths", protocol::Json::array())) {
                    if (auto decoded = protocol::decode_raw_path(
                            path.is_string() ? path.get<std::string>() : std::string{})) {
                        arrival.paths.push_back(std::move(*decoded));
                    }
                }
                albums.push_back(std::move(arrival));
            }
            if (self && !albums.empty()) {
                QMetaObject::invokeMethod(
                    self,
                    [self, albums = std::move(albums)] {
                        if (self) {
                            emit self->albumsAdded(albums);
                        }
                    },
                    Qt::QueuedConnection);
            }
            return;
        }
        if (event.name == "dynamic.rules") {
            auto rules = dynamicRulesOf(event.data);
            if (self) {
                QMetaObject::invokeMethod(
                    self,
                    [self, rules = std::move(rules)]() mutable {
                        if (self) {
                            self->adoptDynamicRules(std::move(rules));
                        }
                    },
                    Qt::QueuedConnection);
            }
            return;
        }
        if (event.name == "list.continuations") {
            auto continuations = continuationsOf(event.data);
            if (self) {
                QMetaObject::invokeMethod(
                    self,
                    [self, continuations = std::move(continuations)]() mutable {
                        if (self) {
                            self->adoptContinuations(std::move(continuations));
                        }
                    },
                    Qt::QueuedConnection);
            }
            return;
        }
        if (event.name == "list.changed") {
            const auto id = QString::fromStdString(event.data.value("id", std::string{}));
            const auto revision =
                static_cast<quint64>(event.data.value("revision", std::uint64_t{0}));
            const bool deleted = event.data.value("deleted", false);
            if (self && !id.isEmpty()) {
                QMetaObject::invokeMethod(
                    self,
                    [self, id, revision, deleted] {
                        if (self) {
                            emit self->listChanged(id, revision, deleted);
                        }
                    },
                    Qt::QueuedConnection);
            }
            return;
        }
        if (event.name == "playback.changed") {
            adopt(event.data);
        } else if (event.name == "outputs.changed") {
            adoptOutputs(event.data);
        } else {
            return;
        }
        if (self) {
            QMetaObject::invokeMethod(
                self,
                [self] {
                    if (self) {
                        emit self->changed();
                    }
                },
                Qt::QueuedConnection);
        }
    });

    // Asked once, so the workspace is correct before the first event arrives.
    auto snapshot = client->call("playback.state", protocol::Json{{"playback", playback_}});
    if (!snapshot && playback_ != "main" && snapshot.error().code == core::ErrorCode::not_found) {
        snapshot = client->call("playback.state");
    }
    if (snapshot)
        adopt(*snapshot, true);
    if (auto answer = client->call("outputs.list")) {
        adoptOutputs(*answer);
    }
    return client;
}

void EnginePlayback::connectInBackground() {
    if (connecting_) {
        return;
    }
    connecting_ = true;
    // On the command worker, which has nothing to do while there is no
    // connection, and which the destructor already waits for. An engine of
    // this computer's that does not answer is started again there too.
    static_cast<void>(QtConcurrent::run(&pool_, [this, revive = revive_] {
        auto client = handshake();
        if (!client && revive && revive()) {
            client = handshake();
        }
        {
            const std::lock_guard guard{mutex_};
            arrived_ = std::move(client);
        }
        // Dropped if this object is gone by then; arrived_ goes with it.
        QMetaObject::invokeMethod(this, [this] { takeArrived(); }, Qt::QueuedConnection);
    }));
}

void EnginePlayback::takeArrived() {
    connecting_ = false;
    std::unique_ptr<protocol::Client> client;
    {
        const std::lock_guard guard{mutex_};
        client = std::move(arrived_);
    }
    if (!client) {
        return;
    }
    client_ = std::move(client);
    refreshDynamicRules();
    refreshContinuations();
    emit connected();
    emit changed();
}

void EnginePlayback::maintain() {
    if (client_ && client_->connected()) {
        return;
    }
    if (client_) {
        // Calls on a dead connection fail rather than block, so this does not
        // hold the UI thread.
        pool_.waitForDone();
        client_->close();
        client_.reset();
        {
            const std::lock_guard guard{mutex_};
            state_ = State{};
        }
        emit changed();
    }
    // Never on this thread: an engine crashing as it starts answers late or
    // not at all, and starting one waits on systemctl.
    connectInBackground();
}

void EnginePlayback::request(const QString& method, protocol::Json params, Answer answer,
                             const bool settles) {
    if (!client_) {
        answer(std::unexpected(core::Error{
            .code = core::ErrorCode::io, .message = "no engine is connected", .context = {}}));
        return;
    }
    const QPointer self{this};
    const bool targeted = protocol::targets_playback(method.toStdString());
    if (targeted)
        params["playback"] = playback_;
    const auto target = targeted ? playback_ : std::string{};
    if (settles) {
        ++in_flight_;
    }
    static_cast<void>(QtConcurrent::run(&pool_, [self, this, method, params = std::move(params),
                                                 answer = std::move(answer), settles, target] {
        if (!self || client_ == nullptr) {
            if (settles) {
                --in_flight_;
            }
            return;
        }
        auto result = client_->call(method.toStdString(), params);
        if (settles) {
            --in_flight_;
        }
        QMetaObject::invokeMethod(
            self,
            [self, answer, result = std::move(result), settles, target] {
                if (!self) {
                    return;
                }
                if (!target.empty() && target != self->playback_)
                    return;
                answer(result);
                // A state skipped while this was on its way is looked at
                // again now.
                if (settles) {
                    emit self->changed();
                }
            },
            Qt::QueuedConnection);
    }));
}

void EnginePlayback::retire() {
    revive_ = nullptr;
    if (reconnect_timer_ != nullptr) {
        reconnect_timer_->stop();
    }
    if (position_timer_ != nullptr) {
        position_timer_->stop();
    }
}

bool EnginePlayback::active() const { return client_ != nullptr && client_->connected(); }

std::string EnginePlayback::playbackId() const {
    const std::lock_guard guard{mutex_};
    return playback_;
}

void EnginePlayback::queueEntries(QueueAnswer answer) {
    request(QStringLiteral("playback.queue"), protocol::Json::object(),
            [answer = std::move(answer)](const core::Result<protocol::Json>& result) {
                if (!result) {
                    return;
                }
                const auto list = result->find("list");
                answer(queueRows(*result), list != result->end() && list->is_string()
                                               ? list->get<std::string>()
                                               : std::string{});
            });
}

void EnginePlayback::nowPlaying(NowPlayingAnswer answer) {
    request(QStringLiteral("playback.now_playing"), protocol::Json::object(),
            [answer = std::move(answer)](const core::Result<protocol::Json>& result) {
                if (!result || !result->is_object()) {
                    answer(std::nullopt);
                    return;
                }
                const auto track = result->find("track");
                if (track == result->end() || !track->is_object()) {
                    answer(std::nullopt);
                    return;
                }
                const auto text = [&track](const char* key) {
                    const auto found = track->find(key);
                    return found != track->end() && found->is_string() ? found->get<std::string>()
                                                                       : std::string{};
                };
                auto decoded = protocol::decode_raw_path(text("path"));
                const auto identity = core::StableId::parse(text("entry"));
                if (!decoded || !identity) {
                    answer(std::nullopt);
                    return;
                }
                LocalTrackRow row;
                row.entry_id = *identity;
                row.raw_path = std::move(*decoded);
                row.title = text("title");
                row.artist = text("artist");
                row.album = text("album");
                row.album_artist = text("album_artist");
                row.date = text("date");
                row.track_number = text("track_number");
                if (const auto duration = track->find("duration_ms");
                    duration != track->end() && duration->is_number_integer() &&
                    duration->get<std::int64_t>() > 0) {
                    row.duration_ms = duration->get<std::int64_t>();
                }
                answer(std::move(row));
            });
}

namespace {
std::optional<LocalTrackRow> queue_row(const protocol::Json& value) {
    auto entry = engine::queue_entry_from_json(value);
    if (!entry || entry->source.empty()) {
        return std::nullopt;
    }
    LocalTrackRow row;
    row.entry_id = entry->entry_id;
    row.raw_path = std::move(entry->source.raw_path);
    row.selection = entry->source.selection;
    row.segment = entry->source.segment;
    row.title = std::move(entry->title);
    row.album_artist = std::move(entry->group.album_artist);
    row.artist = std::move(entry->group.artist);
    row.album = std::move(entry->group.album);
    row.date = std::move(entry->group.date);
    if (entry->duration_ms && *entry->duration_ms >= 0) {
        row.duration_ms = entry->duration_ms;
    }
    return row;
}
} // namespace

std::vector<LocalTrackRow> EnginePlayback::queueRows(const protocol::Json& answer) {
    const auto entries = answer.find("entries");
    if (entries == answer.end() || !entries->is_array()) {
        return {};
    }
    std::vector<LocalTrackRow> rows;
    rows.reserve(entries->size());
    for (const auto& item : *entries) {
        if (auto row = queue_row(item)) {
            rows.push_back(std::move(*row));
        }
    }
    return rows;
}

EnginePlayback::~EnginePlayback() {
    // Before the client goes: a queued command would otherwise call through a
    // destroyed connection.
    pool_.waitForDone();
    if (client_) {
        client_->close();
    }
}

void EnginePlayback::adopt(const protocol::Json& payload, bool switching) {
    const std::lock_guard guard{mutex_};
    const auto id = payload.value("playback", std::string{"main"});
    if (id != playback_) {
        if (!switching)
            return;
        playback_ = id;
        sequence_ = 0;
        for (auto& output : state_.outputs)
            output.selected = output.playback == id;
    }
    // An engine from before sequences has none, and every state is taken.
    if (const auto sequence = payload.find("sequence");
        sequence != payload.end() && sequence->is_number_integer()) {
        const auto made = sequence->get<std::uint64_t>();
        if (made <= sequence_) {
            return;
        }
        sequence_ = made;
    }
    state_.status = QString::fromStdString(payload.value("status", std::string{"stopped"}));
    state_.entry = payload.contains("entry") && payload.at("entry").is_string()
                       ? QString::fromStdString(payload.at("entry").get<std::string>())
                       : QString{};
    state_.list = payload.contains("list") && payload.at("list").is_string()
                      ? QString::fromStdString(payload.at("list").get<std::string>())
                      : QString{};
    state_.path.clear();
    if (payload.contains("path") && payload.at("path").is_string()) {
        // A raw path is bytes, so it travels base64. Decoded here
        // rather than at every use, and a path this client cannot represent
        // is left empty rather than shown mangled.
        if (auto decoded = protocol::decode_raw_path(payload.at("path").get<std::string>())) {
            state_.path =
                QString::fromLocal8Bit(decoded->data(), static_cast<qsizetype>(decoded->size()));
        }
    }
    state_.position_ms = payload.value("position_ms", qint64{0});
    state_.duration_ms = payload.value("duration_ms", qint64{-1});
    state_.queue_size = payload.value("queue_size", std::size_t{0});
    state_.requests = payload.value("requests", std::size_t{0});
    state_.volume_percent = payload.value("volume_percent", 100);
    state_.instance = payload.value("instance", std::uint64_t{0});
    state_.queue_revision = payload.value("queue_revision", std::uint64_t{0});
    state_.requests_revision = payload.value("requests_revision", std::uint64_t{0});
    state_.consumed = payload.contains("consumed") && payload.at("consumed").is_string()
                          ? QString::fromStdString(payload.at("consumed").get<std::string>())
                          : QString{};
    if (const auto modes = payload.find("modes"); modes != payload.end() && modes->is_object()) {
        state_.modes = engine::modes_from_json(*modes);
    }
    state_.output_target.reset();
    state_.default_output.reset();
    state_.output_available = true;
    state_.output_suspended = false;
    state_.speakers_taken_by.clear();
    state_.error.clear();
    if (const auto error = payload.find("error"); error != payload.end() && error->is_string()) {
        state_.error = QString::fromStdString(error->get<std::string>());
    }
    state_.devices.clear();
    state_.underruns = 0;
    if (const auto output = payload.find("output");
        output != payload.end() && output->is_object()) {
        const auto text = [&output](const char* key) -> std::optional<std::string> {
            const auto value = output->find(key);
            return value != output->end() && value->is_string()
                       ? std::optional{value->get<std::string>()}
                       : std::nullopt;
        };
        state_.output_target = text("target");
        state_.default_output = text("default");
        state_.output_available = output->value("available", true);
        state_.output_suspended = output->value("suspended", false);
        state_.speakers_taken_by = QString::fromStdString(output->value("taken_by", std::string{}));
        state_.underruns = output->value("underruns", std::uint64_t{0});
        if (const auto devices = output->find("devices");
            devices != output->end() && devices->is_array()) {
            for (const auto& device : *devices) {
                state_.devices.push_back(
                    State::Device{.name = device.value("name", std::string{}),
                                  .description = device.value("description", std::string{})});
            }
        }
    }
    if (const auto buffer = payload.find("buffer");
        buffer != payload.end() && buffer->is_object()) {
        state_.buffer_capacity_ms = buffer->value("capacity_ms", qint64{0});
        state_.buffer_start_threshold_ms = buffer->value("start_threshold_ms", qint64{0});
        state_.buffer_pending = buffer->value("pending", false);
    }
    state_.replay_gain_mode = audio::ReplayGainMode::off;
    if (const auto gain = payload.find("replay_gain"); gain != payload.end() && gain->is_object()) {
        state_.replay_gain_preamps.with_gain_db = gain->value("preamp_with_gain_db", 0.0F);
        state_.replay_gain_preamps.without_gain_db = gain->value("preamp_without_gain_db", 0.0F);
        const auto name = gain->value("mode", std::string{"off"});
        if (name == "track") {
            state_.replay_gain_mode = audio::ReplayGainMode::track;
        } else if (name == "album") {
            state_.replay_gain_mode = audio::ReplayGainMode::album;
        }
    }
}

void EnginePlayback::adoptOutputs(const protocol::Json& payload) {
    std::vector<State::Output> outputs;
    if (const auto listed = payload.find("outputs");
        listed != payload.end() && listed->is_array()) {
        for (const auto& output : *listed) {
            if (!output.is_object()) {
                continue;
            }
            outputs.push_back(State::Output{
                .id = output.value("id", std::string{}),
                .name = protocol::displayable_text(output.value("name", std::string{})),
                .local = output.value("local", false),
                .online = output.value("online", false),
                .selected = output.value("selected", false),
                .icon = output.value("icon", std::string{}),
                .playback = output.value("playback", std::string{}),
                .list = output.contains("list") && output.at("list").is_string()
                            ? output.at("list").get<std::string>()
                            : std::string{},
                .stamp = output.value("stamp", std::string{}),
                .track = output.value("track", std::string{}),
                .status = output.value("status", std::string{}),
                .occupied = output.value("occupied", false)});
        }
    }
    const std::lock_guard guard{mutex_};
    for (auto& output : outputs)
        if (!output.playback.empty())
            output.selected = output.playback == playback_;
    state_.outputs = std::move(outputs);
}

void EnginePlayback::selectOutput(const std::string& id, bool control, const std::string& source,
                                  const std::string& destination) {
    if (!client_ || switching_)
        return;
    switching_ = true;
    protocol::Json params{{"id", id}, {"playback", playback_}};
    if (!source.empty())
        params["source"] = source;
    if (!destination.empty())
        params["destination"] = destination;
    const QPointer self{this};
    static_cast<void>(QtConcurrent::run(&pool_, [self, this, params = std::move(params), control] {
        if (!self || !client_)
            return;
        auto result = client_->call(control ? "outputs.control" : "outputs.select", params);
        if (result)
            result = client_->call("playback.state",
                                   protocol::Json{{"playback", result->at("playback")}});
        auto listed = client_->call("outputs.list");
        QMetaObject::invokeMethod(
            this,
            [this, result = std::move(result), listed = std::move(listed)] {
                switching_ = false;
                const auto before = playback_;
                if (listed)
                    adoptOutputs(*listed);
                if (result)
                    adopt(*result, true);
                else
                    emit failed(QString::fromStdString(result.error().message));
                if (before != playback_)
                    emit playbackSwitched();
                emit changed();
            },
            Qt::QueuedConnection);
    }));
}

EnginePlayback::State EnginePlayback::state() const {
    const std::lock_guard guard{mutex_};
    return state_;
}

void EnginePlayback::send(const QString& method, protocol::Json params) {
    std::vector<std::pair<QString, protocol::Json>> one;
    one.emplace_back(method, std::move(params));
    send(std::move(one));
}

void EnginePlayback::send(std::vector<std::pair<QString, protocol::Json>> calls) {
    if (!client_ || calls.empty() || switching_) {
        return;
    }
    // Off the UI thread: a call blocks on a round trip, and a transport
    // button must not wait for one. The answer is a state document, so it is
    // adopted rather than discarded and the UI is correct without waiting for
    // the event that follows.
    //
    // A sequence travels as one task rather than as several, so nothing can be
    // interleaved between a queue and the play that names it.
    const QPointer self{this};
    const auto before = state();
    for (auto& [method, params] : calls) {
        params["playback"] = playback_;
        if ((method == QStringLiteral("playback.replace_queue") ||
             method == QStringLiteral("list.play")) &&
            before.queue_size == 0 && before.requests == 0 && before.entry.isEmpty() && !settling())
            params["require_empty"] = true;
    }
    ++in_flight_;
    static_cast<void>(QtConcurrent::run(&pool_, [self, this, calls = std::move(calls)] {
        if (!self || client_ == nullptr) {
            --in_flight_;
            return;
        }
        bool adopted = false;
        for (const auto& [method, params] : calls) {
            auto answer = client_->call(method.toStdString(), params);
            if (!answer) {
                // Said, not swallowed: a play that did nothing and gave no
                // reason is how an output that cannot play looks like a
                // broken client.
                if (self && client_->connected()) {
                    const auto message =
                        QString::fromStdString(protocol::displayable_text(answer.error().message));
                    QMetaObject::invokeMethod(
                        self,
                        [self, message] {
                            if (self) {
                                emit self->failed(message);
                            }
                        },
                        Qt::QueuedConnection);
                }
                break;
            }
            // Only a state is taken as one: list.play answers what it
            // started, and the state asked for after it says the rest.
            if (answer->contains("status")) {
                adopt(*answer);
                adopted = true;
            }
        }
        // Before the change is announced, so whoever looks at it sees the
        // engine as having caught up.
        --in_flight_;
        if (!self) {
            return;
        }
        if (!adopted) {
            // Still announced: a state skipped while this was in flight is
            // looked at again now.
            QMetaObject::invokeMethod(
                self,
                [self] {
                    if (self) {
                        emit self->changed();
                    }
                },
                Qt::QueuedConnection);
            return;
        }
        QMetaObject::invokeMethod(
            self,
            [self] {
                if (self) {
                    emit self->changed();
                }
            },
            Qt::QueuedConnection);
    }));
}

std::optional<LocalTrackRow> EnginePlayback::rowOfEntry(const protocol::Json& entry) {
    if (!entry.contains("entry")) {
        return std::nullopt;
    }
    auto row = queue_row(entry);
    if (row) {
        // Up Next displays the title the engine holds without another probe.
        row->probed = !row->title.empty();
    }
    return row;
}

std::optional<formats::ReplayGainInfo> cueReplayGain(const LocalTrackRow& row) {
    if (!row.logical_reference || !row.logical_reference->starts_with("cue-v1")) {
        return std::nullopt;
    }
    return formats::cue_replay_gain([&row](std::string_view name) -> std::string_view {
        const auto canonical = metadata::canonicalize_field_name(name);
        for (auto field = row.metadata.fields.rbegin(); field != row.metadata.fields.rend();
             ++field) {
            if (field->provenance == metadata::FieldProvenance::segment &&
                field->canonical_name == canonical && !field->values.empty()) {
                return field->values.back();
            }
        }
        return "";
    });
}

namespace {
enum class QueueForm : std::uint8_t { entry, edit };

protocol::Json queue_item(const LocalTrackRow& row, QueueForm form) {
    protocol::Json item = protocol::Json::object();
    item["path"] = protocol::encode_raw_path(row.raw_path);
    // The row's own identity, so the engine's queue and this
    // model agree about which entry is which with no second mapping.
    item["entry"] = row.entry_id.to_string();
    // What a scrobble names for a file outside the engine's library.
    if (!row.title.empty()) {
        item["title"] = row.title;
    }
    if (row.duration_ms) {
        item["duration_ms"] = *row.duration_ms;
    }
    // Which release this belongs to, so the engine can shuffle albums as
    // units. Sent because its queue is paths and this is a tagging decision
    // the client has already made.
    if (!row.album.empty() || !row.album_artist.empty() || !row.artist.empty()) {
        // Edits carry the same album fields directly on the item.
        auto& group = form == QueueForm::entry ? item["group"] : item;
        group["album_artist"] = row.album_artist;
        group["artist"] = row.artist;
        group["album"] = row.album;
        group["date"] = row.date;
    }
    constexpr auto compact = output::MissingFields::omit;
    if (row.selection.stream_index || row.selection.subsong_index) {
        item["selection"] = output::selection_json(row.selection, compact);
    }
    if (row.segment) {
        item["segment"] = output::segment_json(*row.segment, compact);
    }
    if (const auto gain = cueReplayGain(row)) {
        item["replay_gain"] = output::gain_json(*gain, compact);
    }
    return item;
}

void add_queue_call(std::vector<std::pair<QString, protocol::Json>>& calls, const QString& method,
                    protocol::Json params, const QString& list) {
    if (!list.isEmpty()) {
        params["list"] = list.toStdString();
    }
    calls.emplace_back(method, std::move(params));
}

} // namespace

void EnginePlayback::setRequests(const audio::RequestQueue<LocalTrackRow>& requests) {
    auto entries = protocol::Json::array();
    auto identities = protocol::Json::array();
    for (const auto& entry : requests.pending()) {
        entries.push_back(queue_item(entry.source, QueueForm::entry));
        identities.push_back(entry.source.entry_id.to_string());
    }
    // Enqueue first: a request names an entry the engine holds, and up-next
    // can carry a track that was never in the playing list. The two travel as
    // one sequence, so the engine never sees the second without the first.
    std::vector<std::pair<QString, protocol::Json>> calls;
    calls.emplace_back(QStringLiteral("playback.enqueue"),
                       protocol::Json{{"entries", std::move(entries)}});
    calls.emplace_back(QStringLiteral("playback.set_requests"),
                       protocol::Json{{"entries", std::move(identities)}});
    send(std::move(calls));
}

std::vector<std::pair<QString, protocol::Json>>
EnginePlayback::queueCalls(const std::vector<LocalTrackRow>& rows, const QString& list) const {
    std::vector<std::pair<QString, protocol::Json>> calls;
    // The first request replaces the queue, even when the new queue is empty.
    std::size_t first = 0;
    do {
        auto items = list_batch(first, rows.size(), [&](std::size_t index) {
            return queue_item(rows[index], first == 0 ? QueueForm::entry : QueueForm::edit);
        });
        const auto count = items.size();
        protocol::Json params;
        if (first == 0) {
            params["entries"] = std::move(items);
            add_queue_call(calls, QStringLiteral("playback.replace_queue"), std::move(params),
                           list);
        } else {
            auto& insert = params["edits"][0];
            insert["after"] = rows[first - 1].entry_id.to_string();
            insert["insert"] = std::move(items);
            add_queue_call(calls, QStringLiteral("playback.edit_queue"), std::move(params), list);
        }
        first += count;
    } while (first < rows.size());
    return calls;
}

std::size_t EnginePlayback::queuePrint(const LocalTrackRow& row) {
    const auto source = entry_fingerprint(
        row.raw_path, row.segment ? std::optional{row.segment->start_sample} : std::nullopt,
        row.segment ? row.segment->end_sample : std::nullopt, row.selection.stream_index,
        row.selection.subsong_index);
    if (const auto gain = cueReplayGain(row)) {
        return entry_fingerprint(source, gain->track_gain_db, gain->track_peak, gain->album_gain_db,
                                 gain->album_peak);
    }
    return source;
}

std::vector<persistence::ListEntryPrint>
EnginePlayback::queuePrints(const std::vector<LocalTrackRow>& rows) {
    std::vector<persistence::ListEntryPrint> prints;
    prints.reserve(rows.size());
    for (const auto& row : rows) {
        prints.push_back({.entry = row.entry_id, .print = queuePrint(row)});
    }
    return prints;
}

std::vector<std::pair<QString, protocol::Json>>
EnginePlayback::editQueueCalls(const std::vector<persistence::ListEntryPrint>& before,
                               const std::vector<LocalTrackRow>& rows, const QString& list) const {
    const auto wanted = queuePrints(rows);
    const auto plan = persistence::plan_list_edits(before, wanted);
    std::vector<std::pair<QString, protocol::Json>> calls;
    EditCursor cursor;
    while (cursor.operation < plan.size()) {
        protocol::Json params;
        params["edits"] = cursor.take(plan, wanted, [&](std::size_t index) {
            return queue_item(rows[index], QueueForm::edit);
        });
        add_queue_call(calls, QStringLiteral("playback.edit_queue"), std::move(params), list);
    }
    return calls;
}

void EnginePlayback::editQueue(const std::vector<persistence::ListEntryPrint>& before,
                               const std::vector<LocalTrackRow>& rows, const QString& list) {
    if (auto calls = editQueueCalls(before, rows, list); !calls.empty()) {
        send(std::move(calls));
    }
}

void EnginePlayback::replaceQueue(const std::vector<LocalTrackRow>& rows, const QString& list) {
    send(queueCalls(rows, list));
}

QHash<QString, EnginePlayback::Continuation>
EnginePlayback::continuationsOf(const protocol::Json& data) {
    QHash<QString, Continuation> found;
    const auto lists = data.find("continuations");
    if (lists == data.end() || !lists->is_array()) {
        return found;
    }
    for (const auto& value : *lists) {
        if (!value.is_object()) {
            continue;
        }
        const auto list = QString::fromStdString(value.value("list", std::string{}));
        if (!list.isEmpty()) {
            const auto count = [&value](const char* key, const int fallback) {
                const auto found_count = value.find(key);
                return found_count != value.end() && found_count->is_number_integer() &&
                               found_count->get<std::int64_t>() >= 0
                           ? static_cast<int>(
                                 std::min<std::int64_t>(found_count->get<std::int64_t>(), 500))
                           : fallback;
            };
            found.insert(
                list,
                Continuation{.rule_id = QString::fromStdString(value.value("rule", std::string{})),
                             .name = QString::fromStdString(value.value("name", std::string{})),
                             .query = QString::fromStdString(value.value("query", std::string{})),
                             .group_by =
                                 QString::fromStdString(value.value("group_by", std::string{})),
                             .groups = count("groups", 0),
                             .per_group = count("per_group", 0),
                             .limit = count("limit", 100),
                             .shuffle = value.value("shuffle", false)});
        }
    }
    return found;
}

void EnginePlayback::adoptContinuations(QHash<QString, Continuation> continuations) {
    if (continuations == continuations_) {
        return;
    }
    continuations_ = std::move(continuations);
    emit continuationsChanged();
}

void EnginePlayback::refreshContinuations() {
    request(QStringLiteral("list.continuations"), protocol::Json::object(),
            [this](const core::Result<protocol::Json>& answer) {
                if (answer) {
                    adoptContinuations(continuationsOf(*answer));
                }
            });
}

void EnginePlayback::setContinuation(const QString& list, const std::optional<QString>& rule_id) {
    protocol::Json params{{"list", list.toStdString()}};
    if (rule_id) {
        params["rule"] = rule_id->toStdString();
    }
    request(QStringLiteral("list.continuation.set"), std::move(params),
            [this](const core::Result<protocol::Json>& answer) {
                if (!answer) {
                    emit failed(QString::fromStdString(answer.error().message));
                }
            });
}

QVector<DynamicPlaylistDefinition> EnginePlayback::dynamicRulesOf(const protocol::Json& data) {
    QVector<DynamicPlaylistDefinition> rules;
    const auto told = data.find("rules");
    if (told == data.end() || !told->is_array()) {
        return rules;
    }
    for (const auto& value : *told) {
        auto rule = dynamicRuleOf(value);
        if (!rule.id.isEmpty()) {
            rules.push_back(std::move(rule));
        }
    }
    return rules;
}

void EnginePlayback::adoptDynamicRules(QVector<DynamicPlaylistDefinition> rules) {
    const bool first = !dynamic_rules_known_;
    dynamic_rules_known_ = true;
    if (!first && rules.size() == dynamic_rules_.size() &&
        std::equal(rules.begin(), rules.end(), dynamic_rules_.begin(),
                   [](const auto& a, const auto& b) {
                       return dynamicRuleJson(a) == dynamicRuleJson(b);
                   })) {
        return;
    }
    dynamic_rules_ = std::move(rules);
    emit dynamicRulesChanged();
}

void EnginePlayback::refreshDynamicRules() {
    request(QStringLiteral("dynamic.rules"), protocol::Json::object(),
            [this](const core::Result<protocol::Json>& answer) {
                if (answer) {
                    adoptDynamicRules(dynamicRulesOf(*answer));
                }
            });
}

void EnginePlayback::saveDynamicRule(const DynamicPlaylistDefinition& rule, RuleAnswer answer) {
    request(QStringLiteral("dynamic.save"), protocol::Json{{"rule", dynamicRuleJson(rule)}},
            [answer = std::move(answer)](const core::Result<protocol::Json>& saved) {
                if (!saved) {
                    answer(std::unexpected(saved.error()));
                    return;
                }
                const auto kept = saved->find("rule");
                answer(kept == saved->end() ? DynamicPlaylistDefinition{} : dynamicRuleOf(*kept));
            });
}

void EnginePlayback::deleteDynamicRule(const QString& id,
                                       std::function<void(core::Result<void>)> answer) {
    request(QStringLiteral("dynamic.delete"), protocol::Json{{"id", id.toStdString()}},
            [answer = std::move(answer)](const core::Result<protocol::Json>& deleted) {
                if (!deleted) {
                    answer(std::unexpected(deleted.error()));
                    return;
                }
                answer({});
            });
}

void EnginePlayback::pickDynamic(const DynamicPlaylistDefinition& rule,
                                 core::CancellationToken cancellation,
                                 std::function<void(std::size_t, std::size_t)> progress,
                                 std::function<void(core::Result<DynamicPicked>)> answer) {
    if (!client_) {
        answer(std::unexpected(core::Error{
            .code = core::ErrorCode::io, .message = "no engine is connected", .context = {}}));
        return;
    }
    const QPointer self{this};
    static_cast<void>(QtConcurrent::run(
        &pool_, [self, this, params = protocol::Json{{"rule", dynamicRuleJson(rule)}},
                 cancellation = std::move(cancellation), progress = std::move(progress),
                 answer = std::move(answer)] {
            if (!self || client_ == nullptr) {
                return;
            }
            auto outcome = client_->run_job(
                "dynamic.pick", params,
                [self, progress](const protocol::Json& reported) {
                    const auto done = reported.value("done", std::size_t{0});
                    const auto of = reported.value("of", std::size_t{0});
                    QMetaObject::invokeMethod(
                        self,
                        [self, progress, done, of] {
                            if (self && progress) {
                                progress(done, of);
                            }
                        },
                        Qt::QueuedConnection);
                },
                cancellation);
            core::Result<DynamicPicked> picked = std::unexpected(core::Error{});
            if (!outcome) {
                picked = std::unexpected(std::move(outcome.error()));
            } else if (const auto failed = outcome->find("error"); failed != outcome->end()) {
                picked = std::unexpected(
                    core::Error{.code = core::ErrorCode::backend,
                                .message = failed->is_string() ? failed->get<std::string>()
                                                               : std::string{"the pick failed"},
                                .context = {}});
            } else if (outcome->value("cancelled", false)) {
                picked = std::unexpected(core::Error{
                    .code = core::ErrorCode::cancelled, .message = "cancelled", .context = {}});
            } else {
                DynamicPicked found{.paths = {},
                                    .matched = outcome->value("matched", std::size_t{0}),
                                    .unmatched = outcome->value("unmatched", std::size_t{0})};
                for (const auto& encoded : outcome->value("paths", protocol::Json::array())) {
                    if (!encoded.is_string()) {
                        continue;
                    }
                    if (auto path = protocol::decode_raw_path(encoded.get<std::string>())) {
                        found.paths.push_back(std::move(*path));
                    }
                }
                picked = std::move(found);
            }
            QMetaObject::invokeMethod(
                self,
                [self, answer, picked = std::move(picked)] {
                    if (self) {
                        answer(picked);
                    }
                },
                Qt::QueuedConnection);
        }));
}

void EnginePlayback::play(const std::vector<LocalTrackRow>& rows, const core::StableId& entry,
                          const QString& list) {
    auto calls = queueCalls(rows, list);
    calls.emplace_back(QStringLiteral("playback.play"),
                       protocol::Json{{"entry", entry.to_string()}});
    send(std::move(calls));
}

void EnginePlayback::playList(const QString& list, const core::StableId& entry) {
    std::vector<std::pair<QString, protocol::Json>> calls;
    calls.emplace_back(QStringLiteral("list.play"),
                       protocol::Json{{"id", list.toStdString()}, {"entry", entry.to_string()}});
    calls.emplace_back(QStringLiteral("playback.state"), protocol::Json::object());
    send(std::move(calls));
}

void EnginePlayback::resume() { send(QStringLiteral("playback.resume"), protocol::Json::object()); }

void EnginePlayback::pause() { send(QStringLiteral("playback.pause"), protocol::Json::object()); }

void EnginePlayback::stop() { send(QStringLiteral("playback.stop"), protocol::Json::object()); }

void EnginePlayback::next() { send(QStringLiteral("playback.next"), protocol::Json::object()); }

void EnginePlayback::previous() {
    send(QStringLiteral("playback.previous"), protocol::Json::object());
}

void EnginePlayback::seek(const qint64 position_ms) {
    send(QStringLiteral("playback.seek"), protocol::Json{{"position_ms", position_ms}});
}

void EnginePlayback::request(const core::StableId& entry) {
    send(QStringLiteral("playback.request"), protocol::Json{{"entry", entry.to_string()}});
}

void EnginePlayback::setOutput(const std::optional<std::string>& target) {
    send(QStringLiteral("playback.set_output"),
         protocol::Json{{"target", target ? protocol::Json(*target) : protocol::Json(nullptr)}});
}

void EnginePlayback::refreshOutputs() {
    send(QStringLiteral("playback.refresh_outputs"), protocol::Json::object());
}

void EnginePlayback::setBuffer(const qint64 capacity_ms, const qint64 start_threshold_ms) {
    send(QStringLiteral("playback.set_buffer"),
         protocol::Json{{"capacity_ms", capacity_ms}, {"start_threshold_ms", start_threshold_ms}});
}

void EnginePlayback::setVolume(const int percent) {
    send(QStringLiteral("playback.set_volume"), protocol::Json{{"percent", percent}});
}

void EnginePlayback::setModes(const audio::PlaybackModes& modes) {
    send(QStringLiteral("playback.set_modes"), engine::to_json(modes));
}

void EnginePlayback::setReplayGain(const audio::ReplayGainMode mode,
                                   const audio::ReplayGainPreamps preamps) {
    const auto* name = mode == audio::ReplayGainMode::track   ? "track"
                       : mode == audio::ReplayGainMode::album ? "album"
                                                              : "off";
    send(QStringLiteral("playback.set_replay_gain"),
         protocol::Json{{"mode", name},
                        {"preamp_with_gain_db", preamps.with_gain_db},
                        {"preamp_without_gain_db", preamps.without_gain_db}});
}

} // namespace trackknife::bench
