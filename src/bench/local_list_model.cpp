// SPDX-License-Identifier: GPL-3.0-only

#include "bench/local_list_model.hpp"
#include <QTimer>

#include "trackknife/core/local_sources.hpp"
#include "trackknife/formats/cue_sheet.hpp"
#include "trackknife/operations/loudness_sidecar_apply.hpp"
#include "trackknife/persistence/rating_identity.hpp"
#include "uicommon/rating_color.hpp"
#include "uicommon/track_grouping.hpp"
#include "uicommon/track_row_roles.hpp"

#include <QBrush>
#include <QImage>
#include <QSet>

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <iterator>
#include <map>
#include <numeric>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace trackknife::bench {

namespace {

// Entry identities address a slot, so they must be distinct within
// one list. Rows arrive here by copy -- duplicating a selection, or copying
// between tabs -- and a copy carries its source's identity. Stamping incoming
// collisions keeps the invariant at the insertion boundary, mirroring what
// ListRepository::replace_all does when the list is written.
void stamp_distinct_entry_ids(std::vector<LocalTrackRow>& rows,
                              const LocalListModel* existing = nullptr) {
    std::unordered_set<core::StableId> seen;
    seen.reserve(rows.size());
    for (auto& row : rows) {
        while (row.entry_id.is_nil() || (existing && existing->rowOfEntry(row.entry_id, -1) >= 0) ||
               !seen.insert(row.entry_id).second) {
            row.entry_id = trackknife::core::StableId::random();
        }
    }
}

[[nodiscard]] std::string file_name_of(const std::string& raw_path) {
    const auto slash = raw_path.find_last_of('/');
    if (slash == std::string::npos || slash + 1U >= raw_path.size()) {
        return raw_path;
    }
    return raw_path.substr(slash + 1U);
}

[[nodiscard]] QString escaped(const std::string& raw) {
    return QString::fromStdString(core::display_raw_path(raw));
}

[[nodiscard]] bool same_album(const LocalTrackRow& left, const LocalTrackRow& right) {
    const auto& left_artist = left.album_artist.empty() ? left.artist : left.album_artist;
    const auto& right_artist = right.album_artist.empty() ? right.artist : right.album_artist;
    return left_artist == right_artist && left.album == right.album && left.date == right.date;
}

[[nodiscard]] std::string
metadata_value(const metadata::MetadataDocument& document,
               const std::initializer_list<std::string_view> candidate_names) {
    for (const auto name : candidate_names) {
        if (auto value = document.first_effective_value(name)) {
            return std::move(*value);
        }
    }
    return {};
}

[[nodiscard]] bool replaceable_source_field(const metadata::MetadataField& field) {
    return field.provenance == metadata::FieldProvenance::cached_snapshot ||
           field.provenance == metadata::FieldProvenance::embedded ||
           field.provenance == metadata::FieldProvenance::stream;
}

[[nodiscard]] std::vector<int> normalized_rows(std::vector<int> rows, const int row_count) {
    std::ranges::sort(rows);
    rows.erase(std::ranges::unique(rows).begin(), rows.end());
    std::erase_if(rows, [row_count](const int row) { return row < 0 || row >= row_count; });
    return rows;
}

} // namespace

LocalListModel::LocalListModel(QObject* parent) : QAbstractTableModel(parent) {}

void LocalListModel::replaceRows(std::vector<LocalTrackRow> rows, const bool remember,
                                 QString label) {
    touched();
    Edit edit;
    if (remember) {
        edit.kind = Edit::Kind::replacement;
        edit.label = label.isEmpty() ? tr("Replace list contents") : std::move(label);
    } else {
        clearHistory();
    }
    stamp_distinct_entry_ids(rows);
    beginResetModel();
    if (remember) {
        edit.detached = std::move(rows_);
    }
    rows_ = std::move(rows);
    entry_rows_.clear();
    endResetModel();
    refreshCurrentRow();
    if (remember) {
        rememberEdit(std::move(edit));
    }
}

void LocalListModel::setMissing(const std::vector<std::string>& checked,
                                const std::vector<std::string>& missing) {
    const std::unordered_set<std::string> gone{missing.begin(), missing.end()};
    std::unordered_set<std::string> changed;
    for (const auto& path : checked) {
        if (gone.contains(path) ? missing_.insert(path).second : missing_.erase(path) != 0U) {
            changed.insert(path);
        }
    }
    if (changed.empty()) {
        return;
    }
    std::vector<int> affected;
    for (std::size_t row = 0; row < rows_.size(); ++row) {
        if (changed.contains(rows_[row].raw_path)) {
            affected.push_back(static_cast<int>(row));
        }
    }
    emitRowRuns(affected, 0, columnCount() - 1, {ui::track_missing_role, Qt::ToolTipRole});
}

void LocalListModel::setLinks(const std::vector<std::vector<core::StableId>>& groups) {
    std::unordered_map<core::StableId, std::size_t> linked;
    for (std::size_t group = 0U; group < groups.size(); ++group) {
        for (const auto& entry : groups[group]) {
            linked.emplace(entry, group);
        }
    }
    if (linked == links_) {
        return;
    }
    std::vector<int> affected;
    for (std::size_t row = 0U; row < rows_.size(); ++row) {
        const auto& entry = rows_[row].entry_id;
        if (links_.contains(entry) || linked.contains(entry)) {
            affected.push_back(static_cast<int>(row));
        }
    }
    links_ = std::move(linked);
    emitRowRuns(affected, 0, columnCount() - 1, {ui::track_linked_role});
}

std::optional<std::size_t> LocalListModel::linkOfRow(const int row) const {
    if (links_.empty() || row < 0 || static_cast<std::size_t>(row) >= rows_.size()) {
        return std::nullopt;
    }
    const auto found = links_.find(rows_[static_cast<std::size_t>(row)].entry_id);
    return found == links_.end() ? std::nullopt : std::optional{found->second};
}

