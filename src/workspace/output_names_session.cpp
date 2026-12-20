// SPDX-License-Identifier: GPL-3.0-only
#include "workspace/output_names_session.hpp"

#include <QtConcurrent/QtConcurrentRun>

#include <chrono>
#include <string>
#include <utility>

namespace trackknife::bench {
namespace {

[[nodiscard]] QString text(const protocol::Json& object, const char* key) {
    const auto found = object.find(key);
    return found != object.end() && found->is_string()
               ? QString::fromStdString(found->get<std::string>())
               : QString{};
}

[[nodiscard]] core::Result<protocol::Json>
call(const protocol::Endpoint& endpoint, const std::string& method, const protocol::Json& params) {
    auto client = protocol::Client::connect(endpoint);
    if (!client) {
        return std::unexpected(std::move(client.error()));
    }
    return (*client)->call(method, params, std::chrono::seconds{5});
}

} // namespace

std::vector<OutputNamesSession::Output> outputsFrom(const protocol::Json& answer) {
    std::vector<OutputNamesSession::Output> outputs;
    const auto listed = answer.find("outputs");
    if (listed == answer.end() || !listed->is_array()) {
        return outputs;
    }
    for (const auto& output : *listed) {
        if (!output.is_object()) {
            continue;
        }
        OutputNamesSession::Output kept;
        kept.id = text(output, "id");
        kept.name = text(output, "name");
        // An older engine says only its own name.
        kept.reported =
            output.contains("reported_name") ? text(output, "reported_name") : kept.name;
        kept.renamed = kept.name != kept.reported;
        kept.hidden = output.value("hidden", false);
        kept.icon = output.value("icon", std::string{});
        kept.local = output.value("local", false);
        kept.online = output.value("online", false);
        kept.selected = output.value("selected", false);
        if (output.value("local", false)) {
            kept.kind = QObject::tr("This engine");
        } else if (kept.id.startsWith(QLatin1String("upnp:"))) {
            kept.kind = QObject::tr("UPnP speaker");
        } else {
            kept.kind = QObject::tr("Agent");
        }
        if (!kept.id.isEmpty()) {
            outputs.push_back(std::move(kept));
        }
    }
    return outputs;
}

OutputNamesSession::OutputNamesSession(protocol::Endpoint endpoint, QObject* parent)
    : QObject(parent), endpoint_(std::move(endpoint)) {}

void OutputNamesSession::load() {
    if (busy_) {
        return;
    }
    busy_ = true;
    status_ = tr("Asking the engine…");
    emit changed();
    QtConcurrent::run([endpoint = endpoint_] {
        return call(endpoint, "outputs.list", {{"all", true}}).transform(outputsFrom);
    }).then(this, [this](core::Result<std::vector<Output>> answer) {
        busy_ = false;
        known_ = answer.has_value();
        if (answer) {
            outputs_ = std::move(*answer);
            status_ = outputs_.empty() ? tr("The engine has no outputs yet") : QString{};
        } else {
            status_ = tr("Could not ask the engine · %1")
                          .arg(QString::fromStdString(answer.error().message));
        }
        emit changed();
    });
}

void OutputNamesSession::rename(const QString& id, const QString& name) {
    send("outputs.configure",
         protocol::Json{{"id", id.toStdString()}, {"name", name.trimmed().toStdString()}});
}

void OutputNamesSession::setShown(const QString& id, const bool shown) {
    send("outputs.configure", protocol::Json{{"id", id.toStdString()}, {"hidden", !shown}});
}

void OutputNamesSession::setIcon(const QString& id, const QString& icon) {
    send("outputs.configure",
         protocol::Json{{"id", id.toStdString()}, {"icon", icon.toStdString()}});
}

void OutputNamesSession::arrange(const std::vector<QString>& ids) {
    auto listed = protocol::Json::array();
    for (const auto& id : ids) {
        listed.push_back(id.toStdString());
    }
    send("outputs.arrange", protocol::Json{{"ids", std::move(listed)}});
}

void OutputNamesSession::send(const char* method, protocol::Json params) {
    if (!known_) {
        return;
    }
    pending_.emplace_back(method, std::move(params));
    if (!busy_) {
        sendNext();
    }
}

void OutputNamesSession::sendNext() {
    auto next = std::move(pending_.front());
    pending_.pop_front();
    busy_ = true;
    emit changed();
    QtConcurrent::run([endpoint = endpoint_, next = std::move(next)] {
        return call(endpoint, next.first, next.second);
    }).then(this, [this](core::Result<protocol::Json> answer) {
        if (answer && !pending_.empty()) {
            sendNext();
            return;
        }
        busy_ = false;
        if (!answer) {
            // What follows was made against what the engine refused.
            pending_.clear();
            status_ = tr("The engine did not take it · %1")
                          .arg(QString::fromStdString(answer.error().message));
            emit changed();
            return;
        }
        load();
    });
}

} // namespace trackknife::bench
