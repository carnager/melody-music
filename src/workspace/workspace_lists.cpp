// SPDX-License-Identifier: GPL-3.0-only

#include "bench/engine_list_sync.hpp"
#include "workspace/workspace.hpp"

#include "workspace/file_opening.hpp"

#include "bench/bench_main_window_helpers.hpp"
#include "trackknife/engine/track_description.hpp"
#include "trackknife/metadata/flac_mapping.hpp"
#include "uicommon/debug_log.hpp"
#include "uicommon/track_view_layout.hpp"
#include "workspace/list_view_definitions.hpp"
#include "workspace/preset_service.hpp"
#include "workspace/tab_store.hpp"
#include "workspace/workspace_view.hpp"

#include <QFile>
#include <QSettings>
#include <QThread>
#include <QThreadPool>

#include <algorithm>
#include <filesystem>
#include <iterator>
#include <ranges>
#include <span>
#include <unordered_set>
#include <utility>
#include <vector>

namespace trackknife::bench {

namespace {

// A big list in parts, on a pool as wide as the machine: each row's tags are
// rebuilt and its content identity hashed, and 66,841 rows took 2.8 s on one
// thread -- on the window's own, at every start.
std::vector<LocalTrackRow> rowsOfDocument(const persistence::ListDocument& document) {
    constexpr std::size_t part = 2'048U;
    const std::span<const persistence::ListItem> items{document.items};
    if (items.size() <= part) {
        return rowsOfItems(items);
    }
    std::vector<std::vector<LocalTrackRow>> parts((items.size() + part - 1U) / part);
    {
        QThreadPool pool;
        pool.setMaxThreadCount(std::max(1, QThread::idealThreadCount()));
        for (std::size_t index = 0; index < parts.size(); ++index) {
            pool.start([&parts, items, index, part] {
                const auto first = index * part;
                parts[index] =
                    rowsOfItems(items.subspan(first, std::min(part, items.size() - first)));
            });
        }
        pool.waitForDone();
    }
    std::vector<LocalTrackRow> rows;
    rows.reserve(items.size());
    for (auto& rows_of_part : parts) {
        std::ranges::move(rows_of_part, std::back_inserter(rows));
    }
    return rows;
}

// `columns`, a view's, in the order `kept` has them and shown as it says; one
// it does not know stays as it is, at the end.
std::vector<ui::TrackViewColumnLayout>
arrangedColumns(const std::vector<ui::TrackViewColumnLayout>& columns,
                const std::vector<ui::TrackViewColumnLayout>& kept) {
    const auto artwork = QStringLiteral("artwork");
    std::vector<ui::TrackViewColumnLayout> arranged;
    arranged.reserve(columns.size());
    for (const auto& column : kept) {
        const auto found = std::ranges::find(columns, column.id, &ui::TrackViewColumnLayout::id);
        if (found != columns.end()) {
            arranged.push_back(*found);
            // The cover is shown by the view's artwork, never by its column.
            if (column.id != artwork) {
                arranged.back().visible = column.visible;
            }
        }
    }
    for (const auto& column : columns) {
        if (!std::ranges::contains(arranged, column.id, &ui::TrackViewColumnLayout::id)) {
            arranged.push_back(column);
        }
    }
    // The view may have lost the only ones shown.
    return std::ranges::any_of(
               arranged,
               [&artwork](const auto& column) { return column.visible && column.id != artwork; })
               ? arranged
               : columns;
}

} // namespace

// A stored list's rows, as a tab shows them: what was cached with each is
// taken for what the file says until it is read again.
std::vector<LocalTrackRow> rowsOfItems(const std::span<const persistence::ListItem> items) {
    std::vector<LocalTrackRow> rows;
    rows.reserve(items.size());
    for (const auto& item : items) {
        LocalTrackRow row;
        row.entry_id = item.entry_id;
        row.raw_path = item.source_reference;
        row.logical_reference = item.logical_reference;
        row.selection = item.source_selection.value_or(formats::AudioSourceSelection{});
        row.segment = item.segment;
        row.duration_ms = item.duration_ms;
        row.source_revision = item.source_revision;
        row.metadata.fields.reserve(item.fields.size());
        for (const auto& field : item.fields) {
            const auto canonical_name =
                field.name.empty()
                    ? metadata::resolve_text_property_identity(field.native_name).canonical_name
                    : field.name;
            if (!canonical_name.empty()) {
                row.metadata.fields.push_back(metadata::MetadataField{
                    .canonical_name = canonical_name,
                    .native_name = field.native_name.empty() ? field.name : field.native_name,
                    .values = {field.value},
                    .qualifier =
                        metadata::FieldQualifier{
                            .language = field.language,
                            .description = field.description,
                        },
                    .provenance = field.provenance,
                });
            }
        }
        remove_shadowed_probed_metadata(row.metadata);
        row.restoreSnapshotFields();
        row.probed = row.selection.stream_index.has_value() ||
                     row.selection.subsong_index.has_value() || row.segment.has_value() ||
                     row.duration_ms.has_value() || !item.fields.empty();
        rows.push_back(std::move(row));
    }
    return rows;
}

std::vector<Workspace::PreparedList>
Workspace::prepareLists(std::vector<persistence::ListDocument> documents) {
    std::vector<PreparedList> prepared;
    prepared.reserve(documents.size());
    for (auto& document : documents) {
        auto rows = rowsOfDocument(document);
        // The rows are the list now; the stored items would be a second copy.
        document.items = {};
        prepared.push_back({.document = std::move(document), .rows = std::move(rows)});
    }
    return prepared;
}

ListTab* Workspace::addScratchList(std::string name, const EngineKey& engine, const bool select,
                                   const QString& list_view) {
    return addList(
        PreparedList{.document = persistence::ListDocument{.id = core::StableId::random(),
                                                           .name = std::move(name),
                                                           .pinned = false,
                                                           .dirty = false,
                                                           .items = {},
                                                           .engine = engine.stored()},
                     .rows = {},
                     .list_view = list_view},
        select);
}

ListTab* Workspace::addList(persistence::ListDocument document, const bool select) {
    auto rows = rowsOfDocument(document);
    document.items = {};
    return addList(
        PreparedList{.document = std::move(document), .rows = std::move(rows), .list_view = {}},
        select);
}

ListTab* Workspace::addList(PreparedList prepared, const bool select) {
    auto* model = new LocalListModel(view_->modelParent());
    model->replaceRows(std::move(prepared.rows));
    model->setLinks(links_);
    auto tab = std::make_unique<ListTab>();
    // Without its items: nothing reads them once the rows are made, and on a
    // big list they were the window's second copy of every tag.
    tab->document = std::move(prepared.document);
    tab->document.items = {};
    tab->model = model;
    tab->view_layout.view = prepared.list_view;
    auto* raw_tab = tab.get();
    list_tabs_.push_back(std::move(tab));
    // Whenever it gains rows, which of their files are gone.
    const auto document_id = QString::fromStdString(raw_tab->document.id.to_string());
    connect(model, &QAbstractItemModel::rowsInserted, this,
            [this, document_id] { scheduleMissingCheck(document_id); });
    connect(model, &QAbstractItemModel::modelReset, this,
            [this, document_id] { scheduleMissingCheck(document_id); });
    scheduleMissingCheck(document_id);
    view_->listAdded(*raw_tab, select);
    enqueueUnprobedRows(*raw_tab);
    syncArtwork(*raw_tab);
    return raw_tab;
}

// Another client's version of a list open here. A row that is the
// same entry of the same file keeps what this window already knows of it --
// tags read, cover found -- and only what is new is read again.
void Workspace::adoptEngineList(const persistence::ListDocument& document) {
    auto* tab = tabForDocument(document.id);
    if (tab == nullptr) {
        return;
    }
    auto rows = rowsOfDocument(document);
    // Rows taken out, added or moved elsewhere are an edit of the tab too; a
    // file followed to its new place is not.
    if (!std::ranges::equal(rows, tab->model->rows(), {}, &LocalTrackRow::entry_id,
                            &LocalTrackRow::entry_id)) {
        tab->document.modified = true;
    }
    for (auto& row : rows) {
        const auto at = tab->model->rowOfEntry(row.entry_id, -1);
        if (at >= 0) {
            const auto& known = tab->model->rows()[static_cast<std::size_t>(at)];
            if (known.raw_path == row.raw_path && known.segment == row.segment &&
                known.selection == row.selection) {
                row = known;
            }
        }
    }
    tab->model->replaceRows(std::move(rows));
    tab->document.name = document.name;
    tab->document.dirty = document.dirty;
    if (transport_ && transport_->state().list == document_text(document.id)) {
        attachSharedList(transport_->state().list, false);
    }
    view_->refreshTabChrome(*tab);
    enqueueUnprobedRows(*tab);
    describeEngineRows(*tab);
    syncArtwork(*tab);
    schedulePersist();
}

void Workspace::describeEngineEntries(ListTab& tab, std::vector<core::StableId> entries) {
    const auto id = QString::fromStdString(tab.document.id.to_string());
    auto& pending = redescribe_[id];
    pending.insert(pending.end(), std::make_move_iterator(entries.begin()),
                   std::make_move_iterator(entries.end()));
    describeEngineRows(tab);
}

void Workspace::describeEngineRows(ListTab& tab) {
    const auto id = QString::fromStdString(tab.document.id.to_string());
    if (describing_.contains(id)) {
        describe_again_.insert(id);
        return;
    }
    // A row with a revision was read or described already; a CUE track's
    // title is its own.
    // And the rows whose files changed since.
    std::vector<core::StableId> entries;
    const auto pending = redescribe_.take(id);
    const std::unordered_set<core::StableId> again(pending.begin(), pending.end());
    for (const auto& row : tab.model->rows()) {
        if (!row.segment && (!row.source_revision || again.contains(row.entry_id))) {
            entries.push_back(row.entry_id);
        }
    }
    if (entries.empty() || playbackOf(EngineKey::of(tab.document)) == nullptr) {
        return;
    }
    describing_.insert(id);
    describeEngineRowsFrom(id, std::move(entries), 0U);
}

void Workspace::describeEngineRowsFrom(const QString& document_id,
                                       std::vector<core::StableId> entries,
                                       const std::size_t from) {
    constexpr std::size_t part = 2'000U;
    auto* tab = tabForDocument(document_id);
    auto* engine = tab != nullptr ? playbackOf(EngineKey::of(tab->document)) : nullptr;
    const auto done = [this, document_id] {
        describing_.remove(document_id);
        if (describe_again_.remove(document_id)) {
            if (auto* again = tabForDocument(document_id)) {
                describeEngineRows(*again);
            }
        }
    };
    if (engine == nullptr || from >= entries.size()) {
        done();
        return;
    }
    // By path -- a tab is no list of the engine's.
    auto asked = protocol::Json::array();
    std::vector<std::pair<core::StableId, std::string>> requested;
    const auto end = std::min(entries.size(), from + part);
    requested.reserve(end - from);
    for (auto index = from; index < end; ++index) {
        const auto row = tab->model->rowOfEntry(entries[index], -1);
        if (row >= 0) {
            const auto& path = tab->model->rows()[static_cast<std::size_t>(row)].raw_path;
            asked.push_back(protocol::encode_raw_path(path));
            requested.emplace_back(entries[index], path);
        }
    }
    engine->request(
        QStringLiteral("catalogue.describe"), protocol::Json{{"paths", std::move(asked)}},
        [this, document_id, entries = std::move(entries), end, done,
         requested = std::move(requested)](const core::Result<protocol::Json>& answer) mutable {
            auto* target = tabForDocument(document_id);
            if (target == nullptr || !answer || !answer->contains("items") ||
                !answer->at("items").is_array()) {
                done();
                return;
            }
            bool described = false;
            const auto& items = answer->at("items");
            // Replies are positional. The model resolves each identity again
            // and verifies that the file we asked about still occupies it.
            for (std::size_t index = 0; index < std::min(items.size(), requested.size()); ++index) {
                const auto& item = items[index];
                const auto library = item.find("library");
                if (library == item.end() || library->is_null()) {
                    continue;
                }
                auto& [entry, path] = requested[index];
                if (auto track = engine::described_track(*library, std::move(path))) {
                    if (target->model->describeRow(entry, cached_library_row(std::move(*track)))) {
                        described = true;
                    }
                }
            }
            if (described) {
                syncArtwork(*target);
            }
            describeEngineRowsFrom(document_id, std::move(entries), end);
        });
}

std::vector<std::pair<QString, QString>> Workspace::listTargets(const EngineKey& engine) const {
    std::vector<std::pair<QString, QString>> targets;
    for (auto* tab : view_->listsInOrder()) {
        if (EngineKey::of(tab->document) == engine) {
            targets.emplace_back(QString::fromStdString(tab->document.id.to_string()),
                                 displayText(tab->document.name));
        }
    }
    return targets;
}

ListTab* Workspace::tabOfPlaylist(const EngineKey& key, const QString& id) {
    const auto found = std::ranges::find_if(list_tabs_, [&](const auto& tab) {
        return document_text(tab->document.playlist) == id && EngineKey::of(tab->document) == key;
    });
    return found != list_tabs_.end() ? found->get() : nullptr;
}

void Workspace::openPlaylist(const EngineKey& key, const QString& id,
                             std::function<void(ListTab&)> then) {
    auto* open = tabOfPlaylist(key, id);
    if (open != nullptr) {
        // As the engine's lists were last told.
        const auto* engine = link(key);
        const bool behind =
            engine != nullptr && engine->lists &&
            std::ranges::any_of(*engine->lists, [&](const protocol::Json& list) {
                return list.value("id", std::string{}) == id.toStdString() &&
                       list.value("revision", quint64{0}) > open->document.playlist_revision;
            });
        if (!behind || open->document.modified) {
            view_->showList(*open);
            if (then) {
                then(*open);
            }
            return;
        }
    }
    auto* engine = playbackOf(key);
    if (engine == nullptr) {
        return;
    }
    const auto as = open != nullptr ? open->document.id : core::StableId::random();
    engine->request(
        QStringLiteral("list.open"),
        protocol::Json{{"id", id.toStdString()},
                       {"as", as.to_string()},
                       {"revision", open != nullptr ? list_sync_->revisionOf(as) : quint64{0}}},
        [this, key, id, as,
         then = std::move(then)](const core::Result<protocol::Json>& answer) mutable {
            if (!answer) {
                view_->showMessage(tr("Could not open the playlist: %1")
                                       .arg(QString::fromStdString(answer.error().message)),
                                   5'000);
                return;
            }
            // Opened twice before the first was answered.
            if (auto* other = tabOfPlaylist(key, id);
                other != nullptr && other->document.id != as) {
                if (auto* playback = playbackOf(key)) {
                    playback->request(QStringLiteral("list.delete"),
                                      protocol::Json{{"id", as.to_string()}},
                                      [](const core::Result<protocol::Json>&) {});
                }
                view_->showList(*other);
                if (then) {
                    then(*other);
                }
                return;
            }
            auto document = list_sync_->opened(*answer, key);
            if (!document) {
                return;
            }
            auto* tab = tabForDocument(as);
            if (tab != nullptr) {
                adoptEngineList(*document);
                view_->showList(*tab);
            } else {
                tab = addList(std::move(*document), true);
                describeEngineRows(*tab);
            }
            tab->document.playlist = core::StableId::parse(id.toStdString()).value();
            tab->document.playlist_revision = answer->value("playlist", protocol::Json::object())
                                                  .value("revision", std::uint64_t{0});
            tab->document.modified = false;
            // What continues the playlist continues its tab.
            if (auto* playback = playbackOf(key)) {
                if (const auto rule = playback->continuations().constFind(id);
                    rule != playback->continuations().constEnd()) {
                    playback->setContinuation(document_text(as), rule->rule_id);
                }
            }
            view_->refreshTabChrome(*tab);
            schedulePersist();
            if (then) {
                then(*tab);
            }
        });
}

void Workspace::playlistRenamed(const EngineKey& key, const QString& id, const QString& name,
                                const quint64 revision) {
    if (auto* tab = tabOfPlaylist(key, id)) {
        tab->document.name = utf8Bytes(name);
        // The rename is no news to a tab that knew the playlist until then.
        if (revision == tab->document.playlist_revision + 1U) {
            tab->document.playlist_revision = revision;
        }
        sendTab(*tab);
    }
}

void Workspace::playlistDeleted(const EngineKey& key, const QString& id) {
    if (auto* tab = tabOfPlaylist(key, id)) {
        tab->document.playlist = {};
        view_->refreshTabChrome(*tab);
        schedulePersist();
    }
}

persistence::ListDocument Workspace::headerOf(const ListTab& tab) {
    // Field by field: the tab's document can still hold the items it was
    // opened with, and copying those would be the cost being avoided.
    return persistence::ListDocument{.id = tab.document.id,
                                     .name = tab.document.name,
                                     .pinned = tab.document.pinned,
                                     .dirty = tab.document.dirty,
                                     .items = {},
                                     .engine = tab.document.engine,
                                     .playlist = tab.document.playlist,
                                     .playlist_revision = tab.document.playlist_revision,
                                     .modified = tab.document.modified,
                                     .borrowed = tab.document.borrowed};
}

ListTab::Saved Workspace::savedStateOf(const ListTab& tab) {
    return ListTab::Saved{.revision = tab.model->contentRevision(),
                          .name = tab.document.name,
                          .pinned = tab.document.pinned,
                          .dirty = tab.document.dirty,
                          .engine = tab.document.engine};
}

persistence::ListDocument Workspace::documentOf(const ListTab& tab) const {
    auto document = headerOf(tab);
    document.items.reserve(tab.model->rows().size());
    for (const auto& row : tab.model->rows()) {
        persistence::ListItem item{
            // Carry the row's identity rather than letting ListItem mint a
            // fresh one, which would reassign every entry on every save.
            .entry_id = row.entry_id,
            .profile_id = std::nullopt,
            .source_reference = row.raw_path,
            .logical_reference = row.logical_reference,
            .segment = row.segment,
            .source_selection = persistence::explicit_selection(row.selection),
            .duration_ms = row.duration_ms,
            .source_revision = row.source_revision,
            .fields = {},
        };
        if (!row.metadata.fields.empty()) {
            // This remains a presentation cache, but retaining layers is
            // necessary so a verified embedded refresh cannot erase CUE,
            // chapter, or sidecar projections for the same physical file.
            for (const auto& field : row.metadata.fields) {
                if (field.canonical_name.empty()) {
                    continue;
                }
                for (const auto& value : field.values) {
                    item.fields.push_back({
                        .name = field.canonical_name,
                        .value = value,
                        .native_name = field.native_name,
                        .provenance = field.provenance,
                        .language = field.qualifier.language,
                        .description = field.qualifier.description,
                    });
                }
            }
        } else {
            if (!row.title.empty()) {
                item.fields.push_back({.name = "title", .value = row.title});
            }
            if (!row.artist.empty()) {
                item.fields.push_back({.name = "artist", .value = row.artist});
            }
            if (!row.album.empty()) {
                item.fields.push_back({.name = "album", .value = row.album});
            }
            if (!row.album_artist.empty()) {
                item.fields.push_back({.name = "albumartist", .value = row.album_artist});
            }
            if (!row.date.empty()) {
                item.fields.push_back({.name = "date", .value = row.date});
            }
            if (!row.track_number.empty()) {
                item.fields.push_back({.name = "track", .value = row.track_number});
            }
        }
        document.items.push_back(std::move(item));
    }
    return document;
}

std::vector<persistence::ListDocumentWrite> Workspace::collectWrites() {
    std::vector<persistence::ListDocumentWrite> writes;
    const auto shown = view_->listsInOrder();
    writes.reserve(shown.size());
    for (auto* tab : shown) {
        // Queue views are rebuilt from the player, never restored as ordinary playlists.
        if (tab->queue_view) {
            continue;
        }
        // Unchanged since it was last saved: its header only. A save costs
        // what changed, not the size of every list.
        if (tab->saved && *tab->saved == savedStateOf(*tab)) {
            writes.push_back({.document = headerOf(*tab), .items = false});
        } else {
            writes.push_back({.document = documentOf(*tab), .items = true});
        }
    }
    return writes;
}

std::vector<persistence::TrackViewPreset> Workspace::collectTrackViewLayouts() {
    std::vector<persistence::TrackViewPreset> layouts;
    layouts.reserve(list_tabs_.size());
    for (const auto& tab : list_tabs_) {
        if (tab->queue_view) {
            continue;
        }
        const auto id = QString::fromStdString(tab->document.id.to_string());
        const auto bytes = tab->view_layout_persistence_protected
                               ? tab->preserved_view_layout
                               : ui::serializeTrackViewLayout(view_->captureTrackViewLayout(*tab));
        layouts.push_back(persistence::TrackViewPreset{
            .binding = utf8Bytes(QStringLiteral("local:%1").arg(id)),
            .header_state = std::string{bytes.constData(), static_cast<std::size_t>(bytes.size())},
        });
    }
    return layouts;
}

void Workspace::persistNow(const bool wait) {
    if (tab_store_ == nullptr || !lists_restored_) {
        return;
    }
    auto writes = collectWrites();
    // What each list is as it is written, recorded as saved once the write
    // succeeds -- a failed save leaves it to be written again.
    std::vector<std::pair<core::StableId, ListTab::Saved>> written;
    written.reserve(writes.size());
    for (const auto& write : writes) {
        if (const auto* tab = tabForDocument(write.document.id); tab != nullptr) {
            written.emplace_back(write.document.id, savedStateOf(*tab));
        }
    }
    if (list_sync_ != nullptr) {
        list_sync_->update(writes);
    }
    const auto settle =
        [this](const std::vector<std::pair<core::StableId, ListTab::Saved>>& states) {
            for (const auto& [id, state] : states) {
                if (auto* tab = tabForDocument(id); tab != nullptr) {
                    tab->saved = state;
                }
            }
        };
    // The window keeps its tabs -- which, in what order, how shown
    // -- and a cache of the rows of each that changed; the lists are their
    // engines'.
    TabStore::State state;
    const auto layouts = collectTrackViewLayouts();
    const auto shown = view_->listsInOrder();
    state.tabs.reserve(shown.size());
    for (const auto* tab : shown) {
        if (tab->queue_view) {
            continue;
        }
        TabStore::Tab kept{.id = tab->document.id,
                           .engine = tab->document.engine,
                           .name = tab->document.name,
                           .pinned = tab->document.pinned,
                           .dirty = tab->document.dirty,
                           .layout = {},
                           .revision = list_sync_->revisionOf(tab->document.id),
                           .playlist = tab->document.playlist,
                           .playlist_revision = tab->document.playlist_revision,
                           .modified = tab->document.modified,
                           .borrowed = tab->document.borrowed};
        const auto binding = utf8Bytes(
            QStringLiteral("local:%1").arg(QString::fromStdString(tab->document.id.to_string())));
        for (const auto& layout : layouts) {
            if (layout.binding == binding) {
                kept.layout = QByteArray{layout.header_state.data(),
                                         static_cast<qsizetype>(layout.header_state.size())};
            }
        }
        state.tabs.push_back(std::move(kept));
    }
    if (const auto* current = view_->currentList(); current != nullptr && !current->queue_view) {
        state.active = current->document.id;
    }
    for (auto& write : writes) {
        if (write.items) {
            tab_store_->writeRows(std::move(write.document));
        }
    }
    TabStore::saveState(state);
    if (wait) {
        tab_store_->flush();
        std::vector<core::StableId> open;
        open.reserve(state.tabs.size());
        for (const auto& tab : state.tabs) {
            open.push_back(tab.id);
        }
        tab_store_->dropAllBut(open);
    }
    settle(written);
}

void Workspace::restoreLists(std::vector<PreparedList> documents) {
    lists_restored_ = true;
    qCDebug(tkDebug) << "restoring" << static_cast<int>(documents.size()) << "list documents";
    for (auto& prepared : documents) {
        const auto& document = prepared.document;
        qCDebug(tkDebug) << "  list" << displayText(document.name) << "items"
                         << static_cast<int>(prepared.rows.size());
        // As stored: saving it again writes its header, not its items.
        if (auto* tab = addList(std::move(prepared), false); tab != nullptr) {
            tab->saved = savedStateOf(*tab);
        }
    }
    static_cast<void>(engineTab(localEngine()));
    auto* shown = restored_active_ ? tabForDocument(*restored_active_) : nullptr;
    view_->showList(shown != nullptr ? *shown : *list_tabs_.front());
    // Once saved, the restored lists are on their engines too --
    // which, the first time, is moving them there. And moves an engine missed
    // while this window was closed are handed to it.
    schedulePersist();
    flushEngineRelocations();
}

void Workspace::openLocalPaths(std::vector<std::string> raw_paths) {
    if (raw_paths.empty()) {
        return;
    }
    if (!lists_restored_) {
        pending_open_paths_.insert(pending_open_paths_.end(),
                                   std::make_move_iterator(raw_paths.begin()),
                                   std::make_move_iterator(raw_paths.end()));
        return;
    }
    // Files on this computer go into the list on screen -- one of another
    // engine's taking those it reaches, the rest going into a list of this
    // computer's (FileOpening::finish) -- else the first local one, else a new one.
    auto* tab = view_->currentList();
    if (tab == nullptr) {
        const auto local = std::ranges::find_if(list_tabs_, [](const auto& candidate) {
            return EngineKey::of(candidate->document).isLocal();
        });
        tab = local != list_tabs_.end()
                  ? local->get()
                  : addScratchList(untitled_list_name, EngineKey::local(), true);
        view_->showList(*tab);
    }
    opening_->open(std::move(raw_paths), QString::fromStdString(tab->document.id.to_string()), -1);
}

bool Workspace::openLocalPathsInList(const QString& name, std::vector<std::string> raw_paths) {
    if (!lists_restored_) {
        return false;
    }
    if (raw_paths.empty()) {
        return true;
    }
    const auto wanted = name.trimmed().toStdString();
    const auto found = std::ranges::find_if(list_tabs_, [&wanted](const auto& candidate) {
        return !candidate->queue_view && EngineKey::of(candidate->document).isLocal() &&
               candidate->document.name == wanted;
    });
    auto* tab =
        found != list_tabs_.end() ? found->get() : addScratchList(wanted, EngineKey::local(), true);
    view_->showList(*tab);
    opening_->open(std::move(raw_paths), QString::fromStdString(tab->document.id.to_string()), -1);
    return true;
}

bool Workspace::transferRows(ListTab* source_tab, LocalListModel* source_model,
                             const EngineKey& from, const bool dynamic, std::vector<int> rows,
                             const QString& target_id, const bool move, const int insertion_row) {
    auto* target = tabForDocument(target_id);
    if (target == nullptr) {
        return false;
    }
    if (!source_model || source_tab == target || (!source_tab && !dynamic) || (dynamic && move)) {
        return false;
    }
    const auto into = EngineKey::of(target->document);
    const bool crossing = from != into;
    std::vector<LocalTrackRow> transferred;
    std::vector<int> source_rows;
    transferred.reserve(static_cast<std::size_t>(rows.size()));
    source_rows.reserve(static_cast<std::size_t>(rows.size()));
    for (const auto row_index : rows) {
        if (row_index < 0 || row_index >= static_cast<int>(source_model->rows().size())) {
            continue;
        }
        transferred.push_back(source_model->rows()[static_cast<std::size_t>(row_index)]);
        source_rows.push_back(row_index);
    }
    // A list holds its engine's files only.
    if (crossing) {
        leftOutOfAnotherEngine(transferred.size(), from, into);
        return false;
    }
    if (transferred.empty()) {
        return false;
    }
    CrossTabMoveEdit coordinated;
    if (move) {
        coordinated.source_id = QString::fromStdString(source_tab->document.id.to_string());
        coordinated.target_id = target_id;
        coordinated.source_before = source_tab->model->rows();
        coordinated.target_before = target->model->rows();
    }
    target->model->appendRows(std::move(transferred), insertion_row, !move);
    enqueueUnprobedRows(*target);
    markTabDirty(*target);
    syncArtwork(*target);
    if (move) {
        source_tab->model->removeRowIndexes(std::move(source_rows), false);
        markTabDirty(*source_tab);
        coordinated.source_after = source_tab->model->rows();
        coordinated.target_after = target->model->rows();
        cross_tab_move_edit_ = std::move(coordinated);
    }
    view_->refreshListHistoryActions();
    return true;
}

bool Workspace::canReplayCrossTabMove(const bool undo) {
    if (!cross_tab_move_edit_ || cross_tab_move_edit_->applied != undo) {
        return false;
    }
    const auto* source = tabForDocument(cross_tab_move_edit_->source_id);
    const auto* target = tabForDocument(cross_tab_move_edit_->target_id);
    if (source == nullptr || target == nullptr) {
        return false;
    }
    const auto* current = view_->currentList();
    if (current != source && current != target) {
        return false;
    }
    return source->model->rows() ==
               (undo ? cross_tab_move_edit_->source_after : cross_tab_move_edit_->source_before) &&
           target->model->rows() ==
               (undo ? cross_tab_move_edit_->target_after : cross_tab_move_edit_->target_before);
}

bool Workspace::replayCrossTabMove(const bool undo) {
    if (!canReplayCrossTabMove(undo)) {
        return false;
    }
    auto* source = tabForDocument(cross_tab_move_edit_->source_id);
    auto* target = tabForDocument(cross_tab_move_edit_->target_id);
    source->model->replaceRows(undo ? cross_tab_move_edit_->source_before
                                    : cross_tab_move_edit_->source_after);
    target->model->replaceRows(undo ? cross_tab_move_edit_->target_before
                                    : cross_tab_move_edit_->target_after);
    cross_tab_move_edit_->applied = !undo;
    for (auto* tab : {source, target}) {
        markTabDirty(*tab);
        enqueueUnprobedRows(*tab);
        syncArtwork(*tab);
    }
    view_->refreshSelectionStatus();
    return true;
}

void Workspace::takeEngineChange(ListTab& tab) {
    tab.document.modified = !tab.queue_view;
    sendTab(tab);
}

void Workspace::sendTab(ListTab& tab) {
    if (tab.queue_view) {
        return;
    }
    tab.document.dirty = true;
    list_sync_->edited(tab.document.id, tab.document.name);
    view_->refreshTabChrome(tab);
    schedulePersist();
}

void Workspace::markTabDirty(ListTab& tab) {
    takeEngineChange(tab);
    // An edit to the list that is playing is an edit to the engine's queue.
    // Without this the engine keeps playing the list as it was when play was
    // pressed, and a track removed here still plays.
    if (tab.document.id == playback_.anchors.document) {
        syncEngineQueue();
    }
}

void Workspace::setActiveLocalList(const QString& id) {
    if (active_local_list_id_ == id)
        return;
    active_local_list_id_ = id;
    for (const auto& tab : list_tabs_)
        view_->refreshTabChrome(*tab);
}

bool Workspace::isLastOfEngine(const ListTab& tab) const {
    const auto engine = EngineKey::of(tab.document);
    return link(engine) != nullptr && std::ranges::none_of(list_tabs_, [&](const auto& other) {
               return other.get() != &tab && EngineKey::of(other->document) == engine;
           });
}

void Workspace::closeList(ListTab& tab) {
    // Every engine keeps a list its tracks can go into.
    if (isLastOfEngine(tab)) {
        static_cast<void>(addScratchList(untitled_list_name, EngineKey::of(tab.document),
                                         view_->currentList() == &tab));
    }
    // Gone from its engine too, unless it is another window's.
    if (!tab.queue_view && !tab.document.borrowed) {
        if (continuationOf(tab)) {
            setContinuation(tab, {});
        }
        list_sync_->closed(tab.document.id);
    }
    view_->removeListView(tab);
    if (playback_.requests.active() && tab.document.id == playback_.anchors.document) {
        if (detached_playback_)
            detached_playback_->model->deleteLater();
        detached_playback_ = tab;
        detached_playback_->view = nullptr;
    } else
        tab.model->deleteLater();
    std::erase_if(list_tabs_,
                  [&tab](const std::unique_ptr<ListTab>& owned) { return owned.get() == &tab; });
    schedulePersist();
}

ui::TrackViewLayout
Workspace::defaultTrackViewLayout(const ui::TrackViewPresentation presentation) {
    const auto id = ui::trackViewPresentationId(presentation).toStdString();
    const auto* view = lists::shipped_list_view(id);
    return trackViewLayoutFor(view != nullptr ? *view : lists::shipped_list_views().front());
}

ui::TrackViewLayout
Workspace::trackViewLayoutFor(const lists::ListView& view,
                              const std::vector<ui::TrackViewColumnLayout>& kept,
                              const bool arranged) {
    std::vector<ui::TrackViewColumnLayout> columns;
    columns.reserve(view.columns.size());
    for (const auto& column : view.columns) {
        const auto id = QString::fromStdString(column.id);
        const auto saved = std::ranges::find(kept, id, &ui::TrackViewColumnLayout::id);
        auto width = 150;
        if (saved != kept.end()) {
            width = saved->width;
        } else if (column.width > 0) {
            width = column.width;
        } else if (const auto logical = trackColumnLogical(id); logical >= 0) {
            const auto spec =
                std::ranges::find(track_column_specs, logical, &TrackColumnSpec::logical);
            width = spec->default_width;
            // A cover in the header strip needs no more than its own width.
            if (logical == local_artwork_column && view.artwork == lists::ViewArtwork::header) {
                width = 42;
            }
        }
        columns.push_back({.id = id, .width = width, .visible = column.visible});
    }
    auto own = arranged ? arrangedColumns(columns, kept) : columns;
    const auto shown = [&view](const std::vector<ui::TrackViewColumnLayout>& of) {
        QStringList ids;
        for (const auto& column : of) {
            if (column.id == QStringLiteral("artwork") ? view.artwork != lists::ViewArtwork::none
                                                       : column.visible) {
                ids << column.id;
            }
        }
        return ids;
    };
    // Put back as the view has them, they are the view's again.
    const bool differs = shown(own) != shown(columns);
    // What the window's presentation actions say: the shipped view this is,
    // or the one it looks like.
    auto presentation = ui::TrackViewPresentation::plain_columns;
    if (const auto shipped = ui::trackViewPresentationFromId(QString::fromStdString(view.id))) {
        presentation = *shipped;
    } else if (view.grouping != lists::ViewGrouping::none) {
        presentation = view.artwork == lists::ViewArtwork::beside
                           ? ui::TrackViewPresentation::albums_side_artwork
                           : ui::TrackViewPresentation::albums_header_artwork;
    }
    return ui::TrackViewLayout{.schema_version = ui::track_view_layout_schema_version,
                               .presentation = presentation,
                               .columns = differs ? std::move(own) : std::move(columns),
                               .view = QString::fromStdString(view.id),
                               .arranged = differs,
                               .collapsed = {}};
}

ui::TrackViewLayout Workspace::newListTrackViewLayout() {
    if (const auto view = findListView(newListsViewId())) {
        return trackViewLayoutFor(*view);
    }
    return defaultTrackViewLayout();
}

ui::TrackViewLayout Workspace::restoredTrackViewLayout(ListTab& tab) {
    // A list opened in a view of its own starts there.
    const auto chosen = findListView(tab.view_layout.view);
    auto layout = chosen ? trackViewLayoutFor(*chosen) : newListTrackViewLayout();
    const auto binding = QStringLiteral("local:%1").arg(document_text(tab.document.id));
    const auto stored = restored_track_view_layouts_.value(binding);
    if (stored.isEmpty()) {
        return layout;
    }
    QString layout_error;
    auto decoded = ui::deserializeTrackViewLayout(stored, trackColumnIds(), &layout_error);
    if (!decoded) {
        tab.view_layout_persistence_protected = true;
        tab.preserved_view_layout = stored;
        view_->showMessage(
            QStringLiteral("Track layout was not loaded (%1); the saved value was preserved")
                .arg(layout_error),
            7'000);
        return layout;
    }
    auto view = findListView(decoded->view);
    if (!view) {
        view_->showMessage(
            QStringLiteral("This list's layout is gone; it is shown as a new list instead"), 7'000);
        return layout;
    }
    auto restored = trackViewLayoutFor(*view, decoded->columns, decoded->arranged);
    restored.collapsed = decoded->collapsed;
    return restored;
}

void Workspace::removeRows(ListTab& tab, std::vector<int> rows) {
    if (rows.empty()) {
        return;
    }
    tab.model->removeRowIndexes(std::move(rows));
    markTabDirty(tab);
}

bool Workspace::replayListEdit(ListTab* tab, const bool undo) {
    if (tab == nullptr) {
        return false;
    }
    if (!replayCrossTabMove(undo) && !(undo ? tab->model->undo() : tab->model->redo())) {
        return false;
    }
    markTabDirty(*tab);
    enqueueUnprobedRows(*tab);
    syncArtwork(*tab);
    return true;
}

Workspace::HistoryTexts Workspace::historyTexts(const ListTab* tab) {
    const auto* model = tab == nullptr ? nullptr : tab->model;
    const auto cross_tab_undo = canReplayCrossTabMove(true);
    const auto cross_tab_redo = canReplayCrossTabMove(false);
    HistoryTexts texts;
    texts.can_undo = cross_tab_undo || (model != nullptr && model->canUndo());
    texts.can_redo = cross_tab_redo || (model != nullptr && model->canRedo());
    texts.undo = cross_tab_undo                         ? tr("Undo Move tracks between tabs")
                 : model != nullptr && model->canUndo() ? tr("Undo %1").arg(model->undoLabel())
                                                        : tr("Undo list edit");
    texts.redo = cross_tab_redo                         ? tr("Redo Move tracks between tabs")
                 : model != nullptr && model->canRedo() ? tr("Redo %1").arg(model->redoLabel())
                                                        : tr("Redo list edit");
    // Sorting, reversing, shuffling and removing duplicates need two rows.
    texts.editable = model != nullptr && model->rowCount() > 1;
    return texts;
}

ListTab* Workspace::createList(const QString& name, const EngineKey& engine) {
    if (name.trimmed().isEmpty()) {
        return nullptr;
    }
    auto* tab = addList(
        persistence::ListDocument{
            .id = core::StableId::random(),
            .name = utf8Bytes(name.trimmed()),
            .pinned = false,
            .dirty = true,
            .items = {},
            .engine = engine.stored(),
        },
        true);
    schedulePersist();
    return tab;
}

ListTab* Workspace::duplicateList(const ListTab& tab) {
    auto duplicate = documentOf(tab);
    duplicate.id = core::StableId::random();
    duplicate.name = utf8Bytes(QStringLiteral("%1 copy").arg(displayText(tab.document.name)));
    duplicate.playlist = {};
    duplicate.modified = false;
    duplicate.borrowed = false;
    for (auto& item : duplicate.items) {
        item.entry_id = core::StableId::random();
    }
    duplicate.pinned = false;
    duplicate.dirty = true;
    const auto layout = view_->captureTrackViewLayout(tab);
    auto* duplicated = addList(std::move(duplicate), true);
    schedulePersist();
    if (duplicated != nullptr) {
        duplicated->view_layout = layout;
    }
    return duplicated;
}

void Workspace::togglePinned(ListTab& tab) {
    tab.queue_view = false;
    tab.document.pinned = !tab.document.pinned;
    view_->refreshTabChrome(tab);
    schedulePersist();
}

void Workspace::savePlaylist(ListTab& tab, const core::StableId& playlist, const QString& name,
                             const std::optional<std::uint64_t> revision,
                             std::function<void(const std::optional<core::Error>&)> done) {
    const auto id = tab.document.id;
    const auto target = playlist.is_nil() ? core::StableId::random() : playlist;
    // The queue shown as it plays is kept as a tab from here on.
    tab.queue_view = false;
    // The engine writes its own copy of the tab, so it has to have it first.
    list_sync_->sendNow(tab.document, [this, id, target, name, revision,
                                       done = std::move(done)](const bool ready) {
        auto* sent = tabForDocument(id);
        auto* engine = sent != nullptr ? playbackOf(EngineKey::of(sent->document)) : nullptr;
        if (!ready || engine == nullptr) {
            done(core::Error{.code = core::ErrorCode::io,
                             .message = tr("its engine is not reached").toStdString(),
                             .context = {}});
            return;
        }
        protocol::Json params{{"id", id.to_string()},
                              {"playlist", target.to_string()},
                              {"name", name.trimmed().toStdString()}};
        if (revision) {
            params["revision"] = *revision;
        }
        // What is edited while it is saved is a change since.
        const bool modified = std::exchange(sent->document.modified, false);
        engine->request(
            QStringLiteral("list.store"), std::move(params),
            [this, id, target, name, done, modified](const core::Result<protocol::Json>& answer) {
                auto* saved = tabForDocument(id);
                if (!answer) {
                    if (saved != nullptr && modified) {
                        saved->document.modified = true;
                    }
                    done(answer.error());
                    return;
                }
                if (saved == nullptr) {
                    done(std::nullopt);
                    return;
                }
                const bool renamed = saved->document.name != utf8Bytes(name.trimmed());
                saved->document.name = utf8Bytes(name.trimmed());
                saved->document.playlist = target;
                saved->document.playlist_revision = answer->value("revision", std::uint64_t{0});
                // What continues the tab continues the playlist.
                if (auto* playback = playbackOf(EngineKey::of(saved->document))) {
                    const auto& rules = playback->continuations();
                    const auto own = continuationOf(*saved);
                    if (own || rules.contains(document_text(target))) {
                        playback->setContinuation(document_text(target),
                                                  own ? std::optional{own->rule_id} : std::nullopt);
                    }
                }
                if (renamed) {
                    sendTab(*saved);
                }
                view_->refreshTabChrome(*saved);
                schedulePersist();
                done(std::nullopt);
            },
            true);
    });
}

void Workspace::renameList(ListTab& tab, const QString& name) {
    const auto trimmed = name.trimmed();
    if (trimmed.isEmpty() || trimmed == displayText(tab.document.name)) {
        return;
    }
    // A tab of another name is not the playlist it came from: that one is
    // renamed under Playlists.
    tab.queue_view = false;
    tab.document.name = utf8Bytes(trimmed);
    tab.document.playlist = {};
    takeEngineChange(tab);
}

ListTab* Workspace::transferRowsToNewList(ListTab* source_tab, LocalListModel* source_model,
                                          const EngineKey& from, const bool dynamic,
                                          std::vector<int> rows, const bool move,
                                          const QString& name) {
    if (source_model == nullptr || (!dynamic && source_tab == nullptr) || (dynamic && move) ||
        rows.empty() || std::ranges::any_of(rows, [source_model](const int row) {
            return row < 0 || row >= source_model->rowCount();
        })) {
        return nullptr;
    }
    // The new list is the same engine's as the rows.
    auto* destination = addScratchList(utf8Bytes(name), from, false);
    const auto id = document_text(destination->document.id);
    if (!transferRows(source_tab, source_model, from, dynamic, std::move(rows), id, move, -1)) {
        return nullptr;
    }
    return tabForDocument(id);
}

ListTab* Workspace::openDynamicResult(const QString& name, std::vector<LocalTrackRow> rows,
                                      const EngineKey& engine, const bool show) {
    auto* destination = addScratchList(utf8Bytes(name), engine, false);
    destination->view_layout = defaultTrackViewLayout(ui::TrackViewPresentation::plain_columns);
    destination->model->replaceRows(std::move(rows));
    markTabDirty(*destination);
    syncArtwork(*destination);
    schedulePersist();
    if (show) {
        view_->showList(*destination);
    }
    return destination;
}

void Workspace::markPlaying(LocalListModel& model, const QString& playback_context) {
    int occurrence = 0;
    if (playback_context == document_text(playback_.anchors.document)) {
        if (const auto* tab = tabForDocument(playback_.anchors.document);
            tab && tab->model->rowCount() <= 500)
            for (int i = 0; i < playback_.row && i < tab->model->rowCount(); ++i)
                if (tab->model->source(i) == playback_.anchors.source)
                    ++occurrence;
    }
    int hint = -1;
    for (int i = 0; i < model.rowCount(); ++i)
        if (model.source(i) == playback_.anchors.source && occurrence-- == 0) {
            hint = i;
            break;
        }
    model.setCurrentSource(hint >= 0 ? playback_.anchors.source : LocalTrackSource{}, hint);
}

void Workspace::addImportedList(std::vector<LocalTrackRow> rows, const QString& name) {
    auto* tab = addList({.id = core::StableId::random(),
                         .name = utf8Bytes(name.isEmpty() ? tr("Imported playlist") : name),
                         .pinned = false,
                         .dirty = true,
                         .items = {}},
                        true);
    tab->model->replaceRows(std::move(rows));
    enqueueUnprobedRows(*tab);
    syncArtwork(*tab);
    schedulePersist();
}

void Workspace::backupWorkspace(const QString& path) {
    if (preset_service_ == nullptr) {
        return;
    }
    const auto settings_path = path + QStringLiteral(".settings.ini");
    if (QFile::exists(settings_path)) {
        view_->showMessage(
            QStringLiteral("Workspace backup failed: %1 already exists").arg(settings_path),
            10'000);
        return;
    }
    const auto temporary_settings = settings_path + QStringLiteral(".partial");
    if (QFile::exists(temporary_settings)) {
        view_->showMessage(
            QStringLiteral("Workspace backup failed: stale temporary settings file exists"),
            10'000);
        return;
    }
    // Which tabs are open is in the settings: saved first, so the copy has
    // the tabs as they are.
    persistNow(false);
    QSettings current;
    QSettings settings_backup{temporary_settings, QSettings::IniFormat};
    settings_backup.setValue(QStringLiteral("backup/format"), 1);
    for (const auto& key : current.allKeys()) {
        settings_backup.setValue(QStringLiteral("values/") + key, current.value(key));
    }
    settings_backup.sync();
    if (settings_backup.status() != QSettings::NoError) {
        QFile::remove(temporary_settings);
        view_->showMessage(QStringLiteral("Workspace settings backup failed"), 10'000);
        return;
    }
    const auto encoded = QFile::encodeName(path);
    const auto destination = std::filesystem::path{
        std::string{encoded.constData(), static_cast<std::size_t>(encoded.size())}};
    // The tabs' rows too -- for a tab that is no saved playlist,
    // their only copy.
    if (tab_store_ != nullptr && !tab_store_->copyTo(path + QStringLiteral(".tabs"))) {
        QFile::remove(temporary_settings);
        view_->showMessage(QStringLiteral("Workspace backup failed: the tabs could not be copied"),
                           10'000);
        return;
    }
    view_->showMessage(QStringLiteral("Backing up workspace database…"), 0);
    preset_service_->backupDatabase(
        destination, [this, path, settings_path, temporary_settings](QString error) {
            if (error.isEmpty() && !QFile::rename(temporary_settings, settings_path)) {
                error = QStringLiteral("database saved, but settings could not be published");
            } else if (!error.isEmpty()) {
                QFile::remove(temporary_settings);
            }
            view_->showMessage(error.isEmpty()
                                   ? QStringLiteral("Workspace backed up to %1, %2 and %1.tabs")
                                         .arg(path, settings_path)
                                   : QStringLiteral("Workspace backup failed: %1").arg(error),
                               error.isEmpty() ? 7'000 : 10'000);
        });
}

} // namespace trackknife::bench
