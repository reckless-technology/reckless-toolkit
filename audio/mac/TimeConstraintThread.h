#pragma once

// macOS's time-constraint scheduling policy for a thread, held in one place: a consumer's thread joining a CoreAudio
// stream's standing takes it before the device's audio workgroup (CoreAudioDevice.cpp, JoinCallbackStanding), and a
// thread an app paces with no device behind it takes it alone (RealtimeStanding.cpp, JoinPacedAudioThread). The policy
// is one block's: a period of the block, a computation of half of it, within all of it, preemptible - Apple's
// "Understanding Audio Workgroups" for parallel realtime threads, and what a realtime thread on an Apple-silicon
// machine needs to be scheduled beside the performance cores at all.
//
// Nothing here is realtime-safe, and nothing needs to be: each call is made once per thread, at its start or end.
#include <cstdint>
#include <string>

#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#include <pthread.h>

namespace reckless::audio::mac_realtime
{
/** What a thread's time-constraint policy was before it was set, to put back. */
struct TimeConstraintBefore
{
    bool                                 had_policy{false}; ///< true when the thread had a time-constraint policy
    thread_time_constraint_policy_data_t policy{};          ///< that policy, when it had one
};

/** The calling thread given a time-constraint policy of one block of `block_size` frames at `sample_rate`.
    @param sample_rate  the stream's rate, in hertz
    @param block_size   the frames a block carries
    @param[out] before  what the thread had, for RestoreTimeConstraint; set whether or not the call succeeds
    @param[out] why     what refused it, when it was refused: "time-constraint policy refused (kern_return 5)", or that
                        the block is not known; unchanged on success
    @return             true when the thread now has the policy */
inline bool SetTimeConstraintOfOneBlock(int sample_rate, int block_size, TimeConstraintBefore &before, std::string &why)
{
    const thread_act_t thread = pthread_mach_thread_np(pthread_self());

    // The thread's policy as it is, to put back: a thread with no time-constraint policy reports the default.
    mach_msg_type_number_t count      = THREAD_TIME_CONSTRAINT_POLICY_COUNT;
    boolean_t              is_default = FALSE;
    before.had_policy =
        thread_policy_get(thread, THREAD_TIME_CONSTRAINT_POLICY, reinterpret_cast<thread_policy_t>(&before.policy),
                          &count, &is_default) == KERN_SUCCESS &&
        is_default == FALSE;

    mach_timebase_info_data_t base{};
    if (sample_rate <= 0 || block_size <= 0 || mach_timebase_info(&base) != KERN_SUCCESS || base.numer == 0)
    {
        why = "time-constraint policy not set: the stream's block is not known";
        return false;
    }
    // The block's duration in the clock's own units; the thread asks for up to half of it, within all of it.
    const double nanoseconds = 1.0e9 * static_cast<double>(block_size) / static_cast<double>(sample_rate);
    const auto   period =
        static_cast<std::uint32_t>(nanoseconds * static_cast<double>(base.denom) / static_cast<double>(base.numer));
    thread_time_constraint_policy_data_t policy{};
    policy.period      = period;
    policy.computation = period / 2;
    policy.constraint  = period;
    policy.preemptible = TRUE;
    const kern_return_t status =
        thread_policy_set(thread, THREAD_TIME_CONSTRAINT_POLICY, reinterpret_cast<thread_policy_t>(&policy),
                          THREAD_TIME_CONSTRAINT_POLICY_COUNT);
    if (status != KERN_SUCCESS)
    {
        why = "time-constraint policy refused (kern_return " + std::to_string(status) + ")";
        return false;
    }
    return true;
}

/** The calling thread's policy put back as SetTimeConstraintOfOneBlock found it: its own time-constraint policy, or the
    standard policy where it had none.
    @param before  what the thread had */
inline void RestoreTimeConstraint(const TimeConstraintBefore &before)
{
    const thread_act_t self = pthread_mach_thread_np(pthread_self());
    if (before.had_policy)
    {
        thread_time_constraint_policy_data_t restored = before.policy;
        thread_policy_set(self, THREAD_TIME_CONSTRAINT_POLICY, reinterpret_cast<thread_policy_t>(&restored),
                          THREAD_TIME_CONSTRAINT_POLICY_COUNT);
    }
    else
    {
        thread_standard_policy_data_t standard{};
        thread_policy_set(self, THREAD_STANDARD_POLICY, reinterpret_cast<thread_policy_t>(&standard),
                          THREAD_STANDARD_POLICY_COUNT);
    }
}

/// Why a level above the callback thread's is refused on macOS (RealtimeThreadLevel).
inline constexpr const char *kNoLevelAboveTheCallback =
    "no realtime level above the callback thread's on macOS: its time-constraint threads are scheduled by their "
    "deadlines, and the toolkit asks for no priority among them";
} // namespace reckless::audio::mac_realtime
