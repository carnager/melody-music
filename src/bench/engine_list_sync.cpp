// SPDX-License-Identifier: GPL-3.0-only

#include "bench/engine_list_sync.hpp"

#include "bench/engine_playback.hpp"
#include "bench/list_requests.hpp"
#include "trackknife/engine/list_methods.hpp"
#include "trackknife/protocol/message.hpp"

#include <QSettings>

#include <format>
#include <functional>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace trackknife::bench {
namespace {

using persistence::EngineListItem;
using persistence::ListEdit;
using persistence::ListEntryPrint;
using protocol::Json;

[[nodiscard]] std::shared_ptr<const std::vector<ListEntryPrint>>
prints_of(const std::vector<EngineListItem>& items) {
    std::vector<ListEntryPrint> prints;
    prints.reserve(items.size());
    for (const auto& item : items) {
        prints.push_back({.entry = item.entry_id, .print = EngineListSync::fingerprint(item)});
    }
    return std::make_shared<const std::vector<ListEntryPrint>>(std::move(prints));
}

[[nodiscard]] std::vector<EngineListItem> items_of_answer(const Json& answer) {
    std::vector<EngineListItem> items;
    const auto values = answer.find("items");
    if (values == answer.end() || !values->is_array()) {
        return items;
    }
    items.reserve(values->size());
    for (const auto& value : *values) {
        // Only a new entry in a write may omit its identity.
        const auto id = value.find("entry");
        if (id == value.end() || !id->is_string()) {
            continue;
        }
        if (auto item = engine::list_item_from_json(value)) {
            items.push_back(std::move(*item));
        }
    }
    return items;
}

[[nodiscard]] std::string id_text(const Json& answer) { return answer.value("id", std::string{}); }

struct ListVersion {
    std::string name;
    std::vector<EngineListItem> items;
};

struct MergedList {
    ListVersion list;
    // Something the window's user did is in it, and not in the engine's.
    bool edited{false};
};

// This window's version of a list and its engine's as one, both made from
// `base` -- none, it is not known. What a user edits is the name, and which
// entries there are in what order: edited so on both sides they are two lists,
// and nothing is returned. What an entry says, its path and its tags, is read
// from its file and no edit: where the engine changed it, the engine's stands.
[[nodiscard]] std::optional<MergedList> merge_lists(const std::string* base_name,
                                                    const std::span<const ListEntryPrint> base,
                                                    ListVersion mine, ListVersion theirs) {
    const auto same_entries = [](const auto& left, const auto& right, auto entry_of_left) {
        return std::ranges::equal(left, right, {}, entry_of_left, &EngineListItem::entry_id);
    };
    const auto edited = [&](const std::vector<EngineListItem>& items) {
        return base_name == nullptr || !same_entries(base, items, &ListEntryPrint::entry);
    };
    const auto named = [&](const std::string& name) {
        return base_name == nullptr || *base_name != name;
    };
    const bool differ = !same_entries(mine.items, theirs.items, &EngineListItem::entry_id);
    const bool mine_edited = differ && edited(mine.items);
    const bool mine_named = mine.name != theirs.name && named(mine.name);
    if ((mine_edited && edited(theirs.items)) || (mine_named && named(theirs.name))) {
        return std::nullopt;
    }
    std::unordered_map<core::StableId, std::size_t> before;
    before.reserve(base.size());
    for (const auto& entry : base) {
        before.emplace(entry.entry, entry.print);
    }
    auto& kept = mine_edited ? mine.items : theirs.items;
    auto& other = mine_edited ? theirs.items : mine.items;
    std::unordered_map<core::StableId, EngineListItem*> others;
    others.reserve(other.size());
    for (auto& item : other) {
        others.emplace(item.entry_id, &item);
    }
    for (auto& item : kept) {
        const auto found = others.find(item.entry_id);
        if (found == others.end()) {
            continue;
        }
        const auto was = before.find(item.entry_id);
        const bool engine_changed =
            was == before.end() ||
            was->second != EngineListSync::fingerprint(mine_edited ? *found->second : item);
        if (engine_changed == mine_edited) {
            item = std::move(*found->second);
        }
    }
    return MergedList{.list = {.name = mine_named ? std::move(mine.name) : std::move(theirs.name),
                               .items = std::move(kept)},
                      .edited = mine_edited || mine_named};
}

} // namespace

