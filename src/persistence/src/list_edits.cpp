// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/persistence/list_edits.hpp"

#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <utility>

namespace trackknife::persistence {

core::Result<void> apply_list_edits(std::vector<EngineListItem>& items,
                                    const std::vector<ListEdit>& edits, std::size_t* untouched) {
    return apply_list_edits(
        items, edits, [](const EngineListItem& item) { return item.entry_id; },
        [](const EngineListItem& item) { return item; }, untouched);
}

std::vector<PlannedListEdit> plan_list_edits(std::span<const ListEntryPrint> before,
                                             std::span<const ListEntryPrint> wanted) {
    std::vector<PlannedListEdit> planned;
    std::unordered_map<core::StableId, std::size_t> was;
    was.reserve(before.size());
    for (std::size_t index = 0; index < before.size(); ++index) {
        was.emplace(before[index].entry, index);
    }
    // Match each wanted entry once. Its old position tells us whether
    // it moved, changed or is new. Unmatched old positions are removals.
    PlannedListEdit update{.kind = ListEdit::Kind::update, .entries = {}, .rows = {}, .after = {}};
    std::vector<bool> kept(before.size(), false);
    std::vector<std::size_t> places(wanted.size(), before.size());
    std::vector<std::size_t> previous(wanted.size(), wanted.size());
    std::vector<std::size_t> tails;
    for (std::size_t index = 0; index < wanted.size(); ++index) {
        const auto found = was.find(wanted[index].entry);
        if (found == was.end()) {
            continue;
        }
        const auto place = found->second;
        places[index] = place;
        kept[place] = true;
        if (before[place].print != wanted[index].print) {
            update.rows.push_back(index);
        }
        // Patience sorting: the longest increasing subsequence of old
        // positions can stay. Back links through its tails recover the rows.
        const auto slot = std::ranges::lower_bound(
            tails, place, {}, [&places](std::size_t at) { return places[at]; });
        const auto length = static_cast<std::size_t>(slot - tails.begin());
        if (length > 0U) {
            previous[index] = tails[length - 1U];
        }
        if (slot == tails.end()) {
            tails.push_back(index);
        } else {
            *slot = index;
        }
    }
    std::vector<bool> stays(wanted.size(), false);
    if (!tails.empty()) {
        for (auto at = tails.back(); at != places.size(); at = previous[at]) {
            stays[at] = true;
        }
    }

    PlannedListEdit removal{.kind = ListEdit::Kind::remove, .entries = {}, .rows = {}, .after = {}};
    for (std::size_t index = 0; index < before.size(); ++index) {
        if (!kept[index]) {
            removal.entries.push_back(before[index].entry);
        }
    }
    if (!removal.entries.empty()) {
        planned.push_back(std::move(removal));
    }

    // Runs of new or moved entries, each after the entry before it as wanted:
    // that one is either staying or was placed by an earlier run.
    std::optional<core::StableId> after;
    for (std::size_t row = 0; row < wanted.size();) {
        if (stays[row]) {
            after = wanted[row].entry;
            ++row;
            continue;
        }
        const bool fresh = places[row] == before.size();
        PlannedListEdit run{.kind = fresh ? ListEdit::Kind::insert : ListEdit::Kind::move,
                            .entries = {},
                            .rows = {},
                            .after = after};
        while (row < wanted.size() && !stays[row] && (places[row] == before.size()) == fresh) {
            if (fresh) {
                run.rows.push_back(row);
            } else {
                run.entries.push_back(wanted[row].entry);
            }
            after = wanted[row].entry;
            ++row;
        }
        planned.push_back(std::move(run));
    }

    if (!update.rows.empty()) {
        planned.push_back(std::move(update));
    }
    return planned;
}

} // namespace trackknife::persistence
