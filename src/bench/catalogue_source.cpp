// SPDX-License-Identifier: GPL-3.0-only

#include "bench/catalogue_source.hpp"

#include "trackknife/protocol/message.hpp"
#include "trackknife/protocol/version.hpp"

#include "bench/engine_launcher.hpp"
#include "bench/remote_engines.hpp"
#include "bench/settings_keys.hpp"
#include "trackknife/core/local_sources.hpp"
#include "trackknife/engine/remote_catalogue.hpp"

#include <QObject>
#include <QSettings>

#include <functional>
#include <utility>

namespace trackknife::bench {
namespace {

[[nodiscard]] QString endpointText(const protocol::Endpoint& endpoint) {
    return QString::fromStdString(core::display_raw_path(endpoint.describe()));
}

} // namespace

struct CatalogueSource::Link {
    std::optional<protocol::Endpoint> endpoint;
    std::optional<LocalEngine> local_engine;
    // One connect at a time. Held across the connect itself, which can take
    // seconds; `mutex` never is, so the window asking what the state is does
    // not wait behind a worker trying to reach an engine that is off.
    std::mutex connect_mutex;
    // The fields below. Replaced on reconnect, from whichever worker notices
    // first.
    std::mutex mutex;
    std::shared_ptr<protocol::Client> client;
    QString failure;
    // The name the engine gave for itself once connected (engine.info).
    QString announced;
    // The id the engine keeps, once it has said it.
    QString announced_id;
    // Whether the engine answered and said no, as opposed to not answering.
    // Decided from the error code: a client must never parse the message.
    bool refused{false};