persistence::ListItem list_item_for_tab(EngineListItem item,
                                        const metadata::FieldProvenance source) {
    using metadata::FieldProvenance;
    const bool saved = source == FieldProvenance::cached_snapshot;
    persistence::ListItem listed{.entry_id = item.entry_id,
                                 .profile_id = std::nullopt,
                                 .source_reference = std::move(item.raw_path),
                                 .logical_reference = std::move(item.logical_reference),
                                 .segment = item.segment,
                                 .source_selection = item.source_selection,
                                 .duration_ms = item.duration_ms,
                                 .source_revision = std::nullopt,
                                 .fields = {}};
    const auto add = [&listed](const char* name, std::string value, FieldProvenance provenance) {
        if (value.empty()) {
            return;
        }
        if (provenance == FieldProvenance::cached_snapshot) {
            listed.fields.push_back(
                {.name = metadata::canonicalize_field_name(name), .value = std::move(value)});
        } else {
            listed.fields.push_back({.name = {},
                                     .value = std::move(value),
                                     .native_name = name,
                                     .provenance = provenance});
        }
    };
    add("TITLE", std::move(item.title), source);
    add("ARTIST", std::move(item.artist), source);
    add("ALBUM", std::move(item.album), source);
    add("ALBUMARTIST", std::move(item.album_artist), source);
    add("DATE", std::move(item.date), source);
    for (auto& [name, value] : item.fields) {
        add(name.c_str(), std::move(value), source);
    }
    if (item.replay_gain &&
        (!saved || (listed.logical_reference && listed.logical_reference->starts_with("cue-v1")))) {
        const auto& gain = *item.replay_gain;
        const auto db = [saved](const std::optional<double>& value) {
            return value ? (saved ? std::format("{} dB", *value) : std::format("{:.2f} dB", *value))
                         : std::string{};
        };
        const auto peak = [saved](const std::optional<double>& value) {
            return value ? (saved ? std::format("{}", *value) : std::format("{:.6f}", *value))
                         : std::string{};
        };
        add("REPLAYGAIN_TRACK_GAIN", db(gain.track_gain_db), FieldProvenance::segment);
        add("REPLAYGAIN_TRACK_PEAK", peak(gain.track_peak), FieldProvenance::segment);
        add("REPLAYGAIN_ALBUM_GAIN", db(gain.album_gain_db), FieldProvenance::segment);
        add("REPLAYGAIN_ALBUM_PEAK", peak(gain.album_peak), FieldProvenance::segment);
    }
    return listed;
}

std::size_t EngineListSync::fingerprint(const EngineListItem& item) {
    const auto selection = item.source_selection.value_or(formats::AudioSourceSelection{});
    const auto gain = item.replay_gain.value_or(formats::ReplayGainInfo{});
    std::string fields;
    for (const auto& [name, value] : item.fields) {
        fields.append(name).append(1U, '=').append(value).append(1U, '\n');
    }
    return entry_fingerprint(
        item.raw_path, item.logical_reference,
        item.segment ? std::optional{item.segment->start_sample} : std::nullopt,
        item.segment ? item.segment->end_sample : std::nullopt, selection.stream_index,
        selection.subsong_index,
        item.duration_ms && *item.duration_ms >= 0 ? item.duration_ms : std::nullopt, item.title,
        item.artist, item.album, item.album_artist, item.date, gain.track_gain_db, gain.track_peak,
        gain.album_gain_db, gain.album_peak, fields);
}

