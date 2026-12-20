// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/audio/playback_selection.hpp"

namespace trackknife::audio {

std::optional<int> adjacent_playback_row(const PlaybackRows rows, const PlaybackModes& modes,
                                         PlaybackOrder& order, const RequestQueueState& requests,
                                         const int direction) {
    // Going forward out of a request, the recorded return point wins over the
    // order: it is where ordinary list playback was interrupted. Going back
    // does not use it, and neither does a return point that has since left the
    // list.
    if (direction > 0 && requests.active && rows.request_return >= 0) {
        return rows.request_return;
    }
    if (rows.current < 0) {
        return std::nullopt;
    }
    const auto adjacent = order.adjacent(direction, modes.repeat);
    // Consume removes the row that just played, so landing back on it would
    // mean playing something the list is about to drop.
    if (!adjacent || (modes.consume_active() && *adjacent == rows.current)) {
        return std::nullopt;
    }
    return adjacent;
}

std::optional<int> automatic_playback_row(const PlaybackRows rows, const PlaybackModes& modes,
                                          PlaybackOrder& order, const RequestQueueState& requests) {
    if (modes.single_active()) {
        // Single alone stops. Single with Repeat repeats this track -- but only
        // when nothing else is waiting: a pending or active request is a
        // explicit ask, and Consume is about to remove this row.
        if (modes.repeat && !modes.consume_active() && requests.pending_empty && !requests.active &&
            rows.current >= 0) {
            return rows.current;
        }
        return std::nullopt;
    }
    return adjacent_playback_row(rows, modes, order, requests, 1);
}

} // namespace trackknife::audio
