// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "bench/remote_engines.hpp"
#include "bench/settings_keys.hpp"
#include "workspace/settings_page.hpp"

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVariantMap>

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace trackknife::bench {

// The settings screen, as a draft of the values Save
// writes: each by its QSettings key, read when the screen opens. Beside the
// plain values: the playback buffer's presets, the engines elsewhere, and
// what Save refuses. Pages that keep their own state -- library
// folders, naming profiles, Last.fm, shortcuts -- are drawn beside it. Both
// windows' settings screens draw it.
class SettingsSession final : public QObject {
    Q_OBJECT

  public:
    using Page = SettingsPage;
    struct Choice {
        QString label;
        QVariant value;
    };

    explicit SettingsSession(QObject* parent = nullptr);
    ~SettingsSession() override;

    // What a page says about when its changes take effect, if it does not
    // wait for Save.
    [[nodiscard]] static QString saveNote(Page page);
    [[nodiscard]] static std::vector<Choice> bufferProfiles();
    [[nodiscard]] static std::vector<Choice> ratingScales();
    // The system's colours, or Trackknife's light or dark scheme.
    [[nodiscard]] static std::vector<Choice> colorSchemes();
    [[nodiscard]] static std::vector<Choice> interfaceScales();
    [[nodiscard]] static std::vector<Choice> libraryButtonSizes();
    // What to say under the backup tag's name: why it cannot hold
    // the copy, a warning when it is an official tag whose content the copy
    // replaces, or nothing.
    [[nodiscard]] static QString ratingBackupNote(const QString& name);
    // What to say under the MusicBrainz server's address: what it is for, or
    // why it is none.
    [[nodiscard]] static QString musicbrainzServerNote(const QString& address);
    [[nodiscard]] static std::vector<Choice> fetchSources();
    [[nodiscard]] static std::vector<Choice> artistImageLocations();
    [[nodiscard]] static QStringList folderImageNames();
    [[nodiscard]] static double maximumPreamp();

    // The draft, by settings key.
    [[nodiscard]] QVariant value(const QString& key) const { return values_.value(key); }
    [[nodiscard]] const QVariantMap& values() const { return values_; }
    void setValue(const QString& key, const QVariant& value);
    // A preset fills the buffer's capacity and start; Custom leaves them to
    // be set.
    [[nodiscard]] bool bufferCustom() const;

    // The engine holding the library -- "local", or an engine
    // elsewhere by its address -- as edited.
    [[nodiscard]] QString libraryEngine() const;
    void setLibraryEngine(const QString& engine);

    // The engines elsewhere, as edited; one is shown.
    [[nodiscard]] int currentEngine() const { return engine_current_; }
    [[nodiscard]] int engineCount() const { return static_cast<int>(engines_.size()); }
    [[nodiscard]] RemoteEngineSetting engineAt(int index) const {
        return index >= 0 && index < engineCount() ? engines_[static_cast<std::size_t>(index)]
                                                   : RemoteEngineSetting{};
    }
    [[nodiscard]] RemoteEngineSetting engine() const;
    void selectEngine(int row);
    // One typed: HOST or HOST:PORT, added unless it is there, and chosen.
    // False when it is neither.
    bool addEngineAt(const QString& typed);
    // The one chosen, forgotten: not added again when found.
    void removeEngine();

    // Written; or the page whose value Save refuses, untouched.
    [[nodiscard]] std::optional<Page> save();
    // A standalone editor must leave other settings and the engine list alone.
    void saveChanges(const QVariantMap& before);

  signals:
    // A value changed (by the user, or a preset).
    void changed();
    // The engines' list changed; `current` is the one to show.
    void enginesChanged(int current);

  private:
    QVariantMap values_;
    std::vector<RemoteEngineSetting> engines_;
    // As they were when Settings opened.
    std::vector<RemoteEngineSetting> opened_;
    int engine_current_{-1};
};

} // namespace trackknife::bench