    // With connect_mutex held.
    [[nodiscard]] std::shared_ptr<protocol::Client> connectLocked();
    // Blocks while it connects.
    [[nodiscard]] engine::RemoteCatalogue::Connection open();
};

CatalogueSource::CatalogueSource(std::filesystem::path database, const Role role)
    : database_(std::move(database)), role_(role), link_(std::make_shared<Link>()) {
    const QSettings settings;
    if (role == Role::local) {
        // This computer's engine is always there -- the one the
        // workspace starts, or one named for development and tests.
        const auto running =
            settings.value(QLatin1String(SettingsKeys::library_local_engine_socket_key), QString{})
                .toString();
        if (!running.isEmpty()) {
            endpoint_ = protocol::Endpoint::parse(running.toStdString(), {});
            if (!endpoint_) {
                link_->failure = QObject::tr("not an engine address: %1").arg(running);
                return;
            }
        } else {
            local_engine_ = bench::localEngine();
            if (!local_engine_) {
                link_->failure = QObject::tr("this computer's engine is not started here");
                return;
            }
            endpoint_ = protocol::Endpoint{
                .socket = local_engine_->socket, .host = {}, .port = 0, .token = {}};
        }
    } else {
        // The first engine elsewhere, if one is configured.
        const auto engines = loadRemoteEngines();
        const auto configured = engines.empty() ? RemoteEngineSetting{} : engines.front();
        if (!configureRemote(configured.address, sharedEnginePassword())) {
            return;
        }
    }
    finishConstruction();
}

CatalogueSource::CatalogueSource(std::filesystem::path database, const QString& address,
                                 const QString& password)
    : database_(std::move(database)), role_(Role::remote), link_(std::make_shared<Link>()) {
    if (configureRemote(address, password)) {
        finishConstruction();
    }
}

bool CatalogueSource::configureRemote(const QString& address, const QString& password) {
    if (address.trimmed().isEmpty()) {
        link_->failure = QObject::tr("no remote engine is configured");
        return false;
    }
    endpoint_ = protocol::Endpoint::parse(address.trimmed().toStdString(), password.toStdString());
    if (!endpoint_) {
        link_->failure = QObject::tr("not an engine address: %1").arg(address);
        return false;
    }
    return true;
}

void CatalogueSource::finishConstruction() {
    // An engine over TCP is not connected to here, on the window's thread at
    // startup: one that is switched off holds a connect for seconds. The
    // first open() connects -- from a worker, as the library panel's are.
    link_->endpoint = endpoint_;
    link_->local_engine = local_engine_;
    if (endpoint_->tcp()) {
        return;
    }
    const std::lock_guard guard{link_->connect_mutex};
    static_cast<void>(link_->connectLocked());
}

CatalogueSource::~CatalogueSource() = default;

std::shared_ptr<protocol::Client> CatalogueSource::Link::connectLocked() {
    {
        const std::lock_guard guard{mutex};
        if (client && client->connected()) {
            return client;
        }
    }
    if (!endpoint) {
        return nullptr;
    }
    auto connected =
        local_engine ? connectLocalEngine(*local_engine) : protocol::Client::connect(*endpoint);
    if (!connected) {
        const std::lock_guard guard{mutex};
        client.reset();
        failure = QString::fromUtf8(connected.error().message);
        refused = connected.error().code == core::ErrorCode::unauthorized;
        return nullptr;
    }
    // A connection that dropped is replaced, not repaired: an engine that
    // restarted is a new process, and catalogues already handed out keep the
    // old connection alive until they finish with it.
    std::shared_ptr<protocol::Client> made{std::move(*connected)};
    // What the engine calls itself, shown in place of its address. An
    // engine too old to say keeps being shown by address.
    QString name;
    QString id;
    if (auto info = made->call("engine.info", protocol::Json::object(), std::chrono::seconds{2});
        info) {
        if (info->contains("name") && info->at("name").is_string()) {
            name = QString::fromStdString(
                protocol::displayable_text(info->at("name").get<std::string>()));
        }
        if (info->contains("id") && info->at("id").is_string()) {
            id = QString::fromStdString(info->at("id").get<std::string>());
        }
        // An engine of another protocol is not used.
        const auto peer = protocol::peer_version(*info);
        if (protocol::compatibility(peer) == protocol::Compatibility::incompatible) {
            made->close();
            const std::lock_guard guard{mutex};
            client.reset();
            failure = QString::fromStdString(
                protocol::compatibility_message(peer, name.toStdString(), "Melody"));
            refused = true;
            return nullptr;
        }
    }
    const std::lock_guard guard{mutex};
    client = made;
    failure.clear();
    refused = false;
    if (!name.isEmpty()) {
        announced = name;
    }
    if (!id.isEmpty()) {
        announced_id = id;
    }
    return made;
}

engine::RemoteCatalogue::Connection CatalogueSource::Link::open() {
    const std::lock_guard connecting{connect_mutex};
    if (auto connected = connectLocked()) {
        return connected;
    }
    const std::lock_guard guard{mutex};
    return std::unexpected(core::Error{
        .code = core::ErrorCode::backend,
        .message = (failure.isEmpty() ? QObject::tr("no engine is connected")
                                      : QObject::tr("no engine is connected: %1").arg(failure))
                       .toStdString(),
        .context = {}});
}

std::unique_ptr<engine::Catalogue> CatalogueSource::open() const {
    return std::make_unique<engine::RemoteCatalogue>(link_->open());
}

std::unique_ptr<engine::Catalogue> CatalogueSource::openDeferred() const {
    return std::make_unique<engine::RemoteCatalogue>([link = link_] { return link->open(); });
}

QString CatalogueSource::failure() const {
    const std::lock_guard guard{link_->mutex};
    return link_->failure;
}

bool CatalogueSource::stopLocalEngine() const {
    return local_engine_ && bench::stopLocalEngine(*local_engine_).has_value();
}

bool CatalogueSource::reachable() const {
    const std::lock_guard guard{link_->mutex};
    return link_->client && link_->client->connected();
}

QString CatalogueSource::describe() const {
    const std::lock_guard guard{link_->mutex};
    const auto& failure = link_->failure;
    const auto& announced = link_->announced;
    const bool connected = link_->client && link_->client->connected();
    if (role_ == Role::local) {
        return connected ? QObject::tr("Library: this computer")
                         : QObject::tr("Library unavailable: this computer's engine did not "
                                       "start (%1)")
                               .arg(failure);
    }
    if (connected) {
        // By the name it gave, as its tab is; by address when it gave none.
        return announced.isEmpty()
                   ? QObject::tr("Library: engine at %1").arg(endpointText(*endpoint_))
                   : QObject::tr("Library: %1").arg(announced);
    }
    if (endpoint_) {
        // A refused password is its own case: the engine is there, and saying
        // "unreachable" would send someone looking at the network.
        return link_->refused
                   ? QObject::tr("Library unavailable: the engine at %1 refused the password")
                         .arg(endpointText(*endpoint_))
                   : QObject::tr("Library unavailable: the engine at %1 is unreachable")
                         .arg(endpointText(*endpoint_));
    }
    return QObject::tr("Library unavailable: %1").arg(failure);
}

QString CatalogueSource::name() const {
    if (role_ == Role::local || !endpoint_) {
        return QObject::tr("This computer");
    }
    {
        const std::lock_guard guard{link_->mutex};
        if (!link_->announced.isEmpty()) {
            return link_->announced;
        }
    }
    return addressName();
}

QString CatalogueSource::engineId() const {
    const std::lock_guard guard{link_->mutex};
    return link_->announced_id;
}

QString CatalogueSource::addressName() const {
    if (!endpoint_) {
        return {};
    }
    // The host alone reads as a place; a socket path is named by its file.
    if (endpoint_->tcp()) {
        return QString::fromStdString(endpoint_->host);
    }
    return QString::fromStdString(endpoint_->socket.filename().string());
}

} // namespace trackknife::bench
