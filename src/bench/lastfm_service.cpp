// SPDX-License-Identifier: GPL-3.0-only
#include "lastfm_service.hpp"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include <QUrlQuery>
#include <deque>
#include <functional>

namespace trackknife::bench {
QByteArray lastFmSignature(const QMap<QString, QString>& parameters, const QString& secret) {
    QByteArray bytes;
    for (auto it = parameters.cbegin(); it != parameters.cend(); ++it)
        if (it.key() != "format" && it.key() != "callback" && it.key() != "api_sig")
            bytes += it.key().toUtf8() + it.value().toUtf8();
    return QCryptographicHash::hash(bytes + secret.toUtf8(), QCryptographicHash::Md5).toHex();
}
namespace {
class Worker final : public QObject {
  public:
    Worker(QString path, QUrl endpoint, std::function<void(QString, QJsonObject, QString)> done)
        : path_(std::move(path)), done_(std::move(done)),
          endpoint_(endpoint.isEmpty() ? QUrl(QStringLiteral("https://ws.audioscrobbler.com/2.0/"))
                                       : std::move(endpoint)) {}
    void init() {
        network_ = new QNetworkAccessManager(this);
        QFile file(path_);
        if (file.exists()) {
            if (file.open(QIODevice::ReadOnly)) {
                state_ = QJsonDocument::fromJson(file.readAll()).object();
                if (state_.value("version").toInt() != 1) {
                    blocked_ = true;
                    message_ = "Unsupported Last.fm state file";
                }
            } else {
                blocked_ = true;
                message_ = "Cannot read Last.fm state file";
            }
        }
    }
    QJsonObject status() const {
        return {{"connected", !state_.value("session").toString().isEmpty()},
                {"user", state_.value("user")},
                {"library_only", state_.value("library_only").toBool()},
                {"message", message_},
                {"credentials_saved", state_.value("key").toString().size() == 32 &&
                                          state_.value("secret").toString().size() == 32},
                {"authorization_pending", !token_.isEmpty()}};
    }
    bool save() {
        if (blocked_)
            return false;
        state_["version"] = 1;
        if (!QDir{}.mkpath(QFileInfo(path_).absolutePath()))
            return false;
        QSaveFile file(path_);
        if (!file.open(QIODevice::WriteOnly))
            return false;
        file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        const auto data = QJsonDocument(state_).toJson(QJsonDocument::Compact);
        return file.write(data) == data.size() && file.commit();
    }
    void finish(const QString& op, QJsonObject extra = {}, const QString& error = {}) {
        auto result = status();
        for (auto it = extra.begin(); it != extra.end(); ++it)
            result[it.key()] = it.value();
        done_(op, result, error);
    }
    using Callback = std::function<void(QJsonObject, int)>;
    void call(const QString& method, QMap<QString, QString> params, Callback callback) {
        busy_ = true;
        params["method"] = method;
        params["api_key"] = state_.value("key").toString();
        const auto read_only = method == "track.getInfo";
        if (!read_only) {
            if (!method.startsWith("auth."))
                params["sk"] = state_.value("session").toString();
            params["api_sig"] =
                QString::fromLatin1(lastFmSignature(params, state_.value("secret").toString()));
        }
        params["format"] = "json";
        QByteArray body;
        for (auto it = params.begin(); it != params.end(); ++it) {
            if (!body.isEmpty())
                body += '&';
            body += QUrl::toPercentEncoding(it.key()) + '=' + QUrl::toPercentEncoding(it.value());
        }
        QNetworkRequest request(endpoint_);
        request.setHeader(QNetworkRequest::ContentTypeHeader, "application/x-www-form-urlencoded");
        request.setTransferTimeout(8000);
        if (read_only) {
            auto url = endpoint_;
            url.setQuery(QString::fromLatin1(body));
            request.setUrl(url);
        }
        auto* reply = read_only ? network_->get(request) : network_->post(request, body);
        connect(reply, &QNetworkReply::readyRead, this, [reply] {
            if (reply->bytesAvailable() > 1024 * 1024)
                reply->abort();
        });
        connect(reply, &QNetworkReply::finished, this,
                [this, reply, callback = std::move(callback)] {
                    QJsonParseError parse_error;
                    const auto document = QJsonDocument::fromJson(reply->readAll(), &parse_error);
                    const auto object = document.object();
                    int code = object.value("error").toInt();
                    const bool transport = reply->error() != QNetworkReply::NoError;
                    const int http_status =
                        reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                    if (code == 0 && http_status >= 400)
                        code = http_status;
                    if (code == 0 && (transport || parse_error.error != QJsonParseError::NoError ||
                                      !document.isObject()))
                        code = -1;
                    reply->deleteLater();
                    busy_ = false;
                    callback(object, code);
                    if (!commands_.empty()) {
                        auto command = std::move(commands_.front());
                        commands_.pop_front();
                        execute(command.first, command.second);
                    }
                });
    }
    void execute(const QString& op, const QStringList& args) {
        if (op == "status") {
            finish(op);
            return;
        }
        if (op == "session") {
            // For handing to an engine (lastfm.set_session): in this process
            // only, never shown or logged.
            if (state_.value("session").toString().isEmpty()) {
                finish(op, {}, "Connect Last.fm first");
                return;
            }
            finish(op, {{"api_key", state_.value("key")},
                        {"secret", state_.value("secret")},
                        {"session_key", state_.value("session")}});
            return;
        }
        if (blocked_) {
            finish(op, {}, message_);
            return;
        }
        if (busy_) {
            if (commands_.size() < 32)
                commands_.emplace_back(op, args);
            else
                finish(op, {}, "Last.fm is busy");
            return;
        }
        auto fail = [this, op](const QString& error) { finish(op, {}, error); };
        if (op == "disconnect") {
            // A preference, not the account's: kept for the next one.
            const auto library_only = state_.value("library_only");
            state_ = {};
            if (library_only.toBool())
                state_["library_only"] = true;
            token_.clear();
            message_ = "Disconnected";
            finish(op, {}, save() ? QString{} : QStringLiteral("Could not save Last.fm state"));
            return;
        }
        if (op == "library-only") {
            if (args.size() != 1 || (args[0] != "0" && args[0] != "1")) {
                fail("Invalid library-only value");
                return;
            }
            state_["library_only"] = args[0] == "1";
            finish(op, {}, save() ? QString{} : QStringLiteral("Could not save Last.fm state"));
            return;
        }
        QString method;
        QMap<QString, QString> params;
        if (op == "begin") {
            const auto credentials = args.isEmpty() ? QStringList{state_.value("key").toString(),
                                                                  state_.value("secret").toString()}
                                                    : args;
            if (credentials.size() != 2 || credentials[0].size() != 32 ||
                credentials[1].size() != 32) {
                fail("Provide the 32-character API key and shared secret");
                return;
            }
            if (!state_.value("session").toString().isEmpty() &&
                (state_.value("key") != credentials[0] ||
                 state_.value("secret") != credentials[1])) {
                fail("Disconnect before changing API credentials");
                return;
            }
            token_.clear();
            state_["key"] = credentials[0];
            state_["secret"] = credentials[1];
            method = "auth.getToken";
        } else if (op == "finish") {
            if (token_.isEmpty()) {
                fail("Start authorization first");
                return;
            }
            method = "auth.getSession";
            params["token"] = token_;
        } else if (op == "love" || op == "unlove" || op == "info") {
            if (state_.value("session").toString().isEmpty()) {
                fail("Connect Last.fm first");
                return;
            }
            if (args.size() != 2 || args[0].isEmpty() || args[1].isEmpty()) {
                fail("Artist and title are required");
                return;
            }
            method = "track." + op;
            params["artist"] = args[0];
            params["track"] = args[1];
            if (op == "info") {
                method = "track.getInfo";
                params["username"] = state_.value("user").toString();
                params["autocorrect"] = "0";
            }
        } else {
            fail("Unknown Last.fm operation");
            return;
        }
        call(method, params, [this, op, args](QJsonObject response, int code) {
            if (op == "finish" && code == 14) {
                finish(op, {{"authorization_pending", true}});
                return;
            }
            if (code != 0) {
                finish(op, {}, QStringLiteral("Last.fm request failed (code %1)").arg(code));
                return;
            }
            QJsonObject extra;
            if (op == "begin") {
                token_ = response.value("token").toString();
                if (token_.isEmpty()) {
                    finish(op, {}, "Last.fm returned no token");
                    return;
                }
                QUrl url("https://www.last.fm/api/auth/");
                QUrlQuery query;
                query.addQueryItem("api_key", state_.value("key").toString());
                query.addQueryItem("token", token_);
                url.setQuery(query);
                extra["url"] = url.toString();
            } else if (op == "finish") {
                auto session = response.value("session").toObject();
                if (session.value("key").toString().isEmpty()) {
                    finish(op, {}, "Last.fm returned no session");
                    return;
                }
                state_["session"] = session.value("key");
                state_["user"] = session.value("name");
                token_.clear();
                message_ = "Connected";
            } else {
                extra["artist"] = args[0];
                extra["title"] = args[1];
                if (op == "info") {
                    auto track = response.value("track").toObject();
                    if (!track.contains("userloved")) {
                        finish(op, {}, "Last.fm returned no loved state");
                        return;
                    }
                    extra["loved"] = track.value("userloved").toString() == "1";
                } else {
                    extra["loved"] = op == "love";
                    message_ = "Last.fm updated";
                }
            }
            finish(op, extra,
                   op == "info" || save() ? QString{}
                                          : QStringLiteral("Could not save Last.fm state"));
        });
    }

