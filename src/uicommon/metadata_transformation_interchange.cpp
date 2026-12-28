// SPDX-License-Identifier: GPL-3.0-only

#include "uicommon/metadata_transformation_interchange.hpp"

#include "trackknife/core/unicode.hpp"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QSaveFile>
#include <QString>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

namespace trackknife::ui {
namespace {

constexpr auto interchange_format = "trackknife-metadata-transformation-chain";
// Exports before the application reclaimed its original name used this id.
constexpr auto legacy_interchange_format = "trackbench-metadata-transformation-chain";
constexpr std::uint32_t interchange_version = 1U;

[[nodiscard]] core::Error interchangeError(const core::ErrorCode code, std::string message,
                                           const std::string_view location = {}) {
    core::Error error{.code = code, .message = std::move(message), .context = {}};
    if (!location.empty()) {
        error.context.push_back({"location", std::string{location}});
    }
    return error;
}

[[nodiscard]] QString jsonString(const std::string_view value) {
    return QString::fromUtf8(value.data(), static_cast<qsizetype>(value.size()));
}

[[nodiscard]] std::string exactUtf8(const QString& value) {
    const auto bytes = value.toUtf8();
    return {bytes.constData(), static_cast<std::size_t>(bytes.size())};
}

using Action = metadata::MetadataTransformationAction;
using Scale = metadata::PlainRatingScale;

struct ActionKind {
    std::string_view name;
    Action prototype;
};

const ActionKind actionKinds[] = {
    {"set_values", metadata::MetadataSetValuesAction{}},
    {"add_values", metadata::MetadataAddValuesAction{}},
    {"remove_field", metadata::MetadataRemoveFieldAction{}},
    {"remove_field_if", metadata::MetadataRemoveFieldIfAction{}},
    {"transform_values", metadata::MetadataTransformValuesAction{}},
    {"format_value", metadata::MetadataFormatValueAction{}},
    {"copy_field", metadata::MetadataCopyFieldAction{}},
    {"split_values", metadata::MetadataSplitValuesAction{}},
    {"join_values", metadata::MetadataJoinValuesAction{}},
    {"remove_matching_values", metadata::MetadataRemoveMatchingValuesAction{}},
    {"replace_matching_values", metadata::MetadataReplaceMatchingValuesAction{}},
    {"number_selected_items", metadata::MetadataNumberSelectedItemsAction{}},
    {"number_grouped_items", metadata::MetadataNumberGroupedItemsAction{}},
    {"keep_first_characters", metadata::MetadataKeepFirstCharactersAction{}},
    {"capture_values", metadata::MetadataCaptureValuesAction{}},
    {"blocklist_fields", metadata::MetadataBlocklistFieldsAction{}},
    {"allowlist_fields", metadata::MetadataAllowlistFieldsAction{}},
    {"convert_rating", metadata::MetadataConvertRatingAction{}},
};
static_assert(std::size(actionKinds) == std::variant_size_v<Action>);

// Import, export and the pre-allocation text limit use the same fields.
// Keep the read order stable so the same invalid field is reported first.
void actionFields(auto& step, auto field) {
    if constexpr (requires { step.target_field; }) {
        field("target_field", step.target_field);
    }
    if constexpr (requires { step.values; }) {
        field("values", step.values);
    }
    if constexpr (requires { step.fields; }) {
        field("fields", step.fields);
    }
    if constexpr (requires { step.condition; }) {
        field("condition", step.condition);
    }
    if constexpr (std::is_same_v<std::remove_cvref_t<decltype(step)>,
                                 metadata::MetadataFormatValueAction>) {
        field("source", step.source);
    }
    if constexpr (requires { step.dialect; }) {
        field("dialect", step.dialect);
    }
    if constexpr (requires { step.match_mode; }) {
        field("match_mode", step.match_mode);
    }
    if constexpr (requires { step.transform; }) {
        field("transform", step.transform);
    }
    if constexpr (requires { step.source_field; }) {
        field("source_field", step.source_field);
    }
    if constexpr (requires { step.scale; }) {
        field("scale", step.scale);
    }
    if constexpr (requires { step.separator; }) {
        field("separator", step.separator);
    }
    if constexpr (requires { step.match; }) {
        field("match", step.match);
    }
    if constexpr (requires { step.replacement_values; }) {
        field("replacement_values", step.replacement_values);
    }
    if constexpr (requires { step.group_expression; }) {
        field("group_expression", step.group_expression);
    }
    if constexpr (requires { step.start; }) {
        field("start", step.start);
        field("padding", step.padding);
    }
    if constexpr (requires { step.character_count; }) {
        field("character_count", step.character_count);
    }
    if constexpr (requires { step.source_kind; }) {
        field("source_kind", step.source_kind);
        field("source", step.source);
        field("pattern", step.pattern);
    }
}

[[nodiscard]] bool fitsTextBudget(const metadata::MetadataTransformationChain& chain) {
    auto remaining = static_cast<std::size_t>(metadata_transformation_interchange_maximum_bytes);
    const auto count = [&](std::string_view text) {
        if (text.size() > remaining) {
            return false;
        }
        remaining -= text.size();
        return true;
    };
    bool fits = count(chain.name);
    const auto check = [&]<typename T>(const char*, const T& value) {
        if constexpr (std::is_same_v<T, std::string>) {
            fits = fits && count(value);
        } else if constexpr (std::is_same_v<T, std::vector<std::string>>) {
            fits = fits && std::ranges::all_of(value, count);
        } else if constexpr (requires { value.dialect; }) {
            fits = fits && count(value.dialect);
        }
    };
    for (const auto& action : chain.actions) {
        std::visit([&](const auto& step) { actionFields(step, check); }, action);
        if (!fits) {
            break;
        }
    }
    return fits;
}

[[nodiscard]] core::Error wrongKeys(std::string_view location) {
    return interchangeError(core::ErrorCode::invalid_argument,
                            "Native tagging-script JSON contains missing or unexpected fields",
                            location);
}

[[nodiscard]] core::Result<void> requireExactKeys(const QJsonObject& object,
                                                  std::initializer_list<const char*> keys,
                                                  std::string_view location) {
    if (object.size() != static_cast<qsizetype>(keys.size()) ||
        !std::ranges::all_of(
            keys, [&](const char* key) { return object.contains(QLatin1StringView{key}); })) {
        return std::unexpected(wrongKeys(location));
    }
    return {};
}

[[nodiscard]] core::Result<std::string> readString(const QJsonObject& object, const char* key,
                                                   const std::string_view location) {
    const auto value = object.value(QString::fromLatin1(key));
    if (!value.isString()) {
        return std::unexpected(interchangeError(core::ErrorCode::invalid_argument,
                                                "Native tagging-script field must be a string",
                                                location));
    }
    return exactUtf8(value.toString());
}

[[nodiscard]] core::Result<std::uint32_t> readUnsigned(const QJsonObject& object, const char* key,
                                                       const std::string_view location) {
    const auto value = object.value(QString::fromLatin1(key));
    if (!value.isDouble()) {
        return std::unexpected(interchangeError(core::ErrorCode::invalid_argument,
                                                "Native tagging-script field must be an integer",
                                                location));
    }
    const auto number = value.toDouble();
    if (!std::isfinite(number) || number < 0.0 ||
        number > static_cast<double>(std::numeric_limits<std::uint32_t>::max()) ||
        std::trunc(number) != number) {
        return std::unexpected(interchangeError(
            core::ErrorCode::invalid_argument,
            "Native tagging-script integer is outside the supported range", location));
    }
    return static_cast<std::uint32_t>(number);
}

[[nodiscard]] QJsonArray valuesToJson(const std::vector<std::string>& values) {
    QJsonArray result;
    for (const auto& value : values) {
        result.push_back(jsonString(value));
    }
    return result;
}

[[nodiscard]] core::Result<std::vector<std::string>>
readValues(const QJsonObject& object, const char* key, const std::string_view location) {
    const auto value = object.value(QString::fromLatin1(key));
    if (!value.isArray()) {
        return std::unexpected(
            interchangeError(core::ErrorCode::invalid_argument,
                             "Native tagging-script exact values must be a JSON array", location));
    }
    const auto array = value.toArray();
    std::vector<std::string> result;
    result.reserve(static_cast<std::size_t>(array.size()));
    for (const auto& entry : array) {
        if (!entry.isString()) {
            return std::unexpected(interchangeError(
                core::ErrorCode::invalid_argument,
                "Native tagging-script exact values must all be strings", location));
        }
        result.push_back(exactUtf8(entry.toString()));
    }
    return result;
}

template <typename Dialect> [[nodiscard]] QJsonObject dialectToJson(const Dialect& dialect) {
    return QJsonObject{
        {QStringLiteral("compiler_schema"), static_cast<qint64>(dialect.compiler_schema)},
        {QStringLiteral("dialect"), jsonString(dialect.dialect)},
        {QStringLiteral("dialect_version"), static_cast<qint64>(dialect.dialect_version)},
    };
}

template <typename Dialect>
[[nodiscard]] core::Result<Dialect> readDialect(const QJsonObject& object,
                                                const std::string_view location) {
    const auto value = object.value(QStringLiteral("dialect"));
    if (!value.isObject()) {
        return std::unexpected(
            interchangeError(core::ErrorCode::invalid_argument,
                             "Native tagging-script dialect identity must be an object", location));
    }
    const auto dialect_object = value.toObject();
    if (auto keys = requireExactKeys(dialect_object,
                                     {"compiler_schema", "dialect", "dialect_version"}, location);
        !keys) {
        return std::unexpected(keys.error());
    }
    auto name = readString(dialect_object, "dialect", location);
    auto version = readUnsigned(dialect_object, "dialect_version", location);
    auto compiler = readUnsigned(dialect_object, "compiler_schema", location);
    if (!name) {
        return std::unexpected(name.error());
    }
    if (!version) {
        return std::unexpected(version.error());
    }
    if (!compiler) {
        return std::unexpected(compiler.error());
    }
    return Dialect{
        .dialect = std::move(*name), .dialect_version = *version, .compiler_schema = *compiler};
}

template <typename Enum> struct Label {
    Enum value;
    std::string_view name;
};

using Mode = metadata::MetadataFieldMatchMode;
using Transform = metadata::MetadataValueTransformKind;
using Source = metadata::MetadataCaptureSourceKind;
constexpr Label<Mode> matchModes[] = {{Mode::logical, "logical"},
                                      {Mode::exact_native, "exact_native"}};
constexpr Label<Transform> transforms[] = {{Transform::trim_ascii, "trim_ascii"},
                                           {Transform::lowercase, "lowercase"},
                                           {Transform::uppercase, "uppercase"},
                                           {Transform::capitalize_first, "capitalize_first"},
                                           {Transform::title_case, "title_case"}};
constexpr Label<Source> captureSources[] = {{Source::filename, "filename"},
                                            {Source::full_path, "full_path"},
                                            {Source::formatted, "formatted"},
                                            {Source::field, "field"}};

template <typename Enum> QJsonValue labelOf(Enum value, const auto& labels) {
    for (const auto& entry : labels) {
        if (entry.value == value) {
            return jsonString(entry.name);
        }
    }
    return QString{};
}

template <typename Enum, std::size_t N>
core::Result<Enum> readLabel(const QJsonObject& object, const char* key, std::string_view location,
                             const Label<Enum> (&labels)[N], const char* message) {
    const auto name = readString(object, key, location);
    if (!name) {
        return std::unexpected(name.error());
    }
    for (const auto& entry : labels) {
        if (entry.name == *name) {
            return entry.value;
        }
    }
    return std::unexpected(interchangeError(core::ErrorCode::unsupported, message, location));
}

template <typename T> QJsonValue fieldToJson(const T& value) {
    if constexpr (std::is_same_v<T, std::string>) {
        return jsonString(value);
    } else if constexpr (std::is_same_v<T, std::vector<std::string>>) {
        return valuesToJson(value);
    } else if constexpr (std::is_same_v<T, std::uint32_t>) {
        return static_cast<qint64>(value);
    } else if constexpr (std::is_same_v<T, Scale>) {
        return value == Scale::hundred ? 100 : value == Scale::ten ? 10 : 5;
    } else if constexpr (std::is_same_v<T, metadata::MetadataFieldMatchMode>) {
        return labelOf(value, matchModes);
    } else if constexpr (std::is_same_v<T, metadata::MetadataValueTransformKind>) {
        return labelOf(value, transforms);
    } else if constexpr (std::is_same_v<T, metadata::MetadataCaptureSourceKind>) {
        return labelOf(value, captureSources);
    } else {
        return dialectToJson(value);
    }
}

template <typename T>
core::Result<T> readField(const QJsonObject& object, const char* key, std::string_view location) {
    if constexpr (std::is_same_v<T, std::string>) {
        return readString(object, key, location);
    } else if constexpr (std::is_same_v<T, std::vector<std::string>>) {
        return readValues(object, key, location);
    } else if constexpr (std::is_same_v<T, std::uint32_t>) {
        return readUnsigned(object, key, location);
    } else if constexpr (std::is_same_v<T, Scale>) {
        auto top = readUnsigned(object, key, location);
        if (!top) {
            return std::unexpected(top.error());
        }
        switch (*top) {
        case 5:
            return Scale::five;
        case 10:
            return Scale::ten;
        case 100:
            return Scale::hundred;
        default:
            return std::unexpected(interchangeError(core::ErrorCode::invalid_argument,
                                                    "A rating conversion's scale is 5, 10 or 100",
                                                    location));
        }
    } else if constexpr (std::is_same_v<T, metadata::MetadataFieldMatchMode>) {
        return readLabel(object, key, location, matchModes,
                         "Native tagging-script match mode is unsupported");
    } else if constexpr (std::is_same_v<T, metadata::MetadataValueTransformKind>) {
        return readLabel(object, key, location, transforms,
                         "Native tagging-script value transform is unsupported");
    } else if constexpr (std::is_same_v<T, metadata::MetadataCaptureSourceKind>) {
        return readLabel(object, key, location, captureSources,
                         "Native tagging-script capture source is unsupported");
    } else {
        return readDialect<T>(object, location);
    }
}

[[nodiscard]] core::Result<QJsonObject> actionToJson(const Action& action) {
    const auto kind = std::ranges::find_if(actionKinds, [&](const ActionKind& entry) {
        return entry.prototype.index() == action.index();
    });
    if (kind == std::end(actionKinds)) {
        return core::fail(core::ErrorCode::unsupported,
                          "Native tagging-script action kind is unsupported");
    }
    QJsonObject object{{QStringLiteral("kind"), jsonString(kind->name)}};
    const auto write = [&](const char* key, const auto& value) {
        object.insert(QString::fromLatin1(key), fieldToJson(value));
    };
    std::visit([&](const auto& step) { actionFields(step, write); }, action);
    return object;
}

[[nodiscard]] core::Result<Action> readAction(const QJsonValue& value, std::size_t index) {
    const auto location = "actions[" + std::to_string(index) + "]";
    if (!value.isObject()) {
        return std::unexpected(interchangeError(core::ErrorCode::invalid_argument,
                                                "Native tagging-script action must be an object",
                                                location));
    }
    const auto object = value.toObject();
    const auto kind = readString(object, "kind", location);
    if (!kind) {
        return std::unexpected(kind.error());
    }
    const auto entry = std::ranges::find(actionKinds, *kind, &ActionKind::name);
    if (entry == std::end(actionKinds)) {
        return std::unexpected(interchangeError(core::ErrorCode::unsupported,
                                                "Native tagging-script action kind is unsupported",
                                                location));
    }
    auto action = entry->prototype;
    std::optional<core::Error> error;
    qsizetype expected = 1; // kind
    const auto read = [&]<typename T>(const char* key, T& field) {
        ++expected;
        if (!object.contains(QLatin1StringView{key})) {
            error = wrongKeys(location);
        } else if (!error) {
            auto result = readField<T>(object, key, location);
            if (result) {
                field = std::move(*result);
            } else {
                error = std::move(result.error());
            }
        }
    };
    std::visit([&](auto& step) { actionFields(step, read); }, action);
    if (object.size() != expected) {
        return std::unexpected(wrongKeys(location));
    }
    if (error) {
        return std::unexpected(std::move(*error));
    }
    return action;
}

} // namespace

core::Result<QByteArray>
serializeMetadataTransformationChain(const metadata::MetadataTransformationChain& chain) {
    if (auto valid = metadata::validate_metadata_transformation_chain(chain); !valid) {
        return std::unexpected(std::move(valid.error()));
    }
    if (!fitsTextBudget(chain)) {
        return std::unexpected(
            interchangeError(core::ErrorCode::limit_exceeded,
                             "Native tagging-script JSON exceeds the 8 MiB interchange limit"));
    }
    QJsonArray actions;
    for (const auto& action : chain.actions) {
        auto encoded = actionToJson(action);
        if (!encoded) {
            return std::unexpected(std::move(encoded.error()));
        }
        actions.push_back(*encoded);
    }
    auto bytes = QJsonDocument{
        QJsonObject{
            {QStringLiteral("chain"),
             QJsonObject{
                 {QStringLiteral("actions"), actions},
                 {QStringLiteral("name"), jsonString(chain.name)},
                 {QStringLiteral("schema_version"), static_cast<qint64>(chain.schema_version)},
             }},
            {QStringLiteral("format"), QString::fromLatin1(interchange_format)},
            {QStringLiteral("format_version"), static_cast<qint64>(interchange_version)},
        }}.toJson(QJsonDocument::Indented);
    if (bytes.size() > metadata_transformation_interchange_maximum_bytes) {
        return std::unexpected(
            interchangeError(core::ErrorCode::limit_exceeded,
                             "Native tagging-script JSON exceeds the 8 MiB interchange limit"));
    }
    return bytes;
}

core::Result<metadata::MetadataTransformationChain>
deserializeMetadataTransformationChain(const QByteArray& bytes) {
    if (bytes.isEmpty()) {
        return std::unexpected(interchangeError(core::ErrorCode::invalid_argument,
                                                "Native tagging-script file is empty"));
    }
    if (bytes.size() > metadata_transformation_interchange_maximum_bytes) {
        return std::unexpected(
            interchangeError(core::ErrorCode::limit_exceeded,
                             "Native tagging-script JSON exceeds the 8 MiB interchange limit"));
    }
    const auto utf8 = std::string_view{bytes.constData(), static_cast<std::size_t>(bytes.size())};
    if (auto valid_utf8 = core::unicodeCodePointCount(utf8); !valid_utf8) {
        return std::unexpected(interchangeError(core::ErrorCode::invalid_argument,
                                                "Native tagging-script file is not valid UTF-8"));
    }

    QJsonParseError parse_error;
    const auto document = QJsonDocument::fromJson(bytes, &parse_error);
    if (parse_error.error != QJsonParseError::NoError || !document.isObject()) {
        return std::unexpected(
            interchangeError(core::ErrorCode::invalid_argument,
                             "Native tagging-script file is not a valid JSON object",
                             std::to_string(parse_error.offset)));
    }
    const auto envelope = document.object();
    if (auto keys = requireExactKeys(envelope, {"chain", "format", "format_version"}, "root");
        !keys) {
        return std::unexpected(keys.error());
    }
    auto format = readString(envelope, "format", "root.format");
    auto version = readUnsigned(envelope, "format_version", "root.format_version");
    if (!format) {
        return std::unexpected(format.error());
    }
    if (!version) {
        return std::unexpected(version.error());
    }
    if ((*format != interchange_format && *format != legacy_interchange_format) ||
        *version != interchange_version) {
        return std::unexpected(interchangeError(
            core::ErrorCode::unsupported,
            "Native tagging-script format or envelope version is unsupported", "root"));
    }
    const auto chain_value = envelope.value(QStringLiteral("chain"));
    if (!chain_value.isObject()) {
        return std::unexpected(interchangeError(core::ErrorCode::invalid_argument,
                                                "Native tagging-script chain must be an object",
                                                "root.chain"));
    }
    const auto chain_object = chain_value.toObject();
    if (auto keys =
            requireExactKeys(chain_object, {"actions", "name", "schema_version"}, "root.chain");
        !keys) {
        return std::unexpected(keys.error());
    }
    auto schema = readUnsigned(chain_object, "schema_version", "root.chain.schema_version");
    auto name = readString(chain_object, "name", "root.chain.name");
    if (!schema) {
        return std::unexpected(schema.error());
    }
    if (!name) {
        return std::unexpected(name.error());
    }
    const auto actions_value = chain_object.value(QStringLiteral("actions"));
    if (!actions_value.isArray()) {
        return std::unexpected(interchangeError(core::ErrorCode::invalid_argument,
                                                "Native tagging-script actions must be an array",
                                                "root.chain.actions"));
    }
    const auto action_values = actions_value.toArray();
    std::vector<metadata::MetadataTransformationAction> actions;
    actions.reserve(static_cast<std::size_t>(action_values.size()));
    for (qsizetype index = 0; index < action_values.size(); ++index) {
        auto action = readAction(action_values.at(index), static_cast<std::size_t>(index));
        if (!action) {
            return std::unexpected(action.error());
        }
        actions.push_back(std::move(*action));
    }
    metadata::MetadataTransformationChain chain{
        .schema_version = *schema, .name = std::move(*name), .actions = std::move(actions)};
    if (auto valid = metadata::validate_metadata_transformation_chain(chain); !valid) {
        auto error = std::move(valid.error());
        error.message = "Imported native tagging script is invalid: " + error.message;
        return std::unexpected(std::move(error));
    }
    return chain;
}

core::Result<metadata::MetadataTransformationChain>
loadMetadataTransformationChainFile(const QString& path) {
    QFile input{path};
    if (!input.open(QIODevice::ReadOnly)) {
        return std::unexpected(
            interchangeError(core::ErrorCode::io, "Could not open native tagging script: " +
                                                      exactUtf8(input.errorString())));
    }
    if (input.size() > metadata_transformation_interchange_maximum_bytes) {
        return std::unexpected(
            interchangeError(core::ErrorCode::limit_exceeded,
                             "Native tagging-script JSON exceeds the 8 MiB interchange limit"));
    }
    const auto bytes = input.read(metadata_transformation_interchange_maximum_bytes + 1);
    if (input.error() != QFileDevice::NoError) {
        return std::unexpected(
            interchangeError(core::ErrorCode::io, "Could not read native tagging script: " +
                                                      exactUtf8(input.errorString())));
    }
    return deserializeMetadataTransformationChain(bytes);
}

core::Result<void>
saveMetadataTransformationChainFile(const QString& path,
                                    const metadata::MetadataTransformationChain& chain) {
    auto bytes = serializeMetadataTransformationChain(chain);
    if (!bytes) {
        return std::unexpected(std::move(bytes.error()));
    }
    QSaveFile output{path};
    output.setDirectWriteFallback(false);
    if (!output.open(QIODevice::WriteOnly) || output.write(*bytes) != bytes->size() ||
        !output.commit()) {
        return std::unexpected(interchangeError(
            core::ErrorCode::io, "Could not atomically write native tagging script: " +
                                     exactUtf8(output.errorString())));
    }
    return {};
}

} // namespace trackknife::ui
