// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/operations/left_folders.hpp"

#include "trackknife/core/environment.hpp"
#include "trackknife/core/local_sources.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <fcntl.h>
#include <filesystem>
#include <ranges>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace trackknife::operations {
namespace {

using Path = std::filesystem::path;

[[nodiscard]] bool is_root(const Path& folder) { return folder == folder.parent_path(); }

[[nodiscard]] bool at_or_above(const Path& folder, const Path& other) {
    return std::ranges::mismatch(folder, other).in1 == folder.end();
}

[[nodiscard]] bool holds_home(const Path& folder) {
    const auto* home = core::environment_variable("HOME");
    return home != nullptr && *home == '/' && at_or_above(folder, Path{home}.lexically_normal());
}

[[nodiscard]] std::string marker_in(const Path& folder) {
    return (folder / top_folder_marker).native();
}

// One that cannot be looked for counts as there: nothing is removed then.
[[nodiscard]] bool marked(const Path& folder) {
    struct stat status{};
    return ::lstat(marker_in(folder).c_str(), &status) == 0 ||
           (errno != ENOENT && errno != ENOTDIR);
}

[[nodiscard]] bool engines_top(const Path& folder, const KeptFolders& kept) {
    return kept.contains(folder.native()) && !holds_home(folder);
}

[[nodiscard]] std::optional<Path> nearest_top(Path folder, const KeptFolders& kept) {
    for (; !is_root(folder); folder = folder.parent_path()) {
        if (marked(folder) || engines_top(folder, kept)) {
            return folder;
        }
    }
    return std::nullopt;
}

[[nodiscard]] bool can_write_in(const Path& folder) {
    return ::access(folder.c_str(), W_OK | X_OK) == 0;
}

[[nodiscard]] bool file_managers_own(std::string name) {
    std::ranges::transform(name, name.begin(), [](const unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return name == "thumbs.db" || name == ".ds_store" || name == "desktop.ini";
}

[[nodiscard]] bool remove_empty(const Path& folder) {
    if (::rmdir(folder.c_str()) == 0) {
        return true;
    }
    if (errno != ENOTEMPTY && errno != EEXIST) {
        return false;
    }
    std::vector<Path> leavings;
    std::error_code error;
    std::filesystem::directory_iterator entries{folder, error};
    for (; !error && entries != std::filesystem::directory_iterator{}; entries.increment(error)) {
        struct stat status{};
        if (!file_managers_own(entries->path().filename().native()) ||
            ::lstat(entries->path().c_str(), &status) != 0 || !S_ISREG(status.st_mode)) {
            return false;
        }
        leavings.push_back(entries->path());
    }
    if (error) {
        return false;
    }
    for (const auto& file : leavings) {
        if (::unlink(file.c_str()) != 0) {
            return false;
        }
    }
    return ::rmdir(folder.c_str()) == 0;
}

// The folders a plan moves tracks out of.
[[nodiscard]] std::set<std::string> left_by(const OutputPathPlan& plan) {
    std::set<std::string> left;
    for (const auto& source : plan.sources) {
        const auto from = Path{source.source_raw_path}.parent_path();
        if (!source.companion && from != Path{source.target_raw_path}.parent_path()) {
            left.insert(from.native());
        }
    }
    return left;
}

// The marks between the files and the top chosen, which would come first.
[[nodiscard]] std::set<Path> nearer_marks(const OutputPathPlan& plan, const KeptFolders& kept) {
    std::set<Path> found;
    for (const auto& left : left_by(plan)) {
        for (Path folder{left};
             !is_root(folder) && folder != plan.folder_top->raw_path && !engines_top(folder, kept);
             folder = folder.parent_path()) {
            if (marked(folder)) {
                found.insert(folder);
            }
        }
    }
    return found;
}

// A mark somebody wrote into is theirs to delete.
[[nodiscard]] bool can_unmark(const Path& folder) {
    struct stat status{};
    return ::lstat(marker_in(folder).c_str(), &status) == 0 && S_ISREG(status.st_mode) &&
           status.st_size == 0 && can_write_in(folder);
}

[[nodiscard]] core::Error system_failure(const std::string& what, const Path& folder,
                                         const int error) {
    return core::Error{
        .code = core::ErrorCode::io,
        .message = what + " " + core::display_raw_path(marker_in(folder)) + ": " +
                   std::error_code{error, std::generic_category()}.message() +
                   "; nothing was moved",
        .context = {{.key = "path", .value = core::escape_raw_path(folder.native())}}};
}

} // namespace

void keep_folder(KeptFolders& kept, const std::string& raw_path) {
    const auto plain = [](const Path& path) {
        auto normal = path.lexically_normal();
        return normal.has_filename() ? normal : normal.parent_path();
    };
    kept.insert(plain(raw_path).native());
    std::error_code error;
    if (const auto real = std::filesystem::canonical(raw_path, error); !error) {
        kept.insert(plain(real).native());
    }
}

FolderTops folder_tops(const std::span<const std::string> folders, const KeptFolders& kept) {
    FolderTops result;
    if (folders.empty()) {
        return result;
    }
    Path common{folders.front()};
    const auto first = nearest_top(common, kept);
    for (const auto& folder : folders) {
        while (!at_or_above(common, folder)) {
            common = common.parent_path();
        }
        result.differing = result.differing || nearest_top(folder, kept) != first;
    }
    if (first && !result.differing) {
        result.top = first->native();
    }
    for (auto folder = common; !is_root(folder) && !holds_home(folder);
         folder = folder.parent_path()) {
        const bool own = engines_top(folder, kept);
        if (own || marked(folder) || can_write_in(folder)) {
            result.choices.push_back(folder.native());
        }
        if (own) {
            result.none_possible = false;
            break;
        }
    }
    if (result.top && !std::ranges::contains(result.choices, *result.top)) {
        result.choices.push_back(*result.top);
    }
    return result;
}

std::vector<OutputPathPreflightIssue> check_folder_top(const OutputPathPlan& plan,
                                                       const KeptFolders& kept) {
    std::vector<OutputPathPreflightIssue> issues;
    if (!plan.folder_top) {
        return issues;
    }
    const auto refuse = [&issues](const Path& folder, std::string message) {
        issues.push_back({.kind = OutputPathPreflightIssueKind::folder_top_unusable,
                          .blocking = true,
                          .message = std::move(message),
                          .item_indexes = {},
                          .source_raw_path = folder.native(),
                          .target_raw_path = {}});
    };
    if (const auto& top = plan.folder_top->raw_path; !top.empty()) {
        for (const auto& left : left_by(plan)) {
            if (!at_or_above(top, left)) {
                refuse(left, "The files are not in " + core::display_raw_path(top));
                return issues;
            }
        }
        if (!engines_top(top, kept) && !marked(top) && !can_write_in(top)) {
            refuse(top, "The folder to keep cannot be marked with " +
                            std::string{top_folder_marker} + ": nothing can be written in it");
        }
    }
    for (const auto& folder : nearer_marks(plan, kept)) {
        if (!can_unmark(folder)) {
            refuse(folder, "This folder is kept by a " + std::string{top_folder_marker} +
                               " that is not empty or cannot be deleted; delete it yourself");
        }
    }
    return issues;
}

core::Result<void> mark_folder_top(const OutputPathPlan& plan, const KeptFolders& kept) {
    if (!plan.folder_top) {
        return {};
    }
    if (const auto issues = check_folder_top(plan, kept); !issues.empty()) {
        return core::fail(
            core::ErrorCode::conflict, issues.front().message + "; nothing was moved",
            {{.key = "path", .value = core::escape_raw_path(issues.front().source_raw_path)}});
    }
    if (const Path top{plan.folder_top->raw_path};
        !top.empty() && !engines_top(top, kept) && !marked(top)) {
        const auto file =
            ::open(marker_in(top).c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (file < 0) {
            return std::unexpected(system_failure("Could not make", top, errno));
        }
        ::close(file);
    }
    for (const auto& folder : nearer_marks(plan, kept)) {
        if (::unlink(marker_in(folder).c_str()) != 0) {
            return std::unexpected(system_failure("Could not delete", folder, errno));
        }
    }
    return {};
}

std::vector<std::string> remove_left_folders(const std::set<std::string>& left,
                                             const KeptFolders& kept) {
    std::vector<std::string> removed;
    // A folder sorts after those it is in: the innermost first.
    for (const auto& raw_path : left | std::views::reverse) {
        const auto top = nearest_top(raw_path, kept);
        for (Path folder{raw_path}; folder != top && !is_root(folder) &&
                                    !kept.contains(folder.native()) && remove_empty(folder);
             folder = folder.parent_path()) {
            removed.push_back(folder.native());
            if (!top) {
                break;
            }
        }
    }
    return removed;
}

} // namespace trackknife::operations
