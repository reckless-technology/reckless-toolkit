// A consumer's own audio threads at the callback's standing (audio/RealtimeThread.h, RealtimeThreadScope.h): the
// refusal with no stream open, the scope's join and leave on a system that grants it, and the platform's own calls
// where this suite can make them - Linux's round-robin scheduling, refused on a machine whose `ulimit -r` is 0 and so
// on this one, and Windows' multimedia scheduler. A join on a real stream of each API is the device suite's
// (test_audio_devices.cpp).
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "AudioDevice.h"
#include "OfflineDevice.h"
#include "RealtimeThreadScope.h"

#if defined(__linux__)
#include "linux/RealtimeScheduling.h"
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#elif defined(_WIN32)
#include "win/MmcssThread.h"
#endif

namespace
{
using reckless::audio::AudioCallback;
using reckless::audio::OfflineAudioSystem;
using reckless::audio::PacedStream;
using reckless::audio::RealtimeThreadLevel;
using reckless::audio::RealtimeThreadMembership;
using reckless::audio::RealtimeThreadResult;
using reckless::audio::RealtimeThreadScope;
using reckless::audio::StreamRequest;

/// A callback that does nothing.
class SilentCallback final : public AudioCallback
{
  public:
    void Process(const float *const *, int, float *const *, int, int, std::int64_t, bool) noexcept override
    {
    }

    void StreamFailed() noexcept override
    {
    }
};

/// An open stream that grants the join, counting what it did.
class GrantingSystem final : public reckless::audio::AudioSystem
{
  public:
    std::string Name() const override
    {
        return "Granting";
    }

    std::vector<reckless::audio::DeviceInfo> Devices() override
    {
        return {};
    }

    bool Open(const StreamRequest &, AudioCallback &) override
    {
        return true;
    }

    bool Start() override
    {
        return true;
    }

    void Stop() override
    {
    }

    void Close() override
    {
    }

    bool IsOpen() const override
    {
        return true;
    }

    reckless::audio::StreamFormat Format() const override
    {
        return {};
    }

    std::string LastError() const override
    {
        return {};
    }

    RealtimeThreadResult JoinAudioThread(RealtimeThreadMembership &membership) const override
    {
        ++joins;
        membership.SetUndo([this] { ++leaves; });
        RealtimeThreadResult result;
        result.is_joined = true;
        result.achieved  = "a granted standing";
        return result;
    }

    mutable int joins{0};  ///< the joins made
    mutable int leaves{0}; ///< the leaves made
};

/// A callback that keeps what it was called with, in order: 'S' for the thread hook, 'P' for a block, and the thread.
class ThreadHookRecorder final : public AudioCallback
{
  public:
    void Process(const float *const *, int, float *const *, int, int, std::int64_t, bool) noexcept override
    {
        events += 'P';
        threads.push_back(std::this_thread::get_id());
    }

    void StreamFailed() noexcept override
    {
    }

    void StreamThreadStarted() noexcept override
    {
        events += 'S';
        threads.push_back(std::this_thread::get_id());
    }

    std::string                  events;  ///< what was called, in order
    std::vector<std::thread::id> threads; ///< the thread of each, in the same order
};

/// The offline device's stream on `callback`, opened.
void OpenOffline(OfflineAudioSystem &system, AudioCallback &callback)
{
    StreamRequest request;
    request.output_device = "Offline";
    request.output_count  = 2;
    ASSERT_TRUE(system.Open(request, callback)) << system.LastError();
}
} // namespace

// ---- The stream thread's hook (AudioCallback::StreamThreadStarted) --------------------------------------------------

TEST(StreamThreadStarted, RunsOnTheBlocksThreadBeforeTheFirstBlockOncePerStart)
{
    OfflineAudioSystem system(2, 2);
    ThreadHookRecorder callback;
    OpenOffline(system, callback);
    std::vector<float> left(64), right(64);
    float *const       outputs[] = {left.data(), right.data()};
    const auto         run       = [&] { system.Run(64, nullptr, outputs, 0); };
    run(); // not started: nothing at all
    EXPECT_EQ(callback.events, "");

    std::thread::id first_thread;
    ASSERT_TRUE(system.Start());
    std::thread([&] {
        first_thread = std::this_thread::get_id();
        run();
        run();
        run();
    }).join();
    EXPECT_EQ(callback.events, "SPPP") << "the hook before the first block, and once";

    system.Stop();
    run(); // stopped: nothing
    std::thread::id second_thread;
    ASSERT_TRUE(system.Start());
    std::thread([&] {
        second_thread = std::this_thread::get_id();
        run();
        run();
    }).join();
    EXPECT_EQ(callback.events, "SPPPSPP") << "again after a Stop and a Start, before that Start's first block";
    ASSERT_EQ(callback.threads.size(), 7U);
    for (std::size_t i = 0; i < 4; ++i)
    {
        EXPECT_EQ(callback.threads[i], first_thread) << "event " << i << " on the first start's thread";
    }
    for (std::size_t i = 4; i < 7; ++i)
    {
        EXPECT_EQ(callback.threads[i], second_thread) << "event " << i << " on the second start's thread";
    }
}

