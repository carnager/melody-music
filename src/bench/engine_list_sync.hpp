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
#include <string>
#include <unordered_map>
#include <vector>

namespace trackknife::bench {

class EnginePlayback;

// Build a tab row from a saved playlist or a freshly opened file. CUE
// ReplayGain belongs to the segment in both cases.
[[nodiscard]] persistence::ListItem list_item_for_tab(persistence::EngineListItem item,
                                                      metadata::FieldProvenance source);

// Only saved lists are shared. Scratch tabs stay in the window.
// A list is sent whole once, when it is made, and after that as
// edits. For each list the sync keeps what the engine acknowledged -- its
// revision and its entries, each with a fingerprint -- and sends the edits
// that turn that into what the window shows, in batches well under the
// engine's line limit. A reconnect sends nothing by itself: the engine's
// revisions are compared with the acknowledged ones.
//
// Unsaved edits stay in the window. A change from another client is
// adopted unless there are local edits, in which case Save asks which to keep.
class EngineListSync final : public QObject {
    Q_OBJECT

  public:
    explicit EngineListSync(QObject* parent = nullptr);

    // The connection an engine's lists go to; null, it has none
    // (no longer, or not yet).
    void setEngine(const EngineKey& key, EnginePlayback* playback);
    // An engine known by one key is known by another from now: the remote
    // once it has said who it is. Its lists and pending removals go along.
    void rekey(const EngineKey& from, const EngineKey& to);
    // A list's entries as its engine stores them, read from the tab when the
    // sync needs them; none, it is gone.
    using ItemsOf = std::function<std::optional<std::vector<persistence::EngineListItem>>(
        const core::StableId& id)>;
    // After every save of the workspace: every list, with whether its items
    // changed since the last save. A list not among them was closed.
    void update(const std::vector<persistence::ListDocumentWrite>& documents,
                const ItemsOf& items_of);
    // One list, sent now rather than at the next save, and `then`
    // told once the engine holds it as the window shows it -- true -- or that
    // it will not -- false: no engine, unsaved
    // edits of a saved list, a conflict. What plays the list waits for this.
    void sendNow(const persistence::ListDocument& document, const ItemsOf& items_of,
                 std::function<void(bool)> then);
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

    // The most a single list write carries, in bytes of JSON: a quarter of
    // the engine's line limit, so nothing the window sends comes near it.
    static constexpr std::size_t batch_bytes = 256U * 1024U;

  signals:
    // The engine's version of a list open here, to be shown in its place.
    void adopted(const persistence::ListDocument& document);
    // Deleted by another client.
    void removedElsewhere(const QString& id);
    // A saved list changed on its engine since this window read it, and this
    // window has changes of its own to it.
    void conflicted(const QString& id);
    // Something is ready to be sent: the window should save.
    void wantsSave();

  private:
    // What the engine holds of a list, as far as this window knows.
    struct Acked {
        std::uint64_t revision{0};
        std::string name;
        std::vector<persistence::ListEntryPrint> entries;
    };
    struct Known {
        EngineKey engine;
        bool dirty{false};
        std::string name;
        // The window's entries at its last save; empty, not read yet.
        std::optional<std::vector<persistence::ListEntryPrint>> local;
        // Those entries whole, read with `local`, kept while there is
        // something to send: a long list goes in many batches, and the tab is
        // not read again for each.
        std::shared_ptr<const std::vector<persistence::EngineListItem>> items;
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
    void take(const persistence::ListDocument& document, bool changed, const ItemsOf& items_of);
    // Sends whatever the engine still lacks of one list.
    void sync(const std::string& id);
    // Tells those waiting on a list whether it is in step.
    static void settle(Known& known, bool ready);
    [[nodiscard]] static bool inStep(const Known& known);
    void compare(const EngineKey& key);
    void compared(const EngineKey& key);
    void fetch(const std::string& id, const EngineKey& key, Fetch why);
    void create(const std::string& id, Known& known,
                const std::vector<persistence::EngineListItem>& items);
    void edit(const std::string& id, Known& known,
              const std::vector<persistence::EngineListItem>& items);
    // A write's answer: `applied` takes a success into what is acknowledged.
    void written(const std::string& id, const core::Result<protocol::Json>& answer,
                 const std::function<void(Known&, const protocol::Json&)>& applied);
    void remove(const std::string& id, const EngineKey& key);
    void flushRemovals(const EngineKey& key);
    void storeRemovals() const;

    std::map<EngineKey, Engine> engines_;
    std::unordered_map<std::string, Known> known_;
    // Read from the tab when a list has to be sent, between saves.
    ItemsOf items_of_;
    int in_flight_{0};
    // Deletions that raced a write are repeated until acknowledged.
    static constexpr auto removals_key = "lists/pending-removals";
    std::set<std::pair<EngineKey, std::string>> removals_;
    std::set<std::pair<EngineKey, std::string>> removing_;
};

} // namespace trackknife::bench
