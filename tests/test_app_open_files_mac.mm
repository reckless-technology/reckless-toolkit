// Opened files on macOS (#182): an app that asks for them reads its own command line, so AppKit is told not to take
// the command line's arguments as documents to open as well.
#import <AppKit/AppKit.h>
#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <vector>

#include "AppPlatform.h"

namespace
{
/** @return AppKit's setting for the command line's arguments, as the loop will read it; nil where none is set. */
id TreatUnknownArgumentsAsOpen()
{
    return [[NSUserDefaults standardUserDefaults] objectForKey:@"NSTreatUnknownArgumentsAsOpen"];
}

TEST(AppOpenFiles, AnAppThatAsksForOpenedFilesKeepsItsCommandLineToItself)
{
    const auto platform = reckless::app::AppPlatform::Create("RecklessOpenFilesTest", {});
    ASSERT_NE(platform, nullptr);
    platform->SetOpenFilesHandler([](const std::vector<std::string> &paths) { static_cast<void>(paths); });
    const id value = TreatUnknownArgumentsAsOpen();
    ASSERT_NE(value, nil) << "AppKit would take the command line's files as documents too";
    EXPECT_FALSE([value boolValue]);
}
} // namespace
