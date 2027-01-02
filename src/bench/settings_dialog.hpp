// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "bench/settings_keys.hpp"
#include "workspace/settings_page.hpp"
#include "workspace/settings_session.hpp"

#include "bench/output_profile_store.hpp"

#include <QDialog>

#include <functional>
#include <vector>

class QAction;
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QStackedWidget;
class QTabWidget;
class QSpinBox;
class QDoubleSpinBox;

namespace trackknife::bench {

struct Plugin;

class OutputProfilesManager;
class SectionCard;

// The application settings screen: a paged dialog —
// General (notifications, appearance), Playback (local
// buffering and ReplayGain preamps), Naming (the reusable
// output-layout and move-destination profile managers), ReplayGain
// (set-once scan preferences), and Covers (the storage policy
// captured at cover review). Simple values persist
// through QSettings on Save; profile edits persist immediately through the
// injected store.
class ShortcutSettings;
// The keys live in SettingsKeys, which needs no widgets, so what reads them
// does not pull in this dialog; SettingsDialog::x_key still names them.
class SettingsDialog final : public QDialog, public SettingsKeys {
    Q_OBJECT

  signals:
    // Re-emitted from the Naming page so open tag editors can refresh
    // their profile selectors.
    void outputProfilesChanged();

  public:
    using Page = SettingsPage;
    enum class Scope { player, tagger };
    // A row's watch and output controls follow the selection. Its folder
    // controls follow the engine chosen to hold the library.
    struct EnginePages {
        QString address;
        QString state;
        QWidget* watch{};
        QWidget* outputs{};
        QWidget* folders{};
        QWidget* playlists{};
    };
    using BuildEnginePages = std::function<std::vector<EnginePages>(QWidget*)>;

    explicit SettingsDialog(QWidget* parent = nullptr, OutputProfileStore profile_store = {},
                            BuildEnginePages build_pages = {},
                            std::function<QWidget*(QWidget*)> scrobbling = {},
                            QList<QAction*> shortcuts = {},
                            std::function<QWidget*(QWidget*)> undo_locations = {},
                            Scope scope = Scope::player);
    ~SettingsDialog() override;
    void showPage(Page page);
    // The Naming page, with the move destinations of the engine
    // `key` names.
    void showDestinationsOf(const QString& key);
    // The Naming page, on its naming layouts.
    void showNamingLayouts();
    void editCustomBuffer();
    void focusReplayGainPreamp();

  protected:
    void changeEvent(QEvent* event) override;

  private:
    void sync();
    QWidget* generalPage();
    QWidget* trackMenuPage();
    QWidget* playbackPage();
    QWidget* enginesPage(const BuildEnginePages& build_pages);
    QWidget* fileOperationsPage(OutputProfileStore profile_store,
                                const std::function<QWidget*(QWidget*)>& undo_locations);
    QWidget* ratingsPage();
    QWidget* coversPage();
    QWidget* metadataServicesPage();
    QWidget* pluginsPage();

    // A plugin's settings, in a dialog of its own; what it sets
    // goes into the draft on OK.
    void editPluginSettings(const Plugin& plugin);
    void refreshEngines();
    void refreshEngineRows();
    // What is the engine chosen in the list's; the music
    // folders of the one holding the library; what is known of an engine
    // ("connected"), by "local" or its address.
    void showChosenEngine();
    void showLibraryFolders();
    [[nodiscard]] EnginePages pagesFor(const QString& address) const;
    // A field shown from, and written to, the draft.
    void bind(QCheckBox* box, const char* key);
    void bind(QLineEdit* field, const char* key);
    void bind(QSpinBox* box, const char* key);
    void bind(QDoubleSpinBox* box, const char* key);
    void bind(QComboBox* box, const std::vector<SettingsSession::Choice>& choices, const char* key);
    ShortcutSettings* shortcuts_{};
    SettingsSession* session_{nullptr};
    std::vector<std::function<void()>> syncs_;
    bool syncing_{false};

    QListWidget* pages_{nullptr};
    QTabWidget* file_operations_{nullptr};
    QWidget* replaygain_tab_{nullptr};
    QWidget* undo_tab_{nullptr};
    QComboBox* buffer_profile_{nullptr};
    QSpinBox* buffer_capacity_{nullptr};
    QDoubleSpinBox* preamp_with_{nullptr};
    QListWidget* engines_view_{nullptr};
    SectionCard* folders_box_{nullptr};
    std::vector<EnginePages> engine_pages_;
    QStackedWidget* library_folders_{nullptr};
    QLabel* folders_missing_{nullptr};
    // The library engine's playlist folder, a page per engine.
    SectionCard* playlists_box_{nullptr};
    QStackedWidget* playlist_folders_{nullptr};
    // Whether the engine chosen watches its library's folders.
    QStackedWidget* library_watch_{nullptr};
    // The chosen engine's outputs, named and shown or not.
    SectionCard* outputs_box_{nullptr};
    QStackedWidget* output_names_{nullptr};
    QPushButton* library_here_{nullptr};
    QPushButton* forget_engine_{nullptr};
    QLineEdit* engine_password_{nullptr};
    OutputProfilesManager* output_profiles_{nullptr};
};

} // namespace trackknife::bench