void LocalListModel::applyRatings(const QHash<QString, unsigned>& ratings) {
    RatingsByHash by_hash;
    by_hash.reserve(static_cast<std::size_t>(ratings.size()));
    for (auto rating = ratings.cbegin(); rating != ratings.cend(); ++rating) {
        by_hash.emplace(rating.key().toStdString(), rating.value());
    }
    adoptRatings(by_hash, nullptr);
}

void LocalListModel::applyRatings(const RatingsByHash& ratings) { adoptRatings(ratings, nullptr); }

void LocalListModel::adoptKnownRatings(const RatingsByHash& known,
                                       std::unordered_set<std::string>& unknown) {
    adoptRatings(known, &unknown);
}

void LocalListModel::adoptRatings(const RatingsByHash& ratings,
                                  std::unordered_set<std::string>* unknown) {
    const auto adopt = [&](const std::string& hash, unsigned& value) {
        if (hash.empty()) {
            return false;
        }
        if (const auto found = ratings.find(hash); found != ratings.end()) {
            return std::exchange(value, found->second) != found->second;
        }
        if (unknown) {
            unknown->insert(hash);
        }
        return false;
    };
    std::vector<int> changed;
    for (int at = 0; at < rowCount(); ++at) {
        auto& row = rows_[static_cast<std::size_t>(at)];
        const bool track = adopt(row.rating_hash, row.rating);
        const bool album = adopt(row.album_rating_hash, row.album_rating);
        if (track) {
            forgetEvaluation(row);
        }
        if (track || album) {
            changed.push_back(at);
        }
    }
    if (changed.empty()) {
        return;
    }
    scheduleEvaluation();
    // Album stars paint over the artwork gutter. Notify both columns.
    emitRowRuns(changed, local_artwork_column, local_artwork_column, {ui::track_album_rating_role});
    emitRowRuns(changed, local_rating_column, local_rating_column,
                {Qt::DisplayRole, ui::track_rating_role});
}

void LocalListModel::emitRowRuns(const std::vector<int>& rows, const int first_column,
                                 const int last_column, const QList<int>& roles) {
    if (rows.empty()) {
        return;
    }
    // Scattered over the list: once, from the first to the last, rather than
    // a view hearing of each.
    constexpr std::size_t most_runs = 32U;
    std::size_t runs = 1U;
    for (std::size_t at = 1U; at < rows.size() && runs <= most_runs; ++at) {
        runs += rows[at] != rows[at - 1U] + 1 ? 1U : 0U;
    }
    if (runs > most_runs) {
        emit dataChanged(index(rows.front(), first_column), index(rows.back(), last_column), roles);
        return;
    }
    for (std::size_t at = 0U; at < rows.size();) {
        auto end = at + 1U;
        while (end < rows.size() && rows[end] == rows[end - 1U] + 1) {
            ++end;
        }
        emit dataChanged(index(rows[at], first_column), index(rows[end - 1U], last_column), roles);
        at = end;
    }
}

void LocalListModel::appendRows(std::vector<LocalTrackRow> rows, const int insertion_row,
                                const bool remember) {
    touched();
    if (rows.empty()) {
        return;
    }
    stamp_distinct_entry_ids(rows, this);
    const auto row_count = static_cast<int>(rows_.size());
    const auto target = insertion_row < 0 || insertion_row > row_count ? row_count : insertion_row;
    const auto count = static_cast<int>(rows.size());
    if (!remember) {
        clearHistory();
    }
    beginInsertRows({}, target, target + static_cast<int>(rows.size()) - 1);
    rows_.insert(rows_.begin() + target, std::make_move_iterator(rows.begin()),
                 std::make_move_iterator(rows.end()));
    if (target != row_count) {
        entry_rows_.clear();
    }
    endInsertRows();
    refreshCurrentRow();
    if (remember) {
        Edit edit;
        edit.kind = Edit::Kind::addition;
        edit.label = tr("Add tracks");
        edit.positions.resize(static_cast<std::size_t>(count));
        std::iota(edit.positions.begin(), edit.positions.end(), target);
        rememberEdit(std::move(edit));
    }
}

void LocalListModel::removeRowIndexes(std::vector<int> rows, const bool remember, QString label) {
    touched();
    rows = normalized_rows(std::move(rows), static_cast<int>(rows_.size()));
    if (rows.empty())
        return;
    if (!remember)
        clearHistory();
    Edit edit;
    edit.kind = Edit::Kind::removal;
    edit.label = std::move(label);
    edit.positions = rows;
    removePositions(rows, remember ? &edit.detached : nullptr);
    refreshCurrentRow();
    if (remember)
        rememberEdit(std::move(edit));
}

void LocalListModel::reorderRows(std::vector<int> rows, const int insertion_row) {
    touched();
    rows = normalized_rows(std::move(rows), static_cast<int>(rows_.size()));
    if (rows.empty()) {
        return;
    }
    std::vector<int> order;
    order.reserve(rows_.size());
    auto target_position =
        insertion_row < 0 ? rowCount() : std::clamp(insertion_row, 0, rowCount());
    for (int row = 0; row < rowCount(); ++row) {
        if (!std::binary_search(rows.begin(), rows.end(), row))
            order.push_back(row);
    }
    const auto preceding =
        std::lower_bound(rows.begin(), rows.end(), target_position) - rows.begin();
    target_position -= static_cast<int>(preceding);
    order.insert(order.begin() + target_position, rows.begin(), rows.end());
    bool changed = false;
    Edit edit;
    edit.order.resize(order.size());
    for (std::size_t position = 0; position < order.size(); ++position) {
        edit.order[static_cast<std::size_t>(order[position])] = static_cast<int>(position);
        changed = changed || order[position] != static_cast<int>(position);
    }
    if (!changed)
        return;
    const auto contiguous =
        std::adjacent_find(rows.begin(), rows.end(), [](const int left, const int right) {
            return right != left + 1;
        }) == rows.end();
    if (contiguous) {
        const auto first = rows.front();
        const auto last = rows.back();
        const auto count = last - first + 1;
        auto target = insertion_row < 0
                          ? static_cast<int>(rows_.size())
                          : std::clamp(insertion_row, 0, static_cast<int>(rows_.size()));
        if (target >= first && target <= last + 1) {
            return;
        }
        if (!beginMoveRows({}, first, last, {}, target)) {
            return;
        }
        std::vector<LocalTrackRow> moved;
        moved.reserve(static_cast<std::size_t>(count));
        auto first_iterator = rows_.begin() + first;
        auto last_iterator = first_iterator + count;
        std::move(first_iterator, last_iterator, std::back_inserter(moved));
        rows_.erase(first_iterator, last_iterator);
        if (target > last) {
            target -= count;
        }
        rows_.insert(rows_.begin() + target, std::make_move_iterator(moved.begin()),
                     std::make_move_iterator(moved.end()));
        if (current_row_ >= 0)
            current_row_ = edit.order[static_cast<std::size_t>(current_row_)];
        entry_rows_.clear();
        endMoveRows();
        refreshCurrentRow();
        rememberEdit(std::move(edit));
        return;
    }
    applyOrder(order);
    rememberEdit(std::move(edit));
}

