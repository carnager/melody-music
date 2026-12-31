// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "bench/artwork_services.hpp"
#include "bench/engine_key.hpp"
#include "bench/file_work_tools.hpp"
#include "bench/musicbrainz_lookup.hpp"
#include "bench/output_profile_store.hpp"
#include "bench/replaygain_scan.hpp"
#include "trackknife/engine/convert_wire.hpp"
#include "trackknife/operations/file_publication_apply.hpp"
#include "trackknife/operations/metadata_apply.hpp"
#include "trackknife/operations/preparation_plan.hpp"
#include "trackknife/operations/undo.hpp"
#include "trackknife/persistence/saved_presets.hpp"
#include "workspace/file_work_types.hpp"

#include <QByteArray>
#include <QString>

#include <span>
#include <string_view>

namespace trackknife::bench {

struct MetadataPropertiesSource {
    metadata::StagedMetadataSource source;
    QString track_label;
    MetadataPropertiesAudioSource audio{};
    // The length the list knows, for matching to a release.
    std::optional<std::int64_t> duration_ms{};
    // The codec the list knows; empty when it does not.
    std::string codec{};
};

using MetadataWritePlanApplier = std::function<core::Result<operations::MetadataApplyResult>(
    const metadata::MetadataWritePlan&, const operations::MetadataApplyProgressCallback&,
    const core::CancellationToken&)>;
using MetadataWritePlanApplierFactory = std::function<MetadataWritePlanApplier()>;
using FilePublicationPlanApplier =
    std::function<core::Result<operations::FilePublicationApplyResult>(
        const operations::PreparationPlan&, const operations::FilePublicationApplyProgressCallback&,
        const core::CancellationToken&)>;
using FilePublicationPlanApplierFactory = std::function<FilePublicationPlanApplier()>;
using FilePublicationApplyObserver =
    std::function<void(const operations::FilePublicationApplyResult&)>;

struct MetadataTransformationStore {
    using LoadCompletion =
        std::function<void(std::vector<persistence::SavedMetadataTransformationChain>, QString)>;
    using Completion = std::function<void(QString)>;

    std::function<void(LoadCompletion)> load;
    std::function<void(persistence::SavedMetadataTransformationChain, Completion)> save;
    std::function<void(core::StableId, Completion)> remove;
};

struct MetadataDialogLayoutStore {
    using LoadCompletion = std::function<void(QByteArray, QString)>;
    using Completion = std::function<void(QString)>;

    std::function<void(QString, LoadCompletion)> load;
    std::function<void(QString, QByteArray, Completion)> save;
};

// What the tag editor is given: where it applies tags and files, where its
// scripts, profiles and layouts are kept, and how it looks things up.
struct TaggerServices {
    MetadataWritePlanApplierFactory plan_applier_factory;
    MetadataApplyObserver apply_observer;
    MetadataTransformationStore transformation_store;
    OutputProfileStore output_profile_store;
    FilePublicationPlanApplierFactory file_plan_applier_factory;
    FilePublicationApplyObserver file_apply_observer;
    MetadataDialogLayoutStore layout_store;
    MusicBrainzLookupService musicbrainz;
    FileWorkTools tools;
    // The library's folders, when the library is on another engine
    // and these files are this computer's -- where a move adds them to the
    // library. Each says where it is here, through that engine's mount;
    // nothing when it is not reachable from this computer.
    struct LibraryFolder {
        QString engine;
        std::string root;
        std::optional<std::string> here;
    };
    std::function<std::vector<LibraryFolder>()> library_elsewhere;
    // Writes undone by the engine holding the files, newest first
    // as given. Run on a worker.
    std::function<core::Result<std::vector<operations::UndoOutcome>>(
        std::vector<operations::UndoRequest>, const core::CancellationToken&)>
        undo;
    // The undo copies of those writes let go of, when the tagger
    // that kept them closes, and then what is left of the conversions it held
    // under these ids. Asynchronous; nothing to wait for.
    std::function<void(std::vector<operations::UndoRequest>, std::vector<std::string>)>
        release_undo;
    // Tracks converted by the engine holding them with a preset, into a
    // folder of its own under an id until Apply puts them in place; told how
    // many of how many are done. Run on a worker.
    std::function<core::Result<engine::ConvertedFiles>(
        std::vector<engine::ConvertTrack>, convert::EncoderPreset, std::string,
        std::function<void(std::size_t, std::size_t)>, const core::CancellationToken&)>
        convert{};
    // The person's saved encoder presets, beside the built-ins.
    std::function<void(std::function<void(std::vector<persistence::SavedEncoderPreset>, QString)>)>
        load_encoder_presets{};
    // The top folder of each of these, up to which a move out of it cleans,
    // asked of the engine holding them.
    std::function<void(std::vector<std::string>,
                       std::function<void(core::Result<std::vector<std::optional<std::string>>>)>)>
        folder_tops{};
    // Where what Apply was last set to is remembered: each application its own.
    QString choices_group{QStringLiteral("properties/actions")};
};

// What a tag editor is given for files `work` holds: where it
// applies tags, moves files and keeps its choices, and how this
// workspace follows what it changed.
struct TaggerOpening {
    TaggerServices services;
    ArtworkWritePlanApplierFactory artwork_applier;
    ArtworkApplyObserver artwork_observer;
    // The engine whose files they are, whose destinations it moves to.
    EngineKey engine;
};

class PresetService;
struct LocalTrackRow;
[[nodiscard]] std::span<const std::string_view> taggerFields();
[[nodiscard]] MetadataPropertiesSourceReader taggerFileSources(std::vector<LocalTrackRow> files);

// Melody Tagger's editor: files on this computer and no playlist. Keep the
// preset service alive until the last editor closes.
[[nodiscard]] TaggerOpening standaloneTagger(PresetService& presets,
                                             const std::shared_ptr<engine::RemoteFileWork>& work);

} // namespace trackknife::bench
