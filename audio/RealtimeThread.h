#pragma once

#include <functional>
#include <string>
#include <utility>

namespace reckless::audio
{
/**
    The two realtime levels a thread of a consumer's own can ask for (AudioSystem::JoinAudioThreadAt,
    RealtimeThreadScope, JoinPacedAudioThread).

    - kStreamThread: the standing the stream's callback thread has - what a worker that renders beside the callback,
      inside its deadline, asks for.
    - kAboveStreamThread: one step above that, for a thread that must not wait on the callback thread, on the workers
      at the stream's level, or on any other thread of the stream's standing - a thread that runs those workers, say.
      Linux: round-robin at one priority above the stream thread's (kStreamThreadPriority + 1, so 71 against 70 on
      ALSA; the JACK client's priority + 1 on JACK, where the server allows it), still below a sound server's own
      thread. Windows: the multimedia scheduler's Pro Audio class at its high priority, above the class's normal one
      that the stream thread and its workers run at. macOS: refused, with the reason - the time-constraint threads
      the HAL's callback runs among are scheduled by their deadlines, and the toolkit asks for no priority among them.

    A thread asks for the higher level only with good reason: whatever it runs, it runs ahead of the stream's own
    callback, so it must be at least as short and as free of waits as the callback is.
*/
enum class RealtimeThreadLevel
{
    kStreamThread,     ///< the stream's callback thread's own standing
    kAboveStreamThread ///< one step above the stream's callback thread, where the platform has a step to give
};

/**
    The stream a thread of an app's own paces in real time with no device behind it - a simulated or offline device
    run against the clock, for a measurement or a test: its rate and its block, which is all a platform's realtime
    standing is set from (macOS's time-constraint policy takes its period from the block). JoinPacedAudioThread gives
    such a thread the standing a real stream's callback thread has.
*/
struct PacedStream
{
    int sample_rate{48000}; ///< the rate the thread is paced at, in hertz
    int block_size{512};    ///< the frames each of its blocks carries
};

/**
    What an audio thread of a consumer's own was given when it asked to join the stream's callback thread's standing
    (AudioSystem::JoinAudioThread, RealtimeThreadScope): what took and what did not, in words a person reads in an app's
    audio settings. Never an abort and never silent: a platform that refuses - Linux with no `rtprio` limit, the
    commonest case - says why here, and the thread goes on running as it was.

    Not realtime-safe, and not meant to be: a thread asks once at its start and gives it back once at its end, so
    these strings may allocate.
*/
struct RealtimeThreadResult
{
    bool        is_joined{false}; ///< true when the thread has some realtime standing it did not have: see `achieved`
    std::string achieved;         ///< what the thread was given, e.g. "round-robin priority 70"; empty when nothing
    std::string refused;          ///< what was asked and not given, and why; empty when nothing was refused

    /** The result as one line for a settings card.
        @return  `achieved`, then `refused` where there is any, e.g. "realtime priority refused: ..." */
    std::string Describe() const
    {
        if (is_joined && refused.empty())
        {
            return achieved;
        }
        if (is_joined)
        {
            return achieved + " (" + refused + ")";
        }
        return refused.empty() ? std::string("no realtime standing given") : refused;
    }
};

/**
    What a joined thread keeps to give its standing back: set by the back end that joined it, run by `Leave()` on the
    thread that joined. Move-only, and thread-bound: the platforms' calls it undoes (a scheduling policy, an MMCSS
    task, a workgroup) belong to the calling thread. RealtimeThreadScope holds one.
*/
class RealtimeThreadMembership
{
  public:
    RealtimeThreadMembership() = default;

    RealtimeThreadMembership(const RealtimeThreadMembership &)            = delete;
    RealtimeThreadMembership &operator=(const RealtimeThreadMembership &) = delete;

    /** What it holds, taken from `other`, which is then empty.
        @param other  the membership to take */
    RealtimeThreadMembership(RealtimeThreadMembership &&other) noexcept : undo_(std::exchange(other.undo_, nullptr))
    {
    }

    /** What it holds given back, then `other`'s taken.
        @param other  the membership to take
        @return       this */
    RealtimeThreadMembership &operator=(RealtimeThreadMembership &&other) noexcept
    {
        if (this != &other)
        {
            Leave();
            undo_ = std::exchange(other.undo_, nullptr);
        }
        return *this;
    }

    /** Left, if it was joined. */
    ~RealtimeThreadMembership()
    {
        Leave();
    }

    /** What a back end that joined a thread hands over to be undone; replaces nothing it still holds.
        @param undo  gives the standing back, called once, on the thread that joined */
    void SetUndo(std::function<void()> undo)
    {
        Leave();
        undo_ = std::move(undo);
    }

    /** The standing given back, on the calling thread, which must be the one that joined; nothing when it holds none,
        so it may be called twice. */
    void Leave() noexcept
    {
        if (undo_)
        {
            const std::function<void()> undo = std::exchange(undo_, nullptr);
            undo();
        }
    }

    /** @return  true while it holds a standing to give back */
    bool IsJoined() const
    {
        return static_cast<bool>(undo_);
    }

  private:
    std::function<void()> undo_; ///< gives the standing back; empty when none is held
};

/**
    The calling thread - one of an app's own that paces a simulated or offline device in real time - given the standing
    this platform gives a real stream's callback thread, at `level`, with no device or stream behind it: Linux's
    round-robin scheduling at the ALSA stream thread's priority (or one above it), Windows' multimedia scheduler's Pro
    Audio class (or its high priority), macOS's time-constraint policy of one block of `stream` (the level above is
    refused there; RealtimeThreadLevel says why). What it is not given is a device's audio workgroup on macOS, which
    only a device has. The same refusals, in the same words, as a thread joining a real stream gets, so a simulated
    device behaves as a real one does: Linux with no `rtprio` limit, the commonest. Defined in the
    `reckless_audio_realtime` library.

    Called by the thread itself, once at its start, and undone by `membership` at its end, on the same thread -
    RealtimeThreadScope's PacedStream constructor does both. Not realtime-safe, on purpose: it may allocate and ask the
    kernel.
    @param stream      the rate and block the thread is paced at; both must be positive
    @param level       the level asked for
    @param membership  receives what undoes it, when anything was given
    @return            what was achieved and what was refused, and why */
RealtimeThreadResult JoinPacedAudioThread(const PacedStream &stream, RealtimeThreadLevel level,
                                          RealtimeThreadMembership &membership);
} // namespace reckless::audio
