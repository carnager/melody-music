// SPDX-License-Identifier: GPL-3.0-only

// What the file tools are given -- the engine that does the work,
// the stores their choices are kept in -- and how this workspace follows
// what they changed. The window's tag editor, ReplayGain and converter
// are opened with it.

#include "trackknife/engine/remote_file_work.hpp"
#include "workspace/tagger_services.hpp"
#include "workspace/workspace.hpp"

#include "bench/bench_main_window_helpers.hpp"
#include "bench/post_back.hpp"
#include "trackknife/core/sha256.hpp"
#include "trackknife/formats/cue_sheet.hpp"
#include "trackknife/metadata/local_reader.hpp"
#include "trackknife/operations/file_publication_apply.hpp"
#include "trackknife/operations/metadata_commit.hpp"
#include "trackknife/persistence/saved_transformation.hpp"
#include "workspace/convert_job.hpp"
#include "workspace/library_browser.hpp"
#include "workspace/preset_service.hpp"
#include "workspace/workspace_view.hpp"

#include <QDebug>
#include <QPointer>
#include <QTimer>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <array>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <set>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <unordered_set>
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
    const auto asked = fileWorkOf(engine);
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
        if (row.technicals) {
            item.codec = row.technicals->codec;
            item.sample_rate = row.technicals->sample_rate;
            item.bit_rate = row.technicals->bit_rate;
        }
        if (asked) {
            item.probe = [asked, path = row.raw_path](const core::CancellationToken& cancellation) {
                return asked->probe(path, cancellation);
            };
        }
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

// A store may outlive the window that supplied it. Each preset method
// takes its completion last, with an empty value on a failed load.
template <class... Args>
auto presetAction(PresetService* service, void (PresetService::*method)(Args...)) {
    return [service = QPointer{service}, method](Args... args) {
        if (service) {
            std::invoke(method, *service, std::move(args)...);
            return;
        }
        auto& done = std::get<sizeof...(Args) - 1>(std::tie(args...));
        if (done) {
            const auto unavailable = QStringLiteral("Melody persistence is unavailable");
            if constexpr (std::is_invocable_v<decltype(done), QString>) {
                done(unavailable);
            } else {
                done({}, unavailable);
            }
        }
    };
}

// Naming layouts belong to Melody. Destinations belong to the engine
// that receives the files, always this computer for the converter.
OutputProfileStore::Loader profileLoader(PresetService* service,
                                         DestinationPlace::Loader destinations) {
    return [load = presetAction(service, &PresetService::loadOutputProfiles),
            destinations = std::move(destinations)](OutputProfileStore::LoadCompletion done) {
        load([destinations, done = std::move(done)](auto layouts, QString error) mutable {
            if (!error.isEmpty()) {
                done(std::move(layouts), {}, error);
                return;
            }
            destinations([layouts = std::move(layouts),
                          done = std::move(done)](auto there, QString failed) mutable {
                done(std::move(layouts), std::move(there), failed);
            });
        });
    };
}

} // namespace

OutputProfileStore::Loader Workspace::convertProfiles() {
    auto destinations = [self = QPointer{this}](DestinationPlace::LoadCompletion done) {
        auto work = self ? self->fileWorkOf(EngineKey::local()) : nullptr;
        if (!work) {
            done({}, {});
            return;
        }
        // Conversion can still use a folder picked in the dialog.
        offThread(
            self.data(), [work] { return work->destinations(); },
            [done = std::move(done)](auto listed) {
                done(listed ? std::move(*listed)
                            : std::vector<persistence::SavedDestinationProfile>{},
                     {});
            });
    };
    return profileLoader(preset_service_, std::move(destinations));
}

ConvertPresetStore Workspace::convertPresets() {
    return ConvertPresetStore{
        .load = presetAction(preset_service_, &PresetService::loadEncoderPresets),
        .save = presetAction(preset_service_, &PresetService::saveEncoderPreset),
        .remove = presetAction(preset_service_, &PresetService::removeEncoderPreset),
    };
}

