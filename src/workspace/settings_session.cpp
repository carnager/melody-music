// SPDX-License-Identifier: GPL-3.0-only

#include "workspace/settings_session.hpp"
#include "workspace/library_buttons.hpp"
#include "workspace/track_menu.hpp"

#include "workspace/plugins.hpp"

#include "workspace/interface_scale.hpp"

#include "trackknife/audio/local_audition.hpp"
#include "trackknife/audio/local_playback.hpp"
#include "trackknife/metadata/ratings.hpp"
#include "trackknife/musicbrainz/web_service.hpp"
#include "workspace/color_scheme.hpp"
#include "workspace/sources.hpp"

#include <QPointer>
#include <QSettings>
#include <QSysInfo>

#include <algorithm>
#include <utility>

namespace trackknife::bench {
namespace {

const QString notifications_key = QStringLiteral("desktop/notifications");
const QString notifications_background_key =
    QStringLiteral("desktop/notifications-background-only");
const QString panel_animations_key = QStringLiteral("appearance/panel-animations");
const QString coloured_initials_key = QStringLiteral("appearance/library-coloured-initials");
const QString lists_display_key = QStringLiteral("appearance/lists-display");
const QString buffer_profile_key = QStringLiteral("playback/buffer-profile");
const QString buffer_capacity_key = QStringLiteral("playback/buffer-capacity-ms");
const QString buffer_threshold_key = QStringLiteral("playback/buffer-start-threshold-ms");
const QString preamp_with_key = QStringLiteral("playback/rg-preamp-with");
const QString preamp_without_key = QStringLiteral("playback/rg-preamp-without");

} // namespace

SettingsSession::SettingsSession(QObject* parent) : QObject(parent) {
    const QSettings settings;
    // As the type its default has: an INI file hands every value back as text,
    // and the text "false" is true to anything that only asks whether a
    // value is there -- a checkbox would show every option left off as on.
    const auto read = [this, &settings](const QString& key, const QVariant& fallback) {
        auto value = settings.value(key, fallback);
        if (value.metaType() != fallback.metaType() && !value.convert(fallback.metaType())) {
            value = fallback;
        }
        values_.insert(key, value);
    };
    read(notifications_key, false);
    read(notifications_background_key, false);
    read(panel_animations_key, true);
    read(coloured_initials_key, false);
    for (const auto& button : library_buttons) {
        read(QLatin1String(button.setting), button.shown_by_default);
    }
    read(QLatin1String(library_button_size_key), library_button_size_default);
    for (const auto& entry : track_menu_entries) {
        if (entry.setting != nullptr) {
            read(QLatin1String(entry.setting), trackMenuPlaceId(entry.by_default));
        }
    }
    for (const auto& found : discoverPlugins()) {
        if (!found.plugin) {
            continue;
        }
        read(pluginEnabledKey(found.name), false);
        for (const auto& action : found.plugin->actions) {
            read(pluginActionMenuKey(found.name, action.id),
                 trackMenuPlaceId(TrackMenuPlace::submenu));
        }
    }
    read(QLatin1String(color_scheme_key), QLatin1String(system_theme_id));
    if (const auto chosen = values_.value(QLatin1String(color_scheme_key)).toString();
        std::ranges::none_of(colorSchemes(),
                             [&chosen](const Choice& choice) { return choice.value == chosen; })) {
        values_.insert(QLatin1String(color_scheme_key), QLatin1String(system_theme_id));
    }
    const auto accent = chosenAccentOverride();
    values_.insert(QLatin1String(accent_override_key),
                   accent.isValid() ? accent.name() : QString{});
    // As its choices hold it, so the combo shows what is chosen: unread, it
    // showed "As the system" whatever the next start would use.
    values_.insert(QLatin1String(interface_scale_key), QString::number(chosenInterfaceScale()));
    read(lists_display_key, QStringLiteral("tabs"));
    auto profile = settings.value(buffer_profile_key, QStringLiteral("balanced")).toString();
    const auto capacity = settings.value(buffer_capacity_key, 750).toInt();
    const auto threshold = settings.value(buffer_threshold_key, 100).toInt();
    if (profile == QStringLiteral("custom") &&
        (capacity < 10 || capacity > 10000 || threshold < 1 || threshold > capacity)) {
        profile = QStringLiteral("balanced");
    }
    if (std::ranges::none_of(bufferProfiles(), [&profile](const Choice& choice) {
            return choice.value == profile;
        })) {
        profile = QStringLiteral("balanced");
    }
    values_.insert(buffer_capacity_key, std::clamp(capacity, 10, 10000));
    values_.insert(buffer_threshold_key, std::clamp(threshold, 1, 10000));
    setValue(buffer_profile_key, profile);
    read(preamp_with_key, 0.0);
    read(preamp_without_key, 0.0);
    read(QLatin1String(SettingsKeys::ratings_in_tags_key), false);
    read(QLatin1String(SettingsKeys::rating_tag_scale_key), QStringLiteral("off"));
    read(QLatin1String(SettingsKeys::rating_backup_key), false);
    read(QLatin1String(SettingsKeys::rating_backup_tag_key),
         QString::fromLatin1(metadata::default_rating_backup_tag));
    read(QLatin1String(SettingsKeys::engine_password_key), QString{});
    // Which engine holds the library, as Settings had it.
    values_.insert(QLatin1String(SettingsKeys::library_engine_key), bench::libraryEngine());
    read(QLatin1String(SettingsKeys::engine_upnp_key), false);
    read(QLatin1String(SettingsKeys::engine_share_key), false);
    read(QLatin1String(SettingsKeys::engine_listen_key),
         QString::fromLatin1(SettingsKeys::engine_listen_default));
    read(QLatin1String(SettingsKeys::engine_stream_port_key),
         SettingsKeys::engine_stream_port_default);
    read(QLatin1String(SettingsKeys::engine_play_for_remote_key), true);
    read(QLatin1String(SettingsKeys::engine_stream_nearby_key),
         SettingsKeys::engine_stream_nearby_default);
    read(QLatin1String(SettingsKeys::engine_stream_away_key),
         SettingsKeys::engine_stream_away_default);
    read(QLatin1String(SettingsKeys::replaygain_sidecar_only_key), false);
    read(QLatin1String(SettingsKeys::replaygain_true_peak_key), false);
    read(QLatin1String(SettingsKeys::artwork_embed_key), true);
    read(QLatin1String(SettingsKeys::artwork_folder_image_key), false);
    read(QLatin1String(SettingsKeys::artwork_folder_image_name_key), QStringLiteral("cover.jpg"));
    read(QLatin1String(SettingsKeys::artwork_fetch_source_key),
         QStringLiteral("coverartarchive+bandcamp"));
    read(QLatin1String(SettingsKeys::artwork_max_embedded_edge_key),
         SettingsKeys::artwork_default_max_edge);
    read(QLatin1String(SettingsKeys::artwork_max_folder_edge_key),
         SettingsKeys::artwork_default_max_edge);
    read(QLatin1String(SettingsKeys::acoustid_client_key), QString{});
    read(QLatin1String(SettingsKeys::discogs_token_key), QString{});
    read(QLatin1String(SettingsKeys::fanart_api_key), QString{});
    read(QLatin1String(SettingsKeys::musicbrainz_server_key), QString{});
    read(QLatin1String(SettingsKeys::artist_image_fetch_key), true);
    read(QLatin1String(SettingsKeys::artist_image_store_key), false);
    read(QLatin1String(SettingsKeys::artist_image_location_key), QStringLiteral("artist-folder"));

    // Engines on other machines, each connected at once beside
    // this computer's. One to fill in when there are none.
    engines_ = loadRemoteEngines();
    opened_ = engines_;
    engine_current_ = engines_.empty() ? -1 : 0;
}

SettingsSession::~SettingsSession() = default;

QString SettingsSession::saveNote(const Page page) {
    if (page == Page::engine) {
        return QStringLiteral("Music folder changes save immediately. Cancel does not undo "
                              "them.");
    }
    if (page == Page::file_operations) {
        return QStringLiteral("Save layout, Save destination, and Remove take effect immediately. "
                              "Cancel does not undo them.");
    }
    return {};
}

std::vector<SettingsSession::Choice> SettingsSession::bufferProfiles() {
    return {{QStringLiteral("Responsive"), QStringLiteral("responsive")},
            {QStringLiteral("Balanced"), QStringLiteral("balanced")},
            {QStringLiteral("Resilient"), QStringLiteral("resilient")},
            {QStringLiteral("Custom"), QStringLiteral("custom")}};
}

QString SettingsSession::ratingBackupNote(const QString& name) {
    const auto tag = name.trimmed().toStdString();
    if (auto problem = metadata::rating_backup_tag_problem(tag)) {
        return QString::fromStdString(*problem) + QStringLiteral(": nothing is copied.");
    }
    if (metadata::official_tag_name(tag)) {
        return QStringLiteral("%1 is an official tag other players show and use. Whatever it "
                              "holds now is replaced by the rating, in every rated file.")
            .arg(name.trimmed().toUpper());
    }
    return {};
}

QString SettingsSession::musicbrainzServerNote(const QString& address) {
    if (!musicbrainz::server_address(address.toStdString())) {
        return QStringLiteral("This is no server's address, which is like http://server:5000: "
                              "it is not used.");
    }
    return QStringLiteral("A MusicBrainz server of your own, such as http://server:5000, asked "
                          "instead of musicbrainz.org. Engines ask it, so it has to be reachable "
                          "from their computers. Empty: musicbrainz.org, which needs no account.");
}

std::vector<SettingsSession::Choice> SettingsSession::colorSchemes() {
    std::vector<Choice> choices{
        {QStringLiteral("As the system"), QLatin1String(system_theme_id)},
    };
    for (const auto& found : discoverThemes()) {
        if (found.theme) {
            choices.push_back({found.theme->name, found.id});
        }
    }
    return choices;
}

// On top of the desktop's own scaling, which applies by itself.
std::vector<SettingsSession::Choice> SettingsSession::interfaceScales() {
    std::vector<Choice> choices;
    for (const auto scale : bench::interfaceScales()) {
        const auto percent = QString::number(qRound(scale * 100.0));
        choices.push_back(
            {scale == 1.0 ? QStringLiteral("As the system (100%)") : percent + QLatin1Char('%'),
             QString::number(scale)});
    }
    return choices;
}

std::vector<SettingsSession::Choice> SettingsSession::libraryButtonSizes() {
    return {{QStringLiteral("Small"), 10},
            {QStringLiteral("Normal"), library_button_size_default},
            {QStringLiteral("Large"), 16},
            {QStringLiteral("Very large"), 20}};
}

std::vector<SettingsSession::Choice> SettingsSession::ratingScales() {
    return {{QStringLiteral("Don't import"), QStringLiteral("off")},
            {QStringLiteral("1–5 (foobar2000)"), QStringLiteral("5")},
            {QStringLiteral("0–10"), QStringLiteral("10")},
            {QStringLiteral("0–100 (MusicBee, MediaMonkey)"), QStringLiteral("100")}};
}

std::vector<SettingsSession::Choice> SettingsSession::fetchSources() {
    // Bandcamp where the archive has no front cover.
    return {{QStringLiteral("Cover Art Archive, then Bandcamp"),
             QStringLiteral("coverartarchive+bandcamp")},
            {QStringLiteral("Cover Art Archive only"), QStringLiteral("coverartarchive")}};
}

std::vector<SettingsSession::Choice> SettingsSession::artistImageLocations() {
    return {{QStringLiteral("Artist folders (artist.jpg)"), QStringLiteral("artist-folder")},
            {QStringLiteral("Hidden folder in the music library (.melody/artists)"),
             QStringLiteral("library-hidden")}};
}

QStringList SettingsSession::folderImageNames() {
    return {QStringLiteral("cover.jpg"), QStringLiteral("folder.jpg")};
}

double SettingsSession::maximumPreamp() {
    return static_cast<double>(audio::maximum_replay_gain_preamp_db);
}

void SettingsSession::setValue(const QString& key, const QVariant& value) {
    values_.insert(key, value);
    if (key == buffer_profile_key) {
        const auto id = value.toString().toStdString();
        if (const auto preset = audio::playback_buffer_preset_from_id(id)) {
            const auto config = audio::playback_buffer_preset_config(*preset);
            values_.insert(buffer_capacity_key, static_cast<int>(config.capacity.count()));
            values_.insert(buffer_threshold_key, static_cast<int>(config.start_threshold.count()));
        }
    } else if (key == buffer_capacity_key) {
        // The buffer starts playing before it is full, never after.
        values_.insert(buffer_threshold_key,
                       std::min(values_.value(buffer_threshold_key).toInt(), value.toInt()));
    }
    emit changed();
}

bool SettingsSession::bufferCustom() const {
    return !audio::playback_buffer_preset_from_id(
        values_.value(buffer_profile_key).toString().toStdString());
}

// The engines elsewhere.

RemoteEngineSetting SettingsSession::engine() const {
    return engine_current_ >= 0 && engine_current_ < static_cast<int>(engines_.size())
               ? engines_[static_cast<std::size_t>(engine_current_)]
               : RemoteEngineSetting{};
}

QString SettingsSession::libraryEngine() const {
    return values_.value(QLatin1String(SettingsKeys::library_engine_key)).toString();
}

void SettingsSession::setLibraryEngine(const QString& engine) {
    if (engine == libraryEngine()) {
        return;
    }
    values_.insert(QLatin1String(SettingsKeys::library_engine_key), engine);
    emit changed();
}

void SettingsSession::selectEngine(const int row) {
    engine_current_ = row;
    emit enginesChanged(row);
}

bool SettingsSession::addEngineAt(const QString& typed) {
    const auto address = typedEngineAddress(typed);
    if (address.isEmpty()) {
        return false;
    }
    const auto known = std::ranges::find(engines_, address, &RemoteEngineSetting::address);
    const auto index = static_cast<int>(known - engines_.begin());
    if (known == engines_.end()) {
        engines_.push_back(RemoteEngineSetting{.address = address, .id = {}, .name = {}});
    }
    selectEngine(index);
    emit changed();
    return true;
}

void SettingsSession::removeEngine() {
    if (engine_current_ < 0 || engine_current_ >= static_cast<int>(engines_.size())) {
        return;
    }
    // The library's engine removed: this computer holds it.
    if (libraryEngine() == engines_[static_cast<std::size_t>(engine_current_)].address) {
        values_.insert(QLatin1String(SettingsKeys::library_engine_key),
                       QLatin1String(SettingsKeys::library_engine_local));
    }
    engines_.erase(engines_.begin() + engine_current_);
    selectEngine(std::min(engine_current_, static_cast<int>(engines_.size()) - 1));
}

// Saving.

void SettingsSession::saveChanges(const QVariantMap& before) {
    QSettings settings;
    for (auto entry = values_.cbegin(); entry != values_.cend(); ++entry) {
        if (entry.value() == before.value(entry.key()))
            continue;
        const auto& value = entry.value();
        settings.setValue(entry.key(), value.typeId() == QMetaType::QString
                                           ? QVariant(value.toString().trimmed())
                                           : value);
    }
}

std::optional<SettingsSession::Page> SettingsSession::save() {
    QSettings settings;
    const auto trimmed = [this](const QString& key) {
        return values_.value(key).toString().trimmed();
    };
    for (auto entry = values_.cbegin(); entry != values_.cend(); ++entry) {
        // A plugin's secret is kept apart, readable by its owner
        // alone, never with the settings.
        if (isPluginSecretKey(entry.key())) {
            savePluginSecret(entry.key(), entry.value().toString());
            continue;
        }
        settings.setValue(entry.key(), entry.value());
    }
    for (const auto* key :
         {SettingsKeys::acoustid_client_key, SettingsKeys::discogs_token_key,
          SettingsKeys::fanart_api_key, SettingsKeys::musicbrainz_server_key,
          SettingsKeys::engine_listen_key, SettingsKeys::artwork_folder_image_name_key}) {
        settings.setValue(QLatin1String(key), trimmed(QLatin1String(key)));
    }
    // The engines elsewhere, those with an address.
    std::vector<RemoteEngineSetting> kept;
    for (const auto& entry : engines_) {
        if (!entry.address.isEmpty()) {
            kept.push_back(entry);
        }
    }
    // Those found on the network while this was open stay.
    for (auto& added : loadRemoteEngines()) {
        const auto same = [&added](const RemoteEngineSetting& other) {
            return other.address == added.address;
        };
        if (std::ranges::none_of(opened_, same) && std::ranges::none_of(kept, same)) {
            kept.push_back(std::move(added));
        }
    }
    // Those removed here are not added again when they are found; those
    // listed are not forgotten.
    auto forgotten = forgottenEngines();
    for (const auto& before : opened_) {
        const bool gone = std::ranges::none_of(kept, [&before](const RemoteEngineSetting& other) {
            return other.address == before.address ||
                   (!before.id.isEmpty() && other.id == before.id);
        });
        if (gone && !before.id.isEmpty() && !forgotten.contains(before.id)) {
            forgotten.push_back(before.id);
        }
    }
    for (const auto& entry : kept) {
        if (!entry.id.isEmpty()) {
            forgotten.removeAll(entry.id);
        }
    }
    saveForgottenEngines(forgotten);
    saveRemoteEngines(kept);
    return std::nullopt;
}

} // namespace trackknife::bench
