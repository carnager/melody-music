// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "bench/engine_key.hpp"
#include "trackknife/persistence/list_edits.hpp"
#include "trackknife/persistence/list_types.hpp"
#include "trackknife/protocol/message.hpp"

#include <QObject>
#include <QPointer>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace trackknife::bench {

class EnginePlayback;

// Build a tab row from a saved playlist or a freshly opened file. CUE
// ReplayGain belongs to the segment in both cases.
[[nodiscard]] persistence::ListItem list_item_for_tab(persistence::EngineListItem item,
                                                      metadata::FieldProvenance source);

// Every tab is a working list on its engine, for the queue to follow and for
// other clients to see what plays. The window keeps a recovery cache. After the first upload only
// edits travel. What changed on both sides is put together; only a list edited in both
// places at once is two, and the user decides which to keep.
class EngineListSync final : public QObject {
    Q_OBJECT

  public:
    // A list's entries as its engine stores them, read from the tab when the
    // sync needs them; none, it is gone.
    using ItemsOf = std::function<std::optional<std::vector<persistence::EngineListItem>>(
        const core::StableId& id)>;

    explicit EngineListSync(ItemsOf items_of, QObject* parent = nullptr);

    // The connection an engine's lists go to; null, it has none
    // (no longer, or not yet).
    void setEngine(const EngineKey& key, EnginePlayback* playback);
    // An engine known by one key is known by another from now: the remote
    // once it has said who it is. Its lists and pending removals go along.
    void rekey(const EngineKey& from, const EngineKey& to);
    // After every save of the workspace: every list, with whether its items
    // changed since the last save. One not among them is let go of, and stays
    // on its engine.
    void update(const std::vector<persistence::ListDocumentWrite>& documents);
    // A tab closed for good: its list is deleted from its engine, now or once
    // that is reached.
    void closed(const core::StableId& id);
    // Edited here, and named so now; its entries are read when they are needed.
    void edited(const core::StableId& id, std::string name);
    void restoreRevision(const core::StableId& id, quint64 revision);
    [[nodiscard]] quint64 revisionOf(const core::StableId& id) const;
    // One list, sent now rather than at the next save, and `then`
    // told once the engine holds it as the window shows it -- true -- or that
    // it will not -- false on failure or conflict. What plays the list waits for this.
    void sendNow(const persistence::ListDocument& document, std::function<void(bool)> then);
    // An engine connected, or connected again: compared anew before anything
    // more is sent to it.
    void reconnected(const EnginePlayback* engine);
    // An engine said a list changed.
    void listChanged(const EnginePlayback* engine, const QString& id, quint64 revision,
                     bool deleted);

    // Settling a conflict: write this window's version regardless, or take
    // the engine's.
    void keepMine(const QString& id);
    void takeTheirs(const QString& id);

    // Build the tab and remember the same entries as already on the engine.
    [[nodiscard]] std::optional<persistence::ListDocument> opened(const protocol::Json& answer,
                                                                  const EngineKey& engine);

    // What a fingerprint of an entry covers: everything the engine stores.
    [[nodiscard]] static std::size_t fingerprint(const persistence::EngineListItem& item);

    // For tests: whether anything is on its way to or from an engine.
    [[nodiscard]] bool busy() const noexcept { return in_flight_ > 0; }

  signals:
    // The engine's version of a list open here, with what was edited here
    // since, to be shown in its place.
    void adopted(const persistence::ListDocument& document);
    // Deleted by another client.
    void removedElsewhere(const QString& id);
    void synchronized(const QString& id);
    // A list was edited on its engine since this window read it, and this
    // window has edits of its own to it.
    void conflicted(const QString& id);
    // Something is ready to be sent: the window should save.
    void wantsSave();

  private:
    using Snapshot = std::shared_ptr<const std::vector<persistence::ListEntryPrint>>;
    // What the engine holds of a list, as far as this window knows.
    struct Acked {
        std::uint64_t revision{0};
        std::string name;
        // The acknowledged prefix shares the immutable snapshot with the
        // tab until another edit. Sending a batch advances only the count.
        Snapshot snapshot;
        std::size_t count{snapshot ? snapshot->size() : 0U};

        [[nodiscard]] std::span<const persistence::ListEntryPrint> entries() const {
            return std::span{*snapshot}.first(count);
        }
        [[nodiscard]] bool isPrefixOf(const Snapshot& other) const;
    };
    struct Known {
        EngineKey engine;
        bool dirty{false};
        bool pending{false};
        quint64 base{0};
        quint64 notified{0};
        std::string name;
        // The window's entries at its last save; empty, not read yet.
        Snapshot local;
        // Those entries whole, read with `local`, kept while there is
        // something to send: a long list goes in many batches, and the tab is
        // not read again for each.
        std::optional<std::vector<persistence::EngineListItem>> items;
        std::optional<Acked> acked;
        // Compared: the engine has no such list, so it is made.
        bool missing{false};
        bool in_flight{false};
        bool fetching{false};
        // Waiting for the window to settle it -- and whether it has been asked.
        bool conflict{false};
        bool asked{false};
        // "Keep mine": written over whatever the engine has.
        bool overwrite{false};
        // Told once the engine holds the list as the window shows it.
        std::vector<std::function<void(bool)>> waiting;
    };
    struct Engine {
        QPointer<EnginePlayback> playback;
        bool compared{false};
        bool comparing{false};
        int outstanding{0};
    };
    // Why a fetch was made, which decides what its answer does.
    enum class Fetch : std::uint8_t {
        // Comparing on connecting: the engine's revision is not the one known.
        compare,
        // Another client changed it.
        elsewhere,
        // This window's write met a newer revision, and it writes again.
        rewrite,
    };

    [[nodiscard]] EnginePlayback* engineFor(const EngineKey& key) const;
    [[nodiscard]] Engine& stateFor(const EngineKey& key);
    [[nodiscard]] EngineKey keyOf(const EnginePlayback* playback) const;
    // Takes in one written document's header and, when it changed, its items.
    void take(const persistence::ListDocument& document, bool changed);
    // Sends whatever the engine still lacks of one list.
    void sync(const std::string& id);
    // Tells those waiting on a list whether it is in step.
    static void settle(Known& known, bool ready);
    [[nodiscard]] static bool inStep(const Known& known);
    void compare(const EngineKey& key);
    void compared(const EngineKey& key);
    void fetch(const std::string& id, const EngineKey& key, Fetch why);
    void write(const std::string& id, Known& known);
    void written(const std::string& id, const core::Result<protocol::Json>& answer, Acked sent);
    void remove(const std::string& id, const EngineKey& key);
    void flushRemovals(const EngineKey& key);
    void storeRemovals() const;

    std::map<EngineKey, Engine> engines_;
    std::unordered_map<std::string, Known> known_;
    // Read from the tab when a list has to be sent, between saves.
    const ItemsOf items_of_;
    int in_flight_{0};
    // Deletions that raced a write are repeated until acknowledged.
    static constexpr auto removals_key = "lists/pending-removals";
    std::set<std::pair<EngineKey, std::string>> removals_;
    std::set<std::pair<EngineKey, std::string>> removing_;
};

} // namespace trackknife::bench
