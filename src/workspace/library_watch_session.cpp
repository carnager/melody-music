// SPDX-License-Identifier: GPL-3.0-only
#include "workspace/library_watch_session.hpp"

#include <QTimer>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <string>
#include <utility>

namespace trackknife::bench {
namespace {

struct Watch {
    bool watching{true};
    bool from_flags{false};
};

[[nodiscard]] core::Result<Watch> ask(const protocol::Endpoint& endpoint) {
    auto client = protocol::Client::connect(endpoint);
    if (!client) {
        return std::unexpected(std::move(client.error()));
    }
    auto answer = (*client)->call("config.get", protocol::Json::object(), std::chrono::seconds{5});
    if (!answer) {
        return std::unexpected(std::move(answer.error()));
    }
    Watch result;
    if (const auto settings = answer->find("settings");
        settings != answer->end() && settings->is_object()) {
        if (const auto watch = settings->find("watch");
            watch != settings->end() && watch->is_string()) {
            // Missing and unrecognized values take the engine default, on.
            auto value = watch->get<std::string>();
            std::ranges::transform(value, value.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            result.watching = value != "off" && value != "no" && value != "false" && value != "0";
        }
    }
    if (const auto flags = answer->find("from_flags");
        flags != answer->end() && flags->is_array()) {
        result.from_flags = std::ranges::contains(*flags, protocol::Json("watch"));
    }
    return result;
}

[[nodiscard]] core::Result<void> setWatch(const protocol::Endpoint& endpoint, bool on) {
    auto client = protocol::Client::connect(endpoint);
    if (!client) {
        return std::unexpected(std::move(client.error()));
    }
    // Watching is the engine's default. Only off is written.
    const protocol::Json change{{"key", "watch"},
                                {"value", on ? protocol::Json(nullptr) : protocol::Json("no")}};
    auto set = (*client)->call("config.set", {{"changes", protocol::Json::array({change})}},
                               std::chrono::seconds{5});
    if (!set) {
        return std::unexpected(std::move(set.error()));
    }
    // The engine answers, then stops. Its service starts it again.
    static_cast<void>(
        (*client)->call("engine.restart", protocol::Json::object(), std::chrono::seconds{5}));
    return {};
}

} // namespace

LibraryWatchSession::LibraryWatchSession(protocol::Endpoint endpoint, QObject* parent)
    : QObject(parent), endpoint_(std::move(endpoint)) {}

void LibraryWatchSession::load() {
    if (busy_) {
        return;
    }
    busy_ = true;
    status_ = tr("Asking the engine…");
    emit changed();
    QtConcurrent::run(ask, endpoint_).then(this, [this](core::Result<Watch> answer) {
        busy_ = false;
        known_ = answer.has_value();
        if (answer) {
            watching_ = answer->watching;
            status_ = answer->from_flags
                          ? tr("Set on the engine's command line, which wins over this")
                          : QString{};
        } else {
            status_ = tr("Could not ask the engine · %1")
                          .arg(QString::fromStdString(answer.error().message));
        }
        emit changed();
    });
}

void LibraryWatchSession::setWatching(const bool on) {
    if (busy_ || !known_ || on == watching_) {
        return;
    }
    busy_ = true;
    watching_ = on;
    status_ = tr("Restarting the engine…");
    emit changed();
    QtConcurrent::run(setWatch, endpoint_, on).then(this, [this, on](core::Result<void> answer) {
        busy_ = false;
        if (!answer) {
            watching_ = !on;
            status_ = tr("The engine did not take it · %1")
                          .arg(QString::fromStdString(answer.error().message));
        } else {
            // Ask again once it is back, to show what it runs with.
            QTimer::singleShot(std::chrono::seconds{3}, this, &LibraryWatchSession::load);
        }
        emit changed();
    });
}

} // namespace trackknife::bench
