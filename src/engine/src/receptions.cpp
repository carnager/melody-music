// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/engine/receptions.hpp"

#include "trackknife/core/atomic_rename.hpp"
#include "trackknife/core/sha256.hpp"
#include "trackknife/core/stable_id.hpp"
#include "trackknife/engine/catalogue.hpp"
#include "trackknife/engine/file_work_wire.hpp"
#include "trackknife/output/stream_query.hpp"
#include "trackknife/protocol/message.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <iostream>
#include <system_error>
#include <utility>

namespace trackknife::engine {
namespace {

using protocol::Json;

constexpr auto waiting_at_most = std::chrono::hours{1};

[[nodiscard]] core::Error refused(const core::ErrorCode code, std::string message) {
    return core::Error{.code = code, .message = std::move(message), .context = {}};
}

[[nodiscard]] bool within(const std::string_view path, const std::string_view folder) {
    if (folder.empty() || !path.starts_with(folder)) {
        return false;
    }
    return path.size() == folder.size() || folder.back() == '/' || path[folder.size()] == '/';
}

[[nodiscard]] bool exists(const std::string& raw_path) {
    struct stat status{};
    return ::lstat(raw_path.c_str(), &status) == 0 || errno != ENOENT;
}

void sync_folder(const std::filesystem::path& folder) {
    const auto descriptor = ::open(folder.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (descriptor >= 0) {
        static_cast<void>(::fsync(descriptor));
        ::close(descriptor);
    }
}

[[nodiscard]] bool write_all(const int descriptor, const char* data, std::size_t length) {
    while (length > 0U) {
        const auto written = ::write(descriptor, data, length);
        if (written < 0 && errno == EINTR) {
            continue;
        }
        if (written <= 0) {
            return false;
        }
        data += written;
        length -= static_cast<std::size_t>(written);
    }
    return true;
}

} // namespace

Receptions::Receptions(Catalogue& catalogue) : catalogue_(catalogue) {}

Receptions::~Receptions() {
    const std::lock_guard guard{mutex_};
    for (const auto& [id, pending] : pending_) {
        abandon(pending);
    }
}

bool Receptions::in_library(const std::string& raw_path) const {
    const auto roots = catalogue_.roots();
    return roots && std::ranges::any_of(*roots, [&raw_path](const auto& root) {
               return within(raw_path, root.raw_path) && raw_path != root.raw_path;
           });
}

void Receptions::abandon(const Pending& pending) {
    std::error_code ignored;
    if (!pending.part.empty()) {
        std::filesystem::remove(pending.part, ignored);
    }
    // Innermost first, and only while empty: anything else put there since
    // is not this one's to remove.
    for (const auto& folder : std::ranges::reverse_view(pending.made)) {
        std::filesystem::remove(folder, ignored);
    }
}

void Receptions::expire() {
    const auto now = std::chrono::steady_clock::now();
    for (auto at = pending_.begin(); at != pending_.end();) {
        if (!at->second.writing && at->second.expires < now) {
            abandon(at->second);
            at = pending_.erase(at);
        } else {
            ++at;
        }
    }
}

core::Result<std::string> Receptions::announce(const std::string& target, const std::int64_t size) {
    const std::filesystem::path path{target};
    if (!path.is_absolute() || path.lexically_normal() != path || !path.has_filename()) {
        return std::unexpected(
            refused(core::ErrorCode::invalid_argument, "a file is sent to an absolute path"));
    }
    if (size < 0) {
        return std::unexpected(refused(core::ErrorCode::invalid_argument, "a size is required"));
    }
    if (!in_library(target)) {
        return std::unexpected(refused(core::ErrorCode::unauthorized,
                                       "files are sent into the library's folders only"));
    }
    if (exists(target)) {
        return std::unexpected(
            refused(core::ErrorCode::conflict,
                    "a file is already there: " + core::display_raw_path(target)));
    }
    auto id = core::StableId::random().to_string();
    std::erase(id, '-');
    const std::lock_guard guard{mutex_};
    expire();
    pending_.emplace(id, Pending{.target = target,
                                 .part = {},
                                 .size = size,
                                 .expires = std::chrono::steady_clock::now() + waiting_at_most,
                                 .made = {},
                                 .digest = {},
                                 .writing = false});
    return id;
}

core::Result<void> Receptions::write(const std::string_view query, const std::int64_t length,
                                     const Read& read) {
    const auto id = output::query_value(query, "id").value_or("");
    std::filesystem::path target;
    {
        const std::lock_guard guard{mutex_};
        const auto at = pending_.find(id);
        if (at == pending_.end()) {
            return std::unexpected(
                refused(core::ErrorCode::not_found, "nothing announced as that"));
        }
        if (at->second.writing || !at->second.digest.empty()) {
            return std::unexpected(refused(core::ErrorCode::conflict, "already sent"));
        }
        if (length != at->second.size) {
            return std::unexpected(
                refused(core::ErrorCode::invalid_argument, "not the size announced"));
        }
        at->second.writing = true;
        target = at->second.target;
    }
    Pending written{.target = target.string(),
                    .part = {},
                    .size = length,
                    .expires = {},
                    .made = {},
                    .digest = {},
                    .writing = false};
    const auto failed = [this, &id, &written](core::Error error) -> core::Result<void> {
        abandon(written);
        const std::lock_guard guard{mutex_};
        pending_.erase(id);
        return std::unexpected(std::move(error));
    };
    // The folders it goes into, made now: the hidden file is written
    // beside where it goes, so taking it is a rename.
    for (auto folder = target.parent_path(); !folder.empty() && !exists(folder.string());
         folder = folder.parent_path()) {
        written.made.insert(written.made.begin(), folder);
    }
    for (const auto& folder : written.made) {
        std::error_code error;
        if (!std::filesystem::create_directory(folder, error) && error) {
            written.made.erase(std::ranges::find(written.made, folder), written.made.end());
            return failed(refused(core::ErrorCode::io, "could not make " +
                                                           core::display_raw_path(folder.string()) +
                                                           ": " + error.message()));
        }
    }
    written.part = core::temporary_sibling(target, "receiving");
    const auto descriptor =
        ::open(written.part.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (descriptor < 0) {
        const auto error = std::error_code{errno, std::generic_category()};
        written.part.clear();
        return failed(refused(core::ErrorCode::io, "could not write beside " +
                                                       core::display_raw_path(target.string()) +
                                                       ": " + error.message()));
    }
    core::Sha256 hash;
    std::int64_t received = 0;
    std::array<char, 65536> buffer{};
    bool good = true;
    while (received < length) {
        const auto got = read(buffer.data(), static_cast<std::size_t>(std::min<std::int64_t>(
                                                 length - received, buffer.size())));
        if (got <= 0) {
            good = false;
            break;
        }
        if (!write_all(descriptor, buffer.data(), static_cast<std::size_t>(got))) {
            good = false;
            break;
        }
        hash.update(std::string_view{buffer.data(), static_cast<std::size_t>(got)});
        received += got;
    }
    good = good && ::fsync(descriptor) == 0;
    good = ::close(descriptor) == 0 && good;
    if (!good) {
        return failed(refused(core::ErrorCode::io, "the file did not arrive whole"));
    }
    const std::lock_guard guard{mutex_};
    const auto at = pending_.find(id);
    if (at == pending_.end()) {
        abandon(written);
        return std::unexpected(refused(core::ErrorCode::not_found, "nothing announced as that"));
    }
    at->second.part = std::move(written.part);
    at->second.made = std::move(written.made);
    at->second.digest = hash.hex();
    at->second.writing = false;
    at->second.expires = std::chrono::steady_clock::now() + waiting_at_most;
    return {};
}

core::Result<core::LocalSourceRevision> Receptions::take(const std::string& id,
                                                         const std::string& sha256) {
    Pending pending;
    {
        const std::lock_guard guard{mutex_};
        const auto at = pending_.find(id);
        if (at == pending_.end()) {
            return std::unexpected(
                refused(core::ErrorCode::not_found, "nothing announced as that"));
        }
        if (at->second.writing || at->second.digest.empty()) {
            return std::unexpected(refused(core::ErrorCode::conflict, "not all of it is here yet"));
        }
        pending = std::move(at->second);
        pending_.erase(at);
    }
    if (pending.digest != sha256) {
        abandon(pending);
        return std::unexpected(refused(core::ErrorCode::io, "the file arrived changed"));
    }
    if (auto published =
            core::publish_no_replace_at(AT_FDCWD, pending.part.string(), AT_FDCWD, pending.target);
        !published) {
        abandon(pending);
        return std::unexpected(std::move(published.error()));
    }
    const std::filesystem::path target{pending.target};
    sync_folder(target.parent_path());
    auto revision = core::observe_local_source_revision(pending.target);
    if (!revision) {
        return std::unexpected(std::move(revision.error()));
    }
    // In the library at once; the watcher would find it too, later.
    if (auto indexed = catalogue_.refresh({pending.target}); !indexed) {
        std::cerr << "melodyd: a file received was not indexed: " << indexed.error().message
                  << "\n";
    }
    return revision;
}

core::Result<void> Receptions::remove(const std::string& raw_path,
                                      const core::LocalSourceRevision& revision) {
    if (!in_library(raw_path)) {
        return std::unexpected(refused(core::ErrorCode::unauthorized,
                                       "only files in the library's folders are removed"));
    }
    const auto now = core::observe_local_source_revision(raw_path);
    if (!now) {
        return std::unexpected(now.error());
    }
    if (*now != revision) {
        return std::unexpected(refused(core::ErrorCode::conflict,
                                       core::display_raw_path(raw_path) +
                                           " has changed since it was sent; it is left there"));
    }
    if (::unlink(raw_path.c_str()) != 0) {
        return std::unexpected(refused(
            core::ErrorCode::io, "could not remove " + core::display_raw_path(raw_path) + ": " +
                                     std::error_code{errno, std::generic_category()}.message()));
    }
    // The folders it left empty go too, up to the library folder it is in.
    const auto roots = catalogue_.roots();
    std::error_code ignored;
    for (auto folder = std::filesystem::path{raw_path}.parent_path();
         roots && std::ranges::any_of(*roots,
                                      [&folder](const auto& root) {
                                          return within(folder.string(), root.raw_path) &&
                                                 folder.string() != root.raw_path;
                                      });
         folder = folder.parent_path()) {
        if (!std::filesystem::remove(folder, ignored)) {
            break;
        }
    }
    if (auto dropped = catalogue_.refresh({raw_path}); !dropped) {
        std::cerr << "melodyd: a file removed again stays listed: " << dropped.error().message
                  << "\n";
    }
    return {};
}

void register_reception_methods(protocol::Dispatcher& dispatcher, Receptions& receptions,
                                const std::uint16_t port) {
    const auto path_of = [](const Json& params) -> core::Result<std::string> {
        const auto path = params.find("path");
        auto raw = path != params.end() && path->is_string()
                       ? protocol::decode_raw_path(path->get<std::string>())
                       : core::Result<std::string>{std::unexpected(core::Error{})};
        if (!raw) {
            return std::unexpected(
                refused(core::ErrorCode::invalid_argument, "an encoded path is required"));
        }
        return raw;
    };
    dispatcher.on("files.receive_ticket",
                  [&receptions, port, path_of](const Json& params) -> core::Result<Json> {
                      auto path = path_of(params);
                      if (!path) {
                          return std::unexpected(std::move(path.error()));
                      }
                      const auto size = params.find("size");
                      if (size == params.end() || !size->is_number_integer()) {
                          return std::unexpected(
                              refused(core::ErrorCode::invalid_argument, "a size is required"));
                      }
                      auto id = receptions.announce(*path, size->get<std::int64_t>());
                      if (!id) {
                          return std::unexpected(std::move(id.error()));
                      }
                      return Json{{"id", std::move(*id)}, {"port", port}};
                  });
    dispatcher.on("files.receive", [&receptions](const Json& params) -> core::Result<Json> {
        const auto id = params.value("id", std::string{});
        const auto sha256 = params.value("sha256", std::string{});
        if (id.empty() || sha256.empty()) {
            return std::unexpected(
                refused(core::ErrorCode::invalid_argument, "an id and a sha256 are required"));
        }
        auto revision = receptions.take(id, sha256);
        if (!revision) {
            return std::unexpected(std::move(revision.error()));
        }
        return Json{{"revision", wire::encode(*revision)}};
    });
    dispatcher.on(
        "files.unreceive", [&receptions, path_of](const Json& params) -> core::Result<Json> {
            auto path = path_of(params);
            if (!path) {
                return std::unexpected(std::move(path.error()));
            }
            const auto revision = params.find("revision");
            auto decoded =
                revision != params.end()
                    ? wire::decode_revision(*revision)
                    : core::Result<core::LocalSourceRevision>{std::unexpected(core::Error{})};
            if (!decoded) {
                return std::unexpected(
                    refused(core::ErrorCode::invalid_argument, "a revision is required"));
            }
            if (auto removed = receptions.remove(*path, *decoded); !removed) {
                return std::unexpected(std::move(removed.error()));
            }
            return Json::object();
        });
}

} // namespace trackknife::engine