namespace {
persistence::ListDocument document_of(const core::StableId& id, std::string name,
                                      const EngineKey& engine, std::vector<EngineListItem> items) {
    persistence::ListDocument document{.id = id,
                                       .name = std::move(name),
                                       .pinned = false,
                                       .dirty = false,
                                       .items = {},
                                       .engine = engine.stored()};
    document.items.reserve(items.size());
    for (auto& item : items) {
        document.items.push_back(
            list_item_for_tab(std::move(item), metadata::FieldProvenance::cached_snapshot));
    }
    return document;
}
} // namespace

EngineListSync::EngineListSync(ItemsOf items_of, QObject* parent)
    : QObject(parent), items_of_(std::move(items_of)) {
    for (const auto& pending : QSettings{}.value(QLatin1String(removals_key)).toStringList()) {
        // "engine<TAB>id".
        if (const auto tab = pending.indexOf(QLatin1Char('\t')); tab > 0) {
            removals_.emplace(EngineKey::fromText(pending.left(tab)),
                              pending.mid(tab + 1).toStdString());
        }
    }
}

std::optional<persistence::ListDocument> EngineListSync::opened(const Json& answer,
                                                                const EngineKey& engine) {
    const auto id = id_text(answer);
    const auto parsed = core::StableId::parse(id);
    if (!parsed) {
        return std::nullopt;
    }
    auto items = items_of_answer(answer);
    auto& known = known_[id];
    known.engine = engine;
    known.dirty = false;
    known.name = answer.value("name", std::string{});
    known.local = prints_of(items);
    known.acked = Acked{.revision = answer.value("revision", std::uint64_t{0}),
                        .name = known.name,
                        .snapshot = known.local};
    known.base = known.acked->revision;
    known.missing = false;
    // Open again: not to be deleted after all.
    if (removals_.erase({engine, id}) > 0) {
        storeRemovals();
    }
    return document_of(*parsed, known.name, engine, std::move(items));
}

void EngineListSync::setEngine(const EngineKey& key, EnginePlayback* playback) {
    if (playback == nullptr) {
        engines_.erase(key);
        return;
    }
    auto& engine = engines_[key];
    if (engine.playback.data() != playback) {
        engine = Engine{};
        engine.playback = playback;
    }
    // Already connected, it will not say so again: what was left pending
    // last time goes now, not at some later reconnect.
    flushRemovals(key);
}

void EngineListSync::rekey(const EngineKey& from, const EngineKey& to) {
    if (from == to) {
        return;
    }
    if (auto moved = engines_.extract(from); !moved.empty()) {
        moved.key() = to;
        engines_.insert(std::move(moved));
    }
    for (auto& [id, known] : known_) {
        static_cast<void>(id);
        if (known.engine == from) {
            known.engine = to;
        }
    }
    const auto move_all = [&from, &to](std::set<std::pair<EngineKey, std::string>>& entries) {
        std::set<std::pair<EngineKey, std::string>> kept;
        for (const auto& [key, id] : entries) {
            kept.emplace(key == from ? to : key, id);
        }
        entries = std::move(kept);
    };
    move_all(removals_);
    move_all(removing_);
    storeRemovals();
}

EnginePlayback* EngineListSync::engineFor(const EngineKey& key) const {
    const auto found = engines_.find(key);
    if (found == engines_.end()) {
        return nullptr;
    }
    EnginePlayback* engine = found->second.playback.data();
    return engine != nullptr && engine->active() ? engine : nullptr;
}

EngineListSync::Engine& EngineListSync::stateFor(const EngineKey& key) { return engines_[key]; }

EngineKey EngineListSync::keyOf(const EnginePlayback* playback) const {
    for (const auto& [key, engine] : engines_) {
        if (playback != nullptr && engine.playback.data() == playback) {
            return key;
        }
    }
    return {};
}

void EngineListSync::edited(const core::StableId& id, std::string name) {
    auto& known = known_[id.to_string()];
    known.pending = true;
    known.name = std::move(name);
}

void EngineListSync::restoreRevision(const core::StableId& id, const quint64 revision) {
    if (revision) {
        known_[id.to_string()].base = revision;
    }
}

