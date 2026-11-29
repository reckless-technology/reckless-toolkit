// A system's request to end the program, answered where the system waits inside its own loop (app/TerminateRequest.h):
// the answers macOS's delegate gives, and the order the app's ending and the yes come in, with no AppKit. The real
// AppKit request is tests/test_app_terminate_mac.mm.
#include <gtest/gtest.h>

#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "TerminateRequest.h"

namespace
{
using reckless::app::TerminateAnswer;
using reckless::app::TerminateRequest;

/** A request with its reply and its deferred calls recorded, and the app's ending logged among them. */
struct Recorded
{
    /** The request, whose reply and ending write to the log. */
    Recorded()
    {
        request = std::make_shared<TerminateRequest>(
            [this](bool is_ending) { log.push_back(is_ending ? "yes" : "no"); },
            [this](std::function<void()> call) { deferred.push_back(std::move(call)); });
        request->SetEndHandler([this] { log.push_back("end"); });
    }

    /** Runs the deferred calls, as the loop does after the current event.
        @return  how many ran */
    int RunDeferred()
    {
        int ran = 0;
        while (!deferred.empty())
        {
            auto call = std::move(deferred.front());
            deferred.pop_front();
            call();
            ++ran;
        }
        return ran;
    }

    std::shared_ptr<TerminateRequest> request;  ///< the request under test
    std::vector<std::string>          log;      ///< "end", "yes" and "no", in the order they came
    std::deque<std::function<void()>> deferred; ///< the calls the request deferred
};
} // namespace

TEST(TerminateRequest, AQuitAgreedToInsideTheHandlerRunsTheEndingAndIsAnsweredNow)
{
    Recorded recorded;
    bool     is_loop_to_stop = true;
    recorded.request->SetQuitHandler([&] { is_loop_to_stop = recorded.request->Quit(); });
    EXPECT_EQ(recorded.request->ShouldTerminate(), TerminateAnswer::kNow);
    EXPECT_FALSE(is_loop_to_stop) << "the request ends the program: the loop is not asked to stop";
    EXPECT_EQ(recorded.log, (std::vector<std::string>{"end"})) << "the ending ran inside the request, no reply owed";
    EXPECT_FALSE(recorded.request->IsReplyOwed());
}

TEST(TerminateRequest, AHeldRequestAnsweredYesRunsTheEndingAfterTheAnswersCallAndThenTheYesOnce)
{
    Recorded recorded;
    recorded.request->SetQuitHandler([&] { recorded.request->Hold(); });
    EXPECT_EQ(recorded.request->ShouldTerminate(), TerminateAnswer::kLater);
    EXPECT_TRUE(recorded.request->IsReplyOwed());
    EXPECT_TRUE(recorded.log.empty()) << "nothing while the card is up";
    EXPECT_EQ(recorded.request->ShouldTerminate(), TerminateAnswer::kLater) << "asked again while asking: later";

    EXPECT_FALSE(recorded.request->Quit()) << "the person's yes: the request, not the loop, ends the program";
    EXPECT_TRUE(recorded.log.empty()) << "never inside the app's own call to Quit";
    EXPECT_FALSE(recorded.request->Quit()) << "a second yes asks for nothing more";
    recorded.request->Decline();
    EXPECT_EQ(recorded.RunDeferred(), 1);
    EXPECT_EQ(recorded.log, (std::vector<std::string>{"end", "yes"})) << "the ending, then the yes - once each";
    EXPECT_FALSE(recorded.request->IsReplyOwed());
    recorded.request->Finish();
    EXPECT_EQ(recorded.log.size(), 2u) << "no reply is owed any more";
}

