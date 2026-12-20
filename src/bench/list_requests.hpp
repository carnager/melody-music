// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "trackknife/persistence/list_edits.hpp"
#include "trackknife/protocol/message.hpp"

#include <QHashFunctions>

#include <cstddef>
#include <functional>
#include <span>

namespace trackknife::bench {

// Session-local comparison only. Hash fields separately so optional values,
// raw bytes and floating-point gains never need a text representation.
template <typename... Fields> [[nodiscard]] std::size_t entry_fingerprint(const Fields&... fields) {
    return qHashMulti(0, std::hash<Fields>{}(fields)...);
}

using RenderListItem = std::function<protocol::Json(std::size_t)>;

// One request stays well within the engine's line limit. The caller resumes
// at the first unsent row, even when a single insert or move spans requests.
[[nodiscard]] protocol::Json list_batch(std::size_t first, std::size_t end,
                                        const RenderListItem& render);
struct EditCursor {
    std::size_t operation{0};
    std::size_t offset{0};

    [[nodiscard]] protocol::Json take(std::span<const persistence::PlannedListEdit> plan,
                                      std::span<const persistence::ListEntryPrint> wanted,
                                      const RenderListItem& render);
};

} // namespace trackknife::bench
