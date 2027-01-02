// SPDX-License-Identifier: GPL-3.0-only

#include "workspace/library_buttons.hpp"

#include <QCoreApplication>
#include <QSettings>

#include <algorithm>

namespace trackknife::bench {

QString LibraryButton::label() const {
    const auto tr = [](const char* text) {
        return QCoreApplication::translate("trackknife::bench::LibraryButton", text);
    };
    switch (action) {
    case LocalLibraryAction::append:
        return tr("Append to current list");
    case LocalLibraryAction::next:
        return tr("Insert next in current list");
    case LocalLibraryAction::replace:
        return tr("Replace list and play");
    case LocalLibraryAction::new_list:
        return tr("Open in new tab");
    case LocalLibraryAction::request_next:
        return tr("Play next (Up Next)");
    case LocalLibraryAction::request_end:
        return tr("Add to Up Next");
    }
    return {};
}

bool LibraryButton::shown() const {
    return QSettings{}.value(QLatin1String(setting), shown_by_default).toBool();
}

const LibraryButton& libraryButton(const LocalLibraryAction action) {
    return *std::ranges::find(library_buttons, action, &LibraryButton::action);
}

int libraryButtonSize() {
    // No larger than the lowest row, a track's, has room for.
    return std::clamp(
        QSettings{}
            .value(QLatin1String(library_button_size_key), library_button_size_default)
            .toInt(),
        8, 22);
}

} // namespace trackknife::bench
