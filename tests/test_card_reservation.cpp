// The device reservation's logic (audio/linux/CardReservation.h) on an in-memory bus: no device, no daemon, no D-Bus,
// so it runs on every platform. docs/audio/device-reservation.md, "Tests", cases 1 to 11. The cases on a real bus
// daemon of the suite's own are in test_reservation_bus.cpp.
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "BusyHolder.h"
#include "CardReservation.h"

namespace
{
using namespace reckless::audio::reservation;
namespace busy = reckless::audio::busy;

/** A bus in memory: who holds which names, what each holder answers, and a log of every call made on it, in order. */
class FakeBus final : public ReservationBus
{
  public:
    /** Somebody else on the bus. */
    struct Other
    {
        std::string application_name;      ///< what its ApplicationName reads, empty for none
        bool        yields{true};          ///< whether it answers true to RequestRelease
        bool        is_unreachable{false}; ///< whether the call errors (UnknownMethod, NoReply, TimedOut)
        bool        is_taken_by_a_third_party_meanwhile{false}; ///< the name is another's again by the second request
    };

    bool                                has_bus{true};
    std::map<std::string, Other>        others; ///< holders by service name
    std::vector<std::string>            ours;   ///< names we hold
    std::vector<std::string>            log;    ///< every call, in order
    std::map<std::string, ServedObject> served; ///< objects served now, by `Audio<n>`
    std::int32_t                        asked_priority{0};

    bool Connect() override
    {
        log.push_back("connect");
        connected_ = has_bus;
        return connected_;
    }

    void Disconnect() override
    {
        log.push_back("disconnect");
        connected_ = false;
    }

    bool IsConnected() const override
    {
        return connected_;
    }

    NameResult RequestName(const std::string &name, bool does_replace) override
    {
        log.push_back(std::string("request ") + (does_replace ? "replacing " : "") + name);
        auto other = others.find(name);
        if (other != others.end() && !(does_replace && other->second.yields && released_.count(name) != 0))
        {
            return NameResult::kNotOwner;
        }
        if (other != others.end())
        {
            others.erase(other);
        }
        ours.push_back(name);
        return NameResult::kOwner;
    }

    bool ReleaseName(const std::string &name) override
    {
        log.push_back("release " + name);
        const auto found = std::find(ours.begin(), ours.end(), name);
        if (found == ours.end())
        {
            return false;
        }
        ours.erase(found);
        return true;
    }

    ReleaseAnswer AskToRelease(const std::string &name, std::int32_t priority, int timeout_ms) override
    {
        log.push_back("ask " + name);
        asked_priority     = priority;
        asked_timeout      = timeout_ms;
        const Other &other = others.at(name);
        if (other.is_unreachable || !other.yields)
        {
            return ReleaseAnswer::kNo;
        }
        released_.insert(name);
        if (other.is_taken_by_a_third_party_meanwhile)
        {
            released_.erase(name);
        }
        return ReleaseAnswer::kYes;
    }

    std::string ApplicationNameOf(const std::string &name) override
    {
        log.push_back("name of " + name);
        const auto found = others.find(name);
        return found != others.end() ? found->second.application_name : std::string();
    }

    std::int64_t OwnerProcess(const std::string &) override
    {
        return 0;
    }

    void Serve(const std::string &card_name, const ServedObject &object) override
    {
        log.push_back("serve " + card_name);
        served[card_name] = object;
    }

    void StopServing(const std::string &card_name) override
    {
        log.push_back("stop serving " + card_name);
        served.erase(card_name);
    }

    int asked_timeout{0}; ///< the timeout the last AskToRelease was given

  private:
    bool                  connected_{false};
    std::set<std::string> released_; ///< names whose holder answered yes
};

/** How many times `what` is in the log. */
int Count(const FakeBus &bus, const std::string &what)
{
    return static_cast<int>(std::count(bus.log.begin(), bus.log.end(), what));
}
} // namespace

TEST(CardReservation, NamesTheServiceAndTheObjectAfterTheCard)
{
    EXPECT_EQ(ServiceName(0), "org.freedesktop.ReserveDevice1.Audio0");
    EXPECT_EQ(ObjectPath(0), "/org/freedesktop/ReserveDevice1/Audio0");
    EXPECT_EQ(ServiceName(12), "org.freedesktop.ReserveDevice1.Audio12");
    EXPECT_EQ(ObjectPath(12), "/org/freedesktop/ReserveDevice1/Audio12");
}