TEST(StreamThreadStarted, IsNothingToACallbackThatDoesNotWantIt)
{
    // SilentCallback keeps the default: it is called as it was before the hook existed.
    OfflineAudioSystem system(2, 2);
    SilentCallback     callback;
    OpenOffline(system, callback);
    ASSERT_TRUE(system.Start());
    std::vector<float> left(64), right(64);
    float *const       outputs[] = {left.data(), right.data()};
    system.Run(64, nullptr, outputs, 0);
    callback.StreamThreadStarted(); // and the default may be called on its own
    SUCCEED();
}

// ---- The two levels (RealtimeThreadLevel) ---------------------------------------------------------------------------

TEST(RealtimeThreadLevels, ASystemThatGivesOneLevelOnlyJoinsTheStreamsAndRefusesTheOneAbove)
{
    GrantingSystem system; // overrides JoinAudioThread alone, as a system written before the levels did
    {
        const RealtimeThreadScope scope(system, RealtimeThreadLevel::kStreamThread);
        EXPECT_TRUE(scope.Result().is_joined);
        EXPECT_EQ(system.joins, 1) << "the stream's level is JoinAudioThread's";
    }
    EXPECT_EQ(system.leaves, 1);
    {
        const RealtimeThreadScope scope(system, RealtimeThreadLevel::kAboveStreamThread);
        EXPECT_FALSE(scope.Result().is_joined);
        EXPECT_NE(scope.Result().refused.find("no realtime level above its stream thread's"), std::string::npos)
            << scope.Result().refused;
    }
    EXPECT_EQ(system.joins, 1) << "the level above was not answered by a join at the stream's";

    OfflineAudioSystem       offline(2, 2);
    RealtimeThreadMembership membership;
    EXPECT_NE(offline.JoinAudioThreadAt(RealtimeThreadLevel::kAboveStreamThread, membership)
                  .refused.find("no stream is open"),
              std::string::npos);
}

// ---- A paced thread with no device (JoinPacedAudioThread) -----------------------------------------------------------

TEST(PacedAudioThread, IsRefusedWithAReasonForAStreamWithNoRateOrBlock)
{
    for (const PacedStream stream : {PacedStream{0, 512}, PacedStream{48000, 0}, PacedStream{-1, -1}})
    {
        const RealtimeThreadScope scope(stream);
        EXPECT_FALSE(scope.Result().is_joined);
        EXPECT_NE(scope.Result().refused.find("must be positive"), std::string::npos) << scope.Result().refused;
    }
}

TEST(RealtimeThreads, AreRefusedWithAReasonWhenNoStreamIsOpen)
{
    const OfflineAudioSystem   system(2, 2);
    RealtimeThreadMembership   membership;
    const RealtimeThreadResult result = system.JoinAudioThread(membership);
    EXPECT_FALSE(result.is_joined);
    EXPECT_FALSE(membership.IsJoined());
    EXPECT_NE(result.refused.find("no stream is open"), std::string::npos) << result.refused;
    EXPECT_EQ(result.Describe(), result.refused);
}

TEST(RealtimeThreads, AreRefusedByAnApiThatGivesNothingAnOpenStreamToo)
{
    OfflineAudioSystem system(2, 2);
    SilentCallback     callback;
    StreamRequest      request;
    request.output_device = "Offline";
    request.output_count  = 2;
    ASSERT_TRUE(system.Open(request, callback)) << system.LastError();
    const RealtimeThreadScope scope(system);
    EXPECT_FALSE(scope.Result().is_joined);
    EXPECT_NE(scope.Result().refused.find("no realtime standing"), std::string::npos) << scope.Result().refused;
}