bool LocalListModel::applyPermutation(const std::vector<int>& order, QString label) {
    touched();
    if (order.size() != rows_.size())
        return false;
    Edit edit;
    edit.label = std::move(label);
    edit.order.assign(order.size(), -1);
    bool changed = false;
    for (std::size_t row = 0; row < order.size(); ++row) {
        const auto source = order[row];
        if (source < 0 || source >= rowCount() ||
            edit.order[static_cast<std::size_t>(source)] != -1)
            return false;
        edit.order[static_cast<std::size_t>(source)] = static_cast<int>(row);
        changed = changed || source != static_cast<int>(row);
    }
    if (!changed)
        return false;
    applyOrder(order);
    rememberEdit(std::move(edit));
    return true;
}

void LocalListModel::applyOrder(const std::vector<int>& order) {
    touched();
    emit layoutAboutToBeChanged();
    const auto previous = persistentIndexList();
    std::vector<int> destinations(order.size());
    std::vector<LocalTrackRow> reordered;
    reordered.reserve(rows_.size());
    for (std::size_t row = 0; row < order.size(); ++row) {
        destinations[static_cast<std::size_t>(order[row])] = static_cast<int>(row);
        reordered.push_back(std::move(rows_[static_cast<std::size_t>(order[row])]));
    }
    rows_ = std::move(reordered);
    QModelIndexList next;
    next.reserve(previous.size());
    for (const auto& old : previous)
        next.push_back(index(destinations[static_cast<std::size_t>(old.row())], old.column()));
    changePersistentIndexList(previous, next);
    if (current_row_ >= 0)
        current_row_ = destinations[static_cast<std::size_t>(current_row_)];
    entry_rows_.clear();
    emit layoutChanged();
    refreshCurrentRow();
}

QString LocalListModel::undoLabel() const {
    if (canUndo() && !history_[history_cursor_ - 1].label.isEmpty())
        return history_[history_cursor_ - 1].label;
    return canUndo()
               ? (history_[history_cursor_ - 1].kind == Edit::Kind::removal ? tr("Remove tracks")
                                                                            : tr("Reorder tracks"))
               : QString{};
}
QString LocalListModel::redoLabel() const {
    if (canRedo() && !history_[history_cursor_].label.isEmpty())
        return history_[history_cursor_].label;
    return canRedo()
               ? (history_[history_cursor_].kind == Edit::Kind::removal ? tr("Remove tracks")
                                                                        : tr("Reorder tracks"))
               : QString{};
}
void LocalListModel::clearHistory() {
    if (history_.empty())
        return;
    history_.clear();
    history_cursor_ = 0;
    emit historyChanged();
}
void LocalListModel::rememberEdit(Edit edit) {
    history_.erase(history_.begin() + static_cast<std::ptrdiff_t>(history_cursor_), history_.end());
    history_.push_back(std::move(edit));
    history_cursor_ = history_.size();
    trimHistory();
    emit historyChanged();
}
void LocalListModel::trimHistory() {
    const auto bytes = [](const Edit& edit) {
        std::size_t size = sizeof(Edit) +
                           static_cast<std::size_t>(edit.label.size()) * sizeof(QChar) +
                           (edit.positions.capacity() + edit.order.capacity()) * sizeof(int) +
                           edit.detached.capacity() * sizeof(LocalTrackRow);
        for (const auto& row : edit.detached) {
            for (const auto* value : {&row.raw_path, &row.title, &row.artist, &row.album,
                                      &row.album_artist, &row.date, &row.track_number})
                size += value->capacity();
            if (row.logical_reference)
                size += row.logical_reference->capacity();
            size += row.metadata.fields.capacity() * sizeof(metadata::MetadataField);
            for (const auto& field : row.metadata.fields) {
                size += field.canonical_name.capacity() + field.native_name.capacity();
                if (field.qualifier.language)
                    size += field.qualifier.language->capacity();
                if (field.qualifier.description)
                    size += field.qualifier.description->capacity();
                size += field.values.capacity() * sizeof(std::string);
                for (const auto& value : field.values)
                    size += value.capacity();
            }
            size += row.metadata.unsupported_native_objects.capacity() *
                    sizeof(metadata::NativeObjectIdentity);
            for (const auto& object : row.metadata.unsupported_native_objects)
                size += object.identity.capacity();
        }
        return size;
    };
    std::size_t total = 0;
    for (const auto& edit : history_)
        total += bytes(edit);
    bool trimmed = false;
    while (history_.size() > 100 || total > 64U * 1024U * 1024U) {
        // A redo-only chain depends on its first entry; discard it as a unit.
        if (history_cursor_ == 0) {
            clearHistory();
            trimmed = true;
            break;
        }
        total -= bytes(history_.front());
        history_.erase(history_.begin());
        --history_cursor_;
        trimmed = true;
    }
    if (trimmed) {
        emit historyChanged();
        emit historyDiscarded(tr("Older list edits were discarded to keep undo history bounded."));
    }
}
void LocalListModel::removePositions(const std::vector<int>& positions,
                                     std::vector<LocalTrackRow>* detached) {
    touched();
    if (detached != nullptr)
        detached->resize(positions.size());
    for (std::size_t end = positions.size(); end > 0;) {
        auto begin = end - 1;
        while (begin > 0 && positions[begin - 1] + 1 == positions[begin])
            --begin;
        const auto first = positions[begin];
        const auto last = positions[end - 1];
        beginRemoveRows({}, first, last);
        if (detached != nullptr) {
            std::move(rows_.begin() + first, rows_.begin() + last + 1,
                      detached->begin() + static_cast<std::ptrdiff_t>(begin));
        }
        rows_.erase(rows_.begin() + first, rows_.begin() + last + 1);
        if (current_row_ > last)
            current_row_ -= last - first + 1;
        else if (current_row_ >= first) {
            current_row_ = -1;
            current_source_ = {};
        }
        entry_rows_.clear();
        endRemoveRows();
        end = begin;
    }
}

