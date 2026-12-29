// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/operations/left_folders.hpp"

#include "trackknife/core/environment.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <filesystem>
#include <ranges>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>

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

std::optional<std::string> top_folder(const std::string& folder, const KeptFolders& kept) {
    for (Path at{folder}; !is_root(at); at = at.parent_path()) {
        if (marked(at) || engines_top(at, kept)) {
            return at.native();
        }
    }
    return std::nullopt;
}

std::vector<std::string> remove_left_folders(const std::set<std::string>& left,
                                             const KeptFolders& kept) {
    std::vector<std::string> removed;
    // A folder sorts after those it is in: the innermost first.
    for (const auto& raw_path : left | std::views::reverse) {
        const auto top = top_folder(raw_path, kept);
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