quint64 EngineListSync::revisionOf(const core::StableId& id) const {
    const auto found = known_.find(id.to_string());
    if (found == known_.end()) {
        return 0;
    }
    // A conflicting reply describes their version. Keep our cache tied
    // to the revision we actually edited, including through a restart.
    return found->second.base;
}

void EngineListSync::take(const persistence::ListDocument& document, const bool changed) {
    auto& known = known_[document.id.to_string()];
    known.engine = EngineKey::of(document);
    known.dirty = document.dirty;
    known.pending = false;
    known.name = document.name;
    // Unchanged since the last save, a list keeps the entries read then; one
    // this window has not read yet is read once.
    if (changed || !known.local) {
        if (auto items = items_of_(document.id)) {
            known.local = prints_of(*items);
            known.items = std::move(*items);
        }
    }
}

bool EngineListSync::Acked::isPrefixOf(const Snapshot& other) const {
    if (snapshot == other) {
        return true;
    }
    const auto held = entries();
    return held.size() <= other->size() &&
           std::ranges::equal(held, std::span{*other}.first(held.size()));
}

bool EngineListSync::inStep(const Known& known) {
    return known.acked && known.local && !known.overwrite && known.acked->name == known.name &&
           known.acked->count == known.local->size() && known.acked->isPrefixOf(known.local);
}

void EngineListSync::settle(Known& known, const bool ready) {
    auto waiting = std::exchange(known.waiting, {});
    for (auto& then : waiting) {
        then(ready);
    }
}

void EngineListSync::update(const std::vector<persistence::ListDocumentWrite>& documents) {
    std::unordered_set<std::string> present;
    for (const auto& write : documents) {
        const auto id = write.document.id.to_string();
        // Empty placeholders shown on startup are not user-created playlists.
        if (!write.document.dirty && !known_.contains(id)) {
            // A restored tab can have a header-only cache write.
            auto items = items_of_(write.document.id);
            if (!items || items->empty()) {
                continue;
            }
            known_[id].local = prints_of(*items);
            known_[id].items = std::move(*items);
        }
        present.insert(id);
        take(write.document, write.items);
    }
    for (const auto& id : present) {
        sync(id);
    }
    std::vector<EngineKey> keys;
    keys.reserve(engines_.size());
    for (const auto& [key, engine] : engines_) {
        keys.push_back(key);
    }
    for (const auto& key : keys) {
        if (engineFor(key) != nullptr && !stateFor(key).compared) {
            compare(key);
        }
    }
    for (auto entry = known_.begin(); entry != known_.end();) {
        if (present.contains(entry->first)) {
            ++entry;
            continue;
        }
        settle(entry->second, false);
        entry = known_.erase(entry);
    }
}

void EngineListSync::closed(const core::StableId& list) {
    // A placeholder nothing was put into was never sent.
    if (auto known = known_.extract(list.to_string()); !known.empty()) {
        settle(known.mapped(), false);
        remove(known.key(), known.mapped().engine);
    }
}

void EngineListSync::sendNow(const persistence::ListDocument& document,
                             std::function<void(bool)> then) {
    const auto id = document.id.to_string();
    take(document, true);
    auto& known = known_[id];
    known.waiting.push_back(std::move(then));
    // Not compared yet -- the window has only just connected: compared now,
    // and this goes as soon as that is done.
    if (engineFor(known.engine) != nullptr && !stateFor(known.engine).compared) {
        compare(known.engine);
    }
    sync(id);
}

