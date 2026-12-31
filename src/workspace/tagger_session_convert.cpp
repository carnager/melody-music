// SPDX-License-Identifier: GPL-3.0-only

// Convert as the tagger's first Apply action. The engine holding
// the files converts them with an encoder preset of Melody's into a folder of
// its own; the editor then holds what was made, the draft carried onto it, and
// the rest of Apply is done to that and puts it in place: where it is moved
// to, or beside its original. Nothing is among the music before that.

#include "trackknife/persistence/saved_encoder_preset.hpp"
#include "workspace/apply_progress.hpp"
#include "workspace/tagger_session.hpp"

#include "bench/metadata_dialog_helpers.hpp"
#include "bench/metadata_grid_model.hpp"
#include "bench/settings_keys.hpp"
#include "trackknife/convert/preset.hpp"
#include "trackknife/core/local_sources.hpp"
#include "trackknife/core/stable_id.hpp"
#include "trackknife/formats/probe.hpp"
#include "trackknife/metadata/artwork_write_plan.hpp"

#include <QSettings>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <filesystem>
#include <iterator>
#include <map>
#include <ranges>
#include <utility>

namespace trackknife::bench {
namespace {

// The covers staged for the originals, for the files made of them instead. A
// file that holds no covers is left out, as it is where covers are staged.
[[nodiscard]] std::vector<metadata::ArtworkWritePlanIntent>
carryArtwork(const std::vector<metadata::ArtworkWritePlanIntent>& staged,
             engine::ConvertedFiles& made, const operations::ArtworkFileAccess& artwork,
             const metadata::ArtworkStoragePolicy& policy, const core::CancellationToken& token) {
    struct Original {
        std::vector<metadata::ArtworkWritePlanIntent> intents;
        // Read once, though many tracks are made of the file.
        std::optional<core::Result<metadata::LocalArtworkInventory>> covers;
    };
    std::map<std::string, Original> of_file;
    for (const auto& intent : staged) {
        of_file[intent.raw_media_path].intents.push_back(intent);
    }
    const auto folder_only = !policy.embed && policy.write_folder_image;
    std::vector<metadata::ArtworkWritePlanIntent> carried;
    for (const auto& file : made.files) {
        const auto source = of_file.find(file.source_raw_path);
        if (!file.converted || source == of_file.end()) {
            continue;
        }
        const auto read = [&](const std::string& path) {
            return artwork.inventory(path, metadata::default_artwork_inventory_policy(), token);
        };
        auto& [intents, covers] = source->second;
        if (!covers) {
            covers = read(file.source_raw_path);
        }
        const auto& original = *covers;
        const auto converted = original ? read(file.target_raw_path) : original;
        if (!converted) {
            made.problems.push_back(core::display_raw_path(file.source_raw_path) +
                                    ": its covers could not be read: " + converted.error().message);
            continue;
        }
        if (!folder_only &&
            (!converted->capabilities.embedded_readable ||
             !metadata::is_qualified_artwork_adapter(converted->embedded_adapter_name))) {
            continue;
        }
        std::ranges::move(metadata::carry_artwork_intents(intents, *original, *converted),
                          std::back_inserter(carried));
    }
    return carried;
}

} // namespace

bool TaggerSession::convertAvailable() const {
    return services_.convert && !converted_ && grid_model_ != nullptr;
}

bool TaggerSession::splitsTracks() const {
    if (grid_model_ == nullptr || converted_) {
        return false;
    }
    const auto& selection = grid_model_->selection();
    for (std::size_t item = 0U; item < selection.item_count(); ++item) {
        if (!selection.source(item).cue_sheet && !(*audio_sources_)[item].range) {
            return false;
        }
    }
    return selection.item_count() > 0U;
}

bool TaggerSession::knownLossless() const {
    // DSD is lossless, but does not stay what it is as FLAC.
    const auto kept = [](const std::string_view codec) {
        return formats::is_lossless_codec(codec) && !codec.starts_with("dsd_");
    };
    const auto& selection = grid_model_->selection();
    for (std::size_t item = 0U; item < selection.item_count(); ++item) {
        const auto read = technical_cache_.find(selection.source(item).raw_path);
        const auto probed = read != technical_cache_.end() && read->second.info;
        if (!kept(probed ? read->second.info->codec : codecs_[item])) {
            return false;
        }
    }
    return true;
}

bool TaggerSession::convertOnApply() const {
    if (!convertAvailable()) {
        return false;
    }
    if (!splitsTracks()) {
        return convert_on_apply_;
    }
    return split_chosen_ ? *split_chosen_ : split_on_apply_ && knownLossless();
}

QString TaggerSession::convertText() const {
    return splitsTracks() ? QStringLiteral("Split into one file per track")
                          : QStringLiteral("Convert");
}

QString TaggerSession::convertTooltip() const {
    if (!services_.convert) {
        return QStringLiteral("No engine to convert these files");
    }
    if (converted_) {
        return QStringLiteral("Converted already: these are the files made");
    }
    if (splitsTracks()) {
        return QStringLiteral(
            "Each track becomes a file of its own first; the rest is done to the files made, "
            "which then go beside the originals, or where they are moved. The originals are left "
            "as they are. FLAC keeps the sound exactly as it is");
    }
    return QStringLiteral(
        "Converted first; the rest is done to the files made, which then go "
        "beside the originals, or where they are moved. Each track of a CUE sheet "
        "becomes a file of its own. The originals are left as they are");
}

std::map<std::string, std::string> TaggerSession::unplacedHomes() const {
    std::map<std::string, std::string> unplaced;
    if (homes_.empty() || grid_model_ == nullptr) {
        return unplaced;
    }
    const auto& selection = grid_model_->selection();
    for (std::size_t item = 0U; item < selection.item_count(); ++item) {
        if (const auto home = homes_.find(selection.source(item).raw_path); home != homes_.end()) {
            unplaced.insert(*home);
        }
    }
    return unplaced;
}

std::vector<TaggerSession::Choice> TaggerSession::encoderPresets() const {
    std::vector<Choice> choices;
    for (const auto& preset : convert::builtin_encoder_presets()) {
        choices.push_back(
            {.id = QString::fromStdString(preset.id), .name = display_utf8(preset.display_name)});
    }
    for (const auto& saved : saved_encoder_presets_) {
        choices.push_back({.id = QString::fromStdString(saved.preset.id),
                           .name = display_utf8(saved.preset.display_name)});
    }
    return choices;
}

int TaggerSession::encoderPresetIndex() const {
    const auto choices = encoderPresets();
    const auto found = std::ranges::find(
        choices, splitsTracks() ? split_preset_id_ : encoder_preset_id_, &Choice::id);
    if (found != choices.end()) {
        return static_cast<int>(std::distance(choices.begin(), found));
    }
    // None chosen yet: the person's own first, else FLAC.
    if (!splitsTracks() && !saved_encoder_presets_.empty()) {
        return static_cast<int>(convert::builtin_encoder_presets().size());
    }
    const auto flac = std::ranges::find(choices, QStringLiteral("flac"), &Choice::id);
    return flac == choices.end() ? 0 : static_cast<int>(std::distance(choices.begin(), flac));
}

std::optional<convert::EncoderPreset> TaggerSession::chosenEncoderPreset() const {
    const auto choices = encoderPresets();
    const auto index = encoderPresetIndex();
    if (index < 0 || static_cast<std::size_t>(index) >= choices.size()) {
        return std::nullopt;
    }
    const auto id = choices[static_cast<std::size_t>(index)].id.toStdString();
    const auto saved = std::ranges::find_if(
        saved_encoder_presets_, [&id](const auto& entry) { return entry.preset.id == id; });
    if (saved != saved_encoder_presets_.end()) {
        return saved->preset;
    }
    return convert::find_encoder_preset(id);
}

void TaggerSession::chooseConvert(const bool on) {
    if (splitsTracks()) {
        split_chosen_ = on;
        // Turned on for lossy files, it is for these.
        if (knownLossless()) {
            split_on_apply_ = on;
        }
    } else {
        convert_on_apply_ = on;
    }
    rememberActionChoices();
    invalidateWritePlan();
}

void TaggerSession::selectEncoderPreset(const int index) {
    const auto choices = encoderPresets();
    if (index < 0 || static_cast<std::size_t>(index) >= choices.size()) {
        return;
    }
    (splitsTracks() ? split_preset_id_ : encoder_preset_id_) =
        choices[static_cast<std::size_t>(index)].id;
    rememberActionChoices();
    invalidateWritePlan();
}

void TaggerSession::startConversion() {
    auto preset = chosenEncoderPreset();
    if (!preset) {
        showStickyStatus(QStringLiteral("Choose an encoder preset to convert with"));
        return;
    }
    // Each track once, though it be open several times.
    const auto& selection = grid_model_->selection();
    std::vector<engine::ConvertTrack> tracks;
    std::vector<std::size_t> track_of_row;
    std::map<std::pair<std::string, metadata::StagedLogicalIdentity>, std::size_t> seen;
    for (std::size_t item = 0U; item < selection.item_count(); ++item) {
        const auto& source = selection.source(item);
        const auto& [part, range] = (*audio_sources_)[item];
        const auto [track, added] = seen.try_emplace(
            {source.raw_path,
             {.stream_index = part.stream_index,
              .subsong_index = part.subsong_index,
              .start_sample = range ? std::optional{range->start_sample} : std::nullopt,
              .end_sample = range ? range->end_sample : std::nullopt}},
            tracks.size());
        track_of_row.push_back(track->second);
        if (added) {
            tracks.push_back({.raw_path = source.raw_path,
                              .selection = part,
                              .range = range,
                              .tags = source.baseline});
        }
    }
    if (tracks.empty()) {
        return;
    }
    beginApply(ApplyKind::convert, tracks.size());
    held_conversions_.push_back(core::StableId::random().to_string());
    convert_watcher_.setFuture(QtConcurrent::run(
        [convert = services_.convert, tracks = std::move(tracks),
         track_of_row = std::move(track_of_row), preset = std::move(*preset),
         held = held_conversions_.back(), progress = apply_progress_,
         cancellation = apply_cancellation_.token(),
         staged = artwork_ != nullptr ? artwork_->pendingIntents()
                                      : std::vector<metadata::ArtworkWritePlanIntent>{},
         artwork = services_.tools.artwork, policy = SettingsKeys::artworkPolicy()]() mutable {
            return std::make_shared<core::Result<Conversion>>(
                convert(
                    std::move(tracks), std::move(preset), held,
                    [progress](const std::size_t done, const std::size_t of) {
                        progress->completed.store(done);
                        if (of > 0U) {
                            progress->total.store(of);
                        }
                    },
                    cancellation)
                    .transform([&](engine::ConvertedFiles made) {
                        auto carried = carryArtwork(staged, made, artwork, policy, cancellation);
                        return Conversion{.made = std::move(made),
                                          .track_of_row = std::move(track_of_row),
                                          .artwork = std::move(carried)};
                    }));
        }));
}

void TaggerSession::finishConversion() {
    endApply();
    const auto outcome = convert_watcher_.result();
    if (close_waiting_) {
        // Closing: nothing more is begun.
        emit changed();
        return;
    }
    if (!outcome || !*outcome) {
        const auto stopped = outcome && (*outcome).error().code == core::ErrorCode::cancelled;
        showStickyStatus(
            stopped ? QStringLiteral("Converting stopped · nothing else was done")
                    : QStringLiteral("Nothing was converted · %1")
                          .arg(outcome ? display_utf8((*outcome).error().message)
                                       : QStringLiteral("the conversion returned no result")));
        return;
    }
    const auto& made = (*outcome)->made;
    const auto& track_of_row = (*outcome)->track_of_row;
    std::vector<PreparationFeedbackRow> rows;
    for (std::size_t track = 0U; track < made.files.size(); ++track) {
        const auto& file = made.files[track];
        if (file.converted) {
            continue;
        }
        // Of several tracks of one file, which.
        auto name = QString::fromStdString(core::display_raw_path(file.source_raw_path));
        const auto row =
            std::distance(track_of_row.begin(), std::ranges::find(track_of_row, track));
        if (const auto item = static_cast<std::size_t>(row);
            item < track_of_row.size() && grid_model_->selection().source(item).logical_track) {
            name += QStringLiteral(" · ") + grid_model_->trackLabel(static_cast<int>(row));
        }
        rows.push_back(PreparationFeedbackRow{
            .file = name,
            .detail = file.error ? display_utf8(*file.error) : QStringLiteral("Not converted")});
    }
    for (const auto& problem : made.problems) {
        rows.push_back(PreparationFeedbackRow{.file = {}, .detail = display_utf8(problem)});
    }
    const auto& selection = grid_model_->selection();
    RowPaths converted;
    for (std::size_t item = 0U; item < track_of_row.size() && rows.empty(); ++item) {
        const auto& original = selection.source(item).raw_path;
        const auto track = track_of_row[item];
        if (track >= made.files.size() || made.files[track].source_raw_path != original) {
            rows.push_back(PreparationFeedbackRow{
                .file = QString::fromStdString(core::display_raw_path(original)),
                .detail = QStringLiteral("The engine did not say what it made of it")});
            break;
        }
        converted.emplace_back(item, made.files[track].target_raw_path);
    }
    // All or nothing: the editor goes on with what was made only when every
    // file was; the engine keeps none of it otherwise.
    if (!rows.empty()) {
        const auto summary =
            QStringLiteral("Nothing was changed: the files below could not be converted, and "
                           "Apply goes on only with all of them.");
        setStatus(QStringLiteral("Nothing was changed · %1 not converted").arg(rows.size()));
        emit changed();
        showFeedback(QStringLiteral("Not converted"), summary, std::move(rows));
        return;
    }
    converted_ = true;
    for (const auto& file : made.files) {
        homes_.emplace(file.target_raw_path,
                       std::filesystem::path{file.source_raw_path}.parent_path().native());
    }
    if (artwork_ != nullptr && artwork_->hasPendingChanges()) {
        artwork_->replacePendingIntents(std::move((*outcome)->artwork));
    }
    converted_status_ =
        QStringLiteral("Converted %1 %2")
            .arg(made.files.size())
            .arg(pluralized(made.files.size(), QStringLiteral("file"), QStringLiteral("files")));
    // Read where they were made, the draft kept for them; Apply goes on.
    readAgain(metadata::MetadataReread::converted, std::move(converted));
}

} // namespace trackknife::bench
