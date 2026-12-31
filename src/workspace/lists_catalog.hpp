// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "bench/engine_key.hpp"

#include <QObject>
#include <QString>
#include <QTimer>

#include <functional>
#include <vector>

namespace trackknife::bench {

class Workspace;

// Every engine's playlists, by name: what was saved, not what is open. A tab
// opened from one is a copy of its contents, so each is shown as its engine
// has it. They are opened, renamed and deleted from here.
class ListsCatalog final : public QObject {
    Q_OBJECT

  public:
    struct List {
        QString id;
        QString name;
        // A tab here was opened from it.
        bool open{false};
        bool playing{false};
        // Unknown: -1.
        int tracks{-1};
        quint64 revision{};
    };
    struct Group {
        QString name;
        EngineKey engine;
        std::vector<List> lists;
        // Said in place of lists when there are none: an engine away, say.
        QString note;
    };

    explicit ListsCatalog(Workspace& work, QObject* parent = nullptr);

    [[nodiscard]] const std::vector<Group>& groups() const { return groups_; }
    // The engines are asked for their playlists again, shortly, once for many
    // asks; which are open and playing here is gathered again at once.
    void fetch();
    void present();

    void open(const EngineKey& engine, const QString& id);
    // A new, empty one, opened.
    void create(const EngineKey& engine, const QString& name);
    void rename(const EngineKey& engine, const QString& id, const QString& name);
    // Deleted from its engine; a tab opened from it and its files stay.
    void remove(const EngineKey& engine, const QString& id);

  signals:
    void changed();

  private:
    [[nodiscard]] quint64 revisionOf(const EngineKey& engine, const QString& id) const;
    Workspace& work_;
    std::vector<Group> groups_;
    QTimer fetch_timer_;
};

} // namespace trackknife::bench
