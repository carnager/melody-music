// SPDX-License-Identifier: GPL-3.0-only

#include "workspace/track_menu.hpp"

#include <QCoreApplication>
#include <QSettings>

namespace trackknife::bench {
namespace {

QString tr(const char* text) {
    return QCoreApplication::translate("trackknife::bench::TrackMenuEntry", text);
}

TrackMenuPlace saved(const QString& key, const TrackMenuPlace by_default) {
    const auto value = QSettings{}.value(key).toString();
    for (const auto place :
         {TrackMenuPlace::menu, TrackMenuPlace::submenu, TrackMenuPlace::hidden}) {
        if (value == trackMenuPlaceId(place)) {
            return place;
        }
    }
    return by_default;
}

} // namespace

QString TrackMenuEntry::label() const {
    switch (item) {
    case TrackMenuItem::play:
        return tr("Play");
    case TrackMenuItem::play_next:
        return tr("Play next");
    case TrackMenuItem::up_next:
        return tr("Add to Up Next");
    case TrackMenuItem::link:
        return tr("Link tracks");
    case TrackMenuItem::edit_tags:
        return tr("Edit tags…");
    case TrackMenuItem::identify:
        return tr("Identify…");
    case TrackMenuItem::replaygain:
        return tr("ReplayGain…");
    case TrackMenuItem::convert:
        return tr("Convert files…");
    case TrackMenuItem::rate:
        return tr("Rate");
    case TrackMenuItem::rate_album:
        return tr("Rate album");
    case TrackMenuItem::locate_artist:
        return tr("Locate artist");
    case TrackMenuItem::locate_album:
        return tr("Locate album");
    case TrackMenuItem::copy:
        return tr("Copy to list");
    case TrackMenuItem::move:
        return tr("Move to list");
    case TrackMenuItem::plugin_actions:
        return tr("Plugins");
    case TrackMenuItem::lastfm:
        return tr("Last.fm");
    case TrackMenuItem::remove:
        return tr("Remove selected");
    case TrackMenuItem::sort:
        return tr("Sort list");
    case TrackMenuItem::reverse:
        return tr("Reverse list");
    case TrackMenuItem::shuffle_albums:
        return tr("Shuffle albums");
    case TrackMenuItem::deduplicate:
        return tr("Remove duplicate entries");
    case TrackMenuItem::undo:
        return tr("Undo list edit");
    case TrackMenuItem::redo:
        return tr("Redo list edit");
    }
    return {};
}

QString TrackMenuEntry::submenuLabel() const {
    switch (item) {
    case TrackMenuItem::rate:
        return tr("Track");
    case TrackMenuItem::rate_album:
    case TrackMenuItem::locate_album:
        return tr("Album");
    case TrackMenuItem::locate_artist:
        return tr("Artist");
    default:
        return label();
    }
}

TrackMenuPlace TrackMenuEntry::place() const {
    return setting == nullptr ? by_default : saved(QLatin1String(setting), by_default);
}

QString pluginActionMenuKey(const QString& plugin, const QString& action) {
    return QStringLiteral("track-menu/plugins/%1/%2").arg(plugin, action);
}

TrackMenuPlace pluginActionPlace(const QString& plugin, const QString& action) {
    return saved(pluginActionMenuKey(plugin, action), TrackMenuPlace::submenu);
}

QString trackMenuGroupLabel(const TrackMenuGroup group) {
    switch (group) {
    case TrackMenuGroup::none:
        return {};
    case TrackMenuGroup::tools:
        return tr("Tools");
    case TrackMenuGroup::rate:
        return tr("Rate");
    case TrackMenuGroup::locate:
        return tr("Locate");
    case TrackMenuGroup::list:
        return tr("List");
    case TrackMenuGroup::plugins:
        return tr("Plugins");
    }
    return {};
}

QString trackMenuPlaceId(const TrackMenuPlace place) {
    return place == TrackMenuPlace::menu      ? QStringLiteral("menu")
           : place == TrackMenuPlace::submenu ? QStringLiteral("submenu")
                                              : QStringLiteral("hidden");
}

} // namespace trackknife::bench