  private:
    QString path_, token_, message_;
    QJsonObject state_;
    std::function<void(QString, QJsonObject, QString)> done_;
    QUrl endpoint_;
    QNetworkAccessManager* network_{};
    bool busy_{}, blocked_{};
    std::deque<std::pair<QString, QStringList>> commands_;
};
} // namespace
LastFmService::LastFmService(QString path, QObject* parent, QUrl endpoint) : QObject(parent) {
    auto* worker = new Worker(
        std::move(path), std::move(endpoint), [this](QString op, QJsonObject state, QString error) {
            QMetaObject::invokeMethod(
                this,
                [this, op = std::move(op), state = std::move(state), error = std::move(error)] {
                    emit completed(op, state, error);
                },
                Qt::QueuedConnection);
        });
    worker_ = worker;
    worker->moveToThread(&thread_);
    connect(&thread_, &QThread::started, worker, [worker] { worker->init(); });
    connect(&thread_, &QThread::finished, worker, &QObject::deleteLater);
    thread_.start();
}
LastFmService::~LastFmService() {
    thread_.quit();
    thread_.wait();
}
void LastFmService::execute(const QString& op, const QStringList& args) {
    auto* worker = static_cast<Worker*>(worker_);
    QMetaObject::invokeMethod(
        worker, [worker, op, args] { worker->execute(op, args); }, Qt::QueuedConnection);
}
} // namespace trackknife::bench
