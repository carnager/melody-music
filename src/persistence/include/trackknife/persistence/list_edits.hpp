// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "trackknife/core/result.hpp"
#include "trackknife/core/stable_id.hpp"
#include "trackknife/persistence/list_types.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <list>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace trackknife::persistence {

// A change to a list, by entry identity. A list is sent whole once,
// when it is made, and after that only as these.
struct ListEdit {
    enum class Kind : std::uint8_t {
        // `entries` go.
        remove,
        // `items`, new, placed after `after` -- first when it is empty.
        insert,
        // `entries`, held already, taken out and placed after `after` in the
        // order given.
        move,
        // `items` replace the entries of the same identity where they are.
        update,
    };
    Kind kind{Kind::remove};
    std::vector<core::StableId> entries;
    std::vector<EngineListItem> items;
    std::optional<core::StableId> after;

    friend bool operator==(const ListEdit&, const ListEdit&) = default;
};

// Applies `edits` in order to a list of anything with an identity:
// `identity(element)` names one, and `make(item)` is what an inserted or
// updated item becomes. An entry or anchor the list does not hold, an insert
// of one it does, or an entry named twice refuses all of them and leaves
// `list` as it was. The store can keep the leading untouched rows in place.
template <typename Element, typename Identity, typename Make>
[[nodiscard]] core::Result<void>
apply_list_edits(std::vector<Element>& list, const std::vector<ListEdit>& edits, Identity identity,
                 Make make, std::size_t* untouched = nullptr) {
    if (edits.empty()) {
        if (untouched) {
            *untouched = list.size();
        }
        return {};
    }
    // Move references while validating. The original rows are untouched until
    // every edit has succeeded, even when a new entry is itself moved or updated.
    struct Slot {
        Element* original;
        const EngineListItem* replacement;
    };
    using Working = std::list<Slot>;
    Working working;
    std::unordered_map<core::StableId, typename Working::iterator> where;
    where.reserve(list.size());
    for (auto& row : list) {
        where.emplace(identity(row), working.insert(working.end(), Slot{&row, nullptr}));
    }
    for (const auto& edit : edits) {
        const bool moving = edit.kind == ListEdit::Kind::move;
        Working taken;
        if (moving || edit.kind == ListEdit::Kind::remove) {
            std::unordered_set<core::StableId> named;
            for (const auto& entry : edit.entries) {
                if (!named.insert(entry).second) {
                    return core::fail(core::ErrorCode::invalid_argument,
                                      "an edit names an entry twice");
                }
                const auto found = where.find(entry);
                if (found == where.end()) {
                    return core::fail(core::ErrorCode::not_found,
                                      moving ? "an edit moves an entry the list does not hold"
                                             : "an edit removes an entry the list does not hold");
                }
                if (moving) {
                    taken.splice(taken.end(), working, found->second);
                } else {
                    working.erase(found->second);
                    where.erase(found);
                }
            }
            if (!moving) {
                continue;
            }
            if (edit.after && named.contains(*edit.after)) {
                return core::fail(core::ErrorCode::invalid_argument,
                                  "entries cannot be moved after one of themselves");
            }
        }
        if (edit.kind == ListEdit::Kind::update) {
            for (const auto& item : edit.items) {
                const auto found = where.find(item.entry_id);
                if (found == where.end()) {
                    return core::fail(core::ErrorCode::not_found,
                                      "an edit updates an entry the list does not hold");
                }
                found->second->replacement = &item;
            }
            continue;
        }

        // Resolve the anchor after the moving rows have been lifted out.
        auto at = working.begin();
        if (edit.after) {
            const auto anchor = where.find(*edit.after);
            if (anchor == where.end()) {
                return core::fail(core::ErrorCode::not_found,
                                  "an edit is placed after an entry the list does not hold");
            }
            at = std::next(anchor->second);
        }
        if (moving) {
            working.splice(at, taken);
        } else {
            for (const auto& item : edit.items) {
                if (item.entry_id.is_nil() || where.contains(item.entry_id)) {
                    return core::fail(core::ErrorCode::invalid_argument,
                                      "an inserted entry needs an identity the list does not hold");
                }
                where.emplace(item.entry_id, working.insert(at, Slot{nullptr, &item}));
            }
        }
    }
    if (untouched) {
        const auto first_change =
            std::ranges::mismatch(working, list, [](const Slot& slot, const Element& row) {
                return !slot.replacement && slot.original == &row;
            });
        *untouched = static_cast<std::size_t>(first_change.in2 - list.begin());
    }
    std::vector<Element> result;
    result.reserve(working.size());
    for (const auto& slot : working) {
        result.push_back(slot.replacement ? make(*slot.replacement) : std::move(*slot.original));
    }
    list = std::move(result);
    return {};
}

// The same, for a list as the engine stores it.
[[nodiscard]] core::Result<void> apply_list_edits(std::vector<EngineListItem>& items,
                                                  const std::vector<ListEdit>& edits,
                                                  std::size_t* untouched = nullptr);

// One entry of a list as a sync compares it: its identity, and a fingerprint
// of what the engine stores for it.
struct ListEntryPrint {
    core::StableId entry;
    std::size_t print{0};

    friend bool operator==(const ListEntryPrint&, const ListEntryPrint&) = default;
};

// An edit as `plan_list_edits` works it out: what `ListEdit` says, with the
// items of an insert or update named by their index in the list wanted rather
// than copied, for the caller to describe.
struct PlannedListEdit {
    ListEdit::Kind kind{ListEdit::Kind::remove};
    std::vector<core::StableId> entries;
    std::vector<std::size_t> rows;
    std::optional<core::StableId> after;

    friend bool operator==(const PlannedListEdit&, const PlannedListEdit&) = default;
};

// The edits that turn `before` into `wanted`, by identity: removals first,
// then runs of new or moved entries in the order wanted, each after the entry
// before it, then updates of entries whose fingerprint changed. Entries are
// moved only when they left the longest run that kept its order, so dragging
// three rows moves three. Both lists hold each identity at most once.
[[nodiscard]] std::vector<PlannedListEdit> plan_list_edits(std::span<const ListEntryPrint> before,
                                                           std::span<const ListEntryPrint> wanted);

} // namespace trackknife::persistence
