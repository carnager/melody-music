// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/engine/naming_methods.hpp"

#include "trackknife/core/environment.hpp"
#include "trackknife/engine/file_work_wire.hpp"
#include "trackknife/engine/local_catalogue.hpp"
#include "trackknife/engine/workspace.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace trackknife::engine {
namespace {

using protocol::Json;

[[nodiscard]] core::Error bad_params(std::string message, std::string member) {
    return core::Error{.code = core::ErrorCode::invalid_argument,
                       .message = std::move(message),
                       .context = {{.key = "param", .value = std::move(member)}}};
}

[[nodiscard]] core::Result<Json> destinations(const Workspace& workspace) {
    auto saved = workspace.load_destination_profiles();
    if (!saved) {
        return std::unexpected(std::move(saved.error()));
    }
    auto list = Json::array();
    for (const auto& destination : *saved) {
        list.push_back(wire::encode(destination));
    }
    return Json{{"destinations", std::move(list)}};
}

} // namespace

core::Result<operations::KeptFolders> kept_folders(const Workspace& workspace,
                                                   const LocalCatalogue* catalogue) {
    operations::KeptFolders kept;
    auto destinations = workspace.load_destination_profiles();
    if (!destinations) {
        return std::unexpected(std::move(destinations.error()));
    }
    for (const auto& destination : *destinations) {
        operations::keep_folder(kept, destination.profile.root_raw_path);
    }
    if (catalogue != nullptr) {
        auto roots = catalogue->roots();
        if (!roots) {
            return std::unexpected(std::move(roots.error()));
        }
        for (const auto& root : *roots) {
            operations::keep_folder(kept, root.raw_path);
        }
    }
    return kept;
}