TEST(TerminateRequest, AHeldRequestAnsweredNoRunsNoEndingAndTheNextIsAnsweredAfresh)
{
    Recorded recorded;
    recorded.request->SetQuitHandler([&] { recorded.request->Hold(); });
    EXPECT_EQ(recorded.request->ShouldTerminate(), TerminateAnswer::kLater);
    recorded.request->Decline();
    EXPECT_EQ(recorded.log, (std::vector<std::string>{"no"}));
    recorded.request->Decline();
    EXPECT_EQ(recorded.log.size(), 1u) << "one reply per request";
    EXPECT_TRUE(recorded.request->Quit()) << "with nothing pending, a Quit ends the loop as it always did";
    EXPECT_EQ(recorded.RunDeferred(), 0);

    recorded.request->SetQuitHandler([&] { recorded.request->Quit(); });
    EXPECT_EQ(recorded.request->ShouldTerminate(), TerminateAnswer::kNow) << "the next request is answered afresh";
    EXPECT_EQ(recorded.log, (std::vector<std::string>{"no", "end"}));
}

TEST(TerminateRequest, AHandlerThatDeclinesOrDoesNothingIsAnsweredCancel)
{
    Recorded recorded;
    recorded.request->SetQuitHandler([&] {
        recorded.request->Hold();
        recorded.request->Decline(); // a card canceled before the handler returned
    });
    EXPECT_EQ(recorded.request->ShouldTerminate(), TerminateAnswer::kCancel);
    recorded.request->SetQuitHandler([] {});
    EXPECT_EQ(recorded.request->ShouldTerminate(), TerminateAnswer::kCancel);
    EXPECT_TRUE(recorded.log.empty()) << "no ending and no late reply";
    EXPECT_FALSE(recorded.request->IsReplyOwed());
    recorded.request->Hold();
    EXPECT_EQ(recorded.request->ShouldTerminate(), TerminateAnswer::kCancel) << "a hold outside the handler is nothing";
}

TEST(TerminateRequest, WithNoQuitHandlerTheEndingRunsAndTheAnswerIsNow)
{
    Recorded recorded;
    EXPECT_FALSE(recorded.request->HasQuitHandler());
    EXPECT_EQ(recorded.request->ShouldTerminate(), TerminateAnswer::kNow);
    EXPECT_EQ(recorded.log, (std::vector<std::string>{"end"}));
    recorded.request->SetEndHandler(nullptr);
    EXPECT_EQ(recorded.request->ShouldTerminate(), TerminateAnswer::kNow) << "and with no ending either";
}

TEST(TerminateRequest, AQuitTheEndingItselfCallsAsksForNothingMore)
{
    Recorded recorded;
    bool     is_loop_to_stop = true;
    recorded.request->SetEndHandler([&] {
        recorded.log.push_back("end");
        is_loop_to_stop = recorded.request->Quit();
    });
    recorded.request->SetQuitHandler([&] { recorded.request->Quit(); });
    EXPECT_EQ(recorded.request->ShouldTerminate(), TerminateAnswer::kNow);
    EXPECT_FALSE(is_loop_to_stop);
    EXPECT_EQ(recorded.RunDeferred(), 0);
    EXPECT_EQ(recorded.log, (std::vector<std::string>{"end"}));
    EXPECT_TRUE(recorded.request->Quit()) << "once the request is over, a Quit ends the loop again";
}

TEST(TerminateRequest, AReplyStillOwedAfterTheLoopIsTheYesOfFinish)
{
    Recorded recorded;
    recorded.request->SetQuitHandler([&] { recorded.request->Hold(); });
    EXPECT_EQ(recorded.request->ShouldTerminate(), TerminateAnswer::kLater);
    recorded.request->Finish();
    EXPECT_EQ(recorded.log, (std::vector<std::string>{"end", "yes"}));
}

TEST(TerminateRequest, ADeferredEndingOutlivedByNoRequestDoesNothing)
{
    std::deque<std::function<void()>> deferred;
    bool                              has_replied = false;
    {
        auto request = std::make_shared<TerminateRequest>(
            [&](bool) { has_replied = true; },
            [&](std::function<void()> call) { deferred.push_back(std::move(call)); });
        request->SetQuitHandler([&request] { request->Hold(); });
        EXPECT_EQ(request->ShouldTerminate(), TerminateAnswer::kLater);
        EXPECT_FALSE(request->Quit());
    }
    ASSERT_EQ(deferred.size(), 1u);
    deferred.front()();
    EXPECT_FALSE(has_replied) << "the platform is gone: nothing to answer";
}
