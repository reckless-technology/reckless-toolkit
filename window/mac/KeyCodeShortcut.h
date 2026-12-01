#pragma once

#include "Shortcut.h"

namespace reckless::app
{
using view::Shortcut;
using view::ShortcutKey;

/** The character a numeric keypad key is marked with, by the key code a Mac's keyboard sends (the kVK_ANSI_Keypad
    codes of Carbon's Events.h, by value so that this plain function builds and is tested on every platform): the
    digits, the decimal point, the four operators and the equals sign, and 'C' for Clear. Enter is code 76
    (kVK_ANSI_KeypadEnter), which the caller names as Return.
    @param key_code  NSEvent's keyCode
    @return          the character; 0 for a key that is not on the keypad (or is its Enter) */
inline char32_t KeypadCharacterOfKeyCode(unsigned key_code) noexcept
{
    switch (key_code)
    {
    case 82: // kVK_ANSI_Keypad0
        return U'0';
    case 83:
        return U'1';
    case 84:
        return U'2';
    case 85:
        return U'3';
    case 86:
        return U'4';
    case 87:
        return U'5';
    case 88:
        return U'6';
    case 89:
        return U'7';
    case 91: // kVK_ANSI_Keypad8 (90 is the F20 key)
        return U'8';
    case 92:
        return U'9';
    case 65: // kVK_ANSI_KeypadDecimal
        return U'.';
    case 67: // kVK_ANSI_KeypadMultiply
        return U'*';
    case 69: // kVK_ANSI_KeypadPlus
        return U'+';
    case 75: // kVK_ANSI_KeypadDivide
        return U'/';
    case 78: // kVK_ANSI_KeypadMinus
        return U'-';
    case 81: // kVK_ANSI_KeypadEquals
        return U'=';
    default:
        return 0;
    }
}

/** The shortcut a key code names where it is a keypad key, Enter, or the Insert key's place (code 114, the Help key of
    an extended keyboard, which a Mac has instead). The modifiers are the caller's.
    @param key_code  NSEvent's keyCode
    @param stroke    the shortcut to set the key of, its modifiers already set
    @return          true when the code is one of these keys and the stroke is complete */
inline bool NameKeypadOrInsert(unsigned key_code, Shortcut &stroke) noexcept
{
    if (key_code == 76) // kVK_ANSI_KeypadEnter
    {
        stroke.key    = ShortcutKey::kReturn;
        stroke.keypad = true;
        return true;
    }
    if (key_code == 114) // kVK_Help
    {
        stroke.key = ShortcutKey::kInsert;
        return true;
    }
    const char32_t marked = KeypadCharacterOfKeyCode(key_code);
    if (marked == 0)
    {
        return false;
    }
    stroke.key       = ShortcutKey::kCharacter;
    stroke.character = marked;
    stroke.keypad    = true;
    return true;
}

/** The shortcut a key code names, as the platform's own table: the keypad's keys, its Enter and Insert's place
    (NameKeypadOrInsert), the editing and moving keys and the function keys by name, and any other key by the character
    it types with no modifier applied, which only the event can say.
    @param key_code  NSEvent's keyCode
    @param typed     the character the event types with no modifier applied (charactersByApplyingModifiers:0), when it
                     is exactly one UTF-16 unit; 0 for none
    @param stroke    the stroke to name, its modifiers already set; a key that names none leaves it empty
    @return          the stroke */
inline Shortcut KeyCodeStroke(unsigned key_code, char32_t typed, Shortcut stroke) noexcept
{
    if (NameKeypadOrInsert(key_code, stroke))
    {
        return stroke;
    }

    struct Named
    {
        unsigned    code;
        ShortcutKey key;
    };

    static constexpr Named kNamed[] = {
        {53, ShortcutKey::kEscape},  {36, ShortcutKey::kReturn},    {48, ShortcutKey::kTab},
        {49, ShortcutKey::kSpace},   {51, ShortcutKey::kBackspace}, {117, ShortcutKey::kDelete},
        {123, ShortcutKey::kLeft},   {124, ShortcutKey::kRight},    {125, ShortcutKey::kDown},
        {126, ShortcutKey::kUp},     {115, ShortcutKey::kHome},     {119, ShortcutKey::kEnd},
        {116, ShortcutKey::kPageUp}, {121, ShortcutKey::kPageDown},
    };
    for (const Named &named : kNamed)
    {
        if (named.code == key_code)
        {
            stroke.key = named.key;
            return stroke;
        }
    }
    // The function keys' codes, F1 to F12, as the keyboard sends them.
    static constexpr unsigned kFunctionCodes[] = {122, 120, 99, 118, 96, 97, 98, 100, 101, 109, 103, 111};
    for (int i = 0; i < 12; ++i)
    {
        if (key_code == kFunctionCodes[i])
        {
            stroke.key = static_cast<ShortcutKey>(static_cast<int>(ShortcutKey::kF1) + i);
            return stroke;
        }
    }
    if (typed >= 32 && typed < 0xF700)
    {
        stroke.key       = ShortcutKey::kCharacter;
        stroke.character = Shortcut::Lowered(typed);
    }
    return stroke;
}
} // namespace reckless::app
