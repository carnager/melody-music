// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/engine/job_registry.hpp"
#include "trackknife/engine/player.hpp"
#include "trackknife/engine/workspace.hpp"
#include "trackknife/output/agent_audition.hpp"
#if MELODY_ENABLE_UPNP
#include "trackknife/output/upnp_audition.hpp"
#endif
#include "trackknife/protocol/dispatch.hpp"

#include <array>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <vector>

namespace trackknife::engine {

class MediaStreams;

// What the engine can play on -- its own audio, if it has any, and
// every output agent that has registered -- and which queue each one plays.
//
// An agent is kept by name once seen. One that drops is the same output when
// it comes back, and if it was the one playing, the music takes up where it
// stopped there, rather than moving somewhere else.
class Outputs final {
  public:
    static constexpr auto selection_key = "outputs.selected.v1";
    static constexpr auto local_id = "local";
    // Each output's volume and ReplayGain mode, as last set.
    static constexpr auto settings_key = "outputs.settings.v1";
    // Each output's own name, if given one, and whether it is
    // hidden from the outputs clients list.
    static constexpr auto custom_key = "outputs.custom.v1";
    // A name given an output is at most this long, in bytes.
    static constexpr std::size_t longest_name = 100;
    // The order the user put the outputs in.
    static constexpr auto order_key = "outputs.order.v1";
    // The icons an output can be given, by name. Each client draws
    // its own for each: the names are the protocol, not the pictures.
    static constexpr std::array<std::string_view, 15> icons{
        "speaker",     "headphones", "tv",   "computer", "laptop", "phone",  "car",  "radio",
        "living-room", "kitchen",    "bath", "bedroom",  "office", "garden", "music"};

    // `own_name` is what the engine's own audio is listed as: the engine's
    // name, so a client shows "gemenon", not "this machine".
    Outputs(Player& player, output::AgentPaths paths, Workspace* workspace, EventSink sink,
            std::string own_name = "this machine");
    Outputs(const Outputs&) = delete;
    Outputs& operator=(const Outputs&) = delete;
    Outputs(Outputs&&) = delete;
    Outputs& operator=(Outputs&&) = delete;
    ~Outputs();

    using Bind = std::function<void(protocol::Dispatcher&, Player&, const std::string&)>;
    // Bind playback methods once per player. Untargeted calls keep using
    // the original player, including after it has moved to another output.
    void enable_playbacks(protocol::Dispatcher& dispatcher, Bind bind,
                          std::function<void(Player&)> tick = {}, MediaStreams* streams = nullptr);
    void stop();
    [[nodiscard]] std::vector<Player*> players() const;
    // Players keep their identity and live until the engine shuts down.
    [[nodiscard]] Player* player(const std::string& id) const;
    [[nodiscard]] core::Result<protocol::Json> control(const std::string& output);
    [[nodiscard]] core::Result<protocol::Json> move(const protocol::Json& params);

    // A connection that sent agent.register: the server's agent handler.
    void admit(const protocol::Json& params, int descriptor);

    struct Listed final {
        std::string id;
        // As the user named it, or else as the output calls itself.
        std::string name;
        // As the output calls itself: an agent's name, a renderer's
        // friendly name, the engine's own name.
        std::string reported_name{};
        // Left out of what clients are shown, unless it plays.
        bool hidden{false};
        // One of `icons`, or empty for the client's own choice.
        std::string icon{};
        bool local{false};
        bool online{false};
        bool selected{false};
        bool replay_gain{true};
        std::string playback{};
        std::string list{};
        std::string status{};
        std::string track{};
        std::string stamp{};
        bool occupied{false};
    };
    // Every output, hidden ones too, as each calls itself.
    [[nodiscard]] std::vector<Listed> list() const;
    // As clients are shown them; `all` keeps the hidden ones.
    [[nodiscard]] std::vector<Listed> visible(bool all) const;
    // What the user changes of an output; each left out is kept.
    struct Change final {
        // Empty gives the output back its own.
        std::optional<std::string> name;
        std::optional<bool> hidden;
        // One of `icons`; empty leaves the choice to each client.
        std::optional<std::string> icon;
    };
    // Kept by the engine, and told to every client.
    [[nodiscard]] core::Result<void> configure(const std::string& id, Change change);
    // The outputs in this order, first to last; those not named
    // follow, in the order they were.
    [[nodiscard]] core::Result<void> arrange(std::vector<std::string> ids);

