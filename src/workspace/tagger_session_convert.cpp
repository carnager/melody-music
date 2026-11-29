// SPDX-License-Identifier: GPL-3.0-only

// ADR-0362: Convert as the tagger's first Apply action. The engine holding
// the files converts them with an encoder preset of Melody's, each beside
// the file it is made from; the editor then holds what was made, the draft
// carried onto it, and the rest of Apply is done to that.

#include "workspace/tagger_session.hpp"

#include "bench/metadata_dialog_helpers.hpp"
#include "bench/metadata_grid_model.hpp"
#include "trackknife/convert/preset.hpp"
#include "trackknife/core/local_sources.hpp"

#include <QSettings>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <map>
#include <ranges>
#include <set>
#include <utility>

namespace trackknife::bench {

bool TaggerSession::convertAvailable() const {
    if (!services_.convert || converted_ || grid_model_ == nullptr) {
        return false;
    }
    // Whole files only: a CUE sheet's tracks, a stream or subsong of a file,
    // are not files of their own to convert.
    const auto& selection = grid_model_->selection();
    for (std::size_t item = 0U; item < selection.item_count(); ++item) {
        const auto& source = selection.source(item);
        if (source.logical_track || source.cue_sheet) {
            return false;
        }
    }
    return true;
}

QString TaggerSession::convertTooltip() const {
    if (!services_.convert) {
        return QStringLiteral("No engine to convert these files");
    }
    if (converted_) {
        return QStringLiteral("Converted already: these are the files made");
    }
    if (grid_model_ != nullptr && !convertAvailable()) {
        return QStringLiteral("Tracks of a CUE sheet, or of one file, are not converted here");
    }
    return QStringLiteral("Converted first, beside the originals, which are left as they are; "
                          "the rest is done to the files made");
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
    const auto found = std::ranges::find(choices, encoder_preset_id_, &Choice::id);
    if (found != choices.end()) {
        return static_cast<int>(std::distance(choices.begin(), found));
    }
    // None chosen yet: the person's own first, else FLAC.
    if (!saved_encoder_presets_.empty()) {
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
    convert_on_apply_ = on;
    rememberActionChoices();
    invalidateWritePlan();
}

void TaggerSession::selectEncoderPreset(const int index) {
    const auto choices = encoderPresets();
    if (index < 0 || static_cast<std::size_t>(index) >= choices.size()) {
        return;
    }
    encoder_preset_id_ = choices[static_cast<std::size_t>(index)].id;
    rememberActionChoices();
    invalidateWritePlan();
}

void TaggerSession::startConversion() {
    auto preset = chosenEncoderPreset();
    if (!preset) {
        showStickyStatus(QStringLiteral("Choose an encoder preset to convert with"));
        return;
    }
    // Each file once, though several of its items be open.
    const auto& selection = grid_model_->selection();
    std::vector<std::string> paths;
    std::set<std::string> seen;
    for (std::size_t item = 0U; item < selection.item_count(); ++item) {
        if (const auto& path = selection.source(item).raw_path; seen.insert(path).second) {
            paths.push_back(path);
        }
    }
    if (paths.empty()) {
        return;
    }
    apply_cancellation_.request_cancellation();
    apply_cancellation_ = core::CancellationSource{};
    apply_progress_state_.reset();
    file_apply_progress_state_.reset();
    apply_running_ = true;
    converting_ = true;
    apply_stop_requested_ = false;
    awake_ = KeepAwake::hold(QStringLiteral("Converting"));
    if (artwork_ != nullptr) {
        artwork_->setWorking(true);
    }
    convert_completed_ = std::make_shared<std::atomic_size_t>(0U);
    convert_total_ = std::make_shared<std::atomic_size_t>(paths.size());
    progress_maximum_ = static_cast<int>(paths.size());
    progress_value_ = 0;
    setStatus(QStringLiteral("Converting · 0 of %1 files").arg(paths.size()));
    apply_progress_timer_.start();
    emit changed();
    convert_watcher_.setFuture(QtConcurrent::run(
        [convert = services_.convert, paths = std::move(paths), preset = std::move(*preset),
         completed = convert_completed_, total = convert_total_,
         cancellation = apply_cancellation_.token()]() mutable {
            return std::make_shared<core::Result<engine::ConvertedFiles>>(convert(
                std::move(paths), std::move(preset),
                [completed, total](const std::size_t done, const std::size_t of) {
                    completed->store(done);
                    if (of > 0U) {
                        total->store(of);
                    }
                },
                cancellation));
        }));
}

void TaggerSession::finishConversion() {
    apply_progress_timer_.stop();
    apply_running_ = false;
    converting_ = false;
    awake_.reset();
    if (artwork_ != nullptr) {
        artwork_->setWorking(false);
    }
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
    const auto& made = **outcome;
    std::map<std::string, std::string> converted;
    std::vector<PreparationFeedbackRow> rows;
    for (const auto& file : made.files) {
        if (file.converted) {
            converted.emplace(file.source_raw_path, file.target_raw_path);
            continue;
        }
        rows.push_back(PreparationFeedbackRow{
            .file = QString::fromStdString(core::display_raw_path(file.source_raw_path)),
            .detail = file.error ? display_utf8(*file.error) : QStringLiteral("Not converted")});
    }
    for (const auto& problem : made.problems) {
        rows.push_back(PreparationFeedbackRow{.file = {}, .detail = display_utf8(problem)});
    }
    const auto& selection = grid_model_->selection();
    std::vector<Rewritten> moved;
    for (std::size_t item = 0U; item < selection.item_count(); ++item) {
        const auto found = converted.find(selection.source(item).raw_path);
        if (found == converted.end()) {
            if (rows.empty()) {
                rows.push_back(PreparationFeedbackRow{
                    .file = QString::fromStdString(
                        core::display_raw_path(selection.source(item).raw_path)),
                    .detail = QStringLiteral("The engine did not say what it made of it")});
            }
            moved.clear();
            break;
        }
        moved.push_back({.item = item, .raw_path = found->second});
    }
    // All or nothing: the editor goes on with what was made only when every
    // file was. What was made stays beside its original either way.
    if (!rows.empty() || moved.empty()) {
        const auto summary =
            QStringLiteral("%1 of %2 files converted. Nothing else was done; the files below "
                           "were not converted, and those that were are beside their originals.")
                .arg(converted.size())
                .arg(converted.size() + rows.size());
        setStatus(QStringLiteral("%1 converted · %2 not · nothing else done")
                      .arg(converted.size())
                      .arg(rows.size()));
        emit changed();
        showFeedback(QStringLiteral("Converted with problems"), summary, std::move(rows));
        return;
    }
    converted_ = true;
    converted_status_ =
        QStringLiteral("Converted %1 %2 beside the originals")
            .arg(converted.size())
            .arg(pluralized(converted.size(), QStringLiteral("file"), QStringLiteral("files")));
    // Read where they were made, the draft kept for them; Apply goes on.
    const auto& current = grid_model_->selection();
    sources_.clear();
    sources_.reserve(current.item_count());
    for (std::size_t item = 0U; item < current.item_count(); ++item) {
        sources_.push_back(current.source(item));
    }
    converted_items_.clear();
    for (auto& item : moved) {
        converted_items_.push_back(item.item);
        auto& source = sources_[item.item];
        source.raw_path = std::move(item.raw_path);
        source.source_revision.reset();
        source.needs_metadata_capture = true;
    }
    rewritten_items_.clear();
    reading_converted_ = true;
    apply_after_convert_ = true;
    provisional_ = true;
    updateApplySummary();
    setStatus(converted_status_ + QStringLiteral(" · reading them…"));
    emit changed();
    startSelection();
}

} // namespace trackknife::bench