void LocalListModel::replayEdit(Edit& edit, const bool undoing) {
    touched();
    if (edit.kind == Edit::Kind::reorder) {
        std::vector<int> inverse(edit.order.size());
        for (std::size_t row = 0; row < edit.order.size(); ++row)
            inverse[static_cast<std::size_t>(edit.order[row])] = static_cast<int>(row);
        applyOrder(edit.order);
        edit.order = std::move(inverse);
    } else if (edit.kind == Edit::Kind::replacement) {
        beginResetModel();
        rows_.swap(edit.detached);
        entry_rows_.clear();
        endResetModel();
        refreshCurrentRow();
    } else if ((edit.kind == Edit::Kind::removal && undoing) ||
               (edit.kind == Edit::Kind::addition && !undoing)) {
        for (std::size_t begin = 0; begin < edit.positions.size();) {
            auto end = begin + 1;
            while (end < edit.positions.size() &&
                   edit.positions[end - 1] + 1 == edit.positions[end])
                ++end;
            const auto first = edit.positions[begin];
            const auto last = edit.positions[end - 1];
            beginInsertRows({}, first, last);
            rows_.insert(
                rows_.begin() + first,
                std::make_move_iterator(edit.detached.begin() + static_cast<std::ptrdiff_t>(begin)),
                std::make_move_iterator(edit.detached.begin() + static_cast<std::ptrdiff_t>(end)));
            if (current_row_ >= first)
                current_row_ += last - first + 1;
            entry_rows_.clear();
            endInsertRows();
            begin = end;
        }
        edit.detached.clear();
        refreshCurrentRow();
    } else {
        removePositions(edit.positions, &edit.detached);
        refreshCurrentRow();
    }
}

bool LocalListModel::undo() {
    if (!canUndo())
        return false;
    replayEdit(history_[--history_cursor_], true);
    if (history_[history_cursor_].kind == Edit::Kind::removal) {
        const auto& positions = history_[history_cursor_].positions;
        emit historyRowsRestored(QList<int>(positions.begin(), positions.end()));
    }
    emit historyChanged();
    return true;
}
bool LocalListModel::redo() {
    if (!canRedo())
        return false;
    replayEdit(history_[history_cursor_++], false);
    trimHistory();
    emit historyChanged();
    return true;
}

bool LocalListModel::applyMetadata(const std::string& raw_path, const int hint_row,
                                   LocalTrackRow metadata) {
    touched();
    const auto row = rowOfPath(raw_path, hint_row);
    if (row < 0) {
        return false;
    }
    // A probe refreshes what a row says about its track, not which
    // entry it is. The identity is preserved alongside the other fields that
    // outlive a probe, or anything anchored to this row -- playback position,
    // the request return point -- would stop resolving the moment enrichment
    // completed.
    metadata.entry_id = rows_[static_cast<std::size_t>(row)].entry_id;
    metadata.logical_reference = rows_[static_cast<std::size_t>(row)].logical_reference;
    metadata.selection = rows_[static_cast<std::size_t>(row)].selection;
    metadata.segment = rows_[static_cast<std::size_t>(row)].segment;
    metadata.raw_path = raw_path;
    metadata.probed = true;
    rows_[static_cast<std::size_t>(row)] = std::move(metadata);
    emitRowChanged(row);
    return true;
}

bool LocalListModel::describeRow(const core::StableId& entry, LocalTrackRow described) {
    const auto row = rowOfEntry(entry, -1);
    if (row < 0) {
        return false;
    }
    auto& current = rows_[static_cast<std::size_t>(row)];
    if (current.raw_path != described.raw_path || current.segment) {
        return false;
    }
    touched();
    described.entry_id = current.entry_id;
    described.logical_reference = current.logical_reference;
    described.selection = current.selection;
    if (!described.duration_ms) {
        described.duration_ms = current.duration_ms;
    }
    described.probed = true;
    current = std::move(described);
    emitRowChanged(row);
    return true;
}

bool RawPathsAt::covers(const std::string_view raw_path) const {
    if (paths_.empty()) {
        return false;
    }
    if (paths_.contains(raw_path)) {
        return true;
    }
    // Each folder above it: the path up to every '/' -- the empty one, the
    // root's, included, as "under ''" always meant.
    for (auto slash = raw_path.find('/'); slash != std::string_view::npos;
         slash = raw_path.find('/', slash + 1U)) {
        if (paths_.contains(raw_path.substr(0U, slash))) {
            return true;
        }
    }
    return false;
}

