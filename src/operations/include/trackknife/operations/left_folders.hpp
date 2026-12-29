// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/result.hpp"
#include "trackknife/operations/output_path_preflight.hpp"

#include <optional>
#include <set>
#include <span>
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
//
// The home folder and those above it are tops only by a `.nodelete`: a
// destination there says nothing about every folder in it.
inline constexpr std::string_view top_folder_marker = ".nodelete";

// The engine's own folders: paths without a trailing slash.
using KeptFolders = std::set<std::string>;

// `raw_path` as KeptFolders holds it, and as it is without links.
void keep_folder(KeptFolders& kept, const std::string& raw_path);

// What can be chosen as the top folder of files in `folders`.
struct FolderTops {
    // The folders all of them are in, nearest first, which can be marked or
    // are tops already. The first is the folder itself where there is one.
    std::vector<std::string> choices;
    // The nearest top now; none, or not the same for all of them.
    std::optional<std::string> top;
    bool differing{false};
    // Whether having none is a choice: not below a folder of the engine's.
    bool none_possible{true};

    friend bool operator==(const FolderTops&, const FolderTops&) = default;
};
[[nodiscard]] FolderTops folder_tops(std::span<const std::string> folders, const KeptFolders& kept);

// The top folder a plan chooses (OutputPathPlan::folder_top), looked at:
// blocking issues where it cannot be marked, or a nearer mark not removed.
[[nodiscard]] std::vector<OutputPathPreflightIssue> check_folder_top(const OutputPathPlan& plan,
                                                                     const KeptFolders& kept);

// The chosen top marked, and the marks nearer to the files removed -- empty
// ones only. Nothing where the plan chooses none.
[[nodiscard]] core::Result<void> mark_folder_top(const OutputPathPlan& plan,
                                                 const KeptFolders& kept);

// Removes the folders in `left` that hold nothing, or only what a file
// manager wrote there (Thumbs.db, .DS_Store, desktop.ini), and those above
// them as said at the top. The folders removed.
std::vector<std::string> remove_left_folders(const std::set<std::string>& left,
                                             const KeptFolders& kept);

} // namespace trackknife::operations