std::span<const std::string_view> taggerFields() { return std::span{default_metadata_fields}; }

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

// A file of this computer's sent to the library elsewhere: moved into
// the outbox by the tagger, sent from there, and kept while that tagger
// is open -- taken back there on its undo, let go of here when it
// closes. By the journal id of the move into the outbox.
struct SentToLibrary {
    std::shared_ptr<engine::RemoteFileWork> library;
    std::string target;
    core::LocalSourceRevision revision;
    std::string outbox_path;
};
class SentLedger final {
  public:
    // On their way, until `settle`: an undo asked for meanwhile waits, or
    // the library would keep a copy of what is put back here.
    void sending(const std::vector<core::StableId>& journals);
    void settle(const std::vector<core::StableId>& journals);
    void awaitSettled(const std::vector<operations::UndoRequest>& requests);
    void put(const core::StableId& journal, SentToLibrary sent);
    [[nodiscard]] std::optional<SentToLibrary> take(const core::StableId& journal);
    // The outbox copies of these, let go of; one still on its way is let
    // go of when it arrives (letGoLate).
    [[nodiscard]] std::vector<std::string>
    letGo(const std::vector<operations::UndoRequest>& requests);
    [[nodiscard]] std::vector<std::string> letGoLate();

  private:
    std::mutex mutex_;
    std::condition_variable settled_;
    std::set<core::StableId> sending_;
    std::map<core::StableId, SentToLibrary> sent_;
    std::set<core::StableId> released_;
    std::vector<std::string> late_;
};

namespace {
// Each tagger apply keeps undo copies until the editor closes.
auto taggerApplier(std::shared_ptr<engine::RemoteFileWork> work, auto method) {
    return [work = std::move(work), method] {
        return [work, method](const auto& plan, const auto& progress, const auto& cancellation) {
            return std::invoke(method, *work, plan, progress, cancellation, true);
        };
    };
}

std::vector<const operations::MetadataCommitResult*>
committedTags(const std::vector<operations::MetadataApplySourceResult>& sources) {
    std::vector<const operations::MetadataCommitResult*> commits;
    for (const auto& source : sources) {
        if (source.commit) {
            commits.push_back(&*source.commit);
        }
    }
    return commits;
}
} // namespace