std::vector<core::StableId> LocalListModel::entriesAt(const std::vector<std::string>& raw_paths,
                                                      const bool everything) const {
    std::vector<core::StableId> entries;
    static const std::vector<std::string> none;
    const RawPathsAt at{everything ? none : raw_paths};
    if (!everything && at.empty()) {
        return entries;
    }
    for (const auto& row : rows_) {
        if (row.segment) {
            continue;
        }
        if (everything || at.covers(row.raw_path)) {
            entries.push_back(row.entry_id);
        }
    }
    return entries;
}

bool LocalListModel::applyProbeRows(const std::string& raw_path, const int hint_row,
                                    std::vector<LocalTrackRow> rows) {
    touched();
    if (rows.empty()) {
        return false;
    }
    const auto is_provisional = [&raw_path](const LocalTrackRow& row) {
        return row.raw_path == raw_path && !row.probed;
    };
    auto target = -1;
    if (hint_row >= 0 && hint_row < static_cast<int>(rows_.size()) &&
        is_provisional(rows_[static_cast<std::size_t>(hint_row)])) {
        target = hint_row;
    } else {
        const auto found = std::ranges::find_if(rows_, is_provisional);
        if (found != rows_.end()) {
            target = static_cast<int>(std::distance(rows_.begin(), found));
        }
    }
    if (target < 0) {
        return false;
    }

    for (auto& row : rows) {
        row.raw_path = raw_path;
        row.probed = true;
    }
    // The first probed row replaces the provisional entry and keeps its
    // identity; any further rows are genuinely new entries -- subsongs or
    // chapters discovered by the probe -- and keep the fresh ones they were
    // constructed with.
    rows.front().entry_id = rows_[static_cast<std::size_t>(target)].entry_id;
    rows_[static_cast<std::size_t>(target)] = std::move(rows.front());
    emitRowChanged(target);
    if (rows.size() > 1U) {
        clearHistory();
        const auto first_inserted = target + 1;
        const auto last_inserted = target + static_cast<int>(rows.size()) - 1;
        beginInsertRows({}, first_inserted, last_inserted);
        rows_.insert(rows_.begin() + first_inserted, std::make_move_iterator(rows.begin() + 1),
                     std::make_move_iterator(rows.end()));
        entry_rows_.clear();
        endInsertRows();
    }
    refreshCurrentRow();
    return true;
}

void LocalListModel::visitSourcePaths(const std::function<void(const std::string&)>& visit) const {
    for (const auto& row : rows_) {
        visit(row.raw_path);
    }
    for (const auto& edit : history_) {
        for (const auto& row : edit.detached) {
            visit(row.raw_path);
        }
    }
}

void LocalListModel::discardStaleHistory(auto stale, const char* reason) {
    if (std::ranges::any_of(history_, [&](const Edit& edit) {
            return std::ranges::any_of(edit.detached, stale);
        })) {
        clearHistory();
        emit historyDiscarded(tr(reason));
    }
}

// A restored row must never show cells computed before the write.
std::size_t LocalListModel::updateRows(auto update) {
    touched();
    bool history_changed = false;
    for (auto& edit : history_) {
        for (auto& row : edit.detached) {
            if (update(row)) {
                forgetEvaluation(row);
                history_changed = true;
            }
        }
    }
    if (history_changed) {
        trimHistory();
    }
    std::vector<int> changed;
    for (std::size_t i = 0; i < rows_.size(); ++i) {
        if (update(rows_[i])) {
            forgetEvaluation(rows_[i]);
            changed.push_back(static_cast<int>(i));
        }
    }
    emitRowRuns(changed, 0, columnCount() - 1, {});
    return changed.size();
}

LocalListModel::RefreshResult LocalListModel::applyReadMetadata(const MetadataByPath& updates) {
    const auto stale = [&](const LocalTrackRow& row) {
        return row.logical_reference && updates.contains(row.raw_path) &&
               std::ranges::any_of(row.metadata.fields, [](const auto& field) {
                   return field.provenance == metadata::FieldProvenance::cached_snapshot;
               });
    };
    discardStaleHistory(
        stale,
        QT_TR_NOOP("List undo was cleared because a removed logical track needs fresh metadata."));

    // One stale visible occurrence blocks its entire file, not its neighbours.
    std::unordered_set<std::string> blocked;
    for (const auto& row : rows_) {
        if (stale(row)) {
            blocked.insert(row.raw_path);
        }
    }
    const auto changed = updateRows([&](LocalTrackRow& row) {
        const auto found = updates.find(row.raw_path);
        if (found == updates.end() || blocked.contains(row.raw_path)) {
            return false;
        }
        auto updated = found->second.document;
        for (auto& field : row.metadata.fields) {
            if (!replaceable_source_field(field)) {
                updated.fields.push_back(std::move(field));
            }
        }
        row.metadata = std::move(updated);
        row.source_revision = found->second.revision;
        row.probed = true;
        row.refreshDisplayFields();
        return true;
    });
    if (blocked.empty()) {
        return {changed, std::nullopt};
    }
    return {changed, core::Error{core::ErrorCode::conflict,
                                 "Logical tracks must be freshly probed before metadata commit",
                                 {{"source_path", *blocked.begin()}}}};
}

void LocalTrackRow::refreshDisplayFields() {
    title = metadata_value(metadata, {"title"});
    artist = metadata_value(metadata, {"artist"});
    album = metadata_value(metadata, {"album"});
    album_artist = metadata_value(metadata, {"albumartist"});
    date = metadata_value(metadata, {"date", "year"});
    track_number = metadata_value(metadata, {"tracknumber", "track"});
}

void LocalTrackRow::restoreSnapshotFields() {
    refreshDisplayFields();
    if (!raw_path.empty()) {
        auto identity = persistence::rating_identity(metadata, raw_path);
        rating_hash = std::move(identity.track_hash);
        album_rating_hash = std::move(identity.album_hash);
    }
}

