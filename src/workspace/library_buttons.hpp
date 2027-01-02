// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "workspace/library_browser.hpp"

#include <QString>

#include <array>

namespace trackknife::bench {

// What can be done with what is chosen in the library: its menu's commands,
// and the buttons on the row under the mouse -- those shown, as Settings has
// them.
struct LibraryButton {
    LocalLibraryAction action;
    const char* icon; // of the icon theme
    const char* setting;
    bool shown_by_default;

    [[nodiscard]] QString label() const;
    [[nodiscard]] bool shown() const;
};

// In the order the row has them.
inline constexpr std::array library_buttons{
    LibraryButton{LocalLibraryAction::append, "list-add", "appearance/library-button-append", true},
    LibraryButton{LocalLibraryAction::next, "go-next", "appearance/library-button-next", true},
    LibraryButton{LocalLibraryAction::new_list, "tab-new", "appearance/library-button-new-tab",
                  false},
    LibraryButton{LocalLibraryAction::request_next, "media-skip-forward",
                  "appearance/library-button-up-next-first", false},
    LibraryButton{LocalLibraryAction::request_end, "media-playlist-append",
                  "appearance/library-button-up-next", true},
    LibraryButton{LocalLibraryAction::replace, "media-playback-start",
                  "appearance/library-button-replace", true},
};
[[nodiscard]] const LibraryButton& libraryButton(LocalLibraryAction action);

// The side of a button's icon, in pixels.
inline constexpr auto library_button_size_key = "appearance/library-button-size";
inline constexpr int library_button_size_default = 12;
[[nodiscard]] int libraryButtonSize();

} // namespace trackknife::bench