TEST(CardReservation, HoldsAFreeCardAndServesItsObjectWithoutAskingAnybody)
{
    FakeBus         bus;
    CardReservation reservation(bus, "Reckless Studio");
    const Result    result = reservation.Acquire({2});
    EXPECT_EQ(result.outcome, Outcome::kHeld);
    EXPECT_FALSE(result.was_displaced);
    EXPECT_TRUE(result.holder.empty());
    EXPECT_TRUE(reservation.Holds(2));
    EXPECT_EQ(Count(bus, "ask " + ServiceName(2)), 0);
    ASSERT_EQ(bus.served.count("Audio2"), 1u);
    EXPECT_EQ(bus.served["Audio2"].application_name, "Reckless Studio");
    EXPECT_EQ(bus.served["Audio2"].priority, INT32_MAX);
}

TEST(CardReservation, AsksAHolderThatYieldsAndTakesTheCardReportingWhoYielded)
{
    FakeBus bus;
    bus.others[ServiceName(2)] = {"WirePlumber", true};
    CardReservation reservation(bus, "Reckless Studio");
    const Result    result = reservation.Acquire({2});
    EXPECT_EQ(result.outcome, Outcome::kHeld);
    EXPECT_TRUE(result.was_displaced);
    EXPECT_EQ(result.holder, "WirePlumber");
    EXPECT_EQ(Count(bus, "ask " + ServiceName(2)), 1);
    EXPECT_EQ(bus.asked_priority, INT32_MAX);
    EXPECT_EQ(bus.asked_timeout, 2000);
    EXPECT_EQ(Count(bus, "request replacing " + ServiceName(2)), 1);
    EXPECT_EQ(bus.ours, std::vector<std::string>{ServiceName(2)});
}

TEST(CardReservation, IsRefusedByAHolderThatAnswersFalseAndNeverRequestsTheNameAgain)
{
    FakeBus bus;
    bus.others[ServiceName(2)] = {"Jack audio server", false};
    CardReservation reservation(bus, "Reckless Studio");
    const Result    result = reservation.Acquire({2});
    EXPECT_EQ(result.outcome, Outcome::kRefused);
    EXPECT_EQ(result.holder, "Jack audio server");
    EXPECT_EQ(result.refused_card, 2);
    EXPECT_EQ(Count(bus, "request replacing " + ServiceName(2)), 0);
    EXPECT_FALSE(reservation.Holds(2));
    EXPECT_TRUE(bus.served.empty());
}

TEST(CardReservation, TakesAnUnknownMethodNoReplyOrTimeoutForANoNotAnError)
{
    // The three errors are all one in the fake: the call did not come back with true.
    FakeBus bus;
    bus.others[ServiceName(1)] = {"Silent", true, true};
    CardReservation reservation(bus, "Reckless Studio");
    const Result    result = reservation.Acquire({1});
    EXPECT_EQ(result.outcome, Outcome::kRefused);
    EXPECT_EQ(result.holder, "Silent");
}

TEST(CardReservation, IsRefusedWithNoNameFromAHolderThatExportsNone)
{
    FakeBus bus;
    bus.others[ServiceName(1)] = {"", false};
    CardReservation reservation(bus, "Reckless Studio");
    const Result    result = reservation.Acquire({1});
    EXPECT_EQ(result.outcome, Outcome::kRefused);
    EXPECT_TRUE(result.holder.empty());
}

TEST(CardReservation, IsRefusedWhenAThirdPartyTakesTheNameBetweenTheYesAndTheSecondRequest)
{
    FakeBus bus;
    bus.others[ServiceName(1)] = {"WirePlumber", true, false, true};
    CardReservation reservation(bus, "Reckless Studio");
    const Result    result = reservation.Acquire({1});
    EXPECT_EQ(result.outcome, Outcome::kRefused);
    EXPECT_FALSE(reservation.Holds(1));
}

TEST(CardReservation, SaysNoBusAndCallsNothingElseWhereThereIsNone)
{
    FakeBus bus;
    bus.has_bus = false;
    CardReservation reservation(bus, "Reckless Studio");
    EXPECT_EQ(reservation.Acquire({2}).outcome, Outcome::kNoBus);
    EXPECT_EQ(bus.log, std::vector<std::string>{"connect"});
}

TEST(CardReservation, GivesTheFirstCardBackWhenTheSecondIsRefused)
{
    FakeBus bus;
    bus.others[ServiceName(3)] = {"Jack audio server", false};
    CardReservation reservation(bus, "Reckless Studio");
    const Result    result = reservation.Acquire({2, 3});
    EXPECT_EQ(result.outcome, Outcome::kRefused);
    EXPECT_EQ(result.refused_card, 3);
    EXPECT_FALSE(reservation.Holds(2));
    EXPECT_TRUE(bus.ours.empty());
    // Released after it was taken, and after the second was refused.
    const auto released = std::find(bus.log.begin(), bus.log.end(), "release " + ServiceName(2));
    const auto refused  = std::find(bus.log.begin(), bus.log.end(), "ask " + ServiceName(3));
    ASSERT_NE(released, bus.log.end());
    ASSERT_NE(refused, bus.log.end());
    EXPECT_GT(released, refused);
}

