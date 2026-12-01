#pragma once

#include "MenuBar.h"

namespace reckless::app
{
/** The Windows virtual-key codes the table below reads, by value, so that the table is a plain function that builds
    and is tested on every platform (the codes are part of Windows' ABI and never change). */
namespace win_keys
{
inline constexpr unsigned kClear    = 0x0C; ///< VK_CLEAR: the keypad's 5 with Num Lock off
inline constexpr unsigned kPrior    = 0x21; ///< VK_PRIOR: Page Up
inline constexpr unsigned kNext     = 0x22; ///< VK_NEXT: Page Down
inline constexpr unsigned kEnd      = 0x23; ///< VK_END
inline constexpr unsigned kHome     = 0x24; ///< VK_HOME
inline constexpr unsigned kLeft     = 0x25; ///< VK_LEFT
inline constexpr unsigned kUp       = 0x26; ///< VK_UP
inline constexpr unsigned kRight    = 0x27; ///< VK_RIGHT
inline constexpr unsigned kDown     = 0x28; ///< VK_DOWN
inline constexpr unsigned kInsert   = 0x2D; ///< VK_INSERT
inline constexpr unsigned kDelete   = 0x2E; ///< VK_DELETE
inline constexpr unsigned kReturn   = 0x0D; ///< VK_RETURN
inline constexpr unsigned kNumpad0  = 0x60; ///< VK_NUMPAD0; VK_NUMPAD9 follows at 0x69
inline constexpr unsigned kNumpad9  = 0x69; ///< VK_NUMPAD9
inline constexpr unsigned kMultiply = 0x6A; ///< VK_MULTIPLY
inline constexpr unsigned kAdd      = 0x6B; ///< VK_ADD
inline constexpr unsigned kSubtract = 0x6D; ///< VK_SUBTRACT
inline constexpr unsigned kDecimal  = 0x6E; ///< VK_DECIMAL
inline constexpr unsigned kDivide   = 0x6F; ///< VK_DIVIDE
} // namespace win_keys

/** The numeric keypad key a virtual-key code names, by the key's position: the keypad's own codes (VK_NUMPAD0 to
    VK_NUMPAD9, VK_DECIMAL and the four operators), its Enter (VK_RETURN with the extended-key flag), and the moving
    keys Num Lock off turns the digits into, which Windows sends without the extended-key flag (with it they are the
    editing block's and the arrows').
    @param vk           the virtual-key code, a key message's wparam
    @param is_extended  the message's extended-key flag (lparam bit 24)
    @param navigation   set to the moving key the press is with Num Lock off (kLeft for the 4), kNone for any other
    @return             the character the key is marked with ('0' to '9', '.', '+', '-', '*', '/'), or 0 for no
                        keypad key; for Enter, a carriage return */
inline char32_t KeypadCharacterOfVirtualKey(unsigned vk, bool is_extended, ShortcutKey &navigation) noexcept
{
    navigation = ShortcutKey::kNone;
    if (vk >= win_keys::kNumpad0 && vk <= win_keys::kNumpad9)
    {
        return U'0' + static_cast<char32_t>(vk - win_keys::kNumpad0);
    }
    switch (vk)
    {
    case win_keys::kMultiply:
        return U'*';
    case win_keys::kAdd:
        return U'+';
    case win_keys::kSubtract:
        return U'-';
    case win_keys::kDecimal:
        return U'.';
    case win_keys::kDivide:
        return U'/';
    case win_keys::kReturn:
        return is_extended ? U'\r' : 0;
    default:
        break;
    }
    if (is_extended)
    {
        return 0; // the editing block's and the arrows' own keys
    }
    switch (vk)
    {
    case win_keys::kInsert:
        navigation = ShortcutKey::kInsert;
        return U'0';
    case win_keys::kEnd:
        navigation = ShortcutKey::kEnd;
        return U'1';
    case win_keys::kDown:
        navigation = ShortcutKey::kDown;
        return U'2';
    case win_keys::kNext:
        navigation = ShortcutKey::kPageDown;
        return U'3';
    case win_keys::kLeft:
        navigation = ShortcutKey::kLeft;
        return U'4';
    case win_keys::kClear:
        return U'5';
    case win_keys::kRight:
        navigation = ShortcutKey::kRight;
        return U'6';
    case win_keys::kHome:
        navigation = ShortcutKey::kHome;
        return U'7';
    case win_keys::kUp:
        navigation = ShortcutKey::kUp;
        return U'8';
    case win_keys::kPrior:
        navigation = ShortcutKey::kPageUp;
        return U'9';
    case win_keys::kDelete:
        navigation = ShortcutKey::kDelete;
        return U'.';
    default:
        return 0;
    }
}

/** The shortcut a virtual-key code names, apart from the character a key types (which the platform asks Windows for):
    the keypad's keys as the keypad's (KeypadCharacterOfVirtualKey) and Insert, the rest as they were - letters and
    digits by their character, the function keys and the other editing and moving keys by name. The modifiers are the
    caller's. A keypad digit keeps the key and character it always had (a character); `keypad` is added beside.
    @param vk           the virtual-key code
    @param is_extended  the extended-key flag
    @param stroke       the shortcut to set the key of, its modifiers already set
    @return             true when the code is one of these keys and the stroke is complete */
inline bool NameKeypadOrInsert(unsigned vk, bool is_extended, Shortcut &stroke) noexcept
{
    ShortcutKey    navigation = ShortcutKey::kNone;
    const char32_t marked     = KeypadCharacterOfVirtualKey(vk, is_extended, navigation);
    if (marked == U'\r')
    {
        stroke.key    = ShortcutKey::kReturn;
        stroke.keypad = true;
        return true;
    }
    if (marked != 0)
    {
        stroke.key        = ShortcutKey::kCharacter;
        stroke.character  = marked;
        stroke.keypad     = true;
        stroke.navigation = navigation;
        return true;
    }
    if (vk == win_keys::kInsert)
    {
        stroke.key = ShortcutKey::kInsert;
        return true;
    }
    return false;
}
} // namespace reckless::app
