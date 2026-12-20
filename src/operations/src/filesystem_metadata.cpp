// SPDX-License-Identifier: GPL-3.0-only

#include "filesystem_metadata.hpp"

#include <algorithm>
#include <cerrno>
#include <system_error>
#include <utility>

namespace trackknife::operations::detail {
namespace {

using Code = core::ErrorCode;
constexpr std::size_t maximum_xattr_name_bytes = 1U * 1024U * 1024U;
constexpr std::size_t maximum_xattr_count = 4'096U;
constexpr std::size_t maximum_xattr_value_bytes = 16U * 1024U * 1024U;
constexpr std::size_t maximum_total_xattr_bytes = 64U * 1024U * 1024U;

} // namespace

core::Error FileOperation::error(Code code, std::string message) const {
    core::Error result{.code = code,
                       .message = std::move(message),
                       .context = {{"source", core::escape_raw_path(source)}}};
    if (!target.empty()) {
        result.context.push_back({"target", core::escape_raw_path(target)});
    }
    if (journal_id) {
        result.context.push_back({"journal_id", journal_id->to_string()});
    }
    return result;
}

core::Error FileOperation::system_error(std::string_view operation, int number) const {
    return error(Code::io, std::string{operation} + ": " +
                               std::error_code{number, std::generic_category()}.message());
}

core::Result<ExtendedAttributeListing>
FileOperation::attributes(const core::FileDescriptor& file, std::string_view description) const {
    const auto io = [&](int number, std::string_view saving, std::string_view copying) {
        return std::unexpected(
            target.empty()
                ? system_error(saving, number)
                : system_error(std::string{copying} + std::string{description} + " failed",
                               number));
    };
    const auto fail = [&](Code code, std::string_view saving, std::string_view copying) {
        return std::unexpected(error(code, target.empty()
                                               ? std::string{saving}
                                               : std::string{description} + std::string{copying}));
    };

    const auto listed = core::list_extended_attributes(file.get(), nullptr, 0U);
    if (listed < 0 && (errno == ENOTSUP || errno == EOPNOTSUPP)) {
        return ExtendedAttributeListing{.attributes = {}, .supported = false};
    }
    if (listed < 0) {
        return io(errno, "listing extended attributes failed", "Listing extended attributes on ");
    }
    if (static_cast<std::size_t>(listed) > maximum_xattr_name_bytes) {
        return fail(Code::limit_exceeded, "extended-attribute names exceed the commit limit",
                    " has too many extended-attribute name bytes");
    }
    std::string names(static_cast<std::size_t>(listed), '\0');
    if (!names.empty()) {
        const auto repeated =
            core::list_extended_attributes(file.get(), names.data(), names.size());
        if (repeated < 0) {
            return target.empty() ? fail(Code::io, "reading extended-attribute names failed", {})
                                  : io(errno, {}, "Reading extended-attribute names on ");
        }
        if (repeated != listed) {
            return fail(Code::conflict, "extended attributes changed while being read",
                        " extended attributes changed while being observed");
        }
    }

    ExtendedAttributeListing result;
    std::size_t total = 0U;
    for (std::size_t offset = 0U; offset < names.size();) {
        const auto end = names.find('\0', offset);
        if (end == std::string::npos || end == offset ||
            result.attributes.size() == maximum_xattr_count) {
            return fail(Code::backend, "extended-attribute name list is malformed",
                        " has a malformed extended-attribute name list");
        }
        auto name = names.substr(offset, end - offset);
        offset = end + 1U;
        const auto size = core::get_extended_attribute(file.get(), name.c_str(), nullptr, 0U);
        if (size < 0) {
            return io(errno, "sizing extended attribute failed",
                      "Sizing an extended attribute on ");
        }
        const auto bytes = static_cast<std::size_t>(size);
        if (bytes > maximum_xattr_value_bytes || bytes > maximum_total_xattr_bytes - total) {
            return fail(Code::limit_exceeded, "extended-attribute values exceed commit limits",
                        " extended-attribute values exceed copy limits");
        }
        total += bytes;
        std::vector<unsigned char> value(bytes);
        if (!value.empty()) {
            const auto read =
                core::get_extended_attribute(file.get(), name.c_str(), value.data(), value.size());
            if (read < 0) {
                return target.empty() ? fail(Code::io, "reading extended attribute failed", {})
                                      : io(errno, {}, "Reading an extended attribute on ");
            }
            if (read != size) {
                return fail(Code::conflict, "extended attribute changed while being read",
                            " extended attributes changed while being read");
            }
        }
        // Count all bytes against the limits. The destination manages
        // system attributes such as NFS ACLs and SELinux labels itself.
        if (core::user_extended_attribute(name)) {
            result.attributes.push_back({std::move(name), std::move(value)});
        }
    }
    std::ranges::sort(result.attributes, {}, &ExtendedAttribute::name);
    return result;
}

core::Result<void> FileOperation::verify_attributes(const core::FileDescriptor& original,
                                                    const core::FileDescriptor& prepared,
                                                    const ExtendedAttributeListing& expected,
                                                    std::string_view conflict) const {
    auto before = attributes(original, "the locked source");
    auto after = attributes(prepared, "the prepared target copy");
    if (!before || !after) {
        return std::unexpected(!before ? std::move(before.error()) : std::move(after.error()));
    }
    if (expected.differs_from(*before) || expected.differs_from(*after)) {
        return std::unexpected(error(Code::conflict, std::string{conflict}));
    }
    return {};
}

core::Result<AppliedFilesystemMetadata>
FileOperation::preserve(const core::FileDescriptor& original, const struct stat& status,
                        const ExtendedAttributeListing& expected,
                        const core::FileDescriptor& prepared) const {
    const auto io = [&](int number, std::string_view saving, std::string_view copying) {
        return std::unexpected(system_error(target.empty() ? saving : copying, number));
    };
    AppliedFilesystemMetadata applied;
    auto existing = attributes(prepared, "the prepared target copy");
    if (!existing) {
        return std::unexpected(std::move(existing.error()));
    }
    const int fd = prepared.get();
    for (const auto& attribute : existing->attributes) {
        if (!std::ranges::binary_search(expected.attributes, attribute.name, {},
                                        &ExtendedAttribute::name) &&
            core::remove_extended_attribute(fd, attribute.name.c_str()) != 0) {
            return io(errno, "removing unowned extended attribute failed",
                      "Removing an unowned prepared-copy extended attribute failed");
        }
    }
    if (!target.empty() && !existing->supported && !expected.attributes.empty()) {
        applied.notes.push_back("Extended attributes were not preserved: the destination "
                                "filesystem does not support them");
    }
    struct stat current{};
    if (::fstat(fd, &current) != 0) {
        return io(errno, "observing prepared ownership failed",
                  "Observing prepared-copy ownership failed");
    }
    if (!core::kept_identity(status, current).owner &&
        ::fchown(fd, status.st_uid, status.st_gid) != 0) {
        // A network filesystem may enforce its own identities.
        if (errno != EPERM && errno != ENOTSUP && errno != EOPNOTSUPP) {
            return io(errno, "preserving prepared ownership failed",
                      "Preserving prepared-copy ownership failed");
        }
        applied.ownership_preserved = false;
        if (!target.empty()) {
            applied.notes.push_back("File ownership was not preserved: the destination "
                                    "filesystem refused the change");
        }
    }
    if (core::keep_mode(fd, status.st_mode & 07777) != 0) {
        return io(errno, "preserving prepared permissions failed",
                  "Preserving prepared-copy permissions failed");
    }
    // A share may accept the change without keeping it. Verify against
    // what it actually kept for the remainder of preparation.
    struct stat settled{};
    if (::fstat(fd, &settled) != 0) {
        return io(errno, "observing prepared permissions failed",
                  "Observing prepared-copy permissions failed");
    }
    if (!target.empty()) {
        const auto kept = core::kept_identity(status, settled);
        if (!kept.owner && applied.ownership_preserved) {
            applied.ownership_preserved = false;
            applied.notes.push_back("File ownership was not preserved: the destination "
                                    "filesystem decides it");
        }
        if (!kept.mode) {
            applied.mode_preserved = false;
            applied.notes.push_back("File permissions were not preserved: the destination "
                                    "filesystem decides them");
        }
    }
    if (existing->supported) {
        for (const auto& attribute : expected.attributes) {
            const auto* data = attribute.value.empty() ? nullptr : attribute.value.data();
            if (core::set_extended_attribute(fd, attribute.name.c_str(), data,
                                             attribute.value.size()) != 0) {
                return io(errno, "preserving extended attribute failed",
                          "Preserving a prepared-copy extended attribute failed");
            }
        }
    }
    auto verified = verify_attributes(
        original, prepared, expected,
        target.empty() ? "filesystem metadata changed during preparation"
                       : "Filesystem extended attributes changed during copy preparation");
    if (!verified) {
        return std::unexpected(std::move(verified.error()));
    }
    if (::fstat(fd, &current) != 0 || !core::same_identity(settled, current)) {
        return std::unexpected(error(
            Code::conflict,
            target.empty() ? "prepared ownership or permissions changed"
                           : "Prepared-copy ownership or permissions changed during preparation"));
    }
    return applied;
}

} // namespace trackknife::operations::detail