TEST(RealtimeThreadScope, JoinsOnConstructionAndLeavesOnceOnLeaveOrDestruction)
{
    GrantingSystem system;
    {
        RealtimeThreadScope scope(system);
        EXPECT_TRUE(scope.Result().is_joined);
        EXPECT_EQ(scope.Result().Describe(), "a granted standing");
        EXPECT_EQ(system.joins, 1);
        EXPECT_EQ(system.leaves, 0);
        scope.Leave();
        EXPECT_EQ(system.leaves, 1);
        scope.Leave(); // twice is harmless
        EXPECT_EQ(system.leaves, 1);
        EXPECT_TRUE(scope.Result().is_joined) << "the result stays as the join left it";
    }
    EXPECT_EQ(system.leaves, 1);
    {
        const RealtimeThreadScope scope(system);
    }
    EXPECT_EQ(system.joins, 2);
    EXPECT_EQ(system.leaves, 2) << "the destructor gives the standing back";
}

TEST(RealtimeThreadResult, DescribesWhatWasAchievedAndWhatWasRefused)
{
    RealtimeThreadResult result;
    EXPECT_EQ(result.Describe(), "no realtime standing given");
    result.is_joined = true;
    result.achieved  = "priority 70";
    EXPECT_EQ(result.Describe(), "priority 70");
    result.refused = "workgroup refused";
    EXPECT_EQ(result.Describe(), "priority 70 (workgroup refused)");
}

#if defined(__linux__)
namespace
{
/** What the calling thread's scheduling is now. */
void CurrentSchedule(int &policy, int &priority)
{
    sched_param param{};
    pthread_getschedparam(pthread_self(), &policy, &param);
    priority = param.sched_priority;
}
} // namespace

TEST(LinuxRealtimeScheduling, GivesTheAlsaPriorityOrRefusesWithTheSystemsReasonAndLeavesTheThreadAsItWas)
{
    std::thread([] {
        int policy_before   = 0;
        int priority_before = 0;
        CurrentSchedule(policy_before, priority_before);
        rlimit limit{};
        getrlimit(RLIMIT_RTPRIO, &limit);
        {
            RealtimeThreadMembership   membership;
            const RealtimeThreadResult result = reckless::audio::linux_realtime::JoinRoundRobin(membership);
            std::printf("round-robin join with RLIMIT_RTPRIO %llu: %s\n",
                        static_cast<unsigned long long>(limit.rlim_cur), result.Describe().c_str());
            if (result.is_joined)
            {
                int policy   = 0;
                int priority = 0;
                CurrentSchedule(policy, priority);
                EXPECT_EQ(policy, SCHED_RR);
                EXPECT_EQ(priority, reckless::audio::linux_realtime::StreamThreadPriority());
                EXPECT_TRUE(membership.IsJoined());
            }
            else
            {
                EXPECT_NE(result.refused.find("realtime priority refused: "), std::string::npos) << result.refused;
                EXPECT_FALSE(membership.IsJoined());
            }
        }
        int policy_after   = 0;
        int priority_after = 0;
        CurrentSchedule(policy_after, priority_after);
        EXPECT_EQ(policy_after, policy_before);
        EXPECT_EQ(priority_after, priority_before);
    }).join();
}

namespace
{
/** What one thread was given by a join, read back from the kernel while it was joined and after it left. */
struct Granted
{
    RealtimeThreadResult result;            ///< what the join said
    int                  policy{0};         ///< the thread's policy while joined
    int                  priority{0};       ///< its priority while joined
    int                  policy_after{0};   ///< its policy once it had left
    int                  priority_after{0}; ///< its priority once it had left
};

/** `join` made on a new thread, which then leaves.
    @param join  makes the join into the membership it is handed
    @return      what the thread was given */
template <typename Join> Granted JoinOnAThreadOfItsOwn(Join join)
{
    Granted granted;
    std::thread([&] {
        {
            RealtimeThreadMembership membership;
            granted.result = join(membership);
            CurrentSchedule(granted.policy, granted.priority);
        }
        CurrentSchedule(granted.policy_after, granted.priority_after);
    }).join();
    return granted;
}
} // namespace

TEST(LinuxRealtimeScheduling, TheLevelAboveIsOnePriorityAboveTheStreamThreadsAndBelowTheSystemsTop)
{
    using reckless::audio::linux_realtime::PriorityFor;
    // The numbers, wherever the limit is: the ALSA stream thread and its workers at 70, the level above at 71 - one
    // step, so nothing between 72 and the system's 99 (a sound server's thread, the kernel's) is passed.
    EXPECT_EQ(PriorityFor(RealtimeThreadLevel::kStreamThread), 70);
    EXPECT_EQ(PriorityFor(RealtimeThreadLevel::kAboveStreamThread), 71);
    EXPECT_LT(PriorityFor(RealtimeThreadLevel::kAboveStreamThread), sched_get_priority_max(SCHED_RR));
    std::printf("SCHED_RR: the stream thread's level %d, the level above %d, the system's highest %d\n",
                PriorityFor(RealtimeThreadLevel::kStreamThread), PriorityFor(RealtimeThreadLevel::kAboveStreamThread),
                sched_get_priority_max(SCHED_RR));
}

