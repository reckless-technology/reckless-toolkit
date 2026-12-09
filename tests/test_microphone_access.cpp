// What a stream that asks for inputs the app may not record from says on macOS (audio/MicrophoneAccess.h), held on
// every platform: nothing for a granted app; for each other answer a sentence that says the inputs are not open while
// playback runs and, where the person can change it, where; and a test's stand-in answering in the system's place.
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "MicrophoneAccess.h"

#include <gtest/gtest.h>

namespace
{
using reckless::audio::MicrophoneAccess;
using reckless::audio::MicrophoneAccessStandIn;
using reckless::audio::MicrophoneRefusal;
using reckless::audio::ScopedMicrophoneAccessStandIn;

TEST(MicrophoneAccess, AGrantedAppIsNotRefused)
{
    EXPECT_FALSE(MicrophoneRefusal(MicrophoneAccess::kGranted).has_value());
}

TEST(MicrophoneAccess, ARefusalSaysTheInputsAreNotOpenAndWhereToAllowThem)
{
    const std::optional<std::string> refused = MicrophoneRefusal(MicrophoneAccess::kRefused);
    ASSERT_TRUE(refused.has_value()) << "a refused app would record silence, unsaid";
    EXPECT_NE(refused->find("refused"), std::string::npos) << *refused;
    EXPECT_NE(refused->find("inputs are not open"), std::string::npos) << *refused;
    EXPECT_NE(refused->find("playback is"), std::string::npos) << *refused;
    EXPECT_NE(refused->find("Privacy & Security, Microphone"), std::string::npos) << *refused;
    EXPECT_NE(refused->find("quit and reopen this app"), std::string::npos)
        << "a running app keeps the refusal after an allow: " << *refused;
    EXPECT_EQ(refused->find("choose the device again"), std::string::npos)
        << "choosing the device again does not lift a refusal: " << *refused;

    const std::optional<std::string> undecided = MicrophoneRefusal(MicrophoneAccess::kUndecided);
    ASSERT_TRUE(undecided.has_value());
    EXPECT_NE(undecided->find("asking"), std::string::npos) << *undecided;
}

TEST(MicrophoneAccess, ARestrictionSaysItIsNotThePersonsToChange)
{
    const std::optional<std::string> restricted = MicrophoneRefusal(MicrophoneAccess::kRestricted);
    ASSERT_TRUE(restricted.has_value());
    EXPECT_NE(restricted->find("cannot change"), std::string::npos) << *restricted;
    EXPECT_EQ(restricted->find("allow it in"), std::string::npos) << "the person cannot allow it: " << *restricted;
}

TEST(MicrophoneAccess, AStandInAnswersInTheSystemsPlaceForItsLife)
{
    std::vector<std::function<void(MicrophoneAccess)>> questions;
    {
        const ScopedMicrophoneAccessStandIn stand_in(MicrophoneAccessStandIn{
            MicrophoneAccess::kRefused,
            [&questions](std::function<void(MicrophoneAccess)> answered) { questions.push_back(answered); }});
        EXPECT_EQ(reckless::audio::CurrentMicrophoneAccess(), MicrophoneAccess::kRefused);
        int              told = 0;
        MicrophoneAccess answer{MicrophoneAccess::kUndecided};
        reckless::audio::AskForMicrophoneAccess([&](MicrophoneAccess access) {
            ++told;
            answer = access;
        });
        ASSERT_EQ(questions.size(), 1U) << "asking goes to the stand-in";
        EXPECT_EQ(told, 0) << "asking does not wait for the answer";
        questions.front()(MicrophoneAccess::kGranted);
        EXPECT_EQ(told, 1);
        EXPECT_EQ(answer, MicrophoneAccess::kGranted);
    }
    EXPECT_FALSE(reckless::audio::MicrophoneAccessStandInSlot().has_value()) << "the stand-in outlived its scope";
#if !defined(__APPLE__)
    EXPECT_EQ(reckless::audio::CurrentMicrophoneAccess(), MicrophoneAccess::kGranted) << "no permission to refuse here";
#endif
}
} // namespace
