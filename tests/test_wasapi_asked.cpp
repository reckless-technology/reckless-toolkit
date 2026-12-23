// Whether a run has asked for Windows Audio (devices/DeviceRig.h's IsWasapiAsked): the decision itself, which needs no
// Windows and no sound, so every platform checks it.

#include <gtest/gtest.h>

#include "devices/DeviceRig.h"

using reckless::audio::test::IsWasapiAsked;

TEST(WasapiAsked, NothingSetIsNotAsked)
{
    EXPECT_FALSE(IsWasapiAsked("", ""));
    EXPECT_FALSE(IsWasapiAsked("  ", " "));
}

TEST(WasapiAsked, ANamedEndpointAsks)
{
    EXPECT_TRUE(IsWasapiAsked("OUT 03-04 (Interface)", ""));
    EXPECT_TRUE(IsWasapiAsked("Speakers", "ASIO"));
}

TEST(WasapiAsked, RequiringEitherModeAsks)
{
    EXPECT_TRUE(IsWasapiAsked("", "Windows Audio"));
    EXPECT_TRUE(IsWasapiAsked("", "Windows Audio (Exclusive Mode)"));
    EXPECT_TRUE(IsWasapiAsked("", "ASIO, Windows Audio"));
    EXPECT_TRUE(IsWasapiAsked("", "ASIO,Windows Audio (Exclusive Mode),CoreAudio"));
}

TEST(WasapiAsked, RequiringOtherApisDoesNot)
{
    EXPECT_FALSE(IsWasapiAsked("", "ASIO"));
    EXPECT_FALSE(IsWasapiAsked("", "ALSA,JACK,Reservation"));
    EXPECT_FALSE(IsWasapiAsked("", "Windows"));
    EXPECT_FALSE(IsWasapiAsked("", "Windows Audio Extra"));
}
