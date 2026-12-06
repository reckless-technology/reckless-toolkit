// The restore's sound server on libpulse (PulseLoader.h): a non-threaded main loop iterated by hand, a connection that
// never autospawns a server, and a time limit on everything it waits for.
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "DesktopSound.h"
#include "PulseLoader.h"

namespace reckless::audio::desktop_sound
{
namespace
{
using Clock = std::chrono::steady_clock; ///< the clock every wait here is held to

/** How long the connection, and each question put to the server, may take. */
constexpr std::chrono::milliseconds kLimit{1500};

/** What the info callbacks gather. */
struct Gathered
{
    std::vector<Node> nodes;           ///< the card's nodes
    int               card{-1};        ///< the card asked about
    bool              is_sink{true};   ///< whether the list is of sinks
    std::string       default_sink;    ///< the server's default sink
    std::string       default_source;  ///< the server's default source
    std::string       looked_for;      ///< a name the list is searched for (HasNode)
    bool              is_found{false}; ///< whether `looked_for` was in the list
};

/** One sink or source of the list, kept when it belongs to the card and is no monitor.
    @param node_info  the node, null at the end of the list
    @param is_end     non-zero at the end of the list
    @param data       the Gathered */
void OnNode(pulse::Context *, const pulse::NodeInfo *node_info, int is_end, void *data)
{
    auto *gathered = static_cast<Gathered *>(data);
    if (is_end != 0 || node_info == nullptr)
    {
        return;
    }
    const pulse::Functions &p    = pulse::Library();
    const char             *card = p.proplist_gets(node_info->proplist, "alsa.card");
    if (card == nullptr || std::atoi(card) != gathered->card ||
        (!gathered->is_sink && node_info->monitor != 0xffffffffu))
    {
        return; // another card's, or a sink's monitor source
    }
    Node node;
    node.is_sink = gathered->is_sink;
    node.name    = node_info->name != nullptr ? node_info->name : "";
    if (const char *profile = p.proplist_gets(node_info->proplist, "device.profile.name"))
    {
        node.profile = profile;
    }
    node.volumes.assign(node_info->volume.values, node_info->volume.values + node_info->volume.channels);
    node.is_muted = node_info->mute != 0;
    gathered->nodes.push_back(std::move(node));
}

/** One sink or source of the list, noted when it is the one looked for, whichever card it is on.
    @param node_info  the node, null at the end of the list
    @param is_end     non-zero at the end of the list
    @param data       the Gathered */
void OnName(pulse::Context *, const pulse::NodeInfo *node_info, int is_end, void *data)
{
    auto *gathered = static_cast<Gathered *>(data);
    if (is_end == 0 && node_info != nullptr && node_info->name != nullptr && gathered->looked_for == node_info->name)
    {
        gathered->is_found = true;
    }
}

/** The server's defaults.
    @param server_info  the server
    @param data         the Gathered */
void OnServer(pulse::Context *, const pulse::ServerInfo *server_info, void *data)
{
    auto *gathered = static_cast<Gathered *>(data);
    if (server_info != nullptr)
    {
        gathered->default_sink   = server_info->default_sink_name != nullptr ? server_info->default_sink_name : "";
        gathered->default_source = server_info->default_source_name != nullptr ? server_info->default_source_name : "";
    }
}

/** A set's answer, unused. */
void OnDone(pulse::Context *, int, void *)
{
}

/** The real sound server. */
class PulseServer final : public SoundServer
{
  public:
    PulseServer() = default;

    /** The connection closed. */
    ~PulseServer() override
    {
        Disconnect();
    }

    PulseServer(const PulseServer &)            = delete;
    PulseServer &operator=(const PulseServer &) = delete;

    bool Connect() override
    {
        const pulse::Functions &p = pulse::Library();
        if (context_ != nullptr)
        {
            return p.context_get_state(context_) == pulse::kContextReady;
        }
        if (!p.is_available)
        {
            return false;
        }
        loop_ = p.mainloop_new();
        if (loop_ == nullptr)
        {
            return false;
        }
        context_ = p.context_new(p.mainloop_get_api(loop_), "Reckless");
        if (context_ == nullptr || p.context_connect(context_, nullptr, pulse::kNoAutospawn, nullptr) < 0)
        {
            Disconnect();
            return false;
        }
        const auto deadline = Clock::now() + kLimit;
        for (;;)
        {
            const int state = p.context_get_state(context_);
            if (state == pulse::kContextReady)
            {
                return true;
            }
            if (state == pulse::kContextFailed || state == pulse::kContextTerminated || Clock::now() >= deadline)
            {
                Disconnect();
                return false;
            }
            Iterate();
        }
    }

    void Disconnect() override
    {
        const pulse::Functions &p = pulse::Library();
        if (context_ != nullptr)
        {
            p.context_disconnect(context_);
            p.context_unref(context_);
            context_ = nullptr;
        }
        if (loop_ != nullptr)
        {
            p.mainloop_free(loop_);
            loop_ = nullptr;
        }
    }