metadata::StagedLogicalIdentity LocalTrackRow::logicalIdentity() const {
    return {.stream_index = selection.stream_index,
            .subsong_index = selection.subsong_index,
            .start_sample = segment ? std::optional{segment->start_sample} : std::nullopt,
            .end_sample = segment ? segment->end_sample : std::nullopt};
}

namespace {
using GainFields = std::vector<operations::CueReplayGainAppliedField>;

void update_gain_fields(LocalTrackRow& row, metadata::FieldProvenance layer,
                        const GainFields& fields) {
    for (const auto& field : fields) {
        std::erase_if(row.metadata.fields, [&](const auto& existing) {
            return existing.provenance == layer && existing.canonical_name == field.canonical_name;
        });
        if (field.value) {
            row.metadata.fields.push_back({.canonical_name = field.canonical_name,
                                           .native_name = field.display_name,
                                           .values = {*field.value},
                                           .qualifier = {},
                                           .provenance = layer});
        }
    }
}
} // namespace

void LocalListModel::applyCueReplayGain(const operations::CueReplayGainCommitResult& result) {
    const auto prefix = formats::cue_sheet_logical_prefix(result.raw_cue_path);
    std::multimap<std::string, const GainFields*> tracks;
    for (const auto& track : result.tracks) {
        if (!track.fields.empty()) {
            tracks.emplace(formats::cue_track_logical_reference(
                               result.raw_cue_path, track.file_index, track.track_index),
                           &track.fields);
        }
    }
    if (tracks.empty() && result.album_fields.empty()) {
        return;
    }
    updateRows([&](LocalTrackRow& row) {
        if (!row.logical_reference || !row.logical_reference->starts_with(prefix)) {
            return false;
        }
        // Album REMs live in the header and apply even to tracks outside the selection.
        constexpr auto layer = metadata::FieldProvenance::segment;
        update_gain_fields(row, layer, result.album_fields);
        const auto [first, last] = tracks.equal_range(*row.logical_reference);
        for (auto it = first; it != last; ++it) {
            update_gain_fields(row, layer, *it->second);
        }
        return !result.album_fields.empty() || first != last;
    });
}

void LocalListModel::applySidecarLoudness(const operations::LoudnessSidecarCommitResult& result) {
    std::multimap<metadata::StagedLogicalIdentity, const GainFields*> entries;
    for (const auto& entry : result.entries) {
        if (!entry.fields.empty()) {
            entries.emplace(entry.identity, &entry.fields);
        }
    }
    if (entries.empty()) {
        return;
    }
    updateRows([&](LocalTrackRow& row) {
        if (row.raw_path != result.raw_audio_path) {
            return false;
        }
        const auto [first, last] = entries.equal_range(row.logicalIdentity());
        for (auto it = first; it != last; ++it) {
            update_gain_fields(row, metadata::FieldProvenance::sidecar, *it->second);
        }
        return first != last;
    });
}

core::Result<std::size_t>
LocalListModel::applyCommittedRelocation(const std::string& source_raw_path,
                                         const std::string& target_raw_path,
                                         const core::LocalSourceRevision& previous_revision,
                                         const core::LocalSourceRevision& published_revision) {
    if (source_raw_path.empty() || target_raw_path.empty() || source_raw_path == target_raw_path ||
        previous_revision.inode == 0U || published_revision.inode == 0U) {
        return core::fail(core::ErrorCode::invalid_argument,
                          "Committed relocation requires distinct paths and valid revisions");
    }
    // A row the engine described again after the write already names the
    // published file: it is the same row, and follows.
    const auto matches = [source_raw_path](const LocalTrackRow& row) {
        return row.raw_path == source_raw_path;
    };
    const auto stale = [&](const LocalTrackRow& row) {
        return matches(row) && row.source_revision != previous_revision &&
               row.source_revision != published_revision;
    };
    discardStaleHistory(
        stale, QT_TR_NOOP("List undo was cleared because a removed file's revision changed."));
    if (std::ranges::none_of(rows_, matches) &&
        std::ranges::none_of(history_, [&](const Edit& edit) {
            return std::ranges::any_of(edit.detached, matches);
        })) {
        return std::size_t{0U};
    }
    if (std::ranges::contains(rows_, target_raw_path, &LocalTrackRow::raw_path)) {
        return core::fail(core::ErrorCode::conflict,
                          "Relocation target already exists in the local list",
                          {{"target_path", target_raw_path}});
    }
    if (std::ranges::any_of(rows_, stale)) {
        return core::fail(core::ErrorCode::conflict,
                          "Relocated rows no longer identify the published source",
                          {{"source_path", source_raw_path}});
    }

    if (current_source_.raw_path == source_raw_path) {
        current_source_.raw_path = target_raw_path;
    }
    const auto changed = updateRows([&](LocalTrackRow& row) {
        if (!matches(row)) {
            return false;
        }
        row.raw_path = target_raw_path;
        row.source_revision = published_revision;
        return true;
    });
    refreshCurrentRow();
    return changed;
}

void LocalListModel::setCurrentPath(std::string raw_path, const int hint_row) {
    setCurrentSource(
        LocalTrackSource{.raw_path = std::move(raw_path), .selection = {}, .segment = std::nullopt},
        hint_row);
}

void LocalListModel::setCurrentSource(LocalTrackSource source, const int hint_row) {
    const auto previous = current_row_;
    current_source_ = std::move(source);
    current_row_ = current_source_.raw_path.empty() ? -1 : rowOfSource(current_source_, hint_row);
    if (previous >= 0 && previous < static_cast<int>(rows_.size())) {
        emitCurrentRowChanged(previous);
    }
    if (current_row_ >= 0) {
        emitCurrentRowChanged(current_row_);
    }
}

LocalTrackSource LocalListModel::source(const int row) const {
    if (row < 0 || row >= static_cast<int>(rows_.size())) {
        return {};
    }
    const auto& track = rows_[static_cast<std::size_t>(row)];
    return LocalTrackSource{
        .raw_path = track.raw_path, .selection = track.selection, .segment = track.segment};
}