void EngineListSync::sync(const std::string& id) {
    const auto found = known_.find(id);
    if (found == known_.end()) {
        return;
    }
    auto& known = found->second;
    if (engineFor(known.engine) == nullptr) {
        settle(known, false);
        return;
    }
    // Compared with the engine before anything is sent to it: this window's
    // copy may be older than what changed while it was closed. The
    // comparison's end asks for a save, which comes back here.
    if (!stateFor(known.engine).compared) {
        return;
    }
    // An edit between two saves has no snapshot yet.
    if (known.pending) {
        return;
    }
    // Saved here after it changed there: the window settles which stands,
    // asked once.
    if (known.conflict) {
        if (!known.asked) {
            known.asked = true;
            emit conflicted(QString::fromStdString(id));
        }
        settle(known, false);
        return;
    }
    if (known.in_flight || known.fetching) {
        return;
    }
    if (inStep(known)) {
        known.items.reset();
        if (known.dirty) {
            known.dirty = false;
            emit synchronized(QString::fromStdString(id));
        }
        settle(known, true);
        return;
    }
    // Not known to the engine either way -- a failed write, an answer lost
    // with its connection: what it holds is read first.
    if (!known.acked && !known.missing) {
        fetch(id, known.engine, Fetch::rewrite);
        return;
    }
    if (!known.items || !known.local) {
        auto list_id = core::StableId::parse(id);
        auto items = list_id ? items_of_(*list_id) : std::nullopt;
        if (!items) {
            settle(known, false);
            return;
        }
        known.local = prints_of(*items);
        known.items = std::move(*items);
        if (inStep(known)) {
            sync(id);
            return;
        }
    }
    write(id, known);
}

namespace {

// A general edit split across requests needs the exact intermediate state.
// Whole edits and appends already have the fingerprints they need.
bool apply_prefix(std::vector<ListEntryPrint>& entries,
                  const std::vector<persistence::PlannedListEdit>& plan,
                  const std::vector<EngineListItem>& items, EditCursor sent) {
    std::vector<ListEdit> edits;
    for (std::size_t i = 0; i < sent.operation + (sent.offset > 0 ? 1U : 0U); ++i) {
        const auto& op = plan[i];
        ListEdit edit{.kind = op.kind, .entries = {}, .items = {}, .after = op.after};
        const auto count = i == sent.operation ? sent.offset : op.entries.size() + op.rows.size();
        if (!op.entries.empty()) {
            edit.entries.assign(op.entries.begin(),
                                op.entries.begin() + static_cast<std::ptrdiff_t>(count));
        } else {
            for (std::size_t row = 0; row < count; ++row) {
                edit.items.push_back(items[op.rows[row]]);
            }
        }
        edits.push_back(std::move(edit));
    }
    return persistence::apply_list_edits(
               entries, edits, [](const ListEntryPrint& entry) { return entry.entry; },
               [](const EngineListItem& item) {
                   return ListEntryPrint{.entry = item.entry_id,
                                         .print = EngineListSync::fingerprint(item)};
               })
        .has_value();
}

} // namespace

void EngineListSync::write(const std::string& id, Known& known) {
    const auto& wanted = *known.local;
    const auto render = [&known](std::size_t index) {
        return engine::list_item_json((*known.items)[index], engine::ListItemForm::edit);
    };
    const bool create = !known.acked;
    Acked sent{.revision = create ? 0 : known.acked->revision,
               .name = known.name,
               .snapshot = known.local};
    Json params{{"id", id}, {"revision", sent.revision}};
    if (create || known.acked->name != known.name) {
        params["name"] = protocol::displayable_text(known.name);
    }

    // A long list starts with list.save and continues one batch at a time
    // after its acknowledged tail. Never plan the entire remaining suffix.
    if (create || (known.acked->count < wanted.size() && known.acked->isPrefixOf(known.local))) {
        const auto first = create ? 0U : known.acked->count;
        auto batch = list_batch(first, wanted.size(), render);
        sent.count = first + batch.size();
        if (create) {
            params["kind"] = "working";
            params["items"] = std::move(batch);
        } else {
            auto& insert = params["edits"][0];
            insert["after"] = first ? Json(wanted[first - 1].entry.to_string()) : Json(nullptr);
            insert["insert"] = std::move(batch);
        }
    } else {
        const auto held = known.acked->entries();
        const auto plan = persistence::plan_list_edits(held, wanted);
        EditCursor cursor;
        params["edits"] = cursor.take(plan, wanted, render);
        if (cursor.operation < plan.size()) {
            auto intermediate =
                std::make_shared<std::vector<ListEntryPrint>>(held.begin(), held.end());
            if (!apply_prefix(*intermediate, plan, *known.items, cursor)) {
                settle(known, false);
                return;
            }
            sent.count = intermediate->size();
            sent.snapshot = std::move(intermediate);
        }
    }
    known.in_flight = true;
    ++in_flight_;
    const QPointer self{this};
    engineFor(known.engine)
        ->request(
            create ? QStringLiteral("list.save") : QStringLiteral("list.edit"), std::move(params),
            [self, id, sent = std::move(sent)](core::Result<Json> answer) mutable {
                if (self) {
                    self->written(id, answer, std::move(sent));
                }
            },
            true);
}