    std::vector<Node> NodesOfCard(int card) override
    {
        const pulse::Functions &p = pulse::Library();
        Gathered                gathered;
        gathered.card = card;
        Wait(p.get_server_info(context_, &OnServer, &gathered));
        gathered.is_sink = true;
        Wait(p.get_sink_info_list(context_, &OnNode, &gathered));
        const std::size_t sinks = gathered.nodes.size();
        gathered.is_sink        = false;
        Wait(p.get_source_info_list(context_, &OnNode, &gathered));
        for (std::size_t i = 0; i < gathered.nodes.size(); ++i)
        {
            Node &node      = gathered.nodes[i];
            node.is_default = node.name == (i < sinks ? gathered.default_sink : gathered.default_source);
        }
        return gathered.nodes;
    }

    Defaults LiveDefaults() override
    {
        Gathered gathered;
        Wait(pulse::Library().get_server_info(context_, &OnServer, &gathered));
        return {gathered.default_sink, gathered.default_source};
    }

    bool HasNode(bool is_sink, const std::string &name) override
    {
        const pulse::Functions &p = pulse::Library();
        Gathered                gathered;
        gathered.looked_for = name;
        Wait(is_sink ? p.get_sink_info_list(context_, &OnName, &gathered)
                     : p.get_source_info_list(context_, &OnName, &gathered));
        return gathered.is_found;
    }

    void SetVolumes(const Node &node, const std::vector<std::uint32_t> &volumes) override
    {
        const pulse::Functions &p = pulse::Library();
        pulse::ChannelVolumes   cvolume{};
        cvolume.channels = static_cast<std::uint8_t>(std::min<std::size_t>(volumes.size(), 32));
        for (std::size_t c = 0; c < cvolume.channels; ++c)
        {
            cvolume.values[c] = volumes[c];
        }
        Wait(node.is_sink ? p.set_sink_volume_by_name(context_, node.name.c_str(), &cvolume, &OnDone, nullptr)
                          : p.set_source_volume_by_name(context_, node.name.c_str(), &cvolume, &OnDone, nullptr));
    }

    void SetMute(const Node &node, bool is_muted) override
    {
        const pulse::Functions &p = pulse::Library();
        Wait(node.is_sink ? p.set_sink_mute_by_name(context_, node.name.c_str(), is_muted ? 1 : 0, &OnDone, nullptr)
                          : p.set_source_mute_by_name(context_, node.name.c_str(), is_muted ? 1 : 0, &OnDone, nullptr));
    }

    /** libpulse's `set_default_sink` writes the configured default, so the live one is set through PipeWire's
        `pw-metadata`, which writes the one key and nothing else; where it is not installed, nothing is set.
        @param node  the node to make the live default sink or source */
    void SetLiveDefault(const Node &node) override
    {
        const std::string          key   = LiveDefaultKey(node.is_sink);
        const std::string          value = DefaultValueJson(node.name);
        std::vector<char *>        arguments{const_cast<char *>("pw-metadata"),     const_cast<char *>("-n"),
                                             const_cast<char *>("default"),         const_cast<char *>("0"),
                                             const_cast<char *>(key.c_str()),       const_cast<char *>(value.c_str()),
                                             const_cast<char *>("Spa:String:JSON"), nullptr};
        pid_t                      process = 0;
        posix_spawn_file_actions_t quiet;
        posix_spawn_file_actions_init(&quiet); // its report of what it set is not the program's to print
        posix_spawn_file_actions_addopen(&quiet, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
        const int spawned = posix_spawnp(&process, "pw-metadata", &quiet, nullptr, arguments.data(), environ);
        posix_spawn_file_actions_destroy(&quiet);
        if (spawned != 0)
        {
            return;
        }
        const auto deadline = Clock::now() + kLimit;
        int        status   = 0;
        while (waitpid(process, &status, WNOHANG) == 0)
        {
            if (Clock::now() >= deadline)
            {
                kill(process, SIGKILL);
                waitpid(process, &status, 0);
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }

  private:
    /** One pass of the main loop, without waiting for anything, and a moment's rest so the wait is no spin. */
    void Iterate()
    {
        int result = 0;
        pulse::Library().mainloop_iterate(loop_, 0, &result);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    /** An operation waited for, within the limit, and let go.
        @param operation  what a request returned, null for a request that was not made */
    void Wait(pulse::Operation *operation)
    {
        if (operation == nullptr)
        {
            return;
        }
        const pulse::Functions &p        = pulse::Library();
        const auto              deadline = Clock::now() + kLimit;
        while (p.operation_get_state(operation) == pulse::kOperationRunning && Clock::now() < deadline)
        {
            Iterate();
        }
        p.operation_unref(operation);
    }

    pulse::MainLoop *loop_{nullptr};    ///< the main loop, iterated by hand
    pulse::Context  *context_{nullptr}; ///< the connection
};
} // namespace

std::unique_ptr<SoundServer> MakePulseServer()
{
    return std::make_unique<PulseServer>();
}
} // namespace reckless::audio::desktop_sound
