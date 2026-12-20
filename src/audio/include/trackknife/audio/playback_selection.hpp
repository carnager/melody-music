// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/audio/playback_anchors.hpp"
#include "trackknife/audio/playback_modes.hpp"
#include "trackknife/audio/playback_order.hpp"
#include "trackknife/core/stable_id.hpp"

#include <optional>
#include <unordered_map>
#include <vector>

namespace trackknife::audio {

// A request from outside the list has no current row but can still
// return to one. Either identity can disappear in a list edit.
struct PlaybackRows final {
    int current{-1};
    int request_return{-1};
};

// Both tab rows and queue entries have stable identities. Check the hint
// before building an index. Appending leaves earlier rows valid, so only
// edits that move or remove existing rows need to clear it.
template <class Row> class EntryRows final {
  public:
    explicit EntryRows(const std::vector<Row>& rows) : rows_(rows) {}
    void clear() {
        index_.clear();
        indexed_ = 0;
    }
    [[nodiscard]] int find(const core::StableId& entry, int hint = -1) const {
        if (entry.is_nil()) {
            return -1;
        }
        if (hint >= 0 && static_cast<std::size_t>(hint) < rows_.size() &&
            rows_[static_cast<std::size_t>(hint)].entry_id == entry) {
            return hint;
        }
        if (const auto found = index_.find(entry); found != index_.end()) {
            return found->second;
        }
        // Consuming from the front invalidates the index every track.
        // Stop once the wanted row is known, even after such a change.
        while (indexed_ < rows_.size()) {
            const auto& id = rows_[indexed_].entry_id;
            const auto row = static_cast<int>(indexed_);
            index_.try_emplace(id, row);
            ++indexed_;
            if (id == entry) {
                return row;
            }
        }
        return -1;
    }
    [[nodiscard]] PlaybackRows resolve(const PlaybackAnchors& anchors, int hint) const {
        if (anchors.source.empty()) {
            return {};
        }
        return {.current = find(anchors.current, hint),
                .request_return = find(anchors.request_return)};
    }

  private:
    const std::vector<Row>& rows_;
    mutable std::size_t indexed_{0};
    mutable std::unordered_map<core::StableId, int> index_;
};

// Whether a request queue is in the way. The advance rules care about exactly
// these two facts, so they take them rather than the queue itself.
struct RequestQueueState final {
    bool active{false};
    bool pending_empty{true};

    friend bool operator==(const RequestQueueState&, const RequestQueueState&) = default;
};

// The row `direction` away from the current one, or nothing when playback
// should stop. An active request queue with a recorded return point overrides
// the order: that is where ordinary list playback resumes.
//
// `order` is advanced-by-reference because PlaybackOrder::adjacent consumes a
// lazily drawn shuffle, which is state, not a query.
[[nodiscard]] std::optional<int>
adjacent_playback_row(PlaybackRows rows, const PlaybackModes& modes, PlaybackOrder& order,
                      const RequestQueueState& requests, int direction);

// What to play when a track ends by itself, as opposed to being asked for.
// Single stops after the current track, unless Repeat turns it into repeating
// that track -- and Consume outranks that, because repeating a row the list is
// about to drop is incoherent.
[[nodiscard]] std::optional<int> automatic_playback_row(PlaybackRows rows,
                                                        const PlaybackModes& modes,
                                                        PlaybackOrder& order,
                                                        const RequestQueueState& requests);

} // namespace trackknife::audio