    struct Custom final {
        std::string name{};
        bool hidden{false};
        std::string icon{};
    };
    // The outputs as clients are shown them: each named as the user named
    // it, in the user's order, and those hidden left out -- unless `all`, or
    // it is the one playing, which is never hidden from view.
    [[nodiscard]] static std::vector<Listed> shown(std::vector<Listed> listed,
                                                   const std::map<std::string, Custom>& custom,
                                                   const std::vector<std::string>& order, bool all);
    // "local", or "agent:<name>". Persisted, so a restart plays on the same.
    [[nodiscard]] core::Result<void> select(const std::string& id);
    // What was chosen last time. An agent chosen then and not connected yet
    // is waited for: playback resumes on it once it registers.
    void restore();
#if MELODY_ENABLE_UPNP
    // Configured before discovery starts. A restored renderer can wait offline.
    void configure_upnp(std::shared_ptr<discovery::UpnpControl> control,
                        output::UpnpAudition::Prepare prepare);
    void renderer_changed(const discovery::UpnpRenderer& renderer);
#endif

  private:
    // Called with mutex_ held.
    [[nodiscard]] std::unique_ptr<output::AgentAudition> make_agent(const std::string& name);
    void announce();
    void keep_custom();
    void keep_order();
    // The volume and ReplayGain mode just set, kept for the output
    // playing; and those kept for `id`, given back to it.
    void remember(Player& player);
    void recall(Player& player, const std::string& id);
    struct Playback;
    [[nodiscard]] Player* owner(const std::string& output) const;
    [[nodiscard]] audio::Audition* device(const std::string& id) const;
    [[nodiscard]] core::Result<protocol::Json> move_locked(const protocol::Json& params);
    [[nodiscard]] Playback* create(const std::string& id);
    [[nodiscard]] core::Result<void> save_routes(const std::map<std::string, std::string>& routes);
    void describe(Listed& output, Player& player) const;
    // A move excludes commands while both devices change hands. The
    // device map mutex is never held across a player or network call.
    mutable std::shared_mutex routing_;
    std::map<std::string, std::unique_ptr<Playback>> playbacks_;
    std::map<std::string, std::string> routes_{{"main", {}}};
    Bind bind_;
    std::function<void(Player&)> tick_;
    MediaStreams* streams_{nullptr};

    struct Remembered final {
        std::optional<int> volume;
        std::optional<audio::ReplayGainMode> replay_gain;
    };

    Player* player_;
    std::string own_name_;
    output::AgentPaths paths_;
    Workspace* workspace_;
    EventSink sink_;
    mutable std::mutex mutex_;
    // Stable addresses: the player holds a pointer to whichever is playing.
    std::map<std::string, std::unique_ptr<output::AgentAudition>> agents_;

    std::map<std::string, Remembered> remembered_;
    std::map<std::string, Custom> custom_;
    std::vector<std::string> order_;
    // Set while recall() gives settings back: what it sets is not news.
    std::atomic<bool> recalling_{false};
#if MELODY_ENABLE_UPNP
    std::shared_ptr<discovery::UpnpControl> upnp_control_;
    output::UpnpAudition::Prepare upnp_prepare_;
    std::map<std::string, std::unique_ptr<output::UpnpAudition>> renderers_;
#endif
};

void register_output_methods(protocol::Dispatcher& dispatcher, Outputs& outputs);

} // namespace trackknife::engine
