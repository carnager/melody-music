// SPDX-License-Identifier: GPL-3.0-only

#include "bench/engine_list_sync.hpp"

#include "bench/engine_playback.hpp"
#include "bench/list_requests.hpp"
#include "trackknife/engine/list_methods.hpp"
#include "trackknife/protocol/message.hpp"

#include <QSettings>

#include <format>
#include <functional>
#include <unordered_set>
#include <utility>

namespace trackknife::bench {
namespace {

using persistence::EngineListItem;
using persistence::ListEdit;
using persistence::ListEntryPrint;
using protocol::Json;

[[nodiscard]] std::vector<ListEntryPrint> prints_of(const std::vector<EngineListItem>& items) {
    std::vector<ListEntryPrint> prints;
    prints.reserve(items.size());
    for (const auto& item : items) {
        prints.push_back({.entry = item.entry_id, .print = EngineListSync::fingerprint(item)});
    }
    return prints;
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
    const auto selection = item.source_selection.value_or(persistence::ListItemSourceSelection{});
    const auto gain = item.replay_gain.value_or(persistence::ListItemReplayGain{});
    return entry_fingerprint(
        item.raw_path, item.logical_reference,
        item.segment ? std::optional{item.segment->start_sample} : std::nullopt,
        item.segment ? item.segment->end_sample : std::nullopt, selection.audio_stream_index,
        selection.subsong_index,
        item.duration_ms && *item.duration_ms >= 0 ? item.duration_ms : std::nullopt, item.title,
        item.artist, item.album, item.album_artist, item.date, gain.track_gain_db, gain.track_peak,
        gain.album_gain_db, gain.album_peak);
}

namespace {
persistence::ListDocument document_of(const core::StableId& id, const Json& answer,
                                      const EngineKey& engine, std::vector<EngineListItem> items) {
    persistence::ListDocument document{.id = id,
                                       .kind = answer.value("kind", std::string{}) == "saved"
                                                   ? persistence::ListKind::saved
                                                   : persistence::ListKind::scratch,
                                       .name = answer.value("name", std::string{}),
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

EngineListSync::EngineListSync(QObject* parent) : QObject(parent) {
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
    if (answer.value("kind", std::string{}) != "saved") {
        return document_of(*parsed, answer, engine, std::move(items));
    }
    auto& known = known_[id];
    known.engine = engine;
    known.dirty = false;
    known.name = answer.value("name", std::string{});
    auto prints = prints_of(items);
    known.local = prints;
    known.acked = Acked{.revision = answer.value("revision", std::uint64_t{0}),
                        .name = known.name,
                        .entries = std::move(prints)};
    known.missing = false;
    // Open again: not to be deleted after all.
    if (removals_.erase({engine, id}) > 0) {
        storeRemovals();
    }
    return document_of(*parsed, answer, engine, std::move(items));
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

void EngineListSync::take(const persistence::ListDocument& document, const bool changed,
                          const ItemsOf& items_of) {
    auto& known = known_[document.id.to_string()];
    known.engine = EngineKey::of(document);
    known.dirty = document.dirty;
    known.name = document.name;
    // Unchanged since the last save, a list keeps the entries read then; one
    // this window has not read yet is read once.
    if (changed || !known.local) {
        if (auto items = items_of(document.id)) {
            known.local = prints_of(*items);
            known.items = std::make_shared<const std::vector<EngineListItem>>(std::move(*items));
        }
    }
}

bool EngineListSync::inStep(const Known& known) {
    return known.acked && known.local && !known.overwrite && known.acked->name == known.name &&
           known.acked->entries == *known.local;
}

void EngineListSync::settle(Known& known, const bool ready) {
    auto waiting = std::exchange(known.waiting, {});
    for (auto& then : waiting) {
        then(ready);
    }
}

void EngineListSync::update(const std::vector<persistence::ListDocumentWrite>& documents,
                            const ItemsOf& items_of) {
    items_of_ = items_of;
    std::unordered_set<std::string> present;
    for (const auto& write : documents) {
        if (write.document.kind == persistence::ListKind::saved) {
            present.insert(write.document.id.to_string());
            take(write.document, write.items, items_of);
        }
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
    // Gone from the window: a saved list stays on its engine, which is what
    // saving it was for; a tab was never there.
    for (auto entry = known_.begin(); entry != known_.end();) {
        if (present.contains(entry->first)) {
            ++entry;
            continue;
        }
        settle(entry->second, false);
        entry = known_.erase(entry);
    }
}

void EngineListSync::sendNow(const persistence::ListDocument& document, const ItemsOf& items_of,
                             std::function<void(bool)> then) {
    if (document.kind != persistence::ListKind::saved) {
        then(false);
        return;
    }
    items_of_ = items_of;
    const auto id = document.id.to_string();
    take(document, true, items_of);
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
    // A saved list's unsaved edits stay in this window until Save.
    if (known.dirty) {
        settle(known, false);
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
        auto items = list_id && items_of_ ? items_of_(*list_id) : std::nullopt;
        if (!items) {
            settle(known, false);
            return;
        }
        known.local = prints_of(*items);
        known.items = std::make_shared<const std::vector<EngineListItem>>(std::move(*items));
        if (inStep(known)) {
            known.items.reset();
            settle(known, true);
            return;
        }
    }
    // Held, not borrowed: a save while this is on its way replaces them.
    const auto items = known.items;
    if (!known.acked) {
        create(id, known, *items);
    } else {
        edit(id, known, *items);
    }
}

void EngineListSync::create(const std::string& id, Known& known,
                            const std::vector<EngineListItem>& items) {
    // Made with as many items as one batch holds; the rest follow as inserts.
    auto batch = Json::array();
    std::size_t bytes = 0;
    for (const auto& item : items) {
        auto rendered = engine::list_item_json(item, engine::ListItemForm::edit);
        const auto size = rendered.dump().size() + 1U;
        if (!batch.empty() && bytes + size > batch_bytes) {
            break;
        }
        bytes += size;
        batch.push_back(std::move(rendered));
    }
    std::vector<ListEntryPrint> sent(
        known.local->begin(), known.local->begin() + static_cast<std::ptrdiff_t>(batch.size()));
    Json params{{"id", id},
                {"name", protocol::displayable_text(known.name)},
                {"kind", "saved"},
                {"items", std::move(batch)},
                {"revision", 0}};
    known.in_flight = true;
    ++in_flight_;
    const QPointer self{this};
    engineFor(known.engine)
        ->request(
            QStringLiteral("list.save"), std::move(params),
            [self, id, sent = std::move(sent), name = known.name](core::Result<Json> answer) {
                if (!self) {
                    return;
                }
                // As it was sent: a save while this was on its way
                // changed the window's, not what the engine has.
                self->written(id, answer, [&sent, &name](Known& list, const Json& summary) {
                    list.acked = Acked{.revision = summary.value("revision", std::uint64_t{0}),
                                       .name = name,
                                       .entries = sent};
                    list.missing = false;
                });
            },
            true);
}

void EngineListSync::edit(const std::string& id, Known& known,
                          const std::vector<EngineListItem>& items) {
    // What the engine holds leading what is shown -- a long list being made,
    // batch after batch -- needs no working out: the rest goes after it.
    const auto& held = known.acked->entries;
    const auto& wanted = *known.local;
    std::vector<persistence::PlannedListEdit> plan;
    if (held.size() < wanted.size() && std::ranges::starts_with(wanted, held)) {
        persistence::PlannedListEdit rest{.kind = ListEdit::Kind::insert,
                                          .entries = {},
                                          .rows = {},
                                          .after = held.empty() ? std::nullopt
                                                                : std::optional{held.back().entry}};
        rest.rows.reserve(wanted.size() - held.size());
        for (auto row = held.size(); row < wanted.size(); ++row) {
            rest.rows.push_back(row);
        }
        plan.push_back(std::move(rest));
    } else {
        plan = persistence::plan_list_edits(held, wanted);
    }
    // As much of the plan as one batch holds, in order. What is left is
    // worked out again once this is answered, from what the engine then has.
    auto edits = Json::array();
    std::vector<ListEdit> sent;
    std::size_t bytes = 0;
    bool full = false;
    for (const auto& planned : plan) {
        ListEdit piece{.kind = planned.kind, .entries = {}, .items = {}, .after = planned.after};
        auto listed = Json::array();
        const auto fits = [&](const std::size_t size) {
            if ((!sent.empty() || !listed.empty()) && bytes + size > batch_bytes) {
                full = true;
                return false;
            }
            bytes += size;
            return true;
        };
        for (const auto& entry : planned.entries) {
            auto text = entry.to_string();
            if (!fits(text.size() + 3U)) {
                break;
            }
            listed.push_back(std::move(text));
            piece.entries.push_back(entry);
        }
        for (const auto row : planned.rows) {
            auto rendered = engine::list_item_json(items[row], engine::ListItemForm::edit);
            if (!fits(rendered.dump().size() + 1U)) {
                break;
            }
            listed.push_back(std::move(rendered));
            piece.items.push_back(items[row]);
        }
        if (!listed.empty()) {
            Json op;
            switch (planned.kind) {
            case ListEdit::Kind::remove:
                op = Json{{"remove", std::move(listed)}};
                break;
            case ListEdit::Kind::insert:
                op = Json{{"insert", std::move(listed)}};
                break;
            case ListEdit::Kind::move:
                op = Json{{"move", std::move(listed)}};
                break;
            case ListEdit::Kind::update:
                op = Json{{"update", std::move(listed)}};
                break;
            }
            if (planned.kind == ListEdit::Kind::insert || planned.kind == ListEdit::Kind::move) {
                op["after"] = planned.after ? Json(planned.after->to_string()) : Json(nullptr);
            }
            edits.push_back(std::move(op));
            sent.push_back(std::move(piece));
        }
        if (full) {
            break;
        }
    }
    Json params{{"id", id}, {"revision", known.acked->revision}, {"edits", std::move(edits)}};
    if (known.acked->name != known.name) {
        params["name"] = protocol::displayable_text(known.name);
    }
    known.in_flight = true;
    ++in_flight_;
    const QPointer self{this};
    engineFor(known.engine)
        ->request(
            QStringLiteral("list.edit"), std::move(params),
            [self, id, sent = std::move(sent), name = known.name](core::Result<Json> answer) {
                if (!self) {
                    return;
                }
                self->written(id, answer, [&sent, &name](Known& list, const Json& summary) {
                    if (!list.acked) {
                        return;
                    }
                    auto applied = persistence::apply_list_edits(
                        list.acked->entries, sent,
                        [](const ListEntryPrint& entry) { return entry.entry; },
                        [](const EngineListItem& item) {
                            return ListEntryPrint{.entry = item.entry_id,
                                                  .print = fingerprint(item)};
                        });
                    if (!applied) {
                        // The engine took what this window cannot
                        // follow: what it holds is read again.
                        list.acked.reset();
                        return;
                    }
                    // The name and kind as sent with it: a save on the
                    // way since is the next edit's.
                    list.acked->revision = summary.value("revision", std::uint64_t{0});
                    list.acked->name = name;
                });
            },
            true);
}

void EngineListSync::written(const std::string& id, const core::Result<Json>& answer,
                             const std::function<void(Known&, const Json&)>& applied) {
    --in_flight_;
    const auto found = known_.find(id);
    if (found == known_.end()) {
        return;
    }
    auto& known = found->second;
    known.in_flight = false;
    if (answer) {
        applied(known, *answer);
        known.overwrite = false;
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
        known.conflict = true;
        known.asked = true;
        emit conflicted(QString::fromStdString(id));
        settle(known, false);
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
            for (auto& [id, known] : self->known_) {
                if (known.engine != key) {
                    continue;
                }
                const auto there = listed.find(id);
                if (there == listed.end()) {
                    if (answer) {
                        known.acked.reset();
                        known.missing = true;
                    }
                    continue;
                }
                if (!known.acked || known.acked->revision != there->second) {
                    wanted.push_back(id);
                }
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
    engine->request(QStringLiteral("list.get"), Json{{"id", id}},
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
                                // Not there: made again, whole.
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
                        if (!parsed || id_text(*answer) != id ||
                            answer->value("kind", std::string{}) != "saved") {
                            self->settle(known, false);
                            finish();
                            return;
                        }
                        auto items = items_of_answer(*answer);
                        auto entries = prints_of(items);
                        const bool same = known.local == entries;
                        known.acked = Acked{.revision = answer->value("revision", std::uint64_t{0}),
                                            .name = answer->value("name", std::string{}),
                                            .entries = std::move(entries)};
                        known.missing = false;
                        if (why == Fetch::rewrite || same) {
                            // This window's version goes on from what the
                            // engine has.
                            if (why == Fetch::rewrite) {
                                self->sync(id);
                            }
                        } else if (known.dirty) {
                            // Changed there while edited here: settled when saved.
                            known.conflict = true;
                        } else {
                            known.local = known.acked->entries;
                            known.name = known.acked->name;
                            known.conflict = false;
                            known.asked = false;
                            emit self->adopted(
                                document_of(*parsed, *answer, key, std::move(items)));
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