std::string LocalListModel::rawPath(const int row) const {
    if (row < 0 || row >= static_cast<int>(rows_.size())) {
        return {};
    }
    return rows_[static_cast<std::size_t>(row)].raw_path;
}

int LocalListModel::rowOfPath(const std::string& raw_path, const int hint_row) const {
    if (hint_row >= 0 && hint_row < static_cast<int>(rows_.size()) &&
        rows_[static_cast<std::size_t>(hint_row)].raw_path == raw_path) {
        return hint_row;
    }
    const auto found = std::ranges::find(rows_, raw_path, &LocalTrackRow::raw_path);
    if (found == rows_.end()) {
        return -1;
    }
    return static_cast<int>(std::distance(rows_.begin(), found));
}

int LocalListModel::rowOfEntry(const core::StableId& entry, const int hint_row) const {
    return entry_rows_.find(entry, hint_row);
}

int LocalListModel::rowOfSource(const LocalTrackSource& source, const int hint_row) const {
    const auto matches = [&source](const LocalTrackRow& row) {
        return row.raw_path == source.raw_path && row.selection == source.selection &&
               row.segment == source.segment;
    };
    if (hint_row >= 0 && hint_row < static_cast<int>(rows_.size()) &&
        matches(rows_[static_cast<std::size_t>(hint_row)])) {
        return hint_row;
    }
    const auto found = std::ranges::find_if(rows_, matches);
    return found == rows_.end() ? -1 : static_cast<int>(std::distance(rows_.begin(), found));
}

int LocalListModel::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : static_cast<int>(rows_.size());
}

int LocalListModel::columnCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : local_column_count + expression_columns_;
}

QVariant LocalListModel::data(const QModelIndex& index, const int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= static_cast<int>(rows_.size())) {
        return {};
    }
    const auto& row = rows_[static_cast<std::size_t>(index.row())];
    // The view's expression columns, and its groups.
    if (index.column() >= local_column_count &&
        (role == Qt::DisplayRole || role == Qt::TextAlignmentRole)) {
        return viewData(index, role);
    }
    // As the view's style expressions say -- the row's, and an
    // expression cell's own over it.
    if ((role == Qt::ForegroundRole || role == Qt::FontRole) && list_view_ != nullptr) {
        if (auto styled = viewStyle(index, role); styled.isValid()) {
            return styled;
        }
    }
    if (role == ui::track_second_line_role) {
        return list_view_ != nullptr ? viewData(index, role) : QVariant{QString{}};
    }
    if (expressionGrouping() &&
        (role == ui::track_group_key_role || role == ui::track_album_group_start_role ||
         role == ui::track_disc_start_role || role == ui::track_group_title_role ||
         role == ui::track_group_details_role)) {
        return viewData(index, role);
    }
    // A built-in column showing an expression of its own.
    if ((role == Qt::DisplayRole || role == Qt::TextAlignmentRole) &&
        index.column() < local_column_count && showsOwnExpression(index.column())) {
        return viewData(index, role);
    }
    if (index.column() == local_play_count_column || index.column() == local_last_played_column) {
        if (role == Qt::DisplayRole || role == Qt::ToolTipRole || role == Qt::TextAlignmentRole)
            return listeningHistoryData(index, role);
    }
    switch (role) {
    case ui::track_source_role:
        return QByteArray(row.raw_path.data(), static_cast<qsizetype>(row.raw_path.size()));
    case ui::track_id_role:
    case ui::track_position_role:
        return index.row();
    case ui::track_duration_ms_role:
        return static_cast<qlonglong>(row.duration_ms.value_or(0));
    case ui::track_current_role:
        return index.row() == current_row_;
    case ui::track_album_artist_role:
        return QString::fromStdString(row.album_artist.empty() ? row.artist : row.album_artist);
    case ui::track_rating_role:
        return QVariant::fromValue(row.rating);
    case ui::track_album_rating_role:
        return QVariant::fromValue(row.album_rating);
    case ui::track_album_artwork_role:
        return QVariant::fromValue(artwork_.value(groupKey(index.row())));
    case ui::track_album_artwork_key_role:
        return groupKey(index.row());
    case ui::track_disc_start_role:
        return discStart(index.row());
    case ui::track_missing_role:
        return missing_.contains(row.raw_path);
    case ui::track_linked_role: {
        const auto group = linkOfRow(index.row());
        return !group ? 0
                      : ui::track_linked |
                            (linkOfRow(index.row() - 1) == group ? ui::track_linked_above : 0) |
                            (linkOfRow(index.row() + 1) == group ? ui::track_linked_below : 0);
    }
    case ui::track_album_group_start_role: {
        const auto row_index = static_cast<std::size_t>(index.row());
        // A lone track is an album of its own.
        return row_index == 0U || !same_album(rows_[row_index - 1U], row);
    }
    default:
        break;
    }
    if (role == Qt::DisplayRole) {
        switch (index.column()) {
        case local_artwork_column:
            return {};
        case local_artist_column:
            return QString::fromStdString(row.artist);
        case local_track_number_column:
            return QString::fromStdString(row.track_number);
        case local_title_column:
            return row.title.empty() ? escaped(file_name_of(row.raw_path))
                                     : QString::fromStdString(row.title);
        case local_album_column:
            return QString::fromStdString(row.album);
        case local_date_column:
            return QString::fromStdString(row.date);
        case local_length_column:
            return row.duration_ms ? ui::formatTrackMinutes(*row.duration_ms) : QString{};
        case local_rating_column:
            return ui::track_rating_stars(row.rating);
        default:
            return {};
        }
    }
    if (role == Qt::ForegroundRole && index.column() == local_rating_column && row.rating > 0U &&
        !showsOwnExpression(local_rating_column)) {
        return QBrush{ui::ratingStarColor()};
    }
    if (role == Qt::ToolTipRole) {
        return missing_.contains(row.raw_path)
                   ? tr("%1\nThe file is not there.").arg(escaped(row.raw_path))
                   : escaped(row.raw_path);
    }
    return {};
}

