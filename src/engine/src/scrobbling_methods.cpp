// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/engine/lastfm.hpp"
#include "trackknife/engine/listenbrainz.hpp"

namespace trackknife::engine {
namespace {
using protocol::Json;

std::optional<bool> library_only(const Json& params) {
    const auto value = params.find("library_only");
    return value != params.end() && value->is_boolean() ? std::optional{value->get<bool>()}
                                                        : std::nullopt;
}

std::optional<std::string> text(const Json& params, const char* key) {
    const auto field = params.find(key);
    if (field == params.end() || !field->is_string() ||
        field->get_ref<const std::string&>().empty()) {
        return std::nullopt;
    }
    return field->get<std::string>();
}

// Credentials only travel in. Every account or option change answers with
// the same public fields as a status request.
template <class Service>
void register_service(protocol::Dispatcher& dispatcher, Service& service,
                      const std::string& prefix) {
    constexpr bool lastfm = std::same_as<Service, LastFm>;
    const auto status = [&service] {
        const auto state = service.status();
        Json answer{{"user", state.user.empty() ? Json(nullptr) : Json(state.user)},
                    {"enabled", state.enabled},
                    {"pending", state.pending},
                    {"message", state.message},
                    {"library_only", state.library_only}};
        if constexpr (!lastfm) {
            answer["server"] = state.server.empty() ? Json(nullptr) : Json(state.server);
        }
        return answer;
    };
    dispatcher.on(prefix + "status",
                  [status](const Json&) -> core::Result<Json> { return status(); });
    dispatcher.on(prefix + "clear",
                  [&service, status](const Json&) { return service.clear().transform(status); });
    dispatcher.on(prefix + "set_options",
                  [&service, status](const Json& params) -> core::Result<Json> {
                      if (const auto only = library_only(params)) {
                          return service.set_library_only(*only).transform(status);
                      }
                      return status();
                  });
    if constexpr (lastfm) {
        dispatcher.on(prefix + "set_session", [&service, status](const Json& params) {
            return service
                .set_session({.api_key = params.value("api_key", std::string{}),
                              .secret = params.value("secret", std::string{}),
                              .session_key = params.value("session_key", std::string{}),
                              .user = params.value("user", std::string{})},
                             library_only(params))
                .transform(status);
        });
    } else {
        dispatcher.on(prefix + "set_account", [&service, status](const Json& params) {
            return service
                .set_account(params.value("server", std::string{}),
                             params.value("token", std::string{}), library_only(params))
                .transform(status);
        });
    }
    dispatcher.on(prefix + "love", [&service](const Json& params) {
        const auto loved = params.value("loved", true);
        const auto playback =
            params.contains("playback") ? text(params, "playback").value_or("") : "main";
        const auto done = [] { return Json::object(); };
        if constexpr (lastfm) {
            return service.love(text(params, "artist"), text(params, "title"), loved, playback)
                .transform(done);
        } else {
            return service
                .love(text(params, "artist"), text(params, "title"), text(params, "recording_mbid"),
                      loved, playback)
                .transform(done);
        }
    });
}
} // namespace

void register_lastfm_methods(protocol::Dispatcher& dispatcher, LastFm& lastfm) {
    register_service(dispatcher, lastfm, "lastfm.");
}

void register_listenbrainz_methods(protocol::Dispatcher& dispatcher, ListenBrainz& listenbrainz) {
    register_service(dispatcher, listenbrainz, "listenbrainz.");
}

} // namespace trackknife::engine
