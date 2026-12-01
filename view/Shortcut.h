#pragma once

#include <cstdint>

namespace reckless::view
{
/** A key a shortcut names: a character, the editing and moving keys by name, and the function keys. */
enum class ShortcutKey
{
    kNone,      ///< no key: no shortcut
    kCharacter, ///< Shortcut::character says which
    kEscape,    ///< the escape key
    kReturn,    ///< the return or enter key
    kTab,       ///< the tab key
    kSpace,     ///< the space bar
    kBackspace, ///< the backspace key (delete on a Mac's keyboard)
    kDelete,    ///< the forward delete key
    kLeft,      ///< the left arrow
    kRight,     ///< the right arrow
    kUp,        ///< the up arrow
    kDown,      ///< the down arrow
    kHome,      ///< the home key
    kEnd,       ///< the end key
    kPageUp,    ///< the page up key
    kPageDown,  ///< the page down key
    kF1,        ///< the first function key
    kF2,        ///< the second function key
    kF3,        ///< the third function key
    kF4,        ///< the fourth function key
    kF5,        ///< the fifth function key
    kF6,        ///< the sixth function key
    kF7,        ///< the seventh function key
    kF8,        ///< the eighth function key
    kF9,        ///< the ninth function key
    kF10,       ///< the tenth function key
    kF11,       ///< the eleventh function key
    kF12,       ///< the twelfth function key
    kInsert,    ///< the insert key (the help key on a Mac's extended keyboard; a laptop has none)
};

/**
    A keyboard shortcut, written once for every platform: a key and the modifiers held with it, the primary modifier
    standing for Command on macOS and Control on Windows and Linux, as the views' Modifiers::command does - so
    Shortcut::Primary('n') is Cmd+N on a Mac and Ctrl+N elsewhere. A character key is named by the character it types
    unshifted, a letter in lower case ('n', not 'N': Shift is a modifier of its own); letters and digits are the same
    key on every layout and platform, punctuation is matched as each platform reports the unshifted key's character.
    The same type is a key pressed (what the platforms hand the shortcuts), and Matches is how a press is matched.
*/
struct Shortcut
{
    ShortcutKey key{ShortcutKey::kNone}; ///< the key; kNone for no shortcut
    char32_t    character{0};            ///< for ShortcutKey::kCharacter: the character the key types unshifted
    bool        primary{false};          ///< Command on macOS, Control on Windows and Linux
    bool        shift{false};            ///< a shift key
    bool        alt{false};              ///< an alt key (Option on macOS)
    /** The Control key on macOS, a modifier of its own beside Command (the primary): Ctrl+Cmd+F, the Mac's full
        screen. Never set on Windows and Linux, where Control is the primary modifier, so a shortcut with it chooses
        nothing there. */
    bool control{false};
    /** For a shortcut: the key is the numeric keypad's, and only a press of that key matches (Matches), however Num
       Lock stands. For a press: the key is from the keypad, and `key` is the character it is marked with (a digit, '.',
        '+', '-', '*' or '/') or kReturn for its Enter, by the key's position. A shortcut with this false is matched
        from either block, as before: Primary('+') is the keypad's plus too. */
    bool keypad{false};
    /** For a press only: the moving key a keypad key is when Num Lock is off (kLeft for the 4, kHome for the 7), where
        a platform reports it so - what a shortcut with `keypad` false has always matched there. kNone otherwise. */
    ShortcutKey navigation{ShortcutKey::kNone};

    /** The primary modifier with a character key: Cmd+key on macOS, Ctrl+key elsewhere.
        @param character  the key's character, unshifted: a letter in lower case, a digit or a mark
        @param shift      true with Shift too
        @param alt        true with Alt (Option) too
        @return           the shortcut */
    static Shortcut Primary(char32_t character, bool shift = false, bool alt = false)
    {
        return {ShortcutKey::kCharacter, Lowered(character), true, shift, alt, false, false, ShortcutKey::kNone};
    }

    /** The primary modifier with a named key: Cmd+key on macOS, Ctrl+key elsewhere.
        @param key    the key
        @param shift  true with Shift too
        @param alt    true with Alt (Option) too
        @return       the shortcut */
    static Shortcut Primary(ShortcutKey key, bool shift = false, bool alt = false)
    {
        return {key, 0, true, shift, alt, false, false, ShortcutKey::kNone};
    }

    /** A key with no primary modifier: a function key, an arrow, a letter alone for a view that takes no typing.
        @param key    the key
        @param shift  true with Shift
        @param alt    true with Alt (Option)
        @return       the shortcut */
    static Shortcut Plain(ShortcutKey key, bool shift = false, bool alt = false)
    {
        return {key, 0, false, shift, alt, false, false, ShortcutKey::kNone};
    }

    /** A character key with no primary modifier.
        @param character  the key's character, unshifted
        @param shift      true with Shift
        @param alt        true with Alt (Option)
        @return           the shortcut */
    static Shortcut Plain(char32_t character, bool shift = false, bool alt = false)
    {
        return {ShortcutKey::kCharacter, Lowered(character), false, shift, alt, false, false, ShortcutKey::kNone};
    }

    /** Whether this names no key.
        @return  true for no shortcut */
    bool empty() const noexcept
    {
        return key == ShortcutKey::kNone || (key == ShortcutKey::kCharacter && character == 0);
    }

    /** Whether a key pressed is this shortcut: the same key - a letter in either case - with exactly these modifiers.
        @param pressed  the key pressed, as a platform hands it over
        @return         true when it chooses this shortcut */
    bool Matches(const Shortcut &pressed) const noexcept
    {
        if (empty() || pressed.primary != primary || pressed.shift != shift || pressed.alt != alt ||
            pressed.control != control)
        {
            return false;
        }
        if (keypad && !pressed.keypad)
        {
            return false; // a keypad shortcut is chosen from the keypad only
        }
        if (IsSameKey(pressed.key, pressed.character))
        {
            return true;
        }
        // A keypad key with Num Lock off is also the moving key it is marked with, where the platform says so.
        return !keypad && pressed.navigation != ShortcutKey::kNone && pressed.navigation == key;
    }

    /** Whether a key and character are this shortcut's.
        @param other_key        the key
        @param other_character  its character, for kCharacter
        @return                 true for the same key */
    bool IsSameKey(ShortcutKey other_key, char32_t other_character) const noexcept
    {
        return other_key == key && (key != ShortcutKey::kCharacter || Lowered(other_character) == Lowered(character));
    }

    /** A letter in lower case; anything else as it is.
        @param c  a character
        @return   the character, an ASCII capital lowered */
    static constexpr char32_t Lowered(char32_t c) noexcept
    {
        return c >= U'A' && c <= U'Z' ? c - U'A' + U'a' : c;
    }
};
} // namespace reckless::view
