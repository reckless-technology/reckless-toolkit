// The numeric keypad's keys and Insert as keys of their own: Windows' and macOS's key tables (plain functions of the
// codes, so they run on every platform), how a keypad press matches a shortcut, and how a shortcut is written. The
// Linux table is held in test_app_platform.cpp, which includes the X11 headers.
#include <string>
#include <vector>

#include "MenuBar.h"
#include "mac/KeyCodeShortcut.h"
#include "win/VirtualKeyShortcut.h"

#include <gtest/gtest.h>

namespace
{
using reckless::app::Shortcut;
using reckless::app::ShortcutKey;

Shortcut WinStroke(unsigned vk, bool is_extended = false)
{
    Shortcut stroke;
    return reckless::app::NameKeypadOrInsert(vk, is_extended, stroke) ? stroke : Shortcut{};
}

Shortcut MacStroke(unsigned key_code)
{
    Shortcut stroke;
    return reckless::app::NameKeypadOrInsert(key_code, stroke) ? stroke : Shortcut{};
}

Shortcut KeypadPress(char32_t character)
{
    Shortcut stroke;
    stroke.key       = ShortcutKey::kCharacter;
    stroke.character = character;
    stroke.keypad    = true;
    return stroke;
}
} // namespace

TEST(KeypadKeysWindows, TheKeypadsOwnCodesAreItsKeys)
{
    for (unsigned digit = 0; digit <= 9; ++digit)
    {
        const Shortcut stroke = WinStroke(0x60 + digit); // VK_NUMPAD0 to VK_NUMPAD9
        EXPECT_EQ(stroke.key, ShortcutKey::kCharacter) << digit;
        EXPECT_EQ(stroke.character, U'0' + digit) << digit;
        EXPECT_TRUE(stroke.keypad) << digit;
        EXPECT_EQ(stroke.navigation, ShortcutKey::kNone) << digit;
    }
    EXPECT_EQ(WinStroke(0x6E).character, U'.'); // VK_DECIMAL
    EXPECT_EQ(WinStroke(0x6A).character, U'*'); // VK_MULTIPLY
    EXPECT_EQ(WinStroke(0x6B).character, U'+'); // VK_ADD
    EXPECT_EQ(WinStroke(0x6D).character, U'-'); // VK_SUBTRACT
    EXPECT_EQ(WinStroke(0x6F).character, U'/'); // VK_DIVIDE
    EXPECT_TRUE(WinStroke(0x6F).keypad);
}

TEST(KeypadKeysWindows, EnterIsTheKeypadsOnlyWithTheExtendedFlag)
{
    const Shortcut keypad = WinStroke(0x0D, true);
    EXPECT_EQ(keypad.key, ShortcutKey::kReturn);
    EXPECT_TRUE(keypad.keypad);
    EXPECT_TRUE(WinStroke(0x0D, false).empty()) << "the main Return is left to the table that names it";
}

TEST(KeypadKeysWindows, NumLockOffMovingKeysWithoutTheExtendedFlagAreTheKeypadsDigits)
{
    struct Row
    {
        unsigned    vk;
        char32_t    digit;
        ShortcutKey moves;
    };

    const Row rows[] = {
        {0x2D, U'0', ShortcutKey::kInsert},   {0x23, U'1', ShortcutKey::kEnd},    {0x28, U'2', ShortcutKey::kDown},
        {0x22, U'3', ShortcutKey::kPageDown}, {0x25, U'4', ShortcutKey::kLeft},   {0x0C, U'5', ShortcutKey::kNone},
        {0x27, U'6', ShortcutKey::kRight},    {0x24, U'7', ShortcutKey::kHome},   {0x26, U'8', ShortcutKey::kUp},
        {0x21, U'9', ShortcutKey::kPageUp},   {0x2E, U'.', ShortcutKey::kDelete},
    };
    for (const Row &row : rows)
    {
        const Shortcut stroke = WinStroke(row.vk, false);
        EXPECT_TRUE(stroke.keypad) << row.vk;
        EXPECT_EQ(stroke.character, row.digit) << row.vk;
        EXPECT_EQ(stroke.navigation, row.moves) << row.vk;
        // With the extended flag they are the editing block's and the arrows': not the keypad's.
        EXPECT_FALSE(WinStroke(row.vk, true).keypad) << row.vk;
    }
}

TEST(KeypadKeysWindows, InsertIsTheEditingBlocksWithTheExtendedFlag)
{
    const Shortcut stroke = WinStroke(0x2D, true);
    EXPECT_EQ(stroke.key, ShortcutKey::kInsert);
    EXPECT_FALSE(stroke.keypad);
    EXPECT_TRUE(WinStroke('A').empty()) << "a letter is no keypad key";
    EXPECT_TRUE(WinStroke('5').empty()) << "a main-row digit is no keypad key";
}

TEST(KeypadKeysMac, TheKeypadsKeyCodesAreItsKeys)
{
    const unsigned codes[] = {82, 83, 84, 85, 86, 87, 88, 89, 91, 92}; // kVK_ANSI_Keypad0 to kVK_ANSI_Keypad9
    for (unsigned digit = 0; digit <= 9; ++digit)
    {
        const Shortcut stroke = MacStroke(codes[digit]);
        EXPECT_EQ(stroke.key, ShortcutKey::kCharacter) << digit;
        EXPECT_EQ(stroke.character, U'0' + digit) << digit;
        EXPECT_TRUE(stroke.keypad) << digit;
    }
    EXPECT_EQ(MacStroke(65).character, U'.');
    EXPECT_EQ(MacStroke(67).character, U'*');
    EXPECT_EQ(MacStroke(69).character, U'+');
    EXPECT_EQ(MacStroke(75).character, U'/');
    EXPECT_EQ(MacStroke(78).character, U'-');
    EXPECT_EQ(MacStroke(81).character, U'=');
    const Shortcut enter = MacStroke(76);
    EXPECT_EQ(enter.key, ShortcutKey::kReturn);
    EXPECT_TRUE(enter.keypad);
}