QVariant LocalListModel::headerData(const int section, const Qt::Orientation orientation,
                                    const int role) const {
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole || section < 0 ||
        section >= columnCount()) {
        return {};
    }
    if (section >= local_column_count) {
        const auto id = columnId(section).toStdString();
        const auto& columns = list_view_->view().columns;
        const auto found = std::ranges::find(columns, id, &lists::ViewColumn::id);
        return found == columns.end() ? QString{} : QString::fromStdString(found->title);
    }
    // A built-in column under a header of the view's.
    if (list_view_ != nullptr) {
        const auto id = columnId(section).toStdString();
        const auto& columns = list_view_->view().columns;
        if (const auto found = std::ranges::find(columns, id, &lists::ViewColumn::id);
            found != columns.end() && !found->title.empty()) {
            return QString::fromStdString(found->title);
        }
    }
    return QString::fromLatin1(ui::track_column_headers.at(static_cast<std::size_t>(section)));
}

Qt::ItemFlags LocalListModel::flags(const QModelIndex& index) const {
    auto item_flags = QAbstractTableModel::flags(index);
    if (index.isValid()) {
        item_flags |= Qt::ItemIsDragEnabled;
    }
    return item_flags;
}

Qt::DropActions LocalListModel::supportedDropActions() const {
    // Drops are executed by the view's typed callbacks, never by the model,
    // but Qt only tracks and paints the drop indicator for actions the target
    // model advertises.
    return Qt::MoveAction | Qt::CopyAction;
}

namespace {

// A disc number as it reads: "2" from "2", "02" or "2/3".
[[nodiscard]] std::string disc_of(const LocalTrackRow& row) {
    auto disc = metadata_value(row.metadata, {"discnumber", "disc"});
    disc = disc.substr(0, disc.find('/'));
    const auto first = disc.find_first_not_of(" 0");
    return first == std::string::npos ? std::string{}
                                      : disc.substr(first, disc.find_last_not_of(' ') - first + 1);
}

} // namespace

QString LocalListModel::discStart(const int row) const {
    if (row < 0 || row >= static_cast<int>(rows_.size())) {
        return {};
    }
    const auto at = static_cast<std::size_t>(row);
    const auto disc = disc_of(rows_[at]);
    if (disc.empty()) {
        return {};
    }
    // Where this disc starts: the album's first row, or a change of disc.
    if (at > 0 && same_album(rows_[at - 1], rows_[at]) && disc_of(rows_[at - 1]) == disc) {
        return {};
    }
    // Only an album with another disc beside this one says which it is.
    auto first = at;
    while (first > 0 && same_album(rows_[first - 1], rows_[at])) {
        --first;
    }
    bool other = false;
    for (auto next = first; next < rows_.size() && same_album(rows_[next], rows_[at]); ++next) {
        const auto theirs = disc_of(rows_[next]);
        if (!theirs.empty() && theirs != disc) {
            other = true;
            break;
        }
    }
    if (!other) {
        return {};
    }
    auto label = QStringLiteral("Disc ") + QString::fromStdString(disc);
    if (const auto subtitle = metadata_value(rows_[at].metadata, {"discsubtitle", "setsubtitle"});
        !subtitle.empty()) {
        label += QStringLiteral(" · ") + QString::fromStdString(subtitle);
    }
    return label;
}

QString LocalListModel::groupKey(const int row) const {
    if (row < 0 || row >= static_cast<int>(rows_.size())) {
        return {};
    }
    return groupKeyOf(rows_[static_cast<std::size_t>(row)]);
}

QString LocalListModel::groupKeyOf(const LocalTrackRow& track) {
    // Must mirror the shared delegate's grouping: album artist (with artist
    // fallback), album, and date, null-separated.
    const auto& artist = track.album_artist.empty() ? track.artist : track.album_artist;
    return QString::fromStdString(artist) + QChar::Null + QString::fromStdString(track.album) +
           QChar::Null + QString::fromStdString(track.date);
}

void LocalListModel::setArtwork(const QString& key, QImage image) {
    if (image.isNull()) {
        clearArtwork({key});
        return;
    }
    artwork_.insert(key, std::move(image));
    emitArtworkChanged();
}

void LocalListModel::clearArtwork(const QSet<QString>& keys) {
    // A cached null image would prevent the replacement cover from arriving.
    const auto before = artwork_.size();
    for (const auto& key : keys) {
        artwork_.remove(key);
    }
    if (artwork_.size() != before) {
        emitArtworkChanged();
    }
}

void LocalListModel::emitArtworkChanged() {
    if (!rows_.empty()) {
        emit dataChanged(index(0, local_artwork_column),
                         index(static_cast<int>(rows_.size()) - 1, local_artwork_column),
                         {ui::track_album_artwork_role});
    }
}

void LocalListModel::refreshCurrentRow() {
    const auto previous = current_row_;
    current_row_ =
        current_source_.raw_path.empty() ? -1 : rowOfSource(current_source_, current_row_);
    if (previous != current_row_) {
        if (previous >= 0 && previous < static_cast<int>(rows_.size())) {
            emitCurrentRowChanged(previous);
        }
        if (current_row_ >= 0) {
            emitCurrentRowChanged(current_row_);
        }
    }
}

void LocalListModel::emitRowChanged(const int row) {
    // What the row says changed, so what its view made of it is made again.
    if (row >= 0 && row < static_cast<int>(rows_.size())) {
        forgetEvaluation(rows_[static_cast<std::size_t>(row)]);
        scheduleEvaluation();
    }
    emit dataChanged(index(row, 0), index(row, columnCount() - 1));
}

void LocalListModel::emitCurrentRowChanged(const int row) {
    emit dataChanged(index(row, 0), index(row, columnCount() - 1), {ui::track_current_role});
}

} // namespace trackknife::bench
