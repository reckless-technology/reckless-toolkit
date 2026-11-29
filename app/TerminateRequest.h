#pragma once

#include <functional>
#include <memory>
#include <utility>

namespace reckless::app
{
/** The answers to a system's request to end the program (macOS's `applicationShouldTerminate:`, whose
    NSApplicationTerminateReply they stand for), given by TerminateRequest::ShouldTerminate. */
enum class TerminateAnswer
{
    kNow,    ///< NSTerminateNow: the app's ending has run, and the process ends as the answer is given
    kLater,  ///< NSTerminateLater: the app is asking the person; the answer comes through the request's reply
    kCancel, ///< NSTerminateCancel: the app declined, and the program goes on
};

/** A system's request to end the program, answered where the system waits for the answer inside its own loop - macOS's
    `terminate:` (the app menu's Quit, the Dock, a logout, a restart), which runs a nested loop of its own until it is
    answered and then ends the process **without the app's loop ever returning**. So nothing the app must do at its
    end may wait for that loop to return: the app's ending (SetEndHandler: RunApp's `on_end`) runs from here, before
    the yes - inside the request when the app's quit handler agreed at once, and, when the app held the request to ask
    the person, as soon as the person's answer to go on has returned, in the system's nested loop.

    The macOS platform keeps one and maps its delegate's calls onto it; it has no platform code, so a suite's platform
    answers exactly as the Mac's does (tests/FakeAppPlatform.h). Main thread only. Made with `std::make_shared`, since a
    deferred ending holds it weakly. */
class TerminateRequest : public std::enable_shared_from_this<TerminateRequest>
{
  public:
    /** @param reply  gives the system the late answer (`replyToApplicationShouldTerminate:`): true lets the process
                      end, false keeps the program running
        @param defer  runs a call once the event being handled has returned, in every mode of the loop - the system's
                      nested loop that waits for the late answer among them */
    TerminateRequest(std::function<void(bool is_ending)> reply, std::function<void(std::function<void()>)> defer)
        : reply_(std::move(reply)), defer_(std::move(defer))
    {
    }

    /** @param handler  the app's quit: it agrees (Quit), holds the request while it asks (Hold) or declines (neither,
                        or Decline); empty for none, when a request ends the process at once */
    void SetQuitHandler(std::function<void()> handler)
    {
        quit_handler_ = std::move(handler);
    }

    /** @return whether a quit handler is set */
    bool HasQuitHandler() const
    {
        return static_cast<bool>(quit_handler_);
    }

    /** @param handler  the app's whole ending, run before the system is let end the process; empty for none, when the
                        app's quit handler is taken to have done its ending itself */
    void SetEndHandler(std::function<void()> handler)
    {
        end_handler_ = std::move(handler);
    }

    /** The system asks: the quit handler runs, and its choice is the answer. Agreed, the app's ending runs before the
        answer kNow; held, the answer is kLater and the reply follows the person's answer; declined, kCancel. A request
        that comes while one is still owed its reply is answered kLater again, and with no quit handler kNow.
        @return  the answer to give the system */
    TerminateAnswer ShouldTerminate()
    {
        if (is_reply_owed_)
        {
            return TerminateAnswer::kLater; // already asking or ending: the reply that is owed answers this too
        }
        if (!quit_handler_)
        {
            RunEnding();
            return TerminateAnswer::kNow;
        }
        is_stop_requested_ = false;
        is_hold_requested_ = false;
        is_declined_       = false;
        is_in_handler_     = true;
        const auto handler = quit_handler_; // a copy: the handler may set another, or none
        handler();
        is_in_handler_ = false;
        if (is_declined_)
        {
            return TerminateAnswer::kCancel; // the person canceled before the handler even returned
        }
        if (is_stop_requested_)
        {
            RunEnding();
            return TerminateAnswer::kNow;
        }
        if (is_hold_requested_)
        {
            is_reply_owed_ = true;
            return TerminateAnswer::kLater;
        }
        return TerminateAnswer::kCancel; // neither agreed nor held: declined, with nothing to wait for
    }

    /** The app's Quit, the loop's end it asks for: inside the quit handler it is the agreement, answered as the
        handler returns; while a held request awaits its reply it is the person's yes, and the app's ending and then the
        yes run once the event being handled has returned (never inside the app's own call, which goes on as it would
        after a Quit anywhere). Outside a request it asks nothing of it.
        @return  true when the caller is to end its loop itself, as a Quit outside a request does; false when the
                 request ends the program */
    bool Quit()
    {
        if (is_in_handler_)
        {
            is_stop_requested_ = true;
            return false;
        }
        if (is_ending_)
        {
            return false; // the ending is under way, and the yes follows it
        }
        if (is_reply_owed_)
        {
            is_ending_                                 = true;
            const std::weak_ptr<TerminateRequest> weak = weak_from_this();
            defer_([weak] {
                if (const std::shared_ptr<TerminateRequest> request = weak.lock())
                {
                    request->RunEnding();
                    request->Reply(true);
                }
            });
            return false;
        }
        return true;
    }

    /** The app holds the request while it asks the person: called from inside its quit handler, it makes the answer
        kLater. Outside the handler it does nothing. */
    void Hold()
    {
        if (is_in_handler_)
        {
            is_hold_requested_ = true;
        }
    }

    /** The app's no, the person having canceled: inside the quit handler the answer is kCancel; to a held request the
        reply is no, at once. Once the ending has begun, or with nothing asked, it does nothing. */
    void Decline()
    {
        if (is_in_handler_)
        {
            is_declined_ = true;
        }
        else if (is_reply_owed_ && !is_ending_)
        {
            Reply(false);
        }
    }

    /** The yes for a held request, if one is still owed it, once the app's ending has run some other way (its loop
        ended and RunApp ran the ending after it). With none owed, nothing. */
    void Finish()
    {
        if (is_reply_owed_ && !is_ending_)
        {
            RunEnding();
            Reply(true);
        }
    }

    /** @return whether a held request awaits its reply */
    bool IsReplyOwed() const
    {
        return is_reply_owed_;
    }

  private:
    /** The app's ending, where one is set: Quit called inside it asks for nothing more. */
    void RunEnding()
    {
        const bool was_ending = is_ending_;
        is_ending_            = true;
        if (end_handler_)
        {
            const auto end = end_handler_; // a copy: the ending may clear it
            end();
        }
        is_ending_ = was_ending;
    }

    /** The late answer, once: the flags are cleared first, so nothing the reply does can owe another.
        @param is_ending  true lets the process end */
    void Reply(bool is_ending)
    {
        is_reply_owed_ = false;
        is_ending_     = false;
        reply_(is_ending);
    }

    std::function<void(bool)>                  reply_;                    ///< gives the system the late answer
    std::function<void(std::function<void()>)> defer_;                    ///< runs a call after the current event
    std::function<void()>                      quit_handler_;             ///< the app's quit; may be empty
    std::function<void()>                      end_handler_;              ///< the app's ending; may be empty
    bool                                       is_in_handler_{false};     ///< the quit handler is running
    bool                                       is_stop_requested_{false}; ///< the app agreed inside the handler
    bool                                       is_hold_requested_{false}; ///< the app held the request in the handler
    bool                                       is_declined_{false};       ///< the app declined inside the handler
    bool                                       is_reply_owed_{false};     ///< a held request awaits its reply
    bool                                       is_ending_{false};         ///< the ending is under way or due
};
} // namespace reckless::app