TEST(KeypadKeysMac, HelpIsInsertAndTheMainBlockIsLeftAlone)
{
    EXPECT_EQ(MacStroke(114).key, ShortcutKey::kInsert);
    EXPECT_FALSE(MacStroke(114).keypad);
    EXPECT_TRUE(MacStroke(36).empty()) << "the main Return";
    EXPECT_TRUE(MacStroke(29).empty()) << "the main 0";
    EXPECT_TRUE(MacStroke(90).empty()) << "F20 is no keypad key";
    EXPECT_TRUE(MacStroke(123).empty()) << "the arrows carry the numeric-pad flag but are not keypad keys";
}

TEST(KeypadKeysMatching, AShortcutOfEitherBlockStillMatchesTheKeypad)
{
    EXPECT_TRUE(Shortcut::Plain(U'5').Matches(KeypadPress(U'5')));
    EXPECT_TRUE(Shortcut::Primary('+').Matches([] {
        Shortcut stroke = KeypadPress(U'+');
        stroke.primary  = true;
        return stroke;
    }()));
    EXPECT_TRUE(Shortcut::Plain(U'5').Matches(Shortcut::Plain(U'5'))) << "and the main row, as before";
}

TEST(KeypadKeysMatching, AKeypadShortcutMatchesTheKeypadOnly)
{
    Shortcut keypad_five = Shortcut::Plain(U'5');
    keypad_five.keypad   = true;
    EXPECT_TRUE(keypad_five.Matches(KeypadPress(U'5')));
    EXPECT_FALSE(keypad_five.Matches(Shortcut::Plain(U'5'))) << "the main row's 5 is not the keypad's";
    EXPECT_FALSE(keypad_five.Matches(KeypadPress(U'6')));
    Shortcut keypad_enter = Shortcut::Plain(ShortcutKey::kReturn);
    keypad_enter.keypad   = true;
    Shortcut press        = Shortcut::Plain(ShortcutKey::kReturn);
    EXPECT_FALSE(keypad_enter.Matches(press));
    press.keypad = true;
    EXPECT_TRUE(keypad_enter.Matches(press));
    EXPECT_TRUE(Shortcut::Plain(ShortcutKey::kReturn).Matches(press))
        << "Return's own shortcut takes the keypad's Enter";
}

TEST(KeypadKeysMatching, ANumLockOffKeypadKeyIsAlsoTheMovingKeyForOldShortcuts)
{
    Shortcut press   = KeypadPress(U'4');
    press.navigation = ShortcutKey::kLeft;
    EXPECT_TRUE(Shortcut::Plain(ShortcutKey::kLeft).Matches(press)) << "what a Left shortcut has always matched there";
    EXPECT_TRUE(Shortcut::Plain(U'4').Matches(press));
    Shortcut keypad_left = Shortcut::Plain(ShortcutKey::kLeft);
    keypad_left.keypad   = true;
    EXPECT_FALSE(keypad_left.Matches(press)) << "a keypad shortcut names the keypad's character, not its alias";
}

TEST(KeypadKeysMatching, TheKeypadsOwnShortcutWinsWhereBothWouldMatch)
{
    using reckless::app::MenuEntry;
    Shortcut keypad_five = Shortcut::Plain(U'5');
    keypad_five.keypad   = true;
    reckless::app::MenuBar bar;
    // The main key's entry first, so that only the precedence, not the order, can choose the keypad's.
    bar.menus.push_back(MenuEntry::Menu(
        "Test", {MenuEntry::Item("Main", 1, Shortcut::Plain(U'5')), MenuEntry::Item("Keypad", 2, keypad_five)}));
    reckless::app::MenuBarController controller;
    std::vector<int>                 chosen;
    controller.Set(bar, [&](int id) { chosen.push_back(id); });
    EXPECT_TRUE(controller.PressShortcut(KeypadPress(U'5')));
    EXPECT_TRUE(controller.PressShortcut(Shortcut::Plain(U'5')));
    EXPECT_EQ(chosen, (std::vector<int>{2, 1}));
}

TEST(KeypadKeysText, AKeypadShortcutIsWrittenWithNumAndInsertWithIns)
{
    Shortcut zero = Shortcut::Plain(U'0');
    zero.keypad   = true;
    EXPECT_EQ(reckless::app::ShortcutText(zero, false), "Num 0");
    Shortcut enter = Shortcut::Primary(ShortcutKey::kReturn);
    enter.keypad   = true;
    EXPECT_EQ(reckless::app::ShortcutText(enter, false), "Ctrl+Num Enter");
    Shortcut plus = Shortcut::Plain(U'+', true);
    plus.keypad   = true;
    EXPECT_EQ(reckless::app::ShortcutText(plus, false), "Shift+Num +");
    EXPECT_EQ(reckless::app::ShortcutText(Shortcut::Plain(U'0'), false), "0") << "the main row's is as it was";
    EXPECT_EQ(reckless::app::ShortcutText(Shortcut::Plain(ShortcutKey::kInsert), false), "Ins");
    EXPECT_EQ(reckless::app::ShortcutText(Shortcut::Plain(ShortcutKey::kF12), false), "F12") << "F keys are unmoved";
}
