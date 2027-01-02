// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include <QString>

#include <array>
#include <cstdint>

namespace trackknife::bench {

// The right-click menu of a list's tracks: what it can have, in its order,
// and where each entry stands -- as Settings has it.
enum class TrackMenuPlace : std::uint8_t { menu, submenu, hidden };

// The submenus entries can stand in; none, the menu or nowhere.
enum class TrackMenuGroup : std::uint8_t { none, tools, rate, locate, list, plugins };

enum class TrackMenuItem : std::uint8_t {
    play,
    play_next,
    up_next,
    link,
    edit_tags,
    identify,
    replaygain,
    convert,
    rate,
    rate_album,
    locate_artist,
    locate_album,
    copy,
    move,
    // Stands for every plugin's actions, each placed by its own setting.
    plugin_actions,
    lastfm,
    remove,
    sort,
    reverse,
    shuffle_albums,
    deduplicate,
    undo,
    redo,
};

struct TrackMenuEntry {
    TrackMenuItem item;
    // A line stands between one section and the next.
    int section;
    TrackMenuGroup group{TrackMenuGroup::none};
    // None, the entry is always in the menu: one left empty could not be opened.
    const char* setting{nullptr};
    TrackMenuPlace by_default{TrackMenuPlace::menu};
    // Else Settings says so once it is hidden.
    bool in_menu_bar{true};

    [[nodiscard]] QString label() const;
    // In its submenu, whose name says the rest.
    [[nodiscard]] QString submenuLabel() const;
    [[nodiscard]] TrackMenuPlace place() const;
};

inline constexpr std::array track_menu_entries{
    TrackMenuEntry{.item = TrackMenuItem::play, .section = 0},
    TrackMenuEntry{.item = TrackMenuItem::play_next,
                   .section = 0,
                   .setting = "track-menu/play-next",
                   .in_menu_bar = false},
    TrackMenuEntry{.item = TrackMenuItem::up_next,
                   .section = 0,
                   .setting = "track-menu/up-next",
                   .in_menu_bar = false},
    TrackMenuEntry{.item = TrackMenuItem::link,
                   .section = 0,
                   .setting = "track-menu/link",
                   .in_menu_bar = false},
    TrackMenuEntry{.item = TrackMenuItem::edit_tags,
                   .section = 1,
                   .group = TrackMenuGroup::tools,
                   .setting = "track-menu/edit-tags"},
    TrackMenuEntry{.item = TrackMenuItem::identify,
                   .section = 1,
                   .group = TrackMenuGroup::tools,
                   .setting = "track-menu/identify",
                   .by_default = TrackMenuPlace::submenu},
    TrackMenuEntry{.item = TrackMenuItem::replaygain,
                   .section = 1,
                   .group = TrackMenuGroup::tools,
                   .setting = "track-menu/replaygain",
                   .by_default = TrackMenuPlace::submenu},
    TrackMenuEntry{.item = TrackMenuItem::convert,
                   .section = 1,
                   .group = TrackMenuGroup::tools,
                   .setting = "track-menu/convert",
                   .by_default = TrackMenuPlace::submenu},
    TrackMenuEntry{.item = TrackMenuItem::rate,
                   .section = 1,
                   .group = TrackMenuGroup::rate,
                   .setting = "track-menu/rate",
                   .by_default = TrackMenuPlace::submenu,
                   .in_menu_bar = false},
    TrackMenuEntry{.item = TrackMenuItem::rate_album,
                   .section = 1,
                   .group = TrackMenuGroup::rate,
                   .setting = "track-menu/rate-album",
                   .by_default = TrackMenuPlace::submenu,
                   .in_menu_bar = false},
    TrackMenuEntry{.item = TrackMenuItem::locate_artist,
                   .section = 2,
                   .group = TrackMenuGroup::locate,
                   .setting = "track-menu/locate-artist",
                   .by_default = TrackMenuPlace::submenu},
    TrackMenuEntry{.item = TrackMenuItem::locate_album,
                   .section = 2,
                   .group = TrackMenuGroup::locate,
                   .setting = "track-menu/locate-album",
                   .by_default = TrackMenuPlace::submenu},
    TrackMenuEntry{.item = TrackMenuItem::copy,
                   .section = 2,
                   .group = TrackMenuGroup::list,
                   .setting = "track-menu/copy",
                   .in_menu_bar = false},
    TrackMenuEntry{.item = TrackMenuItem::move,
                   .section = 2,
                   .group = TrackMenuGroup::list,
                   .setting = "track-menu/move",
                   .in_menu_bar = false},
    TrackMenuEntry{.item = TrackMenuItem::plugin_actions,
                   .section = 2,
                   .group = TrackMenuGroup::plugins,
                   .by_default = TrackMenuPlace::submenu,
                   .in_menu_bar = false},
    TrackMenuEntry{.item = TrackMenuItem::lastfm,
                   .section = 2,
                   .group = TrackMenuGroup::plugins,
                   .setting = "track-menu/lastfm",
                   .by_default = TrackMenuPlace::submenu,
                   .in_menu_bar = false},
    TrackMenuEntry{.item = TrackMenuItem::remove,
                   .section = 3,
                   .group = TrackMenuGroup::list,
                   .setting = "track-menu/remove"},
    TrackMenuEntry{.item = TrackMenuItem::sort,
                   .section = 4,
                   .group = TrackMenuGroup::list,
                   .setting = "track-menu/sort",
                   .by_default = TrackMenuPlace::hidden},
    TrackMenuEntry{.item = TrackMenuItem::reverse,
                   .section = 4,
                   .group = TrackMenuGroup::list,
                   .setting = "track-menu/reverse",
                   .by_default = TrackMenuPlace::hidden},
    TrackMenuEntry{.item = TrackMenuItem::shuffle_albums,
                   .section = 4,
                   .group = TrackMenuGroup::list,
                   .setting = "track-menu/shuffle-albums",
                   .by_default = TrackMenuPlace::hidden},
    TrackMenuEntry{.item = TrackMenuItem::deduplicate,
                   .section = 4,
                   .group = TrackMenuGroup::list,
                   .setting = "track-menu/deduplicate",
                   .by_default = TrackMenuPlace::hidden},
    TrackMenuEntry{.item = TrackMenuItem::undo,
                   .section = 5,
                   .group = TrackMenuGroup::list,
                   .setting = "track-menu/undo",
                   .by_default = TrackMenuPlace::hidden},
    TrackMenuEntry{.item = TrackMenuItem::redo,
                   .section = 5,
                   .group = TrackMenuGroup::list,
                   .setting = "track-menu/redo",
                   .by_default = TrackMenuPlace::hidden},
};

// A plugin's action has a setting of its own.
[[nodiscard]] QString pluginActionMenuKey(const QString& plugin, const QString& action);
[[nodiscard]] TrackMenuPlace pluginActionPlace(const QString& plugin, const QString& action);

[[nodiscard]] QString trackMenuGroupLabel(TrackMenuGroup group);
// As the settings name a place.
[[nodiscard]] QString trackMenuPlaceId(TrackMenuPlace place);

} // namespace trackknife::bench