TEST(CardReservation, ReleasesEachCardHeldOnceAndAFurtherReleaseDoesNothing)
{
    FakeBus         bus;
    CardReservation reservation(bus, "Reckless Studio");
    ASSERT_EQ(reservation.Acquire({0, 2}).outcome, Outcome::kHeld);
    reservation.Release();
    EXPECT_EQ(Count(bus, "release " + ServiceName(0)), 1);
    EXPECT_EQ(Count(bus, "release " + ServiceName(2)), 1);
    EXPECT_TRUE(bus.served.empty());
    const std::size_t calls = bus.log.size();
    reservation.Release();
    EXPECT_EQ(bus.log.size(), calls);
}

TEST(CardReservation, KeepsCardsAcrossAReopenAndGivesBackOnlyThoseTheNewStreamLeaves)
{
    FakeBus bus;
    bus.others[ServiceName(2)] = {"WirePlumber", true};
    CardReservation reservation(bus, "Reckless Studio");
    ASSERT_EQ(reservation.Acquire({2, 3}).outcome, Outcome::kHeld);
    const std::size_t calls = bus.log.size();

    // The same cards again: held, nobody asked, nothing released, no request made.
    const Result again = reservation.Acquire({2, 3});
    EXPECT_EQ(again.outcome, Outcome::kHeld);
    EXPECT_FALSE(again.was_displaced);
    EXPECT_EQ(bus.log.size(), calls);

    // A reopen on card 3 alone: card 2 goes back after, card 3 stays.
    EXPECT_EQ(reservation.Acquire({3}).outcome, Outcome::kHeld);
    reservation.ReleaseExcept({3});
    EXPECT_FALSE(reservation.Holds(2));
    EXPECT_TRUE(reservation.Holds(3));
    EXPECT_EQ(Count(bus, "release " + ServiceName(2)), 1);
    EXPECT_EQ(Count(bus, "release " + ServiceName(3)), 0);
}

TEST(CardReservation, AnswersFalseToEveryonesRequestToReleaseAtAnyPriority)
{
    for (const std::int32_t priority : {INT32_MIN, -20, 0, 1, 100, INT32_MAX})
    {
        EXPECT_FALSE(AnswerRequestRelease(priority)) << priority;
    }
}

namespace
{
/** A /proc of the test's own with one PCM's substream held by `process`, called `name`; `root` is its folder. */
std::filesystem::path MakeProc(const std::string &folder, int card, int device, bool is_capture, long process,
                               const std::string &name)
{
    const std::filesystem::path root = std::filesystem::temp_directory_path() / folder;
    std::filesystem::remove_all(root);
    const std::filesystem::path sub = root / "asound" / ("card" + std::to_string(card)) /
                                      ("pcm" + std::to_string(device) + (is_capture ? "c" : "p")) / "sub0";
    std::filesystem::create_directories(sub);
    std::ofstream(sub / "status") << "state: RUNNING\nowner_pid   : " << process << "\nhw_ptr : 0\n";
    std::ofstream(sub / "hw_params") << "access: MMAP_INTERLEAVED\nchannels: 12\nrate: 48000 (48000/1)\n";
    std::filesystem::create_directories(root / std::to_string(process));
    std::ofstream(root / std::to_string(process) / "comm") << name << "\n";
    return root;
}
} // namespace

TEST(BusyPcm, NamesTheProcessThatHasItOpenFromProc)
{
    const auto root   = MakeProc("reckless-busy-1", 2, 0, false, 1467, "pipewire");
    const auto holder = busy::ProcessHolding(root.string(), 2, 0, false);
    ASSERT_TRUE(holder.has_value());
    EXPECT_EQ(holder->process, 1467);
    EXPECT_EQ(holder->name, "pipewire");
    EXPECT_EQ(busy::Sentence(holder, ""), "pipewire (process 1467) has it open");
    EXPECT_EQ(busy::Sentence(holder, "WirePlumber"),
              "WirePlumber released it, but pipewire (process 1467) still has it open");
    EXPECT_EQ(busy::RunningChannels(root.string(), 2, 0, false), 12);
    EXPECT_FALSE(busy::ProcessHolding(root.string(), 2, 0, true).has_value()) << "the other direction is not held";
    std::filesystem::remove_all(root);
}

TEST(BusyPcm, FallsBackToTodaysSentenceWhereProcCannotBeRead)
{
    const auto holder = busy::ProcessHolding("/nonexistent-proc", 2, 0, false);
    EXPECT_FALSE(holder.has_value());
    EXPECT_EQ(busy::Sentence(holder, ""),
              "the device is in use - another program, or a sound server such as PipeWire, has it open");
    EXPECT_EQ(busy::RunningChannels("/nonexistent-proc", 2, 0, false), 0);
}
