// The desktop's sound put back after a card is given back (audio/linux/DesktopSound.h) on an in-memory sound server:
// no libpulse, no PipeWire, nothing of the desktop's. Every platform runs it.
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "DesktopSound.h"

namespace
{
using namespace reckless::audio::desktop_sound;

/** A sound server in memory: the card's nodes as a list the case edits, and a log of every set made. */
class FakeSound final : public SoundServer
{
  public:
    bool                     has_server{true}; ///< whether Connect succeeds
    std::vector<Node>        nodes;            ///< the card's nodes now
    std::vector<std::string> log;
    std::string              configured_default{"out"}; ///< the saved choice, which a restore must leave as it is
    std::string              live_default{"other"};     ///< where streams go now              ///< every set, in order

    bool Connect() override
    {
        return has_server;
    }

    void Disconnect() override
    {
    }

    std::vector<Node> NodesOfCard(int) override
    {
        return nodes;
    }

    void SetVolumes(const Node &node, const std::vector<std::uint32_t> &volumes) override
    {
        log.push_back("volumes " + node.name + " " + std::to_string(volumes.size()) + "x" +
                      std::to_string(volumes.empty() ? 0 : volumes[0]));
    }

    void SetMute(const Node &node, bool is_muted) override
    {
        log.push_back(std::string("mute ") + node.name + (is_muted ? " on" : " off"));
    }

    /** The only default the interface can set; the configured one is the person's saved choice, which the interface has
        no call to write, so it stays what it was made. */
    void SetLiveDefault(const Node &node) override
    {
        log.push_back("default " + node.name);
        live_default = node.name;
    }
};

/** The interface's sink as it was: 90 % on two of twelve channels, the server's default. */
Node InterfaceSink(const std::string &name)
{
    Node node;
    node.name       = name;
    node.profile    = "multichannel-output";
    node.volumes    = std::vector<std::uint32_t>(12, 0);
    node.volumes[0] = node.volumes[1] = 58982;
    node.is_default                   = true;
    return node;
}
} // namespace

TEST(DesktopSound, DoesNothingWhereTheNameComesBackAsItWas)
{
    FakeSound sound;
    sound.nodes             = {InterfaceSink("out")};
    const Snapshot snapshot = Capture(sound, 2);
    ASSERT_EQ(snapshot.size(), 1u);
    const Restored result = Restore(sound, snapshot, 2, 100);
    EXPECT_EQ(result.nodes_matched, 1);
    EXPECT_EQ(result.nodes_renamed, 0);
    EXPECT_TRUE(sound.log.empty());
    EXPECT_TRUE(result.log.empty());
}

TEST(DesktopSound, SetsTheVolumesTheMuteAndTheDefaultOnANodeThatReturnedRenamedMatchedByProfileNotName)
{
    FakeSound sound;
    Node      before        = InterfaceSink("out");
    before.is_muted         = true;
    sound.nodes             = {before};
    const Snapshot snapshot = Capture(sound, 2);

    Node after            = InterfaceSink("out.2"); // what WirePlumber 0.4 makes of the name it still has marked taken
    after.volumes         = std::vector<std::uint32_t>(12, 65536); // the default volume on every channel
    after.is_default      = false;
    after.is_muted        = false;
    sound.nodes           = {after};
    const Restored result = Restore(sound, snapshot, 2, 100);
    EXPECT_EQ(result.nodes_renamed, 1);
    ASSERT_EQ(sound.log.size(), 3u);
    EXPECT_EQ(sound.log[0], "volumes out.2 12x58982");
    EXPECT_EQ(sound.log[1], "mute out.2 on");
    EXPECT_EQ(sound.log[2], "default out.2");
    EXPECT_EQ(sound.live_default, "out.2");
    EXPECT_EQ(sound.configured_default, "out") << "the restore never writes the configured default";
    EXPECT_NE(result.log.find("out is now out.2"), std::string::npos) << result.log;
}

TEST(DesktopSound, WritesOnlyTheLiveDefaultKeysAndEscapesTheName)
{
    EXPECT_STREQ(LiveDefaultKey(true), "default.audio.sink");
    EXPECT_STREQ(LiveDefaultKey(false), "default.audio.source");
    EXPECT_EQ(std::string(LiveDefaultKey(true)).find("configured"), std::string::npos);
    EXPECT_EQ(std::string(LiveDefaultKey(false)).find("configured"), std::string::npos);
    EXPECT_EQ(DefaultValueJson("alsa_output.x.4"), "{ \"name\": \"alsa_output.x.4\" }");
    EXPECT_EQ(DefaultValueJson("a\"b\\c"), "{ \"name\": \"a\\\"b\\\\c\" }");
}

TEST(DesktopSound, MakesNothingTheDefaultThatWasNotAndTouchesNoVolumeThatIsAsItWas)
{
    FakeSound sound;
    Node      before        = InterfaceSink("out");
    before.is_default       = false;
    sound.nodes             = {before};
    const Snapshot snapshot = Capture(sound, 2);
    Node           after    = before;
    after.name              = "out.3";
    sound.nodes             = {after};
    Restore(sound, snapshot, 2, 100);
    EXPECT_TRUE(sound.log.empty()) << "the same volumes, the same mute, not the default: nothing to set";
}

TEST(DesktopSound, MatchesASinkAndASourceOfOneProfileApartAndEachByItsKind)
{
    FakeSound sound;
    Node      sink          = InterfaceSink("out");
    Node      source        = sink;
    source.is_sink          = false;
    source.name             = "in";
    source.is_default       = false;
    sound.nodes             = {sink, source};
    const Snapshot snapshot = Capture(sound, 2);
    sink.name               = "out.2";
    source.name             = "in.2";
    sink.volumes            = std::vector<std::uint32_t>(12, 65536);
    source.volumes          = std::vector<std::uint32_t>(12, 65536);
    sound.nodes             = {source, sink}; // in the other order
    const Restored result   = Restore(sound, snapshot, 2, 100);
    EXPECT_EQ(result.nodes_matched, 2);
    EXPECT_EQ(result.nodes_renamed, 2);
    EXPECT_EQ(sound.log.size(), 3u); // both volumes, and the sink's default
}

TEST(DesktopSound, SaysSoWhenANodeHasNotComeBackWithinTheWait)
{
    FakeSound sound;
    sound.nodes             = {InterfaceSink("out")};
    const Snapshot snapshot = Capture(sound, 2);
    sound.nodes.clear();
    const Restored result = Restore(sound, snapshot, 2, 60);
    EXPECT_EQ(result.nodes_missing, 1);
    EXPECT_NE(result.log.find("had not come back"), std::string::npos) << result.log;
}

TEST(DesktopSound, RestoresNothingWhereThereIsNoServerOrNothingWasRecorded)
{
    FakeSound sound;
    sound.has_server = false;
    sound.nodes      = {InterfaceSink("out")};
    EXPECT_TRUE(Capture(sound, 2).empty()) << "no server: nothing recorded (and a line logged)";
    sound.has_server = true;
    EXPECT_EQ(Restore(sound, {}, 2, 100).nodes_matched, 0);
    EXPECT_TRUE(sound.log.empty());
}