void EngineListSync::written(const std::string& id, const core::Result<Json>& answer, Acked sent) {
    --in_flight_;
    const auto found = known_.find(id);
    if (found == known_.end()) {
        return;
    }
    auto& known = found->second;
    known.in_flight = false;
    if (answer) {
        // The tab may have changed again while this request was in flight.
        sent.revision = answer->value("revision", std::uint64_t{0});
        known.base = sent.revision;
        known.acked = std::move(sent);
        emit wantsSave();
        known.missing = false;
        known.overwrite = false;
        if (known.notified > known.acked->revision) {
            fetch(id, known.engine, Fetch::elsewhere);
            return;
        }
        // Whatever is left -- the rest of a long list, or what changed while
        // this was on its way -- goes next.
        sync(id);
        return;
    }
    switch (answer.error().code) {
    case core::ErrorCode::conflict:
        if (known.overwrite) {
            known.acked.reset();
            known.missing = false;
            sync(id);
            return;
        }
        // Changed there too, perhaps to the same: a sent file leaves the
        // engine's list and this window's at once. Read, then compared.
        fetch(id, known.engine, Fetch::elsewhere);
        return;
    case core::ErrorCode::not_found:
        // The list, or an entry the edit named, is not what this window
        // thought: what the engine holds is read again.
        known.acked.reset();
        known.missing = false;
        sync(id);
        return;
    default:
        break;
    }
    // Tried again at the next save. Whether the engine took it is not known
    // -- an answer lost with its connection -- so a write against the old
    // revision then finds out.
    settle(known, false);
}

void EngineListSync::reconnected(const EnginePlayback* engine) {
    const auto key = keyOf(engine);
    if (key.isNull()) {
        return;
    }
    auto& state = stateFor(key);
    const QPointer<EnginePlayback> playback = state.playback;
    state = Engine{};
    state.playback = playback;
    flushRemovals(key);
    // What each list was acknowledged at is kept: comparing revisions says
    // whether anything changed while away, and nothing is sent for it.
    emit wantsSave();
}

void EngineListSync::compare(const EngineKey& key) {
    auto& state = stateFor(key);
    auto* engine = engineFor(key);
    if (state.comparing || engine == nullptr) {
        return;
    }
    state.comparing = true;
    ++in_flight_;
    const QPointer self{this};
    engine->request(
        QStringLiteral("list.all"), Json::object(), [self, key](core::Result<Json> answer) {
            if (!self) {
                return;
            }
            --self->in_flight_;
            std::unordered_map<std::string, std::uint64_t> listed;
            if (answer) {
                for (const auto& list : answer->value("lists", Json::array())) {
                    listed.emplace(id_text(list), list.value("revision", std::uint64_t{0}));
                }
            }
            // At the revision acknowledged: in step, nothing to
            // read. Another: read and compared. Not there: made.
            std::vector<std::string> wanted;
            std::vector<std::string> removed;
            for (auto& [id, known] : self->known_) {
                if (known.engine != key) {
                    continue;
                }
                const auto there = listed.find(id);
                if (there == listed.end()) {
                    if (answer && (known.acked || known.base)) {
                        removed.push_back(id);
                    } else if (answer) {
                        known.acked.reset();
                        known.missing = true;
                    }
                    continue;
                }
                if (!known.acked || known.acked->revision != there->second) {
                    wanted.push_back(id);
                }
            }
            for (const auto& id : removed) {
                self->listChanged(self->engineFor(key), QString::fromStdString(id), 0, true);
            }
            for (const auto& id : wanted) {
                self->fetch(id, key, Fetch::compare);
            }
            self->compared(key);
        });
}

