#include "DesktopSound.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <thread>

namespace reckless::audio::desktop_sound
{
const char *LiveDefaultKey(bool is_sink)
{
    return is_sink ? "default.audio.sink" : "default.audio.source";
}

std::string DefaultValueJson(const std::string &name)
{
    std::string escaped;
    for (const char character : name)
    {
        if (character == '"' || character == '\\')
        {
            escaped += '\\';
        }
        escaped += character;
    }
    return "{ \"name\": \"" + escaped + "\" }";
}

namespace
{
/** How long between two looks for the returned nodes. */
constexpr std::chrono::milliseconds kLookStep{25};
} // namespace

void Log(const std::string &text)
{
    std::fprintf(stderr, "reckless audio: %s\n", text.c_str());
}

Snapshot Capture(SoundServer &server, int card)
{
    if (!server.Connect())
    {
        Log("no PulseAudio or PipeWire server to ask: the desktop's sound on card " + std::to_string(card) +
            " will not be put back after the card is released");
        return {};
    }
    return server.NodesOfCard(card);
}

Defaults CaptureDefaults(SoundServer &server)
{
    return server.Connect() ? server.LiveDefaults() : Defaults{};
}

std::string RestoreDefaults(SoundServer &server, const Defaults &before, const Snapshot &snapshot, int card)
{
    if ((before.sink.empty() && before.source.empty()) || !server.Connect())
    {
        return {};
    }
    const Defaults          now   = server.LiveDefaults();
    const std::vector<Node> nodes = server.NodesOfCard(card);
    std::string             said;
    for (const bool is_sink : {true, false})
    {
        const std::string &wanted  = is_sink ? before.sink : before.source;
        const std::string &current = is_sink ? now.sink : now.source;
        const auto         has     = [&](const std::vector<Node> &list, const std::string &name) {
            return std::any_of(list.begin(), list.end(),
                               [&](const Node &node) { return node.is_sink == is_sink && node.name == name; });
        };
        if (wanted.empty() || wanted == current || has(snapshot, wanted) || !has(nodes, current) ||
            !server.HasNode(is_sink, wanted))
        {
            continue; // not moved, or was on the card (Restore's), or moved elsewhere (a choice), or is gone
        }
        Node node;
        node.is_sink = is_sink;
        node.name    = wanted;
        server.SetLiveDefault(node);
        said += (said.empty() ? "" : "; ") + std::string("the default ") + (is_sink ? "output" : "input") + " is " +
                wanted + " again, not " + current;
    }
    return said;
}

Restored Restore(SoundServer &server, const Snapshot &snapshot, int card, int wait_ms)
{
    Restored result;
    if (snapshot.empty())
    {
        return result;
    }
    if (!server.Connect())
    {
        result.log =
            "the sound server is gone: the desktop's sound on card " + std::to_string(card) + " is not put back";
        return result;
    }
    const auto               deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
    std::vector<bool>        is_done(snapshot.size(), false);
    std::vector<std::string> claimed; // the returned nodes already matched, so two of one profile are told apart
    std::string              said;
    for (;;)
    {
        const std::vector<Node> nodes = server.NodesOfCard(card);
        for (std::size_t i = 0; i < snapshot.size(); ++i)
        {
            if (is_done[i])
            {
                continue;
            }
            const Node &before = snapshot[i];
            // By card (the query's) and profile and kind - never by name: the name is what changes.
            const auto found = std::find_if(nodes.begin(), nodes.end(), [&](const Node &now) {
                return now.is_sink == before.is_sink && now.profile == before.profile &&
                       std::find(claimed.begin(), claimed.end(), now.name) == claimed.end();
            });
            if (found == nodes.end())
            {
                continue;
            }
            is_done[i] = true;
            claimed.push_back(found->name);
            ++result.nodes_matched;
            if (found->name == before.name)
            {
                continue; // the name came back as it was: the session manager's own state has put everything back
            }
            ++result.nodes_renamed;
            if (found->volumes.size() == before.volumes.size() && found->volumes != before.volumes)
            {
                server.SetVolumes(*found, before.volumes);
            }
            if (found->is_muted != before.is_muted)
            {
                server.SetMute(*found, before.is_muted);
            }
            if (before.is_default)
            {
                server.SetLiveDefault(*found); // the live default only: the configured one is the person's saved choice
            }
            said += (said.empty() ? "" : "; ") + before.name + " is now " + found->name;
        }
        if (result.nodes_matched == static_cast<int>(snapshot.size()) || std::chrono::steady_clock::now() >= deadline)
        {
            break;
        }
        std::this_thread::sleep_for(kLookStep);
    }
    result.nodes_missing = static_cast<int>(snapshot.size()) - result.nodes_matched;
    if (result.nodes_renamed > 0 || result.nodes_missing > 0)
    {
        result.log = "card " + std::to_string(card) + " given back: " + said;
        if (result.nodes_missing > 0)
        {
            result.log += (said.empty() ? "" : "; ") + std::to_string(result.nodes_missing) +
                          " node(s) had not come back within " + std::to_string(wait_ms) + " ms";
        }
    }
    return result;
}
} // namespace reckless::audio::desktop_sound
