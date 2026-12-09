#pragma once

#include <functional>
#include <optional>
#include <string>
#include <utility>

namespace reckless::audio
{
/**
    What the system allows the app to record, as macOS answers it (AVCaptureDevice's authorization for audio). Every
    audio input on macOS, an interface's as much as the built-in microphone, is behind it: refused, CoreAudio would open
    the inputs anyway and every sample would be silence. So the CoreAudio back end reads it where a stream with inputs
    is opened (mac/CoreAudioDevice.cpp) and, where it is not granted, opens the stream's outputs alone and says why in
    StreamFormat::input_access; undecided, it asks without waiting, and AudioCallback::InputAccessAnswered tells the
    answer (toolkit #184). A refusal that is lifted in System Settings while the app runs does not reach it: macOS keeps
    the answer in the running process, so choosing the device again stays refused and only a restart opens the inputs.
    Elsewhere it is always granted.

    This header is platform-neutral, so the audio suite holds its words on every platform
    (tests/test_microphone_access.cpp); the system's answers are mac/MicrophoneAccess.mm's.
*/
enum class MicrophoneAccess
{
    kGranted,    ///< the app may record
    kRefused,    ///< the person refused it (System Settings, Privacy & Security, Microphone)
    kRestricted, ///< not the person's to give: a device-management profile or Screen Time restricts it
    kUndecided,  ///< never answered: the system is asking, or will be asked
};

/** Why a stream opened without its inputs, in the words of the other refusals: empty where the app may record.
    @param access  what the system allows
    @return        a sentence that says so and, where the person can change it, how; empty for kGranted */
inline std::optional<std::string> MicrophoneRefusal(MicrophoneAccess access)
{
    switch (access)
    {
    case MicrophoneAccess::kGranted:
        return std::nullopt;
    case MicrophoneAccess::kRefused:
        return std::string("macOS refused this app the microphone, so the audio inputs are not open (playback is): "
                           "allow it in System Settings, Privacy & Security, Microphone, then quit and reopen "
                           "this app");
    case MicrophoneAccess::kRestricted:
        return std::string("macOS does not let this app use the microphone, and this Mac's user cannot change that (a "
                           "device-management profile or Screen Time restricts it), so the audio inputs are not open "
                           "(playback is)");
    case MicrophoneAccess::kUndecided:
        return std::string("macOS is asking whether this app may use the microphone: the audio inputs open once it is "
                           "allowed (playback runs meanwhile)");
    }
    return std::nullopt;
}

/** What a test answers in place of the system: the permission now, and what asking does with the answer. */
struct MicrophoneAccessStandIn
{
    MicrophoneAccess current{MicrophoneAccess::kGranted}; ///< what CurrentMicrophoneAccess returns
    /** Called by AskForMicrophoneAccess with its `answered`, which the test may call at once, later on any thread, or
        never; empty, asking answers nothing. */
    std::function<void(std::function<void(MicrophoneAccess)> answered)> ask;
};

/** The stand-in in force, if any: one per program (an inline function's static is one object in every unit). Set and
    cleared on the message thread with no stream open, by ScopedMicrophoneAccessStandIn.
    @return  the slot, empty where the system answers */
inline std::optional<MicrophoneAccessStandIn> &MicrophoneAccessStandInSlot()
{
    static std::optional<MicrophoneAccessStandIn> slot;
    return slot;
}

/** A stand-in for the system's answers for this object's life: a test's, so a stream with inputs can be opened as if
    refused or undecided without asking the person at the machine. */
class ScopedMicrophoneAccessStandIn
{
  public:
    /** @param stand_in  what to answer until this is destroyed */
    explicit ScopedMicrophoneAccessStandIn(MicrophoneAccessStandIn stand_in)
    {
        MicrophoneAccessStandInSlot() = std::move(stand_in);
    }

    /** The system answers again. */
    ~ScopedMicrophoneAccessStandIn()
    {
        MicrophoneAccessStandInSlot().reset();
    }

    ScopedMicrophoneAccessStandIn(const ScopedMicrophoneAccessStandIn &)            = delete;
    ScopedMicrophoneAccessStandIn &operator=(const ScopedMicrophoneAccessStandIn &) = delete;
};

/** macOS's answer now (mac/MicrophoneAccess.mm, built on macOS alone; call CurrentMicrophoneAccess instead). Any
    thread.
    @return  what the system allows */
MicrophoneAccess SystemMicrophoneAccess();

/** Asks macOS, which shows its question, and returns at once (mac/MicrophoneAccess.mm, built on macOS alone; call
    AskForMicrophoneAccess instead).
    @param answered  called once with the answer, on a queue of the system's */
void AskSystemForMicrophoneAccess(std::function<void(MicrophoneAccess)> answered);

/** The app's permission to record now: the stand-in's where one is in force, else the system's; kGranted where the
    platform has no such permission. Any thread.
    @return  what the system allows */
inline MicrophoneAccess CurrentMicrophoneAccess()
{
    if (const std::optional<MicrophoneAccessStandIn> &stand_in = MicrophoneAccessStandInSlot())
    {
        return stand_in->current;
    }
#if defined(__APPLE__)
    return SystemMicrophoneAccess();
#else
    return MicrophoneAccess::kGranted;
#endif
}

/** Asks for the permission to record, without waiting: the system shows its question, and `answered` is called once
    with the answer, on a thread of the system's. The stand-in's ask where one is in force; kGranted at once where the
    platform has no such permission.
    @param answered  told the answer */
inline void AskForMicrophoneAccess(std::function<void(MicrophoneAccess)> answered)
{
    if (const std::optional<MicrophoneAccessStandIn> &stand_in = MicrophoneAccessStandInSlot())
    {
        if (stand_in->ask)
        {
            stand_in->ask(std::move(answered));
        }
        return;
    }
#if defined(__APPLE__)
    AskSystemForMicrophoneAccess(std::move(answered));
#else
    answered(MicrophoneAccess::kGranted);
#endif
}
} // namespace reckless::audio
