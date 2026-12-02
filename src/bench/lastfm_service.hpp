// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QStringList>
#include <QThread>
#include <QUrl>

namespace trackknife::bench {
// This window's Last.fm sign-in: the account handed to engines, which
// scrobble what they play, and loving tracks. The worker owns network,
// credentials and disk; nothing here does I/O on the UI thread.
class LastFmService final : public QObject {
    Q_OBJECT
  public:
    explicit LastFmService(QString state_path, QObject* parent = nullptr, QUrl endpoint = {});
    ~LastFmService() override;
    void execute(const QString& operation, const QStringList& arguments = {});
  signals:
    void completed(const QString& operation, const QJsonObject& state, const QString& error);

  private:
    QThread thread_;
    QObject* worker_{};
};
QByteArray lastFmSignature(const QMap<QString, QString>& parameters, const QString& secret);
} // namespace trackknife::bench
