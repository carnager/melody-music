// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace trackknife::operations {

// The folders files were moved out of, removed once they are empty.
//
// A top folder is never removed, and the folders emptied below it are, all
// the way up to it. A folder is one when it holds a file named `.nodelete`,
// or when it is one of the engine's own: a music folder or a move
// destination. Below no top folder, only the folder the files were in goes.
// The mark is the person's: nothing here makes or deletes one.
//
// The home folder and those above it are tops only by a `.nodelete`: a
// destination there says nothing about every folder in it.
inline constexpr std::string_view top_folder_marker = ".nodelete";

// The engine's own folders: paths without a trailing slash.
using KeptFolders = std::set<std::string>;

// `raw_path` as KeptFolders holds it, and as it is without links.
void keep_folder(KeptFolders& kept, const std::string& raw_path);

// The nearest top folder of the files in `folder`, which may be that folder.
[[nodiscard]] std::optional<std::string> top_folder(const std::string& folder,
                                                    const KeptFolders& kept);

// Removes the folders in `left` that hold nothing, or only what a file
// manager wrote there (Thumbs.db, .DS_Store, desktop.ini), and those above
// them as said at the top. The folders removed.
std::vector<std::string> remove_left_folders(const std::set<std::string>& left,
                                             const KeptFolders& kept);

} // namespace trackknife::operations
