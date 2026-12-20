// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/engine/track_description.hpp"

#include "requests.hpp"

#include <algorithm>
#include <array>

namespace trackknife::engine {
namespace {

using Entry = persistence::LibraryEntry;
using protocol::Json;
enum class Encoding { plain, display, raw };

struct Column {
    std::string_view name;
    Json (*write)(const Entry&);
    bool (*read)(Entry&, Json&);
};

template <auto Member, Encoding encoding = Encoding::plain>
constexpr Column column(std::string_view name) {
    return {name,
            [](const Entry& entry) -> Json {
                if constexpr (encoding == Encoding::raw) {
                    return protocol::encode_raw_path(entry.*Member);
                } else if constexpr (encoding == Encoding::display) {
                    return protocol::displayable_text(entry.*Member);
                } else {
                    return entry.*Member;
                }
            },
            [](Entry& entry, Json& value) {
                auto& field = entry.*Member;
                if constexpr (std::same_as<decltype(field), std::string&>) {
                    auto* text = value.get_ptr<std::string*>();
                    if (!text || text->empty()) {
                        return true;
                    }
                    if constexpr (encoding == Encoding::raw) {
                        auto raw = protocol::decode_raw_path(*text);
                        if (!raw) {
                            return false;
                        }
                        field = std::move(*raw);
                    } else {
                        field = std::move(*text);
                    }
                } else if (value.is_number()) {
                    value.get_to(field);
                }
                return true;
            }};
}

constexpr std::array columns{
    column<&Entry::kind>("kind"),
    column<&Entry::key, Encoding::raw>("key"),
    column<&Entry::label, Encoding::display>("label"),
    column<&Entry::artist, Encoding::display>("artist"),
    column<&Entry::album, Encoding::display>("album"),
    column<&Entry::tracks>("tracks"),
    column<&Entry::available>("available"),
    column<&Entry::track_number>("track_number"),
    column<&Entry::albums>("albums"),
    column<&Entry::rating_hash>("rating_hash"),
    column<&Entry::rating>("rating"),
    column<&Entry::album_rating_hash>("album_rating_hash"),
    column<&Entry::album_rating>("album_rating"),
    column<&Entry::date, Encoding::display>("date"),
    column<&Entry::title, Encoding::display>("title"),
    column<&Entry::added>("added"),
    column<&Entry::duration_ms>("duration_ms"),
    column<&Entry::view_value, Encoding::raw>("view_value"),
};

} // namespace

Json render_page(const persistence::LibraryPage& page, const Json& params) {
    const bool compact = params.value("compact", false);
    std::vector<std::string_view> wanted;
    if (const auto fields = params.find("fields"); fields != params.end() && fields->is_array()) {
        for (const auto& field : *fields) {
            if (field.is_string()) {
                wanted.push_back(field.get_ref<const std::string&>());
            }
        }
    }
    Json answer{{"more", page.more}};
    if (page.located) {
        answer["located"] = true;
    }
    std::vector<const Column*> chosen;
    for (const auto& col : columns) {
        if (wanted.empty() || col.name == "key" || std::ranges::contains(wanted, col.name)) {
            chosen.push_back(&col);
            if (compact) {
                answer["columns"].push_back(col.name);
            }
        }
    }
    Json::array_t rows;
    rows.reserve(page.entries.size());
    for (const auto& entry : page.entries) {
        if (compact) {
            Json::array_t row;
            row.reserve(chosen.size());
            for (const auto* col : chosen) {
                row.push_back(col->write(entry));
            }
            rows.emplace_back(std::move(row));
        } else {
            auto& row = rows.emplace_back(Json::object());
            for (const auto* col : chosen) {
                if (col->name != "view_value" || !entry.view_value.empty() ||
                    entry.kind == persistence::LibraryEntryKind::group) {
                    row[col->name] = col->write(entry);
                }
            }
        }
    }
    answer[compact ? "rows" : "entries"] = std::move(rows);
    return answer;
}

core::Result<persistence::LibraryPage> decode_page(Json&& answer, const char* entries) {
    const bool compact = answer.contains("rows");
    const auto key = compact ? "rows" : entries;
    const auto rows = answer.find(key);
    if (rows == answer.end() || !rows->is_array()) {
        return std::unexpected(requests::malformed(key));
    }
    // Resolve every requested field once, even on a search returning the whole library.
    const auto names = answer.find("columns");
    std::vector<std::pair<const Column*, std::size_t>> layout;
    if (compact) {
        if (names == answer.end() || !names->is_array()) {
            return std::unexpected(requests::malformed(key));
        }
        for (const auto& col : columns) {
            const auto found = std::ranges::find(*names, Json(col.name));
            if (found != names->end()) {
                layout.emplace_back(&col, static_cast<std::size_t>(found - names->begin()));
            }
        }
    }
    persistence::LibraryPage page;
    page.more = answer.value("more", false);
    page.located = answer.value("located", false);
    page.entries.reserve(rows->size());
    for (auto& row : *rows) {
        auto& entry = page.entries.emplace_back();
        // A projection without "kind" has always used the wire default of zero.
        entry.kind = persistence::LibraryEntryKind::artist;
        if (compact) {
            if (!row.is_array() || row.size() != names->size()) {
                return std::unexpected(requests::malformed(key));
            }
            for (const auto& [col, index] : layout) {
                if (!col->read(entry, row[index])) {
                    return std::unexpected(requests::malformed(std::string(col->name)));
                }
            }
        } else {
            if (!row.is_object()) {
                return std::unexpected(requests::malformed(key));
            }
            for (const auto& col : columns) {
                if (const auto field = row.find(col.name);
                    field != row.end() && !col.read(entry, *field)) {
                    return std::unexpected(requests::malformed(std::string(col.name)));
                }
            }
        }
    }
    return page;
}

} // namespace trackknife::engine