TEST(LinuxRealtimeScheduling, APacedThreadIsGivenEachLevelInOrderOrRefusedWithTheSystemsReason)
{
    const PacedStream stream{48000, 256};
    const Granted     at_stream = JoinOnAThreadOfItsOwn([&](RealtimeThreadMembership &membership) {
        return reckless::audio::JoinPacedAudioThread(stream, RealtimeThreadLevel::kStreamThread, membership);
    });
    const Granted     above     = JoinOnAThreadOfItsOwn([&](RealtimeThreadMembership &membership) {
        return reckless::audio::JoinPacedAudioThread(stream, RealtimeThreadLevel::kAboveStreamThread, membership);
    });
    rlimit            limit{};
    getrlimit(RLIMIT_RTPRIO, &limit);
    std::printf("RLIMIT_RTPRIO %llu: the stream's level: %s; the level above: %s\n",
                static_cast<unsigned long long>(limit.rlim_cur), at_stream.result.Describe().c_str(),
                above.result.Describe().c_str());
    for (const Granted *granted : {&at_stream, &above})
    {
        if (granted->result.is_joined)
        {
            EXPECT_EQ(granted->policy, SCHED_RR);
        }
        else
        {
            EXPECT_NE(granted->result.refused.find("realtime priority refused: "), std::string::npos)
                << granted->result.refused;
        }
        EXPECT_EQ(granted->policy_after, SCHED_OTHER) << "the thread is given back as it was";
        EXPECT_EQ(granted->priority_after, 0);
    }
    if (at_stream.result.is_joined)
    {
        EXPECT_EQ(at_stream.priority, reckless::audio::linux_realtime::StreamThreadPriority());
        // A paced thread is given what a worker joining an ALSA stream is, in the same words.
        const Granted worker = JoinOnAThreadOfItsOwn([](RealtimeThreadMembership &membership) {
            return reckless::audio::linux_realtime::JoinRoundRobin(membership);
        });
        EXPECT_EQ(worker.result.Describe(), at_stream.result.Describe());
        EXPECT_EQ(worker.priority, at_stream.priority);
    }
    if (above.result.is_joined)
    {
        ASSERT_TRUE(at_stream.result.is_joined) << "a limit that allows the level above allows the stream's";
        EXPECT_GT(above.priority, at_stream.priority) << "the level above runs ahead of the stream thread's";
        EXPECT_EQ(above.priority, at_stream.priority + reckless::audio::linux_realtime::kAboveStreamThreadStep);
        EXPECT_NE(above.result.achieved.find("above the stream thread's 70"), std::string::npos)
            << above.result.achieved;
    }
}

TEST(LinuxRealtimeScheduling, ALimitAtTheStreamThreadsPriorityGivesItsLevelAndRefusesTheOneAboveSayingWhy)
{
    rlimit original{};
    ASSERT_EQ(getrlimit(RLIMIT_RTPRIO, &original), 0);
    const auto stream_priority = static_cast<rlim_t>(reckless::audio::linux_realtime::StreamThreadPriority());
    if (original.rlim_max != RLIM_INFINITY && original.rlim_max < stream_priority)
    {
        GTEST_SKIP() << "the hard realtime limit is " << original.rlim_max << ", below the stream thread's priority";
    }
    rlimit at_stream   = original;
    at_stream.rlim_cur = stream_priority;
    ASSERT_EQ(setrlimit(RLIMIT_RTPRIO, &at_stream), 0);
    const PacedStream stream{48000, 256};
    const Granted     level = JoinOnAThreadOfItsOwn([&](RealtimeThreadMembership &membership) {
        return reckless::audio::JoinPacedAudioThread(stream, RealtimeThreadLevel::kStreamThread, membership);
    });
    const Granted     above = JoinOnAThreadOfItsOwn([&](RealtimeThreadMembership &membership) {
        return reckless::audio::JoinPacedAudioThread(stream, RealtimeThreadLevel::kAboveStreamThread, membership);
    });
    setrlimit(RLIMIT_RTPRIO, &original);
    if (above.result.is_joined)
    {
        GTEST_SKIP() << "this process may set a realtime priority whatever the limit (root, or CAP_SYS_NICE)";
    }
    EXPECT_TRUE(level.result.is_joined) << level.result.Describe();
    EXPECT_EQ(level.priority, static_cast<int>(stream_priority));
    EXPECT_NE(above.result.refused.find("RLIMIT_RTPRIO"), std::string::npos) << above.result.refused;
    EXPECT_NE(above.result.refused.find("below 71"), std::string::npos) << above.result.refused;
    std::printf("the refusal a person sees: %s\n", above.result.refused.c_str());
}

