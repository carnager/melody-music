// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "trackknife/core/stable_id.hpp"
#include "trackknife/persistence/list_types.hpp"

#include <QByteArray>
#include <QString>

#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace trackknife::bench {

// The window keeps tab order and presentation in its settings and a
// recovery copy of each playlist's rows here. Pending edits may only
// exist in this copy, so unreadable files are kept aside and reported.
class TabStore {
  public:
    struct Tab {
        core::StableId id;
        // EngineKey::stored(): the engine whose list it is.
        std::string engine;
        // As last known, for a tab whose cache is gone.
        std::string name;
        bool pinned{false};
        // Local edits not yet acknowledged by the engine.
        bool dirty{false};
        QByteArray layout;
        quint64 revision{0};
        // See persistence::ListDocument.
        core::StableId playlist{};
        std::uint64_t playlist_revision{0};
        bool modified{false};
        bool borrowed{false};

        friend bool operator==(const Tab&, const Tab&) = default;
    };
    struct State {
        std::vector<Tab> tabs;
        std::optional<core::StableId> active;

        friend bool operator==(const State&, const State&) = default;
    };

    // Rows are kept under `directory`; empty, the window's own
    // (defaultDirectory, where those kept in its cache before are moved).
    explicit TabStore(QString directory = {});
    ~TabStore();
    TabStore(const TabStore&) = delete;
    TabStore& operator=(const TabStore&) = delete;

    // Whether this window has kept its tabs here yet.
    [[nodiscard]] static bool hasState();
    [[nodiscard]] static State loadState();
    static void saveState(const State& state);

    // Until protocol level 57 the tab of a playlist was the playlist, and had
    // its id. Kept so, its edits would still be made in the playlist: such a
    // tab gets an id of its own and says which playlist it is of.
    void partFromPlaylists() const;

    // Written on a thread of its own, the latest of a tab's rows only.
    void writeRows(persistence::ListDocument document);
    // Any thread; nothing for a tab with no rows kept. One whose file cannot
    // be read is set aside beside it (".unreadable") and named by
    // takeUnreadable, for the window to say.
    [[nodiscard]] std::optional<persistence::ListDocument> readRows(const core::StableId& id) const;
    [[nodiscard]] std::vector<QString> takeUnreadable();
    // Every cache but those of `keep`.
    void dropAllBut(const std::vector<core::StableId>& keep);
    // Until what was asked to be written is.
    void flush();

    [[nodiscard]] QString directory() const { return directory_; }
    // AppDataLocation/tabs: with the window's data.
    [[nodiscard]] static QString defaultDirectory();
    // The rows of every tab copied into `destination`, a folder
    // made for them -- the workspace backup's.
    [[nodiscard]] bool copyTo(const QString& destination);
    // The tabs of a backup put in place of these, which are kept beside them
    // ("tabs-before-restore-…"). Before any TabStore is made.
    [[nodiscard]] static bool restoreFrom(const QString& source);

  private:
    [[nodiscard]] QString pathOf(const core::StableId& id) const;
    void setAside(const QString& path) const;
    void work();

    QString directory_;
    mutable std::mutex mutex_;
    // Files set aside by readRows, not said yet.
    mutable std::mutex unreadable_mutex_;
    mutable std::vector<QString> unreadable_;
    std::condition_variable wake_;
    std::condition_variable idle_;
    std::map<std::string, persistence::ListDocument> pending_;
    bool writing_{false};
    bool stopping_{false};
    std::thread writer_;
};

} // namespace trackknife::bench