void EngineListSync::compared(const EngineKey& key) {
    auto& state = stateFor(key);
    if (state.outstanding > 0 || state.compared) {
        return;
    }
    state.comparing = false;
    state.compared = true;
    // What waits to play goes now, not at the next save.
    std::vector<std::string> waiting;
    for (const auto& [id, known] : known_) {
        if (known.engine == key && !known.waiting.empty()) {
            waiting.push_back(id);
        }
    }
    for (const auto& id : waiting) {
        sync(id);
    }
    emit wantsSave();
}

void EngineListSync::fetch(const std::string& id, const EngineKey& key, const Fetch why) {
    auto* engine = engineFor(key);
    const auto found = known_.find(id);
    if (engine == nullptr || found == known_.end()) {
        return;
    }
    found->second.fetching = true;
    ++in_flight_;
    if (why == Fetch::compare) {
        ++stateFor(key).outstanding;
    }
    const QPointer self{this};
    engine->request(
        QStringLiteral("list.get"), Json{{"id", id}},
        [self, id, key, why](core::Result<Json> answer) {
            if (!self) {
                return;
            }
            --self->in_flight_;
            const auto finish = [&self, &key, why] {
                if (why == Fetch::compare) {
                    --self->stateFor(key).outstanding;
                    self->compared(key);
                }
            };
            const auto held = self->known_.find(id);
            if (held == self->known_.end()) {
                finish();
                return;
            }
            auto& known = held->second;
            known.fetching = false;
            if (!answer) {
                if (answer.error().code == core::ErrorCode::not_found) {
                    if (known.acked || known.base) {
                        self->listChanged(self->engineFor(key), QString::fromStdString(id), 0,
                                          true);
                        finish();
                        return;
                    }
                    // Only an unpublished list can be created here.
                    known.acked.reset();
                    known.missing = true;
                    if (why != Fetch::compare) {
                        self->sync(id);
                    }
                } else {
                    self->settle(known, false);
                }
                finish();
                return;
            }
            const auto parsed = core::StableId::parse(id);
            if (!parsed || id_text(*answer) != id) {
                self->settle(known, false);
                finish();
                return;
            }
            auto items = items_of_answer(*answer);
            auto entries = prints_of(items);
            const auto revision = answer->value("revision", std::uint64_t{0});
            const auto name = answer->value("name", std::string{});
            const bool local = known.dirty || known.pending || (known.acked && !inStep(known));
            // An edit not saved yet counts: compared is what is shown now.
            if (local) {
                if (auto shown = self->items_of_(*parsed)) {
                    known.local = prints_of(*shown);
                    known.items = std::move(*shown);
                }
            }
            const bool same = known.local && *known.local == *entries && known.name == name;
            const bool changed = revision != (known.acked ? known.acked->revision : known.base);
            known.missing = false;
            if (known.notified > revision) {
                // Changed again since. What both versions come from is still
                // what was acknowledged, not this one in between.
                self->fetch(id, key, why);
                finish();
                return;
            }
            const auto base = std::exchange(
                known.acked,
                Acked{.revision = revision, .name = name, .snapshot = std::move(entries)});
            if (same || known.overwrite || (local && !changed)) {
                if (same) {
                    known.base = revision;
                }
                self->sync(id);
            } else {
                // A question already asked stays one until it is answered.
                std::optional<MergedList> merged;
                if (!local) {
                    merged = MergedList{.list = {.name = name, .items = std::move(items)}};
                } else if (known.items && !known.conflict) {
                    merged = merge_lists(base ? &base->name : nullptr,
                                         base ? base->entries() : std::span<const ListEntryPrint>{},
                                         {.name = known.name, .items = std::move(*known.items)},
                                         {.name = name, .items = std::move(items)});
                }
                // Read from the tab again when there is something to send.
                known.items.reset();
                if (merged) {
                    known.base = revision;
                    known.local = prints_of(merged->list.items);
                    known.name = merged->list.name;
                    known.dirty = merged->edited;
                    known.conflict = false;
                    known.asked = false;
                    auto document = document_of(*parsed, std::move(merged->list.name), key,
                                                std::move(merged->list.items));
                    document.dirty = merged->edited;
                    emit self->adopted(document);
                } else {
                    known.conflict = true;
                }
                self->sync(id);
            }
            finish();
        });
}