TEST(LinuxRealtimeScheduling, RefusesWithTheLimitNamedWhereNoRealtimePriorityIsAllowed)
{
    rlimit original{};
    ASSERT_EQ(getrlimit(RLIMIT_RTPRIO, &original), 0);
    rlimit none   = original;
    none.rlim_cur = 0;
    ASSERT_EQ(setrlimit(RLIMIT_RTPRIO, &none), 0);
    bool        was_granted = false;
    std::string refusal;
    std::thread([&] {
        RealtimeThreadMembership   membership;
        const RealtimeThreadResult result = reckless::audio::linux_realtime::JoinRoundRobin(membership);
        was_granted                       = result.is_joined;
        refusal                           = result.refused;
    }).join();
    setrlimit(RLIMIT_RTPRIO, &original);
    if (was_granted)
    {
        GTEST_SKIP() << "this process may set a realtime priority whatever the limit (root, or CAP_SYS_NICE)";
    }
    EXPECT_NE(refusal.find("realtime priority refused: "), std::string::npos) << refusal;
    EXPECT_NE(refusal.find("RLIMIT_RTPRIO"), std::string::npos) << refusal;
    std::printf("the refusal a person sees: %s\n", refusal.c_str());
}
#endif

#if defined(__APPLE__)
TEST(MacRealtimeScheduling, APacedThreadIsGivenATimeConstraintPolicyAndTheLevelAboveIsRefusedSayingWhy)
{
    std::thread([] {
        {
            const RealtimeThreadScope scope(PacedStream{48000, 256});
            std::printf("paced time-constraint join: %s\n", scope.Result().Describe().c_str());
            EXPECT_TRUE(scope.Result().is_joined) << scope.Result().Describe();
            EXPECT_EQ(scope.Result().achieved, "a time-constraint policy of one block");
        }
        const RealtimeThreadScope above(PacedStream{48000, 256}, RealtimeThreadLevel::kAboveStreamThread);
        EXPECT_FALSE(above.Result().is_joined);
        EXPECT_NE(above.Result().refused.find("deadlines"), std::string::npos) << above.Result().refused;
    }).join();
}
#endif

#if defined(_WIN32)
TEST(WindowsRealtimeScheduling, APacedThreadJoinsTheProAudioClassAtEachLevelAndLeaves)
{
    RealtimeThreadResult results[2];
    int                  index = 0;
    for (const RealtimeThreadLevel level :
         {RealtimeThreadLevel::kStreamThread, RealtimeThreadLevel::kAboveStreamThread})
    {
        RealtimeThreadResult &result = results[index++];
        std::thread([level, &result] {
            const int priority_before = GetThreadPriority(GetCurrentThread());
            {
                const RealtimeThreadScope scope(PacedStream{48000, 256}, level);
                result = scope.Result();
            }
            EXPECT_EQ(GetThreadPriority(GetCurrentThread()), priority_before);
        }).join();
    }
    std::printf("paced join: the stream's level: %s; the level above: %s\n", results[0].Describe().c_str(),
                results[1].Describe().c_str());
    EXPECT_TRUE(results[0].is_joined) << results[0].Describe();
    if (results[0].achieved == "MMCSS Pro Audio class")
    {
        // The scheduler took the thread, so it has a priority above the class's normal to give.
        EXPECT_TRUE(results[1].is_joined) << results[1].Describe();
        EXPECT_NE(results[1].achieved.find("high priority"), std::string::npos) << results[1].achieved;
    }
    else
    {
        // The scheduler refused, and the stream's level fell back to time-critical, which nothing is above.
        EXPECT_FALSE(results[1].is_joined);
        EXPECT_NE(results[1].refused.find("MMCSS"), std::string::npos) << results[1].refused;
    }
}

TEST(WindowsRealtimeScheduling, JoinsTheProAudioClassOrFallsBackToThePriorityAndLeaves)
{
    std::thread([] {
        const int                  priority_before = GetThreadPriority(GetCurrentThread());
        RealtimeThreadMembership   membership;
        const RealtimeThreadResult result = reckless::audio::windows_realtime::JoinProAudio(membership);
        std::printf("MMCSS join: %s\n", result.Describe().c_str());
        EXPECT_TRUE(result.is_joined) << result.Describe();
        EXPECT_TRUE(membership.IsJoined());
        membership.Leave();
        EXPECT_EQ(GetThreadPriority(GetCurrentThread()), priority_before);
    }).join();
}
#endif
