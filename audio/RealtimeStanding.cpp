// The standing a real stream's callback thread has on this platform, for a thread an app paces with no device behind it
// (RealtimeThread.h, JoinPacedAudioThread): the same calls a back end makes for a consumer's thread joining a real
// stream, from the same headers, so a simulated device's thread and a real one's are given the same, and refused in the
// same words.
#include "RealtimeThread.h"

#include <string>

#if defined(__APPLE__)
#include "mac/TimeConstraintThread.h"
#elif defined(_WIN32)
#include "win/MmcssThread.h"
#elif defined(__linux__)
#include "linux/RealtimeScheduling.h"
#endif

namespace reckless::audio
{
RealtimeThreadResult JoinPacedAudioThread(const PacedStream &stream, RealtimeThreadLevel level,
                                          RealtimeThreadMembership &membership)
{
    RealtimeThreadResult result;
    if (stream.sample_rate <= 0 || stream.block_size <= 0)
    {
        result.refused = "no realtime standing given: the paced stream's rate and block must be positive, and are " +
                         std::to_string(stream.sample_rate) + " Hz and " + std::to_string(stream.block_size) +
                         " frames";
        return result;
    }
#if defined(__APPLE__)
    // The time-constraint policy a CoreAudio worker is given before it joins the device's workgroup; there is no
    // device, so no workgroup, and the result says so.
    if (level == RealtimeThreadLevel::kAboveStreamThread)
    {
        result.refused = mac_realtime::kNoLevelAboveTheCallback;
        return result;
    }
    mac_realtime::TimeConstraintBefore before;
    std::string                        why;
    if (!mac_realtime::SetTimeConstraintOfOneBlock(stream.sample_rate, stream.block_size, before, why))
    {
        result.refused = why;
        return result;
    }
    membership.SetUndo([before] { mac_realtime::RestoreTimeConstraint(before); });
    result.is_joined = true;
    result.achieved  = "a time-constraint policy of one block";
    result.refused   = "no audio workgroup: a paced stream has no device to have one";
    return result;
#elif defined(_WIN32)
    return windows_realtime::JoinProAudio(membership, level);
#elif defined(__linux__)
    return linux_realtime::JoinRoundRobin(membership, level);
#else
    static_cast<void>(level);
    static_cast<void>(membership);
    result.refused = "this platform gives an app's own threads no realtime standing";
    return result;
#endif
}
} // namespace reckless::audio