void register_naming_methods(protocol::Dispatcher& dispatcher, Workspace& workspace, EventSink sink,
                             const LocalCatalogue* catalogue) {
    dispatcher.on("destinations.list", [&workspace](const Json&) -> core::Result<Json> {
        return destinations(workspace);
    });

    const auto changed = [sink] {
        if (sink) {
            sink(protocol::Event{.name = "destinations.changed", .data = Json::object()});
        }
    };

    dispatcher.on(
        "destinations.save", [&workspace, changed](const Json& params) -> core::Result<Json> {
            const auto given = params.find("destination");
            if (given == params.end()) {
                return std::unexpected(bad_params("a destination is required", "destination"));
            }
            auto destination = wire::decode_saved_destination(*given);
            if (!destination) {
                return std::unexpected(std::move(destination.error()));
            }
            if (auto saved = workspace.upsert_destination_profile(*destination); !saved) {
                return std::unexpected(std::move(saved.error()));
            }
            changed();
            return destinations(workspace);
        });

    dispatcher.on("destinations.remove",
                  [&workspace, changed](const Json& params) -> core::Result<Json> {
                      const auto given = params.find("id");
                      if (given == params.end() || !given->is_string()) {
                          return std::unexpected(bad_params("an id is required", "id"));
                      }
                      auto id = core::StableId::parse(given->get<std::string>());
                      if (!id) {
                          return std::unexpected(bad_params("an id is required", "id"));
                      }
                      if (auto removed = workspace.remove_destination_profile(*id); !removed) {
                          return std::unexpected(std::move(removed.error()));
                      }
                      changed();
                      return destinations(workspace);
                  });

    dispatcher.on("folders.list", [catalogue](const Json& params) -> core::Result<Json> {
        std::filesystem::path folder;
        if (const auto given = params.find("path"); given != params.end() && !given->is_null()) {
            auto decoded = given->is_string()
                               ? protocol::decode_raw_path(given->get<std::string>())
                               : core::Result<std::string>{std::unexpected(core::Error{})};
            if (!decoded || decoded->empty() || decoded->front() != '/') {
                return std::unexpected(bad_params("path is an absolute encoded path", "path"));
            }
            folder = std::filesystem::path{*decoded}.lexically_normal();
        } else {
            const auto* home = trackknife::core::environment_variable("HOME");
            folder = home != nullptr && *home == '/' ? std::filesystem::path{home}
                                                     : std::filesystem::path{"/"};
        }
        if (folder.native().size() > 1U && folder.native().back() == '/') {
            folder = folder.parent_path();
        }
        std::error_code error;
        std::filesystem::directory_iterator entries{
            folder, std::filesystem::directory_options::skip_permission_denied, error};
        if (error) {
            return core::fail(core::ErrorCode::not_found,
                              "the folder cannot be read: " + error.message(),
                              {{.key = "path", .value = folder.native()}});
        }
        const bool links = params.value("links", false);
        std::vector<std::string> names;
        std::vector<std::string> linked;
        for (; entries != std::filesystem::directory_iterator{}; entries.increment(error)) {
            if (error) {
                break;
            }
            std::error_code kind;
            // What a move may go below: real folders, not links to them --
            // unless links are asked for, and said.
            const auto type = entries->symlink_status(kind).type();
            if (type == std::filesystem::file_type::directory) {
                names.push_back(entries->path().filename().native());
            } else if (links && type == std::filesystem::file_type::symlink &&
                       entries->is_directory(kind)) {
                names.push_back(entries->path().filename().native());
                linked.push_back(entries->path().filename().native());
            }
            if (names.size() > folder_list_limit) {
                return core::fail(core::ErrorCode::limit_exceeded,
                                  "the folder holds more folders than can be listed",
                                  {{.key = "path", .value = folder.native()}});
            }
        }
        std::ranges::sort(names);
        auto listed = Json::array();
        for (const auto& name : names) {
            listed.push_back(protocol::encode_raw_path(name));
        }
        auto links_listed = Json::array();
        for (const auto& name : linked) {
            links_listed.push_back(protocol::encode_raw_path(name));
        }
        // Where browsing starts: home, and the library's music folders.
        const auto* home = trackknife::core::environment_variable("HOME");
        auto roots = Json::array();
        if (catalogue != nullptr) {
            if (auto found = catalogue->roots()) {
                for (const auto& root : *found) {
                    roots.push_back(protocol::encode_raw_path(root.raw_path));
                }
            }
        }
        const auto parent = folder.parent_path();
        return Json{{"path", protocol::encode_raw_path(folder.native())},
                    {"parent",
                     parent == folder ? Json() : Json(protocol::encode_raw_path(parent.native()))},
                    {"folders", std::move(listed)},
                    {"linked", std::move(links_listed)},
                    {"home", home != nullptr && *home == '/' ? Json(protocol::encode_raw_path(home))
                                                             : Json(nullptr)},
                    {"roots", std::move(roots)}};
    });

    dispatcher.on(
        "folders.tops", [&workspace, catalogue](const Json& params) -> core::Result<Json> {
            const auto given = params.find("folders");
            std::vector<std::string> folders;
            if (given != params.end() && given->is_array()) {
                for (const auto& value : *given) {
                    auto decoded = value.is_string()
                                       ? protocol::decode_raw_path(value.get<std::string>())
                                       : core::Result<std::string>{std::unexpected(core::Error{})};
                    if (!decoded || !decoded->starts_with('/')) {
                        folders.clear();
                        break;
                    }
                    folders.push_back(std::move(*decoded));
                }
            }
            if (folders.empty()) {
                return std::unexpected(bad_params("folders are absolute encoded paths", "folders"));
            }
            auto kept = kept_folders(workspace, catalogue);
            if (!kept) {
                return std::unexpected(std::move(kept.error()));
            }
            const auto tops = operations::folder_tops(folders, *kept);
            auto choices = Json::array();
            for (const auto& choice : tops.choices) {
                choices.push_back(protocol::encode_raw_path(choice));
            }
            return Json{{"choices", std::move(choices)},
                        {"top", tops.top ? Json(protocol::encode_raw_path(*tops.top)) : Json()},
                        {"differing", tops.differing},
                        {"none_possible", tops.none_possible}};
        });

    dispatcher.on("folders.make", [](const Json& params) -> core::Result<Json> {
        const auto given = [&params](const char* key) -> std::optional<std::string> {
            const auto found = params.find(key);
            if (found == params.end() || !found->is_string()) {
                return std::nullopt;
            }
            auto decoded = protocol::decode_raw_path(found->get<std::string>());
            return decoded ? std::optional{std::move(*decoded)} : std::nullopt;
        };
        const auto path = given("path");
        if (!path || !path->starts_with('/')) {
            return std::unexpected(bad_params("path is an absolute encoded path", "path"));
        }
        const auto name = params.value("name", std::string{});
        if (name.empty() || name == "." || name == ".." ||
            name.find_first_of(std::string_view{"/\0", 2}) != std::string::npos) {
            return std::unexpected(bad_params("name is a folder's name, without a slash", "name"));
        }
        const auto made = std::filesystem::path{*path} / name;
        std::error_code error;
        if (std::filesystem::exists(made, error)) {
            return core::fail(core::ErrorCode::conflict, "there is already something of that name",
                              {{.key = "path", .value = made.native()}});
        }
        if (!std::filesystem::create_directory(made, error) || error) {
            return core::fail(core::ErrorCode::io,
                              "the folder could not be made: " + error.message(),
                              {{.key = "path", .value = made.native()}});
        }
        return Json{{"path", protocol::encode_raw_path(made.native())}};
    });
}

} // namespace trackknife::engine