namespace {
// On a worker. `workspace` may be gone: the engine is told all the same.
void releaseSent(const std::shared_ptr<engine::RemoteFileWork>& work,
                 const QPointer<Workspace>& workspace, const std::vector<std::string>& sent) {
    if (!sent.empty() && work->release_sent(sent)) {
        postBack(workspace, [workspace, sent] { workspace->dropSentRows(sent); });
    }
}

TaggerOpening editorServices(PresetService* presets, const EngineKey& work_engine,
                             const std::shared_ptr<engine::RemoteFileWork>& work,
                             OutputProfileStore profiles, const std::shared_ptr<SentLedger>& ledger,
                             const QPointer<Workspace>& workspace) {
    return TaggerOpening{
        .services = TaggerServices{
            // The tagger keeps what its writes replace, to undo
            // them while it is open.
            .plan_applier_factory = taggerApplier(work, &engine::RemoteFileWork::apply),
            .apply_observer = {},
            .transformation_store =
                MetadataTransformationStore{
                    .load = presetAction(presets, &PresetService::loadMetadataTransformationChains),
                    .save = presetAction(presets, &PresetService::saveMetadataTransformationChain),
                    .remove =
                        presetAction(presets, &PresetService::removeMetadataTransformationChain),
                },
            .output_profile_store = std::move(profiles),
            .file_plan_applier_factory = taggerApplier(work, &engine::RemoteFileWork::publish),
            .file_apply_observer = {},
            .layout_store =
                MetadataDialogLayoutStore{
                    .load = presetAction(presets, &PresetService::loadUiState),
                    .save = presetAction(presets, &PresetService::saveUiState),
                },
            .musicbrainz = engineLookupService(work, presets),
            .tools = engineFileWorkTools(work),
            .library_elsewhere = {},
            .undo = [work, ledger](std::vector<operations::UndoRequest> requests,
                                   const core::CancellationToken& cancellation)
                -> core::Result<std::vector<operations::UndoOutcome>> {
                if (!work) {
                    return core::fail(core::ErrorCode::unsupported, "No engine to undo the write");
                }
                // A file sent to the library is taken back there first; one
                // that cannot be -- changed since -- stays where it went.
                ledger->awaitSettled(requests);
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
                [work, ledger, workspace](std::vector<operations::UndoRequest> requests,
                                          std::vector<std::string> converted) {
                    if (!work) {
                        return;
                    }
                    // What was sent goes from the outbox now: the library
                    // has it, and there is no undo left to put it back.
                    auto sent = ledger->letGo(requests);
                    // Off the window's thread, and whether or not it is
                    // still there: the engine is told when it can be.
                    static_cast<void>(QtConcurrent::run(
                        [work, workspace, requests = std::move(requests), sent = std::move(sent),
                         converted = std::move(converted)] {
                            releaseSent(work, workspace, sent);
                            if (!requests.empty()) {
                                static_cast<void>(work->release_undo_copies(requests));
                            }
                            for (const auto& held : converted) {
                                static_cast<void>(work->discard_converted(held));
                            }
                        }));
                },
            // Converted where the files are, with Melody's preset.
            .convert = [work](std::vector<engine::ConvertTrack> tracks,
                              convert::EncoderPreset preset, std::string held,
                              std::function<void(std::size_t, std::size_t)> report,
                              const core::CancellationToken& cancellation)
                -> core::Result<engine::ConvertedFiles> {
                if (!work) {
                    return core::fail(core::ErrorCode::unsupported,
                                      "No engine to convert the files");
                }
                return work->convert_held(tracks, preset, held, report, cancellation);
            },
            .load_encoder_presets = presetAction(presets, &PresetService::loadEncoderPresets),
            .folder_tops =
                [work, presets](std::vector<std::string> folders, auto done) {
                    if (work) {
                        offThread(
                            presets,
                            [work, folders = std::move(folders)] {
                                return work->folder_tops(folders);
                            },
                            std::move(done));
                    }
                },
        },
        .artwork_applier = taggerApplier(work, &engine::RemoteFileWork::artwork_apply),
        .artwork_observer = {},
        .engine = work_engine,
    };
}

} // namespace

TaggerOpening Workspace::taggerServices(std::shared_ptr<engine::RemoteFileWork> work) {
    // The engine holding the files does all the work on them. One
    // elsewhere moves files to its own destinations; this computer's go to
    // the library elsewhere through its outbox, and are sent from there.
    const auto* work_link = linkOfWork(work.get());
    const bool elsewhere = work_link == nullptr || !work_link->key.isLocal();
    const auto work_engine = work_link != nullptr ? work_link->key : EngineKey::local();
    auto ledger = std::make_shared<SentLedger>();
    auto opening = editorServices(preset_service_, work_engine, work,
                                  buildOutputProfileStore(work_engine), ledger, this);
    opening.services.apply_observer = metadataApplyObserver();
    opening.services.file_apply_observer =
        [this, elsewhere, work_engine, work,
         ledger](const operations::FilePublicationApplyResult& result) {
            auto committed = false;
            // Moved on this computer: what went into the outbox is
            // sent on to the library.
            std::vector<operations::FilePublicationCommitResult> moved_here;
            for (const auto& source : result.sources) {
                if (source.metadata_commit) {
                    applyCommittedMetadata({&*source.metadata_commit});
                    committed = true;
                }
                if (!source.commit) {
                    continue;
                }
                applyCommittedRelocation(*source.commit, elsewhere ? work_engine : EngineKey{});
                if (!elsewhere) {
                    moved_here.push_back(*source.commit);
                }
                if (source.published_metadata) {
                    const auto& move = *source.commit;
                    const LocalListModel::PublishedTags tags{*source.published_metadata,
                                                             move.target_revision};
                    if (applyTagsToLists({{move.target_raw_path, tags}}, true)) {
                        invalidateArtwork(move.target_raw_path);
                    }
                } else {
                    readRowsAgain(source.commit->target_raw_path);
                }
                committed = true;
            }
            sendToLibrary(std::move(moved_here), work, ledger);
            if (committed) {
                schedulePersist();
            }
        };
    opening.services.library_elsewhere =
        elsewhere ? std::function<std::vector<TaggerServices::LibraryFolder>()>{} : [this] {
            std::vector<TaggerServices::LibraryFolder> folders;
            const auto* library = libraryElsewhere();
            if (library == nullptr || !library->browser) {
                return folders;
            }
            const auto name =
                library->catalogue != nullptr ? library->catalogue->name() : QString{};
            for (auto& root : library->browser->rootPaths()) {
                auto here = outboxFolderOf(root);
                folders.push_back(
                    {.engine = name, .root = std::move(root), .here = std::move(here)});
            }
            return folders;
        };
    opening.artwork_observer = [this](const operations::ArtworkApplyResult& result) {
        if (applyCommittedMetadata(committedTags(result.sources))) {
            schedulePersist();
        }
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
    std::vector<core::StableId> journals;
    journals.reserve(journal_of.size());
    for (const auto& [path, journal] : journal_of) {
        journals.push_back(journal);
    }
    ledger->sending(journals);
    const auto name = engineName(library->key);
    view_->showMessage(
        tr("Sending %n file(s) to %1's library…", nullptr, static_cast<int>(files.size()))
            .arg(name),
        0);
    offThread(
        this,
        [work, ledger, files, journal_of, journals, library_work = library->file_work,
         address = library->setting.address.toStdString(),
         password = library->password.toStdString()] {
            auto sent = work->send(files, address, password, {}, {});
            if (sent) {
                for (const auto& file : sent->sent) {
                    if (const auto at = journal_of.find(file.raw_path); at != journal_of.end()) {
                        ledger->put(at->second, SentToLibrary{.library = library_work,
                                                              .target = file.target,
                                                              .revision = file.revision,
                                                              .outbox_path = file.raw_path});
                    }
                }
            }
            ledger->settle(journals);
            return sent;
        },
        [this, workspace = QPointer{this}, work, ledger, files, journal_of, name](auto sent) {
            std::vector<operations::UndoRequest> back;
            QString reason;
            if (!sent) {
                reason = QString::fromStdString(sent.error().message);
                for (const auto& [path, journal] : journal_of) {
                    back.push_back(
                        {.kind = operations::UndoKind::publication, .journal_id = journal});
                }
            } else {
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
                static_cast<void>(QtConcurrent::run([work, workspace, late = std::move(late)] {
                    releaseSent(work, workspace, late);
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

void Workspace::dropSentRows(const std::vector<std::string>& raw_paths) {
    const std::unordered_set<std::string_view> gone(raw_paths.begin(), raw_paths.end());
    const auto playing =
        localPlayback() != nullptr ? localPlayback()->state().entry.toStdString() : std::string{};
    for (const auto& tab : list_tabs_) {
        // As the engine does: a saved list is not shortened unasked, and what
        // plays stays.
        if (tab->queue_view || !EngineKey::of(tab->document).isLocal() ||
            tab->document.kind == persistence::ListKind::saved) {
            continue;
        }
        auto rows = tab->model->rows();
        if (std::erase_if(rows, [&](const LocalTrackRow& row) {
                return gone.contains(row.raw_path) && row.entry_id.to_string() != playing;
            }) == 0U) {
            continue;
        }
        tab->model->replaceRows(std::move(rows));
        markTabDirty(*tab);
        syncArtwork(*tab);
    }
}

namespace {
EngineFolderLister taggerFolders(QObject* context,
                                 const std::shared_ptr<engine::RemoteFileWork>& work) {
    EngineFolderLister lister;
    // Browsing goes into folders that are links too, said as such.
    lister.list = [context, work](std::string path, EngineFolderListingCompletion done) {
        offThread(
            context, [work, path] { return work->folders(path, true); },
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
    lister.make = [context, work](std::string path, std::string name,
                                  EngineFolderMadeCompletion done) {
        offThread(
            context, [work, path, name] { return work->make_folder(path, name); },
            [done = std::move(done)](auto made) { done(std::move(made)); });
    };
    return lister;
}
} // namespace

EngineFolderLister
Workspace::engineFolderLister(const std::shared_ptr<engine::RemoteFileWork>& work) {
    return taggerFolders(this, work);
}

namespace {
MetadataPropertiesSource taggerSource(const LocalTrackRow& row, QString label) {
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
    const auto logical_identity = logical ? std::optional{row.logicalIdentity()} : std::nullopt;
    // The file is read in the background, what the row holds shown
    // meanwhile -- always, whether its list has read it yet or not. A row's
    // revision and tags are of the file as it was when the row learned
    // them, and the file may have changed since, through another tagger
    // or another window: the draft must start from the file.
    const auto to_read = !logical;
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
        .codec = row.technicals ? row.technicals->codec : std::string{},
    };
}
} // namespace

MetadataPropertiesSourceReader taggerFileSources(std::vector<LocalTrackRow> files) {
    // files.open returns bare paths for ordinary tracks. Read their tags
    // even though they never passed through a playlist's background probe.
    return [files = std::make_shared<const std::vector<LocalTrackRow>>(std::move(files))](
               std::size_t index) -> std::optional<MetadataPropertiesSource> {
        if (index >= files->size())
            return std::nullopt;
        const auto& row = files->at(index);
        return taggerSource(row, row.title.empty()
                                     ? displayText(core::display_raw_path(row.raw_path))
                                     : displayText(row.title));
    };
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
        return taggerSource(row, std::move(label));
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
        auto committed = applyCommittedMetadata(committedTags(result.sources));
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

const EngineLink* Workspace::linkOfWork(const engine::RemoteFileWork* const work) const {
    for (const auto& candidate : engines_) {
        if (candidate->file_work.get() == work) {
            return candidate.get();
        }
    }
    return nullptr;
}

void SentLedger::sending(const std::vector<core::StableId>& journals) {
    const std::lock_guard guard{mutex_};
    sending_.insert(journals.begin(), journals.end());
}

void SentLedger::settle(const std::vector<core::StableId>& journals) {
    {
        const std::lock_guard guard{mutex_};
        for (const auto& journal : journals) {
            sending_.erase(journal);
        }
    }
    settled_.notify_all();
}

void SentLedger::awaitSettled(const std::vector<operations::UndoRequest>& requests) {
    std::unique_lock guard{mutex_};
    settled_.wait(guard, [&] {
        return std::ranges::none_of(requests, [this](const operations::UndoRequest& request) {
            return sending_.contains(request.journal_id);
        });
    });
}

void SentLedger::put(const core::StableId& journal, SentToLibrary sent) {
    const std::lock_guard guard{mutex_};
    if (released_.erase(journal) > 0U) {
        late_.push_back(std::move(sent.outbox_path));
        return;
    }
    sent_.insert_or_assign(journal, std::move(sent));
}

std::optional<SentToLibrary> SentLedger::take(const core::StableId& journal) {
    const std::lock_guard guard{mutex_};
    auto found = sent_.extract(journal);
    return found.empty() ? std::nullopt : std::optional{std::move(found.mapped())};
}

std::vector<std::string> SentLedger::letGo(const std::vector<operations::UndoRequest>& requests) {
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

std::vector<std::string> SentLedger::letGoLate() {
    const std::lock_guard guard{mutex_};
    return std::exchange(late_, {});
}

namespace {
DestinationPlace destinationPlace(QObject* context, const EngineKey& key, const QString& name,
                                  const std::shared_ptr<engine::RemoteFileWork>& work) {
    return DestinationPlace{
        .key = key.text(),
        .name = name,
        .load =
            [context, work](DestinationPlace::LoadCompletion done) {
                offThread(
                    context, [work] { return work->destinations(); },
                    [done = std::move(done)](auto listed) {
                        if (!listed) {
                            done({}, QString::fromStdString(listed.error().message));
                            return;
                        }
                        done(std::move(*listed), {});
                    });
            },
        .save =
            [context, work](persistence::SavedDestinationProfile profile,
                            DestinationPlace::Completion done) {
                offThread(
                    context, [work, profile] { return work->save_destination(profile); },
                    [done = std::move(done)](auto saved) { done(failure(saved)); });
            },
        .remove =
            [context, work](core::StableId id, DestinationPlace::Completion done) {
                offThread(
                    context, [work, id] { return work->remove_destination(id); },
                    [done = std::move(done)](auto removed) { done(failure(removed)); });
            },
        // This computer's folders are chosen in its own file dialog.
        .folders = key.isLocal() ? EngineFolderLister{} : taggerFolders(context, work),
    };
}

OutputProfileStore profileStore(PresetService* presets, DestinationPlace destinations,
                                std::vector<DestinationPlace> places) {
    const bool elsewhere =
        !destinations.key.isEmpty() && destinations.key != EngineKey::local().text();
    return OutputProfileStore{
        .load = profileLoader(presets, std::move(destinations.load)),
        .save_layout = presetAction(presets, &PresetService::saveOutputLayoutProfile),
        .remove_layout = presetAction(presets, &PresetService::removeOutputLayoutProfile),
        .save_destination = destinations.save,
        .remove_destination = destinations.remove,
        .destinations_on = elsewhere ? destinations.name : QString{},
        .destinations_key = destinations.key,
        .places = std::move(places),
    };
}

} // namespace

TaggerOpening standaloneTagger(PresetService& presets,
                               const std::shared_ptr<engine::RemoteFileWork>& work) {
    const auto key = EngineKey::local();
    auto place = destinationPlace(&presets, key, QObject::tr("this computer"), work);
    auto opening = editorServices(&presets, key, work, profileStore(&presets, place, {place}),
                                  std::make_shared<SentLedger>(), {});
    opening.services.choices_group = QStringLiteral("tagger/actions");
    return opening;
}

OutputProfileStore Workspace::buildOutputProfileStore(const EngineKey& destinations_of) {
    const auto place_of = [this](const EngineLink& engine) {
        return destinationPlace(this, engine.key, engineName(engine.key), engine.file_work);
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
    return profileStore(preset_service_, std::move(destinations), std::move(places));
}

bool Workspace::applyCommittedMetadata(
    const std::vector<const operations::MetadataCommitResult*>& commits) {
    if (commits.empty()) {
        return false;
    }
    // Forget the old album keys together before any row changes album.
    std::set<std::string> written;
    LocalListModel::MetadataByPath updates;
    for (const auto* commit : commits) {
        const auto& path = commit->source_raw_path;
        written.insert(path);
        if (view_) {
            view_->metadataCommitted(path);
        }
        // Some engines return only the path and revision.
        if (commit->document == metadata::MetadataDocument{}) {
            readRowsAgain(path);
        } else {
            updates.erase(path);
            updates.emplace(
                path, LocalListModel::PublishedTags{commit->document, commit->published_revision});
        }
    }
    invalidateArtwork(written);
    refreshLocalLibrary();
    if (!updates.empty()) {
        applyTagsToLists(updates, false);
    }
    return true;
}

bool Workspace::applyTagsToLists(const LocalListModel::MetadataByPath& updates, bool published) {
    bool visible = false;
    for (auto& tab : list_tabs_) {
        const auto result = tab->model->applyReadMetadata(updates);
        if (result.issue && view_) {
            const auto message =
                published ? QStringLiteral("Published metadata view refresh needs attention: %1")
                          : QStringLiteral("Metadata view refresh needs attention: %1");
            view_->showMessage(message.arg(displayText(result.issue->message)), 8'000);
        }
        if (result.visible != 0U) {
            visible = true;
            if (!published) {
                syncArtwork(*tab);
            }
        }
    }
    return visible;
}

void Workspace::applyCommittedCueReplayGain(const operations::CueReplayGainCommitResult& result) {
    refreshLocalLibrary();
    for (auto& tab : list_tabs_) {
        tab->model->applyCueReplayGain(result);
    }
}

void Workspace::applyCommittedLoudnessSidecar(
    const operations::LoudnessSidecarCommitResult& result) {
    refreshLocalLibrary();
    for (auto& tab : list_tabs_) {
        tab->model->applySidecarLoudness(result);
    }
}

void Workspace::applyCommittedRelocation(const operations::FilePublicationCommitResult& result,
                                         const EngineKey& only) {
    if (only.isNull()) {
        queueEngineRelocation(result.source_raw_path, result.target_raw_path);
        refreshLocalLibrary();
    }
    for (auto& tab : list_tabs_) {
        if (!only.isNull() && EngineKey::of(tab->document) != only) {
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
    if (only.isNull()) {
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
    }
    // The engine's queue names files by path. Identities are unchanged by a
    // move, but what each plays is not: the sync sends the moved entries as
    // updates.
    syncEngineQueue();
    syncEngineRequests(true);
}

void Workspace::readRowsAgain(std::string raw_path) {
    if (rows_to_read_.empty()) {
        QTimer::singleShot(150, this, &Workspace::flushRowReads);
    }
    rows_to_read_.insert(std::move(raw_path));
}

void Workspace::flushRowReads() {
    const auto wanted = std::exchange(rows_to_read_, {});
    // Each list's rows are read from the engine the list is of.
    struct Pending {
        std::set<std::string_view> seen;
        std::vector<std::string> paths;
    };
    std::map<EngineKey, Pending> by_engine;
    for (const auto& tab : list_tabs_) {
        auto& pending = by_engine[EngineKey::of(tab->document)];
        tab->model->visitSourcePaths([&](const std::string& path) {
            if (wanted.contains(path) && pending.seen.insert(path).second) {
                pending.paths.push_back(path);
            }
        });
    }
    for (auto& [key, pending] : by_engine) {
        auto work = fileWorkOf(key);
        if (pending.paths.empty() || !work) {
            continue;
        }
        using Reads = std::vector<metadata::LocalMetadataRead>;
        offThread(
            this,
            [work, paths = std::move(pending.paths)] {
                Reads reads;
                // Keep successful reads even if the engine leaves mid-refresh.
                static_cast<void>(metadata::read_metadata_batches(
                    paths, work->access(), {},
                    [&reads](std::size_t, core::Result<metadata::LocalMetadataRead> read) {
                        if (read) {
                            reads.push_back(std::move(*read));
                        }
                    }));
                return reads;
            },
            [this, key](const Reads& reads) {
                if (reads.empty()) {
                    return;
                }
                LocalListModel::MetadataByPath updates;
                updates.reserve(reads.size());
                std::set<std::string> written;
                for (const auto& read : reads) {
                    updates.emplace(read.raw_path, LocalListModel::PublishedTags{
                                                       read.document, read.source_revision});
                    written.insert(read.raw_path);
                }
                for (const auto& tab : list_tabs_) {
                    if (EngineKey::of(tab->document) == key) {
                        tab->model->applyReadMetadata(updates);
                    }
                }
                // A cover miss under the new album name must not outlive a write.
                invalidateArtwork(written);
                schedulePersist();
            });
    }
}

} // namespace trackknife::bench
