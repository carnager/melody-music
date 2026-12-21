// SPDX-License-Identifier: GPL-3.0-only

#include "trackknife/engine/outputs.hpp"

#include "trackknife/core/local_sources.hpp"
#include "trackknife/engine/media_streams.hpp"
#include "trackknife/engine/playback_methods.hpp"
#include "trackknife/engine/playback_store.hpp"
#include "trackknife/engine/recorder.hpp"
#include "trackknife/engine/token.hpp"
#include "trackknife/protocol/client.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>

#include <chrono>
#include <functional>
#include <iostream>
#include <utility>

namespace trackknife::engine {
namespace {

using protocol::Json;

constexpr std::string_view agent_prefix{"agent:"};

[[nodiscard]] std::string_view replay_gain_text(const audio::ReplayGainMode mode) {
    switch (mode) {
    case audio::ReplayGainMode::track:
        return "track";
    case audio::ReplayGainMode::album:
        return "album";
    default:
        return "off";
    }
}

[[nodiscard]] std::optional<audio::ReplayGainMode> replay_gain_of(const std::string& text) {
    if (text == "track") {
        return audio::ReplayGainMode::track;
    }
    if (text == "album") {
        return audio::ReplayGainMode::album;
    }
    if (text == "off") {
        return audio::ReplayGainMode::off;
    }
    return std::nullopt;
}

[[nodiscard]] std::int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

[[nodiscard]] core::Error not_found(const std::string& id) {
    return core::Error{.code = core::ErrorCode::not_found,
                       .message = "no such output",
                       .context = {{.key = "output", .value = id}}};
}

// The engine's own address on a connection, as text: an IPv4 address that
// came in over an IPv6 socket is given as IPv4. Empty for a unix socket.
[[nodiscard]] std::string local_address(const int descriptor) {
    sockaddr_storage address{};
    socklen_t length = sizeof(address);
    if (::getsockname(descriptor, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
        return {};
    }
    std::array<char, INET6_ADDRSTRLEN> text{};
    if (address.ss_family == AF_INET) {
        const auto* ipv4 = reinterpret_cast<const sockaddr_in*>(&address);
        return ::inet_ntop(AF_INET, &ipv4->sin_addr, text.data(), text.size()) != nullptr
                   ? std::string{text.data()}
                   : std::string{};
    }
    if (address.ss_family == AF_INET6) {
        const auto* ipv6 = reinterpret_cast<const sockaddr_in6*>(&address);
        if (IN6_IS_ADDR_V4MAPPED(&ipv6->sin6_addr)) {
            return ::inet_ntop(AF_INET, &ipv6->sin6_addr.s6_addr[12], text.data(), text.size()) !=
                           nullptr
                       ? std::string{text.data()}
                       : std::string{};
        }
        return ::inet_ntop(AF_INET6, &ipv6->sin6_addr, text.data(), text.size()) != nullptr
                   ? std::string{text.data()}
                   : std::string{};
    }
    return {};
}

} // namespace

struct Outputs::Playback {
    std::unique_ptr<Player> owned;
    Player* player{};
    protocol::Dispatcher methods;
    std::unique_ptr<PlaybackStore> store;
    std::unique_ptr<Recorder> recorder;
    std::unique_ptr<PlaybackWatcher> watcher;
};

Player* Outputs::player(const std::string& id) const {
    const std::shared_lock lock{routing_};
    if (id == "main")
        return player_;
    return routes_.contains(id) ? playbacks_.at(id)->player : nullptr;
}

std::vector<Player*> Outputs::players() const {
    const std::lock_guard guard{mutex_};
    std::vector<Player*> result{player_};
    for (const auto& [id, playback] : playbacks_) {
        if (playback->owned)
            result.push_back(playback->player);
    }
    return result;
}

Outputs::Playback* Outputs::create(const std::string& id) {
    if (const auto existing = playbacks_.find(id); existing != playbacks_.end())
        return existing->second.get();
    auto part = std::make_unique<Playback>();
    if (id != "main")
        part->owned = Player::create_without_audio();
    auto* player = part->owned ? part->owned.get() : player_;
    part->player = player;
    if (workspace_) {
        part->store = std::make_unique<PlaybackStore>(*player, *workspace_, std::chrono::seconds{5},
                                                      id == "main" ? "" : "." + id);
        static_cast<void>(part->store->restore());
        part->recorder = std::make_unique<Recorder>(
            *player, *workspace_, std::chrono::seconds{1}, [this](const std::string& path) {
                if (sink_)
                    sink_(protocol::Event{.name = "catalogue.listened",
                                          .data = Json{{"path", protocol::encode_raw_path(path)}}});
            });
    }
    bind_(part->methods, *player, id);
    player->on_output_settings([this, player] { remember(*player); });
    part->watcher = std::make_unique<PlaybackWatcher>(*player, [this, id](protocol::Event event) {
        if (!sink_)
            return;
        const std::shared_lock lock{routing_};
        event.data["playback"] = id;
        sink_(event);
        announce();
    });
    if (tick_)
        part->watcher->set_tick([this, player] { tick_(*player); });
    auto* made = part.get();
    {
        const std::lock_guard guard{mutex_};
        playbacks_.emplace(id, std::move(part));
    }
    if (made->recorder)
        made->recorder->start();
    if (made->store)
        made->store->start();
    made->watcher->start();
    return made;
}

void Outputs::enable_playbacks(protocol::Dispatcher& dispatcher, Bind bind,
                               std::function<void(Player&)> tick, MediaStreams* streams) {
    bind_ = std::move(bind);
    tick_ = std::move(tick);
    streams_ = streams;
    const auto* main = create("main");
    for (const auto& method : main->methods.methods()) {
        if (!protocol::targets_playback(method)) {
            dispatcher.on(method, main->methods.handler(method));
            continue;
        }
        dispatcher.on(method, [this, method](const Json& params) -> core::Result<Json> {
            const std::shared_lock lock{routing_};
            if (params.contains("playback") && !params.at("playback").is_string())
                return core::fail(core::ErrorCode::invalid_argument, "a playback id is a string");
            if (params.contains("require_empty") && !params.at("require_empty").is_boolean())
                return core::fail(core::ErrorCode::invalid_argument, "require_empty is a boolean");
            const auto id = params.value("playback", std::string{"main"});
            const auto found = playbacks_.find(id);
            if (found == playbacks_.end() || !routes_.contains(id))
                return core::fail(core::ErrorCode::not_found, "no such playback");
            auto answer = found->second->methods.handler(method)(params);
            if (answer && answer->is_object())
                (*answer)["playback"] = id;
            return answer;
        });
    }
}

void Outputs::stop() {
    for (auto& [id, part] : playbacks_) {
        part->watcher->stop();
        if (part->recorder)
            part->recorder->stop();
        if (part->store)
            part->store->stop();
    }
}

Player* Outputs::owner(const std::string& output) const {
    for (const auto& [id, route] : routes_) {
        if (route == output)
            return id == "main" ? player_ : playbacks_.at(id)->player;
    }
    return nullptr;
}

void Outputs::describe(Listed& output, Player& player) const {
    const auto state = player.state();
    output.occupied = state.queue_size != 0 || state.requests != 0 || !state.entry.is_nil();
    output.status = state.status;
    output.list = state.queue_list;
    output.stamp = output.id + "/" + output.playback + "/" + std::to_string(state.queue_revision) +
                   "/" + std::to_string(state.requests_revision) + "/" + state.entry.to_string() +
                   "/" + state.status;
    if (state.entry.is_nil())
        return;
    if (auto entry = player.entry(state.entry)) {
        const auto& artist =
            entry->group.artist.empty() ? entry->group.album_artist : entry->group.artist;
        output.track = entry->title.empty()
                           ? core::display_raw_path(
                                 std::filesystem::path(entry->source.raw_path).filename().native())
                           : entry->title;
        if (!artist.empty())
            output.track = artist + " — " + output.track;
    }
}

Outputs::Outputs(Player& player, output::AgentPaths paths, Workspace* workspace, EventSink sink,
                 std::string own_name)
    : player_(&player), own_name_(std::move(own_name)), paths_(std::move(paths)),
      workspace_(workspace), sink_(std::move(sink)) {
    // What each output was last set to.
    if (workspace_ != nullptr) {
        if (auto stored = workspace_->load_engine_state(settings_key); stored && *stored) {
            const auto parsed = Json::parse(**stored, nullptr, false);
            if (parsed.is_object()) {
                for (const auto& [id, kept] : parsed.items()) {
                    if (!kept.is_object()) {
                        continue;
                    }
                    Remembered remembered;
                    if (const auto volume = kept.find("volume");
                        volume != kept.end() && volume->is_number_integer() &&
                        volume->get<int>() >= 0 && volume->get<int>() <= 100) {
                        remembered.volume = volume->get<int>();
                    }
                    if (const auto gain = kept.find("replay_gain");
                        gain != kept.end() && gain->is_string()) {
                        remembered.replay_gain = replay_gain_of(gain->get<std::string>());
                    }
                    remembered_[id] = remembered;
                }
            }
        }
    }
    // Names given and outputs hidden.
    if (workspace_ != nullptr) {
        if (auto stored = workspace_->load_engine_state(custom_key); stored && *stored) {
            const auto parsed = Json::parse(**stored, nullptr, false);
            if (parsed.is_object()) {
                for (const auto& [id, kept] : parsed.items()) {
                    if (!kept.is_object()) {
                        continue;
                    }
                    Custom custom{.name = kept.value("name", std::string{}),
                                  .hidden = kept.value("hidden", false),
                                  .icon = kept.value("icon", std::string{})};
                    if (!custom.name.empty() || custom.hidden || !custom.icon.empty()) {
                        custom_[id] = std::move(custom);
                    }
                }
            }
        }
        if (auto stored = workspace_->load_engine_state(order_key); stored && *stored) {
            const auto parsed = Json::parse(**stored, nullptr, false);
            if (parsed.is_array()) {
                for (const auto& id : parsed) {
                    if (id.is_string()) {
                        order_.push_back(id.get<std::string>());
                    }
                }
            }
        }
    }
    player_->on_output_settings([this] { remember(*player_); });
}

std::vector<Outputs::Listed> Outputs::shown(std::vector<Listed> listed,
                                            const std::map<std::string, Custom>& custom,
                                            const std::vector<std::string>& order, const bool all) {
    // The user's order first; those not in it after, as they were.
    const auto place = [&order](const Listed& output) {
        const auto found = std::ranges::find(order, output.id);
        return static_cast<std::size_t>(found - order.begin());
    };
    std::ranges::stable_sort(listed, std::less{}, place);
    std::vector<Listed> visible;
    for (auto& output : listed) {
        output.reported_name = output.name;
        if (const auto found = custom.find(output.id); found != custom.end()) {
            if (!found->second.name.empty()) {
                output.name = found->second.name;
            }
            output.hidden = found->second.hidden;
            output.icon = found->second.icon;
        }
        if (all || !output.hidden || output.selected || output.occupied) {
            visible.push_back(std::move(output));
        }
    }
    return visible;
}

core::Result<void> Outputs::configure(const std::string& id, Change change) {
    auto& name = change.name;
    if (change.icon && !change.icon->empty() &&
        std::ranges::find(icons, std::string_view{*change.icon}) == icons.end()) {
        return core::fail(core::ErrorCode::invalid_argument, "no such output icon",
                          {{.key = "icon", .value = *change.icon}});
    }
    if (name) {
        // Spaces around it are not part of it; inside, any text.
        const auto first = name->find_first_not_of(" \t\r\n");
        const auto last = name->find_last_not_of(" \t\r\n");
        *name = first == std::string::npos ? std::string{} : name->substr(first, last - first + 1);
        if (name->size() > longest_name) {
            return core::fail(core::ErrorCode::invalid_argument,
                              "an output's name is at most 100 bytes",
                              {{.key = "param", .value = "name"}});
        }
    }
    const auto listed = list();
    const auto own = std::ranges::find(listed, id, &Listed::id);
    {
        const std::lock_guard guard{mutex_};
        if (own == listed.end() && !custom_.contains(id)) {
            return std::unexpected(not_found(id));
        }
        // Its own name typed back is no name of the user's.
        if (name && own != listed.end() && *name == own->name) {
            name->clear();
        }
        if (name && !name->empty()) {
            // A name is one output's: a client choosing by name -- melody-cli,
            // Home Assistant -- finds the one meant. Another's own name counts,
            // so what was written against it still finds that output.
            const auto holder = [&]() -> std::string {
                for (const auto& output : listed) {
                    if (output.id != id && output.name == *name) {
                        return output.id;
                    }
                }
                for (const auto& [other, kept] : custom_) {
                    if (other != id && kept.name == *name) {
                        return other;
                    }
                }
                return {};
            }();
            if (!holder.empty()) {
                return core::fail(
                    core::ErrorCode::conflict, "another output is called that",
                    {{.key = "name", .value = *name}, {.key = "output", .value = holder}});
            }
        }
        auto& custom = custom_[id];
        if (name) {
            custom.name = std::move(*name);
        }
        if (change.hidden) {
            custom.hidden = *change.hidden;
        }
        if (change.icon) {
            custom.icon = std::move(*change.icon);
        }
        if (custom.name.empty() && !custom.hidden && custom.icon.empty()) {
            custom_.erase(id);
        }
    }
    keep_custom();
    announce();
    return {};
}

core::Result<void> Outputs::arrange(std::vector<std::string> ids) {
    std::vector<std::string> order;
    for (auto& id : ids) {
        if (std::ranges::find(order, id) == order.end()) {
            order.push_back(std::move(id));
        }
    }
    {
        const std::lock_guard guard{mutex_};
        // Outputs not named keep their place after those that are, among
        // them any not found since: a renderer off now stays where it was.
        for (const auto& id : order_) {
            if (std::ranges::find(order, id) == order.end()) {
                order.push_back(id);
            }
        }
        order_ = std::move(order);
    }
    keep_order();
    announce();
    return {};
}

void Outputs::keep_order() {
    Json stored;
    {
        const std::lock_guard guard{mutex_};
        stored = order_;
    }
    if (workspace_ != nullptr) {
        static_cast<void>(workspace_->save_engine_state(order_key, stored.dump(), now_ms()));
    }
}

void Outputs::keep_custom() {
    auto stored = Json::object();
    {
        const std::lock_guard guard{mutex_};
        for (const auto& [id, custom] : custom_) {
            auto entry = Json::object();
            if (!custom.name.empty()) {
                entry["name"] = custom.name;
            }
            if (custom.hidden) {
                entry["hidden"] = true;
            }
            if (!custom.icon.empty()) {
                entry["icon"] = custom.icon;
            }
            stored[id] = std::move(entry);
        }
    }
    if (workspace_ != nullptr) {
        static_cast<void>(workspace_->save_engine_state(custom_key, stored.dump(), now_ms()));
    }
}

void Outputs::remember(Player& player) {
    if (recalling_) {
        return;
    }
    std::string id;
    {
        const std::lock_guard guard{mutex_};
        for (const auto& [key, output] : routes_)
            if (owner(output) == &player)
                id = output;
    }
    if (id.empty()) {
        return;
    }
    const auto state = player.state();
    auto stored = Json::object();
    {
        const std::lock_guard guard{mutex_};
        if (owner(id) != &player) {
            return;
        }
        remembered_[id] =
            Remembered{.volume = state.volume_percent, .replay_gain = state.replay_gain_mode};
        for (const auto& [output, kept] : remembered_) {
            auto entry = Json::object();
            if (kept.volume) {
                entry["volume"] = *kept.volume;
            }
            if (kept.replay_gain) {
                entry["replay_gain"] = replay_gain_text(*kept.replay_gain);
            }
            stored[output] = std::move(entry);
        }
    }
    if (workspace_ != nullptr) {
        static_cast<void>(workspace_->save_engine_state(settings_key, stored.dump(), now_ms()));
    }
}

void Outputs::recall(Player& player, const std::string& id) {
    Remembered kept;
    {
        const std::lock_guard guard{mutex_};
        const auto found = remembered_.find(id);
        if (found == remembered_.end()) {
            return;
        }
        kept = found->second;
    }
    recalling_ = true;
    if (kept.replay_gain) {
        static_cast<void>(player.set_replay_gain_mode(*kept.replay_gain));
    }
    if (kept.volume) {
        // An agent away takes it when it is back (admit).
        static_cast<void>(player.set_volume_percent(*kept.volume));
    }
    recalling_ = false;
}

Outputs::~Outputs() {
    stop();
    for (auto* player : players()) {
        player->on_output_settings({});
        static_cast<void>(player->set_output(nullptr, true));
    }
    for (auto& [name, agent] : agents_)
        agent->on_offline({});
    // The player must not be left pointing at an agent about to go.
    static_cast<void>(player_->set_output(player_->local_output()));
}

void Outputs::admit(const Json& params, const int descriptor) {
    const auto name = params.value("name", std::string{});
    if (name.empty()) {
        // Registered without a name: nothing to call it, nothing to keep.
        ::close(descriptor);
        return;
    }
    const std::unique_lock lock{routing_};
    output::AgentAudition* agent = nullptr;
    Player* selected = nullptr;
    bool adopt_first = false;
    std::optional<output::AgentAudition::LastHeard> heard;
    {
        const std::lock_guard guard{mutex_};
        auto& slot = agents_[name];
        if (!slot) {
            slot = make_agent(name);
        }
        agent = slot.get();
        // An engine with nothing to play on -- no audio of its own, no
        // agent chosen yet -- plays on the first agent there is, rather than
        // into silence until someone thinks to choose it.
        adopt_first = routes_.at("main").empty();
        selected = owner(std::string{agent_prefix} + name);
        // Before the new connection wipes it: where it was when it dropped.
        heard = agent->last_heard();
    }
    // Asked before the descriptor is handed over: where this agent reached
    // the engine, which is where it can fetch streams.
    auto reached = local_address(descriptor);
    output::AgentAudition::Returning returning{.instance = params.value("instance", std::string{}),
                                               .report = std::nullopt};
    if (const auto report = params.find("report"); report != params.end() && report->is_object()) {
        returning.report = *report;
    }
    const bool kept = agent->attach(protocol::Client::adopt(descriptor), std::move(reached),
                                    output::StreamWishes::from_json(params), std::move(returning));
    if (adopt_first) {
        static_cast<void>(move_locked(Json{{"id", std::string{agent_prefix} + name}}));
        return;
    }
    // An agent started again starts at its own volume; the one
    // playing is given back what it was set to.
    if (selected) {
        recall(*selected, std::string{agent_prefix} + name);
    }
    // Back having played on from its buffer, and still on what the
    // engine plays: taken as it is, not wound back to where it dropped.
    if (selected && kept && selected->keep_output(agent->snapshot().raw_path)) {
        announce();
        return;
    }
    if (selected) {
        // The music was here when the agent went away; it takes up there.
        static_cast<void>(
            selected->resume_output(heard ? std::optional{heard->position_ms} : std::nullopt,
                                    heard ? std::optional{heard->playing} : std::nullopt));
    }
    announce();
}

std::unique_ptr<output::AgentAudition> Outputs::make_agent(const std::string& name) {
    auto paths = paths_;
    if (streams_)
        paths.stream_token = random_token().value_or("");
    auto agent = std::make_unique<output::AgentAudition>(name, paths);
    if (streams_) {
        streams_->grant(paths.stream_token, [this, on = agent.get()](const std::string& path) {
            return std::ranges::any_of(players(),
                                       [&](Player* player) { return player->holds(path, on); });
        });
    }
    // Gone is worth telling every client: it is listed offline from now.
    agent->on_offline([this] { announce(); });
    return agent;
}

std::vector<Outputs::Listed> Outputs::list() const {
    std::unique_lock guard{mutex_};
    std::vector<Listed> listed;
    if (player_->local_output() != nullptr) {
        listed.push_back(Listed{.id = local_id,
                                .name = own_name_,
                                .local = true,
                                .online = true,
                                .selected = routes_.at("main") == local_id});
    }
    for (const auto& [name, agent] : agents_) {
        const auto id = std::string{agent_prefix} + name;
        listed.push_back(Listed{.id = id,
                                .name = name,
                                .local = false,
                                .online = agent->online(),
                                .selected = routes_.at("main") == id});
    }
#if MELODY_ENABLE_UPNP
    for (const auto& [udn, renderer] : renderers_) {
        const auto id = "upnp:" + udn;
        listed.push_back(Listed{.id = id,
                                .name = renderer->name(),
                                .local = false,
                                .online = renderer->online(),
                                .selected = routes_.at("main") == id,
                                .replay_gain = true});
    }
#endif
    std::vector<Player*> held;
    for (auto& item : listed) {
        for (const auto& [key, output] : routes_)
            if (item.id == output)
                item.playback = key;
        held.push_back(owner(item.id));
    }
    guard.unlock();
    for (std::size_t n = 0; n < listed.size(); ++n)
        if (held[n])
            describe(listed[n], *held[n]);
    return listed;
}

audio::Audition* Outputs::device(const std::string& id) const {
    if (id == local_id)
        return player_->local_output();
#if MELODY_ENABLE_UPNP
    if (id.starts_with("upnp:")) {
        const auto found = renderers_.find(id.substr(5));
        return found == renderers_.end() ? nullptr : found->second.get();
    }
#endif
    if (id.starts_with(agent_prefix)) {
        const auto found = agents_.find(id.substr(agent_prefix.size()));
        return found == agents_.end() ? nullptr : found->second.get();
    }
    return nullptr;
}

core::Result<void> Outputs::save_routes(const std::map<std::string, std::string>& routes) {
    // All assignments are one record. The queue and position records never
    // change keys when two players trade speakers.
    if (workspace_) {
        auto saved = workspace_->save_engine_state(selection_key, Json(routes).dump(), now_ms());
        if (!saved)
            return std::unexpected(saved.error());
    }
    const std::lock_guard guard{mutex_};
    routes_ = routes;
    return {};
}

core::Result<Json> Outputs::control(const std::string& output) {
    const std::unique_lock lock{routing_};
    audio::Audition* chosen = nullptr;
    {
        const std::lock_guard guard{mutex_};
        chosen = device(output);
        if (!chosen)
            return std::unexpected(not_found(output));
        for (const auto& [id, route] : routes_) {
            if (route == output)
                return Json{{"playback", id}};
        }
    }
    if (routes_.at("main").empty())
        return move_locked(Json{{"id", output}});
    if (!bind_)
        return core::fail(core::ErrorCode::unsupported, "independent playback unavailable");
    if (routes_.size() >= 16U)
        return core::fail(core::ErrorCode::conflict, "all 16 playbacks are assigned");
    std::size_t next = 1;
    while (routes_.contains(std::to_string(next)))
        ++next;
    const auto id = std::to_string(next);
    auto routes = routes_;
    routes[id] = output;
    auto* player = create(id)->player;
    static_cast<void>(player->set_output(chosen));
    if (auto saved = save_routes(routes); !saved) {
        static_cast<void>(player->set_output(nullptr));
        return std::unexpected(saved.error());
    }
    recall(*player, output);
    announce();
    return Json{{"playback", id}};
}

core::Result<void> Outputs::select(const std::string& id) {
    auto result = move(Json{{"id", id}});
    if (!result)
        return std::unexpected(result.error());
    return {};
}

core::Result<Json> Outputs::move(const Json& params) {
    const std::unique_lock lock{routing_};
    return move_locked(params);
}

core::Result<Json> Outputs::move_locked(const Json& params) {
    const auto id = params.value("id", std::string{});
    if (params.contains("playback") && !params.at("playback").is_string())
        return core::fail(core::ErrorCode::invalid_argument, "a playback id is a string");
    const auto from = params.value("playback", std::string{"main"});
    auto routes = routes_;
    if (!routes.contains(from))
        return core::fail(core::ErrorCode::not_found, "no such playback");
    const auto origin = routes.at(from);
    if (id == origin && !id.empty())
        return Json{{"playback", from}};
    auto* source = from == "main" ? player_ : playbacks_.at(from)->player;
    Player* displaced = nullptr;
    audio::Audition* target = nullptr;
    audio::Audition* previous = nullptr;
    {
        const std::lock_guard guard{mutex_};
        target = device(id);
        if (!target)
            return std::unexpected(not_found(id));
        previous = device(origin);
        displaced = owner(id);
    }
    Listed current{.id = origin, .name = {}, .playback = from};
    describe(current, *source);
    if (params.contains("source") && params.at("source") != current.stamp)
        return core::fail(core::ErrorCode::conflict,
                          "The source changed. Choose the output again.");
    std::string other;
    if (displaced) {
        for (const auto& [key, route] : routes)
            if (route == id)
                other = key;
        Listed destination{.id = id, .name = {}, .playback = other};
        describe(destination, *displaced);
        if (!current.occupied && destination.occupied)
            return Json{{"playback", other}};
        if ((destination.occupied &&
             (!params.contains("source") || !params.contains("destination"))) ||
            (params.contains("destination") && params.at("destination") != destination.stamp))
            return core::fail(core::ErrorCode::conflict,
                              "This output already has music. Review both queues before moving.");
        if (!previous)
            return core::fail(core::ErrorCode::conflict, "No speaker for the other queue");
        routes[other] = origin;
    }
    if (params.contains("destination") && !displaced)
        return core::fail(core::ErrorCode::conflict,
                          "The destination changed. Choose the output again.");
    routes[from] = id;
    for (const auto& key : {from, other}) {
        const auto found = playbacks_.find(key);
        if (found != playbacks_.end() && found->second->store)
            found->second->store->persist();
    }
    const bool online = [&] {
        for (const auto& item : list())
            if (item.id == id)
                return item.online;
        return false;
    }();
    const auto rollback = [&] {
        static_cast<void>(source->set_output(previous));
        if (displaced)
            static_cast<void>(displaced->set_output(target, true));
        recall(*source, origin);
        if (displaced)
            recall(*displaced, id);
    };
    if (displaced)
        static_cast<void>(displaced->set_output(nullptr, true));
    if (auto moved = source->set_output(target); !moved && online) {
        rollback();
        return std::unexpected(moved.error());
    }
    if (displaced) {
        const auto taken = displaced->set_output(previous, true);
        if (!taken) {
            for (const auto& item : list()) {
                if (item.id == origin && item.online) {
                    static_cast<void>(displaced->set_output(nullptr, true));
                    rollback();
                    return std::unexpected(taken.error());
                }
            }
        }
    }
    if (auto saved = save_routes(routes); !saved) {
        if (displaced)
            static_cast<void>(displaced->set_output(nullptr, true));
        rollback();
        return std::unexpected(saved.error());
    }
    recall(*source, id);
    if (displaced)
        recall(*displaced, origin);
    announce();
    return Json{{"playback", from}};
}

void Outputs::restore() {
    const std::unique_lock lock{routing_};
    std::map<std::string, std::string> routes;
    if (workspace_) {
        if (auto stored = workspace_->load_engine_state(selection_key); stored && *stored) {
            const auto saved = Json::parse(**stored, nullptr, false);
            if (saved.is_object()) {
                for (const auto& [id, output] : saved.items()) {
                    if (output.is_string())
                        routes[id] = output.get<std::string>();
                }
            } else
                routes["main"] = **stored;
        }
    }
    if (!routes.contains("main"))
        routes["main"] = player_->local_output() ? local_id : "";
    for (std::size_t n = 0; n < 16; ++n) {
        const auto key = n == 0 ? std::string{"main"} : std::to_string(n);
        if (!routes.contains(key) || (n && !bind_))
            continue;
        const auto& id = routes.at(key);
        if (id.empty())
            continue;
        audio::Audition* chosen = nullptr;
        {
            const std::lock_guard guard{mutex_};
            if (id.starts_with(agent_prefix)) {
                auto& slot = agents_[id.substr(agent_prefix.size())];
                if (!slot)
                    slot = make_agent(id.substr(agent_prefix.size()));
            }
#if MELODY_ENABLE_UPNP
            if (id.starts_with("upnp:")) {
                auto& slot = renderers_[id.substr(5)];
                if (!slot)
                    slot = std::make_unique<output::UpnpAudition>(id.substr(5), upnp_control_,
                                                                  upnp_prepare_);
            }
#endif
            chosen = device(id);
            if (!chosen || owner(id))
                continue;
        }
        auto* player = n == 0 ? player_ : create(key)->player;
        {
            const std::lock_guard guard{mutex_};
            routes_[key] = id;
        }
        static_cast<void>(player->set_output(chosen, true));
        recall(*player, id);
    }
    announce();
}

#if MELODY_ENABLE_UPNP
void Outputs::configure_upnp(std::shared_ptr<discovery::UpnpControl> control,
                             output::UpnpAudition::Prepare prepare) {
    const std::lock_guard guard{mutex_};
    upnp_control_ = std::move(control);
    upnp_prepare_ = std::move(prepare);
}

void Outputs::renderer_changed(const discovery::UpnpRenderer& renderer) {
    const std::unique_lock lock{routing_};
    output::UpnpAudition* audition = nullptr;
    Player* selected = nullptr;
    bool reconnect = false;
    {
        const std::lock_guard guard{mutex_};
        auto& slot = renderers_[renderer.udn];
        if (!slot) {
            slot =
                std::make_unique<output::UpnpAudition>(renderer.udn, upnp_control_, upnp_prepare_);
        }
        audition = slot.get();
        reconnect = !audition->online() && renderer.online;
        selected = owner("upnp:" + renderer.udn);
    }
    const auto before = audition->snapshot();
    audition->update(renderer);
    if (selected && reconnect) {
        if (before.format && before.format->sample_rate > 0) {
            static_cast<void>(
                selected->resume_output(before.position_sample * 1000 / before.format->sample_rate,
                                        audition->wants_playing()));
        } else {
            static_cast<void>(selected->resume_output(std::nullopt, std::nullopt));
        }
    }
    announce();
}
#endif

namespace {

[[nodiscard]] Json described(const std::vector<Outputs::Listed>& listed) {
    auto outputs = Json::array();
    for (const auto& output : listed) {
        outputs.push_back(Json{{"id", output.id},
                               {"name", output.name},
                               {"reported_name", output.reported_name},
                               {"hidden", output.hidden},
                               {"icon", output.icon},
                               {"local", output.local},
                               {"online", output.online},
                               {"selected", output.selected},
                               {"playback", output.playback},
                               {"list", output.list.empty() ? Json(nullptr) : Json(output.list)},
                               {"status", output.status},
                               {"track", output.track},
                               {"stamp", output.stamp},
                               {"occupied", output.occupied},
                               {"replay_gain", output.replay_gain}});
    }
    return outputs;
}

} // namespace

std::vector<Outputs::Listed> Outputs::visible(const bool all) const {
    auto listed = list();
    const std::lock_guard guard{mutex_};
    return shown(std::move(listed), custom_, order_, all);
}

void Outputs::announce() {
    if (!sink_) {
        return;
    }
    // As clients are shown them -- hidden ones left out.
    sink_(protocol::Event{.name = "outputs.changed",
                          .data = Json{{"outputs", described(visible(false))}}});
}

void register_output_methods(protocol::Dispatcher& dispatcher, Outputs& outputs) {
    // `all` lists hidden outputs too, for whoever names and hides
    // them; otherwise they are left out, unless one is playing.
    dispatcher.on("outputs.list", [&outputs](const Json& params) -> core::Result<Json> {
        if (params.contains("playback") && !params.at("playback").is_string())
            return core::fail(core::ErrorCode::invalid_argument, "a playback id is a string");
        const auto all = params.is_object() && params.value("all", false);
        auto listed = outputs.visible(all);
        const auto playback = params.value("playback", std::string{"main"});
        for (auto& item : listed)
            item.selected = item.playback == playback;
        return Json{{"outputs", described(listed)}};
    });
    dispatcher.on("outputs.configure", [&outputs](const Json& params) -> core::Result<Json> {
        const auto id = params.find("id");
        if (id == params.end() || !id->is_string()) {
            return core::fail(core::ErrorCode::invalid_argument, "an output id is required",
                              {{.key = "param", .value = "id"}});
        }
        std::optional<std::string> name;
        if (const auto given = params.find("name"); given != params.end()) {
            if (given->is_null()) {
                name = std::string{};
            } else if (given->is_string()) {
                name = given->get<std::string>();
            } else {
                return core::fail(core::ErrorCode::invalid_argument, "an output's name is text",
                                  {{.key = "param", .value = "name"}});
            }
        }
        std::optional<bool> hidden;
        if (const auto given = params.find("hidden"); given != params.end()) {
            if (!given->is_boolean()) {
                return core::fail(core::ErrorCode::invalid_argument, "hidden is true or false",
                                  {{.key = "param", .value = "hidden"}});
            }
            hidden = given->get<bool>();
        }
        std::optional<std::string> icon;
        if (const auto given = params.find("icon"); given != params.end()) {
            if (given->is_null()) {
                icon = std::string{};
            } else if (given->is_string()) {
                icon = given->get<std::string>();
            } else {
                return core::fail(core::ErrorCode::invalid_argument, "an output's icon is a name",
                                  {{.key = "param", .value = "icon"}});
            }
        }
        if (!name && !hidden && !icon) {
            return core::fail(core::ErrorCode::invalid_argument, "give a name, hidden or an icon");
        }
        auto configured = outputs.configure(
            id->get<std::string>(),
            Outputs::Change{.name = std::move(name), .hidden = hidden, .icon = std::move(icon)});
        if (!configured) {
            return std::unexpected(std::move(configured.error()));
        }
        return Json::object();
    });
    // The outputs in the user's order, first to last.
    dispatcher.on("outputs.arrange", [&outputs](const Json& params) -> core::Result<Json> {
        const auto ids = params.find("ids");
        if (ids == params.end() || !ids->is_array() || ids->size() > 1'000U ||
            !std::ranges::all_of(*ids, [](const Json& id) { return id.is_string(); })) {
            return core::fail(core::ErrorCode::invalid_argument, "ids is a list of output ids",
                              {{.key = "param", .value = "ids"}});
        }
        auto arranged = outputs.arrange(ids->get<std::vector<std::string>>());
        if (!arranged) {
            return std::unexpected(std::move(arranged.error()));
        }
        return Json::object();
    });
    dispatcher.on("outputs.control", [&outputs](const Json& params) -> core::Result<Json> {
        if (!params.contains("id") || !params.at("id").is_string())
            return core::fail(core::ErrorCode::invalid_argument, "an output id is required");
        return outputs.control(params.at("id").get<std::string>());
    });
    dispatcher.on("outputs.select", [&outputs](const Json& params) -> core::Result<Json> {
        const auto id = params.find("id");
        if (id == params.end() || !id->is_string()) {
            return core::fail(core::ErrorCode::invalid_argument, "an output id is required",
                              {{.key = "param", .value = "id"}});
        }
        return outputs.move(params);
    });
}

} // namespace trackknife::engine
