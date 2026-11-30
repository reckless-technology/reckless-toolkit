#pragma once

// The multimedia class scheduler's Pro Audio class for a thread, as the WASAPI stream thread takes it
// (WasapiDevice.cpp, Run), held for a consumer's own thread that joins the stream's standing
// (AudioSystem::JoinAudioThread, on WASAPI and ASIO). Where the scheduler refuses, the thread priority the stream
// thread falls back to: time-critical.
//
// Nothing here is realtime-safe, and nothing needs to be: each call is made once per thread, at its start or end. The
// caller links avrt.
#include <string>
#include <system_error>

#include <windows.h>

#include <avrt.h>

#include "RealtimeThread.h"

namespace reckless::audio::windows_realtime
{
/** The calling thread put in MMCSS's Pro Audio class (`AvSetMmThreadCharacteristicsW`); where that is refused,
    at THREAD_PRIORITY_TIME_CRITICAL, as the WASAPI stream thread falls back to. At the level above the stream's, the
    class's high priority within the task (`AvSetMmThreadPriority`, AVRT_PRIORITY_HIGH) over the normal one the stream
    thread and its workers run at; with no time-critical fallback, since nothing outside the realtime priority class is
    above time-critical. Undone on the same thread: the task reverted, or the earlier priority put back.
    @param membership  receives the undo
    @param level       the level asked for; the stream thread's own by default
    @return            what was achieved or refused */
inline reckless::audio::RealtimeThreadResult JoinProAudio(
    reckless::audio::RealtimeThreadMembership &membership,
    reckless::audio::RealtimeThreadLevel       level = reckless::audio::RealtimeThreadLevel::kStreamThread)
{
    reckless::audio::RealtimeThreadResult result;
    const bool                            is_above  = level == reckless::audio::RealtimeThreadLevel::kAboveStreamThread;
    DWORD                                 task      = 0;
    HANDLE                                scheduler = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
    if (scheduler != nullptr)
    {
        if (is_above && AvSetMmThreadPriority(scheduler, AVRT_PRIORITY_HIGH) == FALSE)
        {
            const DWORD why = GetLastError();
            AvRevertMmThreadCharacteristics(scheduler);
            result.refused = "MMCSS refused the Pro Audio class's high priority: " +
                             std::system_category().message(static_cast<int>(why));
            return result;
        }
        membership.SetUndo([scheduler] { AvRevertMmThreadCharacteristics(scheduler); });
        result.is_joined = true;
        result.achieved  = is_above ? "MMCSS Pro Audio class at high priority, above the stream thread's normal"
                                    : "MMCSS Pro Audio class";
        return result;
    }
    const DWORD       why   = GetLastError();
    const std::string mmcss = "MMCSS Pro Audio refused: " + std::system_category().message(static_cast<int>(why));
    if (is_above)
    {
        result.refused = mmcss + "; and no thread priority is above the time-critical one the stream thread then has";
        return result;
    }
    const HANDLE thread = GetCurrentThread();
    const int    before = GetThreadPriority(thread);
    if (before != THREAD_PRIORITY_ERROR_RETURN && SetThreadPriority(thread, THREAD_PRIORITY_TIME_CRITICAL) != 0)
    {
        membership.SetUndo([before] { SetThreadPriority(GetCurrentThread(), before); });
        result.is_joined = true;
        result.achieved  = "thread priority time-critical";
        result.refused   = mmcss;
        return result;
    }
    result.refused =
        mmcss + "; thread priority refused: " + std::system_category().message(static_cast<int>(GetLastError()));
    return result;
}
} // namespace reckless::audio::windows_realtime
