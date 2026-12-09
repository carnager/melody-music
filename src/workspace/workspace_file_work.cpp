// SPDX-License-Identifier: GPL-3.0-only

// What the file tools are given -- the engine that does the work,
// the stores their choices are kept in -- and how this workspace follows
// what they changed. The window's tag editor, ReplayGain and converter
// are opened with it.

#include "workspace/workspace.hpp"

#include "bench/bench_main_window_helpers.hpp"
#include "bench/post_back.hpp"
#include "trackknife/core/sha256.hpp"
#include "trackknife/formats/cue_sheet.hpp"
#include "trackknife/metadata/local_reader.hpp"
#include "trackknife/operations/file_publication_apply.hpp"
#include "trackknife/operations/metadata_commit.hpp"
#include "uicommon/list_persistence_service.hpp"
#include "workspace/library_browser.hpp"
#include "workspace/workspace_view.hpp"

#include <QDebug>
#include <QFutureWatcher>
#include <QPointer>
#include <QTimer>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <array>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <string_view>
#include <utility>
#include <vector>

namespace trackknife::bench {

namespace {

constexpr std::array<std::string_view, 12> default_metadata_fields{
    "Title",        "Artist",      "Album Artist", "Album", "Date",     "Track Number",
    "Total Tracks", "Disc Number", "Total Discs",  "Genre", "Composer", "Comment",
};

} // namespace

Workspace::ConvertOpening Workspace::convertItems(LocalListModel& list, const EngineKey& engine,
                                                  std::vector<int> rows) {
    ConvertOpening opening;
    std::ranges::sort(rows);
    auto* model = &list;
    const auto* engine_link = link(engine);
    const auto remote = !engine.isLocal() && engine_link != nullptr;
    // A remote tab's files are fetched from their engine first, as the
    // phone downloads them.
    const auto work = remote && engine_link->does_file_work ? engine_link->file_work : nullptr;
    for (const auto row_index : rows) {
        if (row_index < 0 || row_index >= static_cast<int>(model->rows().size())) {
            continue;
        }
        const auto& row = model->rows()[static_cast<std::size_t>(row_index)];
        auto label = remote ? displayText(row.title.empty() ? row.raw_path : row.title)
                            : model->index(row_index, local_title_column).data().toString();
        if (!row.artist.empty()) {
            label = QStringLiteral("%1 — %2").arg(displayText(row.artist), label);
        }
        ConvertDialogItem item{.raw_path = row.raw_path,
                               .selection = row.selection,
                               .segment = row.segment,
                               .source_revision = row.source_revision,
                               .metadata = row.metadata,
                               .label = std::move(label),
                               .fetch = {}};
        if (remote) {
            if (work) {
                item.fetch = [work,
                              from = row.raw_path](const std::filesystem::path& to,
                                                   const core::CancellationToken& cancellation) {
                    return work->download_original(from, to, cancellation);
                };
            } else {
                ++opening.unreachable;
                continue;
            }
        }
        opening.items.push_back(std::move(item));
    }
    return opening;
}

namespace {

// Blocking engine work off the UI thread, answered on `context`'s.
template <typename Work, typename Done> void offThread(QObject* context, Work work, Done done) {
    const QPointer guard{context};
    static_cast<void>(
        QtConcurrent::run([guard, work = std::move(work), done = std::move(done)]() mutable {
            auto result = work();
            postBack(guard, [done = std::move(done), result = std::move(result)]() mutable {
                done(std::move(result));
            });
        }));
}

[[nodiscard]] QString failure(const core::Result<void>& result) {
    return result ? QString{} : QString::fromStdString(result.error().message);
}

} // namespace

ConvertProfilesLoader Workspace::convertProfiles() {
    auto* const persistence_service = persistence_;
    const QPointer<Workspace> self{this};
    return [persistence_service,
            self](std::function<void(std::vector<persistence::SavedOutputLayoutProfile>,
                                     std::vector<persistence::SavedDestinationProfile>, QString)>
                      completion) {
        if (persistence_service == nullptr) {
            completion({}, {}, QStringLiteral("Melody persistence is unavailable"));
            return;
        }
        // The naming layouts are Melody's; the destinations, this computer's
        // engine's, where the converted files land.
        persistence_service->loadOutputProfiles(
            [self, completion = std::move(completion)](
                std::vector<persistence::SavedOutputLayoutProfile> layouts,
                std::vector<persistence::SavedDestinationProfile>, const QString& error) mutable {
                auto work = self ? self->fileWorkOf(EngineKey::local()) : nullptr;
                if (!error.isEmpty() || !work) {
                    completion(std::move(layouts), {}, error);
                    return;
                }
                offThread(
                    self.data(), [work] { return work->destinations(); },
                    [layouts = std::move(layouts),
                     completion = std::move(completion)](auto listed) mutable {
                        completion(std::move(layouts),
                                   listed ? std::move(*listed)
                                          : std::vector<persistence::SavedDestinationProfile>{},
                                   {});
                    });
            });
    };
}

ConvertPresetStore Workspace::convertPresets() {
    auto* const persistence_service = persistence_;
    const auto unavailable = QStringLiteral("Melody persistence is unavailable");
    return ConvertPresetStore{
        .load =
            [persistence_service, unavailable](ConvertPresetStore::LoadCompletion completion) {
                if (persistence_service == nullptr) {
                    completion({}, unavailable);
                    return;
                }
                persistence_service->loadEncoderPresets(std::move(completion));
            },
        .save =
            [persistence_service, unavailable](persistence::SavedEncoderPreset preset,
                                               ConvertPresetStore::Completion completion) {
                if (persistence_service == nullptr) {
                    completion(unavailable);
                    return;
                }
                persistence_service->saveEncoderPreset(std::move(preset), std::move(completion));
            },
        .remove =
            [persistence_service, unavailable](core::StableId id,
                                               ConvertPresetStore::Completion completion) {
                if (persistence_service == nullptr) {
                    completion(unavailable);
                    return;
                }
                persistence_service->removeEncoderPreset(id, std::move(completion));
            },
    };
}

std::span<const std::string_view> Workspace::taggerFields() {
    return std::span{default_metadata_fields};
}

void Workspace::refreshLocalLibrary() {
    if (auto* browser = localEngine().browser.data()) {
        browser->refreshLibrary();
    }
}

std::shared_ptr<engine::RemoteFileWork> Workspace::fileWorkOf(const EngineKey& engine) const {
    const auto* engine_link = link(engine);
    if (engine_link == nullptr || !engine_link->does_file_work) {
        return nullptr;
    }
    return engine_link->file_work;
}

Workspace::TaggerOpening Workspace::taggerServices(std::shared_ptr<engine::RemoteFileWork> work) {
    auto* const persistence_service = persistence_;
    // The engine holding the files does all the work on them. One
    // elsewhere moves files to its own destinations; this computer's go to
    // the library elsewhere through its outbox, and are sent from there.
    const auto* work_link = linkOfWork(work.get());
    const bool elsewhere = work_link == nullptr || !work_link->key.isLocal();
    const auto work_engine = work_link != nullptr ? work_link->key : EngineKey::local();
    auto ledger = std::make_shared<SentLedger>();
    const auto unavailable = QStringLiteral("Melody persistence is unavailable");
    TaggerOpening opening{
        .services = TaggerServices{
            // The tagger keeps what its writes replace, to undo
            // them while it is open.
            .plan_applier_factory = engineMetadataPlanApplierFactory(work, true),
            .apply_observer = metadataApplyObserver(),
            .transformation_store =
                MetadataTransformationStore{
                    .load =
                        [persistence_service,
                         unavailable](MetadataTransformationStore::LoadCompletion completion) {
                            if (!persistence_service) {
                                completion({}, unavailable);
                                return;
                            }
                            persistence_service->loadMetadataTransformationChains(
                                std::move(completion));
                        },
                    .save =
                        [persistence_service,
                         unavailable](persistence::SavedMetadataTransformationChain chain,
                                      MetadataTransformationStore::Completion completion) {
                            if (!persistence_service) {
                                completion(unavailable);
                                return;
                            }
                            persistence_service->saveMetadataTransformationChain(
                                std::move(chain), std::move(completion));
                        },
                    .remove =
                        [persistence_service, unavailable](
                            core::StableId id, MetadataTransformationStore::Completion completion) {
                            if (!persistence_service) {
                                completion(unavailable);
                                return;
                            }
                            persistence_service->removeMetadataTransformationChain(
                                id, std::move(completion));
                        },
                },
            .output_profile_store = buildOutputProfileStore(work_engine),
            .file_plan_applier_factory =
                enginePublicationPlanApplierFactory(work, true),
            .file_apply_observer =
                [this, elsewhere, work_engine, work,
                 ledger](const operations::FilePublicationApplyResult& result) {
                    auto committed = false;
                    // Moved on this computer: what went into the outbox is
                    // sent on to the library.
                    std::vector<operations::FilePublicationCommitResult> moved_here;
                    for (const auto& source : result.sources) {
                        if (source.metadata_commit) {
                            applyCommittedMetadata(*source.metadata_commit);
                            committed = true;
                        }
                        if (source.commit && elsewhere) {
                            applyEngineRelocation(work_engine, *source.commit);
                            if (source.published_metadata) {
                                applyCommittedPublicationMetadata(*source.commit,
                                                                  *source.published_metadata);
                            } else {
                                readRowsAgain(source.commit->target_raw_path);
                            }
                            committed = true;
                        } else if (source.commit) {
                            applyCommittedRelocation(*source.commit);
                            moved_here.push_back(*source.commit);
                            if (source.published_metadata) {
                                applyCommittedPublicationMetadata(*source.commit,
                                                                  *source.published_metadata);
                            } else {
                                readRowsAgain(source.commit->target_raw_path);
                            }
                            committed = true;
                        }
                    }
                    sendToLibrary(std::move(moved_here), work, ledger);
                    if (committed) {
                        schedulePersist();
                    }
                },
            .layout_store =
                MetadataDialogLayoutStore{
                    .load =
                        [persistence_service, unavailable](
                            QString key, MetadataDialogLayoutStore::LoadCompletion completion) {
                            if (!persistence_service) {
                                completion({}, unavailable);
                                return;
                            }
                            persistence_service->loadUiState(std::move(key), std::move(completion));
                        },
                    .save =
                        [persistence_service,
                         unavailable](QString key, QByteArray value,
                                      MetadataDialogLayoutStore::Completion completion) {
                            if (!persistence_service) {
                                if (completion) {
                                    completion(unavailable);
                                }
                                return;
                            }
                            persistence_service->saveUiState(std::move(key), std::move(value),
                                                             std::move(completion));
                        },
                },
            .musicbrainz = engineLookupService(work, this),
            .tools = engineFileWorkTools(work),
            .library_elsewhere =
                elsewhere ? std::function<std::vector<TaggerServices::LibraryFolder>()>{}
                          : [this] {
                                std::vector<TaggerServices::LibraryFolder> folders;
                                const auto* library = libraryElsewhere();
                                if (library == nullptr || !library->browser) {
                                    return folders;
                                }
                                const auto name = library->catalogue != nullptr
                                                      ? library->catalogue->name()
                                                      : QString{};
                                for (auto& root : library->browser->rootPaths()) {
                                    auto here = outboxFolderOf(root);
                                    folders.push_back({.engine = name,
                                                       .root = std::move(root),
                                                       .here = std::move(here)});
                                }
                                return folders;
                            },
            .undo = [work, ledger](std::vector<operations::UndoRequest> requests,
                                   const core::CancellationToken& cancellation)
                -> core::Result<std::vector<operations::UndoOutcome>> {
                if (!work) {
                    return std::unexpected(core::Error{.code = core::ErrorCode::unsupported,
                                                       .message = "No engine to undo the write",
                                                       .context = {}});
                }
                // A file sent to the library is taken back there first; one
                // that cannot be -- changed since -- stays where it went.
                std::vector<operations::UndoOutcome> kept;
                std::vector<operations::UndoRequest> here;
                for (auto& request : requests) {
                    if (auto sent = ledger->take(request.journal_id)) {
                        if (auto back = sent->library->unreceive(sent->target, sent->revision);
                            !back) {
                            ledger->put(request.journal_id, std::move(*sent));
                            kept.push_back(operations::UndoOutcome{.request = request,
                                                                   .issue = std::move(back.error()),
                                                                   .from_raw_path = {},
                                                                   .to_raw_path = {},
                                                                   .restored = {},
                                                                   .moved_back = {},
                                                                   .published_metadata = {}});
                            continue;
                        }
                    }
                    here.push_back(request);
                }
                auto undone = work->undo(here, {}, cancellation);
                if (undone) {
                    std::ranges::move(kept, std::back_inserter(*undone));
                }
                return undone;
            },
            .release_undo =
                [work, ledger](std::vector<operations::UndoRequest> requests) {
                    if (!work || requests.empty()) {
                        return;
                    }
                    // What was sent goes from the outbox now: the library
                    // has it, and there is no undo left to put it back.
                    auto sent = ledger->letGo(requests);
                    // Off the window's thread, and whether or not it is
                    // still there: the engine is told when it can be.
                    static_cast<void>(QtConcurrent::run(
                        [work, requests = std::move(requests), sent = std::move(sent)] {
                            if (!sent.empty()) {
                                static_cast<void>(work->release_sent(sent));
                            }
                            static_cast<void>(work->release_undo_copies(requests));
                        }));
                },
            // Converted where the files are, with Melody's preset.
            .convert = [work](std::vector<std::string> paths, convert::EncoderPreset preset,
                              std::function<void(std::size_t, std::size_t)> report,
                              const core::CancellationToken& cancellation)
                -> core::Result<engine::ConvertedFiles> {
                if (!work) {
                    return std::unexpected(core::Error{.code = core::ErrorCode::unsupported,
                                                       .message = "No engine to convert the files",
                                                       .context = {}});
                }
                return work->convert_beside(paths, preset, report, cancellation);
            },
            .load_encoder_presets = convertPresets().load,
        },
        .artwork_applier = engineArtworkPlanApplierFactory(work, true),
        .artwork_observer =
            [this](const operations::ArtworkApplyResult& result) {
                auto committed = false;
                for (const auto& source : result.sources) {
                    if (!source.commit) {
                        continue;
                    }
                    applyCommittedMetadata(*source.commit);
                    committed = true;
                }
                if (committed) {
                    schedulePersist();
                }
            },
        .engine = work_engine,
    };
    return opening;
}

std::string Workspace::outboxFolderName(const std::string& library_root) const {
    const auto* library = libraryElsewhere();
    return core::sha256_hex(
               (library != nullptr ? library->setting.address.toStdString() : std::string{}) +
               '\n' + library_root)
        .substr(0, 16);
}

std::optional<std::string> Workspace::outboxFolderOf(const std::string& library_root) const {
    const auto* local = link(EngineKey::local());
    const auto name = outboxFolderName(library_root);
    if (local == nullptr || !local->outbox || !outbox_folders_.contains(name)) {
        return std::nullopt;
    }
    // One folder for each library folder: what lands in it is that
    // folder's, below where it lands.
    return *local->outbox + "/" + name;
}

void Workspace::makeOutboxFolders() {
    const auto* library = libraryElsewhere();
    const auto* local = link(EngineKey::local());
    if (library == nullptr || !library->browser || local == nullptr || !local->file_work ||
        !local->outbox) {
        return;
    }
    std::vector<std::string> wanted;
    for (const auto& root : library->browser->rootPaths()) {
        if (auto name = outboxFolderName(root); !outbox_folders_.contains(name)) {
            wanted.push_back(std::move(name));
        }
    }
    if (wanted.empty()) {
        return;
    }
    offThread(
        this, [work = local->file_work, wanted] { return work->outbox(wanted); },
        [this, wanted](auto made) {
            if (made) {
                outbox_folders_.insert(wanted.begin(), wanted.end());
            }
        });
}

void Workspace::sendToLibrary(std::vector<operations::FilePublicationCommitResult> moved,
                              std::shared_ptr<engine::RemoteFileWork> work,
                              std::shared_ptr<SentLedger> ledger) {
    const auto* library = libraryElsewhere();
    if (moved.empty() || library == nullptr || !library->file_work || !library->browser || !work) {
        return;
    }
    // Each file in the outbox to where it goes there: its library folder,
    // below it as below its folder in the outbox.
    std::vector<engine::RemoteFileWork::SendFile> files;
    std::map<std::string, core::StableId> journal_of;
    for (const auto& root : library->browser->rootPaths()) {
        const auto folder = outboxFolderOf(root);
        if (!folder) {
            continue;
        }
        for (const auto& commit : moved) {
            const auto& path = commit.target_raw_path;
            if (path.size() <= folder->size() || !path.starts_with(*folder) ||
                path[folder->size()] != '/') {
                continue;
            }
            files.push_back({.raw_path = path,
                             .target = (root.ends_with('/') ? root : root + "/") +
                                       path.substr(folder->size() + 1U)});
            journal_of.emplace(path, commit.journal_id);
        }
    }
    if (files.empty()) {
        return;
    }
    const auto name = engineName(library->key);
    view_->showMessage(
        tr("Sending %n file(s) to %1's library…", nullptr, static_cast<int>(files.size()))
            .arg(name),
        0);
    offThread(
        this,
        [work, files, address = library->setting.address.toStdString(),
         password = library->password.toStdString()] {
            return work->send(files, address, password, {}, {});
        },
        [this, work, ledger, files, journal_of = std::move(journal_of),
         library_work = library->file_work, name](auto sent) {
            std::vector<operations::UndoRequest> back;
            QString reason;
            if (!sent) {
                reason = QString::fromStdString(sent.error().message);
                for (const auto& [path, journal] : journal_of) {
                    back.push_back(
                        {.kind = operations::UndoKind::publication, .journal_id = journal});
                }
            } else {
                for (const auto& file : sent->sent) {
                    if (const auto at = journal_of.find(file.raw_path); at != journal_of.end()) {
                        ledger->put(at->second, SentToLibrary{.library = library_work,
                                                              .target = file.target,
                                                              .revision = file.revision,
                                                              .outbox_path = file.raw_path});
                    }
                }
                for (const auto& failed : sent->failed) {
                    if (const auto at = journal_of.find(failed.raw_path); at != journal_of.end()) {
                        back.push_back(
                            {.kind = operations::UndoKind::publication, .journal_id = at->second});
                    }
                    reason = QString::fromStdString(failed.reason);
                }
            }
            // The tagger closed while they went: let go of them now.
            if (auto late = ledger->letGoLate(); !late.empty()) {
                static_cast<void>(QtConcurrent::run([work, late = std::move(late)] {
                    static_cast<void>(work->release_sent(late));
                }));
            }
            if (back.empty()) {
                view_->showMessage(
                    tr("Sent %n file(s) to %1's library", nullptr, static_cast<int>(files.size()))
                        .arg(name),
                    5'000);
                return;
            }
            // What did not go is put back where it was.
            view_->showMessage(tr("%n file(s) could not be sent to %1 (%2); they were put back",
                                  nullptr, static_cast<int>(back.size()))
                                   .arg(name, reason),
                               10'000);
            offThread(
                this, [work, back] { return work->undo(back, {}, {}); },
                [this](auto undone) {
                    if (!undone) {
                        view_->showMessage(tr("Files that were not sent stay in the outbox: %1")
                                               .arg(QString::fromStdString(undone.error().message)),
                                           10'000);
                        return;
                    }
                    for (const auto& outcome : *undone) {
                        if (outcome.moved_back) {
                            applyCommittedRelocation(*outcome.moved_back);
                        }
                    }
                });
        });
}

EngineFolderLister
Workspace::engineFolderLister(const std::shared_ptr<engine::RemoteFileWork>& work) {
    EngineFolderLister lister;
    // Browsing goes into folders that are links too, said as such.
    lister.list = [this, work](std::string path, EngineFolderListingCompletion done) {
        offThread(
            this, [work, path] { return work->folders(path, true); },
            [done = std::move(done)](auto listed) {
                if (!listed) {
                    done(std::unexpected(std::move(listed.error())));
                    return;
                }
                done(EngineFolderListing{.path = std::move(listed->path),
                                         .parent = std::move(listed->parent),
                                         .folders = std::move(listed->folders),
                                         .linked = std::move(listed->linked),
                                         .home = std::move(listed->home),
                                         .roots = std::move(listed->roots)});
            });
    };
    lister.make = [this, work](std::string path, std::string name,
                               EngineFolderMadeCompletion done) {
        offThread(
            this, [work, path, name] { return work->make_folder(path, name); },
            [done = std::move(done)](auto made) { done(std::move(made)); });
    };
    return lister;
}

MetadataPropertiesSourceReader
Workspace::selectionSourceReader(LocalListModel* source_model,
                                 std::vector<QPersistentModelIndex> rows,
                                 std::optional<std::vector<LocalTrackRow>> snapshot) {
    const QPointer model{source_model};
    std::shared_ptr<const std::vector<LocalTrackRow>> frozen;
    if (snapshot) {
        // Given, not read from the list: a remote tab's rows as this computer
        // sees their files.
        frozen = std::make_shared<const std::vector<LocalTrackRow>>(std::move(*snapshot));
    } else if (source_model && source_model->property("definition-owned").toBool()) {
        auto rows_now = std::make_shared<std::vector<LocalTrackRow>>();
        for (const auto& index : rows) {
            if (!index.isValid())
                return {};
            rows_now->push_back(source_model->rows().at(static_cast<std::size_t>(index.row())));
        }
        frozen = std::move(rows_now);
    }
    auto selected_rows = std::move(rows);
    return [model, frozen, selected_rows = std::move(selected_rows)](
               const std::size_t selected_index) -> std::optional<MetadataPropertiesSource> {
        if (selected_index >= (frozen ? frozen->size() : selected_rows.size()) ||
            (!frozen && (model == nullptr || !selected_rows[selected_index].isValid()))) {
            return std::nullopt;
        }
        const auto row_index =
            frozen ? static_cast<int>(selected_index) : selected_rows[selected_index].row();
        if (!frozen && (row_index < 0 || row_index >= static_cast<int>(model->rows().size()))) {
            return std::nullopt;
        }
        const auto& row =
            frozen ? (*frozen)[selected_index] : model->rows()[static_cast<std::size_t>(row_index)];
        auto label = frozen ? displayText(row.title.empty() ? row.raw_path : row.title)
                            : model->index(row_index, local_title_column).data().toString();
        if (!row.artist.empty()) {
            label = QStringLiteral("%1 — %2").arg(displayText(row.artist), label);
        }
        // CUE-bound occurrences capture their sheet identity
        // and revision so ReplayGain drafts can resolve to a sheet
        // rewrite instead of blocked whole-file tags.
        auto cue_binding = [&row]() -> std::optional<metadata::StagedCueSheetBinding> {
            if (!row.logical_reference) {
                return std::nullopt;
            }
            auto parts = parse_cue_logical_reference(*row.logical_reference);
            if (!parts) {
                return std::nullopt;
            }
            // Its revision is observed by the engine, when the tags are read.
            return metadata::StagedCueSheetBinding{
                .raw_cue_path = std::move(parts->raw_cue_path),
                .cue_revision = std::nullopt,
                .file_index = parts->file_index,
                .track_index = parts->track_index,
            };
        }();
        const auto logical = row.logical_reference.has_value() || row.segment ||
                             row.selection.stream_index || row.selection.subsong_index;
        // non-CUE logical occurrences carry their in-file
        // identity so loudness drafts can resolve to the sidecar.
        auto logical_identity =
            logical ? std::optional{metadata::StagedLogicalIdentity{
                          .stream_index = row.selection.stream_index,
                          .subsong_index = row.selection.subsong_index,
                          .start_sample =
                              row.segment ? std::optional{row.segment->start_sample} : std::nullopt,
                          .end_sample = row.segment ? row.segment->end_sample : std::nullopt,
                      }}
                    : std::nullopt;
        // The file is read in the background, what the row holds
        // shown meanwhile -- always, whatever the row knows of the file. Its
        // revision and tags are of the file as it was when the row learned
        // them, and the file may have changed since, through another tagger
        // or another window: the draft must start from the file.
        const auto to_read = row.probed && !logical;
        return MetadataPropertiesSource{
            .source =
                metadata::StagedMetadataSource{
                    .raw_path = row.raw_path,
                    .source_revision = to_read ? std::nullopt : row.source_revision,
                    .baseline = row.metadata,
                    .logical_track = logical,
                    .cue_sheet = std::move(cue_binding),
                    .logical_identity = logical_identity,
                    .needs_metadata_capture = to_read,
                },
            .track_label = std::move(label),
            .audio = {.selection = row.selection, .range = row.segment},
            .duration_ms = row.duration_ms,
        };
    };
}

ReplayGainItemReader Workspace::replayGainItems(LocalListModel* source_model,
                                                std::vector<QPersistentModelIndex> rows) {
    const QPointer model{source_model};
    return [model, rows = std::move(rows)]() {
        std::vector<engine::ReplayGainItem> items;
        if (model == nullptr) {
            return items;
        }
        items.reserve(rows.size());
        for (const auto& index : rows) {
            if (!index.isValid() || index.row() >= static_cast<int>(model->rows().size())) {
                continue;
            }
            const auto& row = model->rows()[static_cast<std::size_t>(index.row())];
            engine::ReplayGainItem item{.raw_path = row.raw_path,
                                        .cue = std::nullopt,
                                        .selection = row.selection,
                                        .range = row.segment};
            if (row.logical_reference) {
                if (auto parts = formats::parse_cue_logical_reference(*row.logical_reference)) {
                    item.cue =
                        engine::ReplayGainItem::Cue{.raw_cue_path = std::move(parts->raw_cue_path),
                                                    .file_index = parts->file_index,
                                                    .track_index = parts->track_index};
                }
            }
            items.push_back(std::move(item));
        }
        return items;
    };
}

MetadataApplyObserver Workspace::metadataApplyObserver() {
    return [this](const operations::MetadataApplyResult& result) {
        auto committed = false;
        for (const auto& source : result.sources) {
            if (!source.commit) {
                continue;
            }
            applyCommittedMetadata(*source.commit);
            committed = true;
        }
        for (const auto& sheet : result.cue_sheets) {
            if (!sheet.commit) {
                continue;
            }
            applyCommittedCueReplayGain(*sheet.commit);
            committed = true;
        }
        for (const auto& sidecar : result.sidecars) {
            if (!sidecar.commit) {
                continue;
            }
            applyCommittedLoudnessSidecar(*sidecar.commit);
            committed = true;
        }
        if (committed) {
            schedulePersist();
        }
    };
}

ArtworkWritePlanApplierFactory
Workspace::engineArtworkPlanApplierFactory(std::shared_ptr<engine::RemoteFileWork> work,
                                           const bool keep_undo) {
    return [work = std::move(work), keep_undo] {
        return ArtworkWritePlanApplier{
            [work, keep_undo](const metadata::ArtworkWritePlan& plan,
                              const operations::ArtworkApplyProgressCallback& progress,
                              const core::CancellationToken& cancellation)
                -> core::Result<operations::ArtworkApplyResult> {
                // The engine writes the pictures and journals them; the
                // open tabs follow from what it answers (there is no
                // copy of the lists here to follow too).
                return work->artwork_apply(plan, progress, cancellation, keep_undo);
            }};
    };
}

MetadataWritePlanApplierFactory
Workspace::engineMetadataPlanApplierFactory(std::shared_ptr<engine::RemoteFileWork> work,
                                            const bool keep_undo) {
    return [work = std::move(work), keep_undo] {
        return MetadataWritePlanApplier{
            [work, keep_undo](const metadata::MetadataWritePlan& plan,
                              const operations::MetadataApplyProgressCallback& progress,
                              const core::CancellationToken& cancellation)
                -> core::Result<operations::MetadataApplyResult> {
                // The engine writes, journals, and refreshes its
                // library in the same commit.
                return work->apply(plan, progress, cancellation, keep_undo);
            }};
    };
}

const EngineLink* Workspace::linkOfWork(const engine::RemoteFileWork* const work) const {
    for (const auto& candidate : engines_) {
        if (candidate->file_work.get() == work) {
            return candidate.get();
        }
    }
    return nullptr;
}

FilePublicationPlanApplierFactory
Workspace::enginePublicationPlanApplierFactory(std::shared_ptr<engine::RemoteFileWork> work,
                                               const bool keep_undo) {
    return [work = std::move(work), keep_undo] {
        return FilePublicationPlanApplier{
            [work, keep_undo](const operations::PreparationPlan& plan,
                              const operations::FilePublicationApplyProgressCallback& progress,
                              const core::CancellationToken& cancellation)
                -> core::Result<operations::FilePublicationApplyResult> {
                // The engine moves the files, and its lists, queue
                // and library follow in the same commit; the open tabs follow
                // from what it answers.
                return work->publish(plan, progress, cancellation, keep_undo);
            }};
    };
}

void Workspace::SentLedger::put(const core::StableId& journal, SentToLibrary sent) {
    const std::lock_guard guard{mutex_};
    if (released_.erase(journal) > 0U) {
        late_.push_back(std::move(sent.outbox_path));
        return;
    }
    sent_.insert_or_assign(journal, std::move(sent));
}

std::optional<Workspace::SentToLibrary> Workspace::SentLedger::take(const core::StableId& journal) {
    const std::lock_guard guard{mutex_};
    auto found = sent_.extract(journal);
    return found.empty() ? std::nullopt : std::optional{std::move(found.mapped())};
}

std::vector<std::string>
Workspace::SentLedger::letGo(const std::vector<operations::UndoRequest>& requests) {
    const std::lock_guard guard{mutex_};
    std::vector<std::string> paths;
    for (const auto& request : requests) {
        if (auto found = sent_.extract(request.journal_id); !found.empty()) {
            paths.push_back(std::move(found.mapped().outbox_path));
        } else {
            released_.insert(request.journal_id);
        }
    }
    return paths;
}

std::vector<std::string> Workspace::SentLedger::letGoLate() {
    const std::lock_guard guard{mutex_};
    return std::exchange(late_, {});
}

void Workspace::applyEngineRelocation(const EngineKey& engine,
                                      const operations::FilePublicationCommitResult& result) {
    for (auto& tab : list_tabs_) {
        if (EngineKey::of(tab->document) != engine) {
            continue;
        }
        auto applied =
            tab->model->applyCommittedRelocation(result.source_raw_path, result.target_raw_path,
                                                 result.source_revision, result.target_revision);
        if (!applied) {
            view_->showMessage(QStringLiteral("File-path view refresh needs attention: %1")
                                   .arg(displayText(applied.error().message)),
                               8'000);
            continue;
        }
        if (*applied > 0U) {
            syncArtwork(*tab);
        }
    }
    // The moved entries go to the engine as updates -- what each
    // plays has changed under the same identity.
    engine_requests_.reset();
    syncEngineQueue();
    syncEngineRequests();
}

OutputProfileStore Workspace::buildOutputProfileStore(const EngineKey& destinations_of) {
    auto* const persistence_service = persistence_;
    const auto unavailable = QStringLiteral("Melody persistence is unavailable");
    // Every engine keeps its own move destinations, this computer's too.
    const auto place_of = [this](const EngineLink& engine) -> DestinationPlace {
        const auto work = engine.file_work;
        return DestinationPlace{
            .key = engine.key.text(),
            .name = engineName(engine.key),
            .load =
                [this, work](DestinationPlace::LoadCompletion done) {
                    offThread(
                        this, [work] { return work->destinations(); },
                        [done = std::move(done)](auto listed) {
                            if (!listed) {
                                done({}, QString::fromStdString(listed.error().message));
                                return;
                            }
                            done(std::move(*listed), {});
                        });
                },
            .save =
                [this, work](persistence::SavedDestinationProfile profile,
                             DestinationPlace::Completion done) {
                    offThread(
                        this, [work, profile] { return work->save_destination(profile); },
                        [done = std::move(done)](auto saved) { done(failure(saved)); });
                },
            .remove =
                [this, work](core::StableId id, DestinationPlace::Completion done) {
                    offThread(
                        this, [work, id] { return work->remove_destination(id); },
                        [done = std::move(done)](auto removed) { done(failure(removed)); });
                },
            // This computer's folders are chosen in its own file dialog.
            .folders = engine.key.isLocal() ? EngineFolderLister{} : engineFolderLister(work),
        };
    };

    const auto ready = [](const EngineLink* engine) {
        return engine != nullptr && engine->does_file_work && engine->file_work;
    };
    std::vector<DestinationPlace> places;
    for (const auto& engine : engines_) {
        if (ready(engine.get())) {
            places.push_back(place_of(*engine));
        }
    }
    const auto* chosen = ready(link(destinations_of)) ? link(destinations_of) : &localEngine();
    auto destinations =
        ready(chosen)
            ? place_of(*chosen)
            : DestinationPlace{
                  .key = EngineKey::local().text(),
                  .name = engineName(EngineKey::local()),
                  .load =
                      [](DestinationPlace::LoadCompletion done) {
                          done({}, tr("this computer's engine is not reached"));
                      },
                  .save =
                      [](persistence::SavedDestinationProfile, DestinationPlace::Completion done) {
                          done(tr("this computer's engine is not reached"));
                      },
                  .remove =
                      [](core::StableId, DestinationPlace::Completion done) {
                          done(tr("this computer's engine is not reached"));
                      },
                  .folders = {},
              };
    const bool elsewhere =
        !destinations.key.isEmpty() && destinations.key != EngineKey::local().text();
    // This computer's, for copying to an engine whose mount reaches them.
    if (ready(&localEngine())) {
        offThread(
            this, [work = localEngine().file_work] { return work->destinations(); },
            [this](auto listed) {
                if (listed) {
                    local_destinations_ = std::move(*listed);
                }
            });
    }
    return OutputProfileStore{
        .load =
            [persistence_service, unavailable,
             load_destinations = destinations.load](OutputProfileStore::LoadCompletion completion) {
                if (!persistence_service) {
                    completion({}, {}, unavailable);
                    return;
                }
                // The naming layouts are Melody's; the
                // destinations, the engine's.
                persistence_service->loadOutputProfiles(
                    [load_destinations, completion = std::move(completion)](
                        std::vector<persistence::SavedOutputLayoutProfile> layouts,
                        std::vector<persistence::SavedDestinationProfile>, QString error) mutable {
                        if (!error.isEmpty()) {
                            completion(std::move(layouts), {}, error);
                            return;
                        }
                        load_destinations(
                            [layouts = std::move(layouts), completion = std::move(completion)](
                                std::vector<persistence::SavedDestinationProfile> there,
                                QString failed) mutable {
                                completion(std::move(layouts), std::move(there), failed);
                            });
                    });
            },
        .save_layout =
            [persistence_service, unavailable](persistence::SavedOutputLayoutProfile profile,
                                               OutputProfileStore::Completion completion) {
                if (!persistence_service) {
                    completion(unavailable);
                    return;
                }
                persistence_service->saveOutputLayoutProfile(
                    std::move(profile),
                    [completion = std::move(completion)](QString error) { completion(error); });
            },
        .remove_layout =
            [persistence_service, unavailable](core::StableId id,
                                               OutputProfileStore::Completion completion) {
                if (!persistence_service) {
                    completion(unavailable);
                    return;
                }
                persistence_service->removeOutputLayoutProfile(
                    id, [completion = std::move(completion)](QString error) { completion(error); });
            },
        .save_destination = destinations.save,
        .remove_destination = destinations.remove,
        .destinations_on = elsewhere ? destinations.name : QString{},
        .destinations_key = destinations.key,
        .places = std::move(places),
    };
}

// This computer's move destinations were kept in Melody's presets;
// its engine keeps them now, as every engine keeps its own. Moved once, when
// the engine is first reached: each one it has not by name is saved there,
// then let go of here.
void Workspace::moveDestinationsToEngine(std::shared_ptr<engine::RemoteFileWork> work) {
    if (persistence_ == nullptr || !work) {
        return;
    }
    const QPointer<Workspace> self{this};
    persistence_->loadOutputProfiles(
        [self, work](std::vector<persistence::SavedOutputLayoutProfile>,
                     std::vector<persistence::SavedDestinationProfile> here, const QString& error) {
            if (!self || !error.isEmpty() || here.empty()) {
                return;
            }
            offThread(
                self.data(),
                [work, here = std::move(here)] {
                    std::vector<core::StableId> moved;
                    const auto there = work->destinations();
                    if (!there) {
                        return moved;
                    }
                    for (const auto& destination : here) {
                        const auto known =
                            std::ranges::any_of(*there, [&destination](const auto& kept) {
                                return kept.profile.name == destination.profile.name;
                            });
                        if (known || work->save_destination(destination)) {
                            moved.push_back(destination.id);
                        }
                    }
                    return moved;
                },
                [self](const std::vector<core::StableId>& moved) {
                    if (!self || self->persistence_ == nullptr) {
                        return;
                    }
                    for (const auto& id : moved) {
                        self->persistence_->removeDestinationProfile(id);
                    }
                });
        });
}

void Workspace::applyCommittedMetadata(const operations::MetadataCommitResult& result) {
    // The same commit boundary carries text-only and embedded-artwork writes.
    // Cached misses and previous covers must not survive either path.
    invalidateArtwork(result.source_raw_path);
    refreshLocalLibrary();
    // An engine names what it wrote and leaves the tags in the
    // file; the rows read them again from there.
    if (result.document == metadata::MetadataDocument{}) {
        readRowsAgain(result.source_raw_path);
        return;
    }
    for (auto& tab : list_tabs_) {
        auto applied = tab->model->applyCommittedMetadata(result.source_raw_path, result.document,
                                                          result.published_revision);
        if (!applied) {
            view_->showMessage(QStringLiteral("Metadata view refresh needs attention: %1")
                                   .arg(displayText(applied.error().message)),
                               8'000);
            continue;
        }
        if (*applied > 0U) {
            syncArtwork(*tab);
        }
    }
}

void Workspace::applyCommittedCueReplayGain(const operations::CueReplayGainCommitResult& result) {
    refreshLocalLibrary();
    const auto to_updates = [](const std::vector<operations::CueReplayGainAppliedField>& fields) {
        std::vector<LocalListModel::CueReplayGainFieldUpdate> updates;
        updates.reserve(fields.size());
        for (const auto& field : fields) {
            updates.push_back({.display_name = field.display_name,
                               .canonical_name = field.canonical_name,
                               .value = field.value});
        }
        return updates;
    };
    // Album REMs live in the sheet header and project onto every logical
    // track of the sheet, planned or not.
    std::string sheet_prefix{"cue-v1"};
    sheet_prefix.push_back('\0');
    sheet_prefix += result.raw_cue_path;
    sheet_prefix.push_back('\0');
    const auto album_updates = to_updates(result.album_fields);
    for (auto& tab : list_tabs_) {
        if (!album_updates.empty()) {
            static_cast<void>(tab->model->applyCueReplayGain(sheet_prefix, true, album_updates));
        }
        for (const auto& track : result.tracks) {
            const auto track_updates = to_updates(track.fields);
            if (track_updates.empty()) {
                continue;
            }
            static_cast<void>(tab->model->applyCueReplayGain(
                cue_track_logical_reference(result.raw_cue_path, track.file_index,
                                            track.track_index),
                false, track_updates));
        }
    }
}

void Workspace::applyCommittedLoudnessSidecar(
    const operations::LoudnessSidecarCommitResult& result) {
    refreshLocalLibrary();
    for (const auto& entry : result.entries) {
        std::vector<LocalListModel::CueReplayGainFieldUpdate> updates;
        updates.reserve(entry.fields.size());
        for (const auto& field : entry.fields) {
            updates.push_back({.display_name = field.display_name,
                               .canonical_name = field.canonical_name,
                               .value = field.value});
        }
        if (updates.empty()) {
            continue;
        }
        const LocalListModel::SidecarRowIdentity identity{
            .stream_index = entry.identity.stream_index,
            .subsong_index = entry.identity.subsong_index,
            .start_sample = entry.identity.start_sample,
            .end_sample = entry.identity.end_sample,
        };
        for (auto& tab : list_tabs_) {
            static_cast<void>(
                tab->model->applySidecarLoudness(result.raw_audio_path, identity, updates));
        }
    }
}

void Workspace::applyCommittedRelocation(const operations::FilePublicationCommitResult& result) {
    queueEngineRelocation(result.source_raw_path, result.target_raw_path);
    refreshLocalLibrary();
    for (auto& tab : list_tabs_) {
        auto applied =
            tab->model->applyCommittedRelocation(result.source_raw_path, result.target_raw_path,
                                                 result.source_revision, result.target_revision);
        if (!applied) {
            view_->showMessage(QStringLiteral("File-path view refresh needs attention: %1")
                                   .arg(displayText(applied.error().message)),
                               8'000);
            continue;
        }
        if (*applied > 0U) {
            syncArtwork(*tab);
        }
    }
    const auto update_request = [&](LocalTrackRow& row) {
        if (row.raw_path == result.source_raw_path) {
            row.raw_path = result.target_raw_path;
            row.source_revision = result.target_revision;
        }
    };
    playback_.requests.updateSources(update_request);
    view_->refreshUpNext();
    if (playback_.anchors.source.raw_path == result.source_raw_path) {
        playback_.anchors.source.raw_path = result.target_raw_path;
    }
    // The engine's queue names files by path. Identities are unchanged by a
    // move, but what each plays is not: the sync sends the moved entries as
    // updates.
    engine_requests_.reset();
    syncEngineQueue();
    syncEngineRequests();
}

void Workspace::applyCommittedPublicationMetadata(
    const operations::FilePublicationCommitResult& result,
    const metadata::MetadataDocument& document) {
    bool applied_any = false;
    for (auto& tab : list_tabs_) {
        auto applied = tab->model->applyCommittedMetadata(result.target_raw_path, document,
                                                          result.target_revision);
        if (!applied) {
            view_->showMessage(QStringLiteral("Published metadata view refresh needs attention: %1")
                                   .arg(displayText(applied.error().message)),
                               8'000);
            continue;
        }
        applied_any = applied_any || *applied > 0U;
    }
    // Written with its move, a cover may be new: a miss cached before -- the
    // file had none -- must not outlive it, as with a write in place.
    if (applied_any) {
        invalidateArtwork(result.target_raw_path);
    }
}
void Workspace::readRowsAgain(std::string raw_path) {
    rows_to_read_.insert(std::move(raw_path));
    if (row_reads_scheduled_) {
        return;
    }
    row_reads_scheduled_ = true;
    // An Apply commits file after file: read together, a moment after.
    QTimer::singleShot(150, this, [this] {
        row_reads_scheduled_ = false;
        flushRowReads();
    });
}

void Workspace::flushRowReads() {
    const auto wanted = std::exchange(rows_to_read_, {});
    // Each list's rows are read from the engine the list is of.
    std::map<EngineKey, std::vector<std::string>> by_engine;
    for (const auto& tab : list_tabs_) {
        auto& paths = by_engine[EngineKey::of(tab->document)];
        for (const auto& row : tab->model->rows()) {
            if (wanted.contains(row.raw_path) && !std::ranges::contains(paths, row.raw_path)) {
                paths.push_back(row.raw_path);
            }
        }
    }
    for (auto& [key, engine_paths] : by_engine) {
        auto work = fileWorkOf(key);
        if (engine_paths.empty() || !work) {
            continue;
        }
        using Reads = std::vector<std::pair<std::string, metadata::LocalMetadataRead>>;
        auto* watcher = new QFutureWatcher<Reads>(this);
        connect(watcher, &QFutureWatcher<Reads>::finished, this, [this, watcher, key] {
            watcher->deleteLater();
            const auto reads = watcher->result();
            for (const auto& tab : list_tabs_) {
                if (EngineKey::of(tab->document) != key) {
                    continue;
                }
                for (const auto& [path, read] : reads) {
                    static_cast<void>(tab->model->applyCommittedMetadata(path, read.document,
                                                                         read.source_revision));
                }
            }
            // Read again because they were written: a cover may be new, and
            // a miss cached before must not outlive it -- under the album as
            // the files now name it.
            std::set<std::string> written;
            for (const auto& [path, read] : reads) {
                written.insert(path);
            }
            invalidateArtwork(written);
            if (!reads.empty()) {
                schedulePersist();
            }
        });
        watcher->setFuture(QtConcurrent::run([access = work->access(),
                                              paths = std::move(engine_paths)] {
            Reads reads;
            for (std::size_t first = 0U; first < paths.size();
                 first += metadata::metadata_capture_batch) {
                const auto last = std::min(paths.size(), first + metadata::metadata_capture_batch);
                const std::vector<std::string> batch{
                    paths.begin() + static_cast<std::ptrdiff_t>(first),
                    paths.begin() + static_cast<std::ptrdiff_t>(last)};
                std::vector<core::Result<metadata::LocalMetadataRead>> results;
                if (access.read_many) {
                    auto asked = access.read_many(batch, {});
                    if (!asked) {
                        break;
                    }
                    results = std::move(*asked);
                } else {
                    for (const auto& path : batch) {
                        results.push_back(access.read(path, {}));
                    }
                }
                for (std::size_t index = 0U; index < results.size() && index < batch.size();
                     ++index) {
                    if (results[index]) {
                        reads.emplace_back(batch[index], std::move(*results[index]));
                    }
                }
            }
            return reads;
        }));
    }
}

} // namespace trackknife::bench
