// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/persistence/saved_presets.hpp"

#include <QByteArray>
#include <QObject>

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

class QThread;

namespace trackknife::bench {

// Melody keeps its presets and saved searches in presets.sqlite, shared
// with melody-cli. All requests run in order on one worker and deliver
// their results on the owner's thread.
class PresetService final : public QObject {
    Q_OBJECT

  public:
    using CompletionCallback = std::function<void(QString)>;
    using UiStateCallback = std::function<void(QByteArray, QString)>;
    using TransformationChainsCallback =
        std::function<void(std::vector<persistence::SavedMetadataTransformationChain>, QString)>;
    using OutputProfilesCallback =
        std::function<void(std::vector<persistence::SavedOutputLayoutProfile>, QString)>;
    using EncoderPresetsCallback =
        std::function<void(std::vector<persistence::SavedEncoderPreset>, QString)>;

    using SearchesCallback = std::function<void(std::vector<persistence::SavedSearch>, QString)>;

    explicit PresetService(std::filesystem::path path, QObject* parent = nullptr,
                           CompletionCallback opened = {});
    ~PresetService() override;

    PresetService(const PresetService&) = delete;
    PresetService& operator=(const PresetService&) = delete;

    // Apply an optional edit, then read the current definitions.
    void savedSearches(std::optional<persistence::SavedSearch> edit, bool remove,
                       SearchesCallback callback);
    void loadMetadataTransformationChains(TransformationChainsCallback callback);
    void saveMetadataTransformationChain(persistence::SavedMetadataTransformationChain chain,
                                         CompletionCallback callback = {});
    void removeMetadataTransformationChain(core::StableId id, CompletionCallback callback = {});
    void loadOutputProfiles(OutputProfilesCallback callback);
    void saveOutputLayoutProfile(persistence::SavedOutputLayoutProfile profile,
                                 CompletionCallback callback = {});
    void removeOutputLayoutProfile(core::StableId id, CompletionCallback callback = {});
    void loadEncoderPresets(EncoderPresetsCallback callback);
    void saveEncoderPreset(persistence::SavedEncoderPreset preset,
                           CompletionCallback callback = {});
    void removeEncoderPreset(core::StableId id, CompletionCallback callback = {});
    void loadUiState(QString key, UiStateCallback callback);
    void saveUiState(QString key, QByteArray value, CompletionCallback callback = {});
    void backupDatabase(std::filesystem::path destination, CompletionCallback callback);

  private:
    template <class Work, class Callback> void submit(Work work, Callback callback);

    struct State;
    QThread* thread_{nullptr};
    QObject* worker_{nullptr};
    std::unique_ptr<State> state_;
};

} // namespace trackknife::bench
