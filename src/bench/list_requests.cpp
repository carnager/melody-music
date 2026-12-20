// SPDX-License-Identifier: GPL-3.0-only

#include "bench/list_requests.hpp"

#include <utility>

namespace trackknife::bench {
namespace {

using protocol::Json;
using Kind = persistence::ListEdit::Kind;

const char* verb(Kind kind) {
    switch (kind) {
    case Kind::remove:
        return "remove";
    case Kind::insert:
        return "insert";
    case Kind::move:
        return "move";
    case Kind::update:
        return "update";
    }
    std::unreachable();
}

Json take_items(std::size_t first, std::size_t end, const RenderListItem& render,
                std::size_t& bytes) {
    constexpr std::size_t limit = 256U * 1024U;
    auto items = Json::array();
    for (auto index = first; index < end; ++index) {
        auto item = render(index);
        const auto size = item.dump().size() + 1U;
        if (bytes && bytes + size > limit) {
            break;
        }
        bytes += size;
        items.push_back(std::move(item));
    }
    return items;
}

} // namespace

Json list_batch(std::size_t first, std::size_t end, const RenderListItem& render) {
    std::size_t bytes = 0;
    return take_items(first, end, render, bytes);
}

Json EditCursor::take(std::span<const persistence::PlannedListEdit> plan,
                      std::span<const persistence::ListEntryPrint> wanted,
                      const RenderListItem& render) {
    auto edits = Json::array();
    std::size_t bytes = 0;
    while (operation < plan.size()) {
        const auto& edit = plan[operation];
        const bool by_id = !edit.entries.empty();
        const auto count = by_id ? edit.entries.size() : edit.rows.size();
        if (count == 0) {
            ++operation;
            continue;
        }
        auto values = take_items(
            offset, count,
            [&](std::size_t index) -> Json {
                return by_id ? Json(edit.entries[index].to_string()) : render(edit.rows[index]);
            },
            bytes);
        if (values.empty()) {
            break;
        }
        Json op;
        if (edit.kind == Kind::insert || edit.kind == Kind::move) {
            auto after = edit.after;
            if (offset > 0) {
                after = by_id ? edit.entries[offset - 1] : wanted[edit.rows[offset - 1]].entry;
            }
            op["after"] = after ? Json(after->to_string()) : Json(nullptr);
        }
        offset += values.size();
        op[verb(edit.kind)] = std::move(values);
        edits.push_back(std::move(op));
        if (offset < count) {
            break;
        }
        ++operation;
        offset = 0;
    }
    return edits;
}

} // namespace trackknife::bench
