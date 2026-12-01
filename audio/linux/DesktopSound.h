// Putting the desktop's sound back after a card is given back (docs/audio/device-reservation.md, "What the desktop does
// after the release"). A sound server's session manager destroys a card's nodes when the card is reserved away and
// makes new ones when it is released. WirePlumber 0.4 leaves the old nodes' names marked taken when it does (fixed
// upstream in ada687a4cc, WirePlumber 0.5.8), so the returned node is named with a suffix - `...output.2` - and it has
// none of the volumes, the mute or the default the old one had: the desktop's sound stays on another output at the
// default volume. This records the card's nodes before the reservation takes it and, after the release, finds the
// returned ones by card and profile - never by name - and, where the name changed, sets the volumes and the mute and
// makes the new node the default again if the old one was. Where the name comes back as it was, it does nothing: the
// session manager and its own state have put everything back.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace reckless::audio::desktop_sound
{
/** One sink or source of a card, as the sound server has it. */
struct Node
{
    bool                       is_sink{true};     ///< a sink (an output) rather than a source (an input)
    std::string                name;              ///< the node's name
    std::string                profile;           ///< the card profile it belongs to: "analog-stereo"
    std::vector<std::uint32_t> volumes;           ///< each channel's volume, 65536 being 100 %
    bool                       is_muted{false};   ///< whether it is muted
    bool                       is_default{false}; ///< whether it was the server's default sink or source
};

/** What a card's nodes were: recorded before the card is taken, used after it is given back. */
using Snapshot = std::vector<Node>;

/** The sound server, as far as the restore needs one; the real one speaks libpulse (PulseServer.cpp) and a suite's is
    in memory. */
class SoundServer
{
  public:
    virtual ~SoundServer() = default;

    /** The server connected to, if it is not already. Never starts a server.
        @return  true when connected, false where there is no library or no server */
    virtual bool Connect() = 0;

    /** The connection closed. */
    virtual void Disconnect() = 0;

    /** The nodes of one card now, monitors left out.
        @param card  the ALSA card's number
        @return      its sinks and sources, with `is_default` read from the server's defaults */
    virtual std::vector<Node> NodesOfCard(int card) = 0;

    /** A node's volumes set.
        @param node     the node (its kind and its name are used)
        @param volumes  each channel's volume */
    virtual void SetVolumes(const Node &node, const std::vector<std::uint32_t> &volumes) = 0;

    /** A node's mute set.
        @param node      the node
        @param is_muted  whether it is muted */
    virtual void SetMute(const Node &node, bool is_muted) = 0;

    /** A node made the server's live default sink or source: the value that decides where streams go now.
        It never writes the configured default (`default.configured.audio.sink`, which is the person's saved choice
        and which `pactl set-default-sink` would overwrite with WirePlumber 0.4's suffixed name).
        @param node  the node */
    virtual void SetLiveDefault(const Node &node) = 0;
};

/** The PipeWire "default" metadata key of the live default, the only one the restore ever writes.
    @param is_sink  true for the sink, false for the source
    @return         `default.audio.sink` or `default.audio.source`; never a `default.configured.` key */
const char *LiveDefaultKey(bool is_sink);

/** The metadata value naming a node, as `{ "name": "..." }` with the name JSON-escaped.
    @param name  the node's name
    @return      the value to set */
std::string DefaultValueJson(const std::string &name);

/** The real server: libpulse, loaded by name, on a connection that never autospawns a server.
    @return  a server, not yet connected; it connects to nothing where there is no libpulse or no server */
std::unique_ptr<SoundServer> MakePulseServer();

/** A card's nodes recorded.
    @param server  the sound server
    @param card    the card's number
    @return        its nodes; empty, and a line logged, where there is no library or no server */
Snapshot Capture(SoundServer &server, int card);

/** What a restore did, for a log and for the suites. */
struct Restored
{
    int         nodes_matched{0}; ///< nodes of the snapshot found again by card, profile and kind
    int         nodes_renamed{0}; ///< of those, ones that came back under another name and were set again
    int         nodes_missing{0}; ///< nodes that had not come back when the wait ended
    std::string log;              ///< one line saying what happened, empty where nothing needed saying
};

/** The desktop's sound put back after `card` was given back.
    @param server   the sound server
    @param snapshot what Capture recorded
    @param card     the card's number
    @param wait_ms  how long to wait for the returned nodes (measured: 30 ms)
    @return         what was done */
Restored Restore(SoundServer &server, const Snapshot &snapshot, int card, int wait_ms);

/** A line to the program's standard error, for what a person debugging a silent desktop would need.
    @param text  the line, without a newline */
void Log(const std::string &text);
} // namespace reckless::audio::desktop_sound