void EngineListSync::listChanged(const EnginePlayback* engine, const QString& id,
                                 const quint64 revision, const bool deleted) {
    const auto key = keyOf(engine);
    const auto found = known_.find(id.toStdString());
    if (key.isNull() || found == known_.end() || found->second.engine != key) {
        return;
    }
    auto& known = found->second;
    // Deleted elsewhere: that stands, even over a write of this window's on
    // its way -- which, landing after the delete, would make the list again.
    // So it is deleted again, after that write on the same connection.
    if (deleted) {
        const bool writing = known.in_flight;
        settle(known, false);
        known_.erase(found);
        if (writing) {
            remove(id.toStdString(), key);
        }
        emit removedElsewhere(id);
        return;
    }
    // This window's own write: its answer brings the revision.
    known.notified = std::max<quint64>(known.notified, revision);
    if (known.in_flight || known.fetching) {
        return;
    }
    if (known.acked && revision <= known.acked->revision) {
        return;
    }
    fetch(id.toStdString(), key, Fetch::elsewhere);
}

void EngineListSync::keepMine(const QString& id) {
    const auto found = known_.find(id.toStdString());
    if (found == known_.end()) {
        return;
    }
    found->second.conflict = false;
    found->second.asked = false;
    // Written over whatever changed there: worked out against what the
    // engine has now.
    found->second.overwrite = true;
    found->second.acked.reset();
    found->second.missing = false;
    emit wantsSave();
}

void EngineListSync::takeTheirs(const QString& id) {
    const auto found = known_.find(id.toStdString());
    if (found == known_.end()) {
        return;
    }
    found->second.conflict = false;
    found->second.asked = false;
    found->second.dirty = false;
    found->second.local.reset();
    found->second.pending = false;
    found->second.acked.reset();
    fetch(id.toStdString(), found->second.engine, Fetch::elsewhere);
}

void EngineListSync::remove(const std::string& id, const EngineKey& key) {
    // Kept until the engine has answered, across restarts: one that is away
    // is told when it is back, or the list stays on it for good.
    removals_.emplace(key, id);
    storeRemovals();
    flushRemovals(key);
}

void EngineListSync::flushRemovals(const EngineKey& key) {
    auto* engine = engineFor(key);
    if (engine == nullptr || !engine->active()) {
        return;
    }
    for (const auto& pending : removals_) {
        if (pending.first != key || removing_.contains(pending)) {
            continue;
        }
        removing_.insert(pending);
        ++in_flight_;
        const QPointer self{this};
        engine->request(QStringLiteral("list.delete"), Json{{"id", pending.second}},
                        [self, pending](const core::Result<Json>& answer) {
                            if (!self) {
                                return;
                            }
                            --self->in_flight_;
                            self->removing_.erase(pending);
                            // Gone: done. Anything else is tried again on
                            // reconnecting.
                            if (answer || answer.error().code == core::ErrorCode::not_found) {
                                self->removals_.erase(pending);
                                self->storeRemovals();
                            }
                        });
    }
}

void EngineListSync::storeRemovals() const {
    QStringList stored;
    for (const auto& [key, id] : removals_) {
        stored.push_back(key.text() + QLatin1Char('\t') + QString::fromStdString(id));
    }
    QSettings settings;
    if (stored.isEmpty()) {
        settings.remove(QLatin1String(removals_key));
    } else {
        settings.setValue(QLatin1String(removals_key), stored);
    }
}

} // namespace trackknife::bench
