#pragma once

#include "Shortcut.h"

// X's headers last: they define macros (None, Bool, Status, Always) that would reach into the headers above.
#include <X11/X.h>
#include <X11/keysym.h>

namespace reckless::app
{
using view::Shortcut;
using view::ShortcutKey;

/** The character a numeric keypad key is marked with, by its key symbol, whatever Num Lock says: the digits, the
    decimal point, the four operators, and the moving symbols the digits' keys send with Num Lock off (X sends the
    moving symbol at the key's first level, so it is the one an unshifted lookup sees).
    @param symbol  a key symbol
    @return        '0' to '9', '.', '+', '-', '*' or '/'; 0 for a symbol that is no keypad key's (or Enter's, which is
                   Return) */
inline char32_t KeypadCharacterOfKeySym(KeySym symbol) noexcept
{
    if (symbol >= XK_KP_0 && symbol <= XK_KP_9)
    {
        return U'0' + static_cast<char32_t>(symbol - XK_KP_0);
    }
    switch (symbol)
    {
    case XK_KP_Insert:
        return U'0';
    case XK_KP_End:
        return U'1';
    case XK_KP_Down:
        return U'2';
    case XK_KP_Page_Down:
        return U'3';
    case XK_KP_Left:
        return U'4';
    case XK_KP_Begin:
        return U'5';
    case XK_KP_Right:
        return U'6';
    case XK_KP_Home:
        return U'7';
    case XK_KP_Up:
        return U'8';
    case XK_KP_Page_Up:
        return U'9';
    case XK_KP_Decimal:
    case XK_KP_Delete:
        return U'.';
    case XK_KP_Add:
        return U'+';
    case XK_KP_Subtract:
        return U'-';
    case XK_KP_Multiply:
        return U'*';
    case XK_KP_Divide:
        return U'/';
    default:
        return 0;
    }
}

/** The shortcut a key symbol and the modifier state of its press name, as the shortcuts match it: the symbol unshifted
    (the press's first, with no modifier applied) - letters, digits and the other Latin-1 characters by the character,
    the numeric keypad's keys as the characters they are marked with, flagged as the keypad's (KeypadCharacterOfKeySym),
   the function keys and the editing and moving keys by name - and Control as the primary modifier, Shift, and Mod1 as
   Alt.
    @param symbol  the key symbol of the press's first group and level, as XLookupKeysym gives it
    @param state   the press's modifier state (XKeyEvent::state)
    @return        the shortcut; its key empty for a key that names none (a modifier alone, a key of another script) */
inline Shortcut ShortcutOfKeySym(KeySym symbol, unsigned int state)
{
    Shortcut stroke;
    stroke.primary = (state & ControlMask) != 0;
    stroke.shift   = (state & ShiftMask) != 0;
    stroke.alt     = (state & Mod1Mask) != 0;
    if (symbol >= XK_F1 && symbol <= XK_F12)
    {
        stroke.key = static_cast<ShortcutKey>(static_cast<int>(ShortcutKey::kF1) + static_cast<int>(symbol - XK_F1));
        return stroke;
    }
    switch (symbol)
    {
    case XK_Escape:
        stroke.key = ShortcutKey::kEscape;
        return stroke;
    case XK_Return:
        stroke.key = ShortcutKey::kReturn;
        return stroke;
    case XK_KP_Enter:
        stroke.key    = ShortcutKey::kReturn;
        stroke.keypad = true;
        return stroke;
    case XK_Insert:
        stroke.key = ShortcutKey::kInsert;
        return stroke;
    case XK_Tab:
    case XK_ISO_Left_Tab:
        stroke.key = ShortcutKey::kTab;
        return stroke;
    case XK_space:
        stroke.key = ShortcutKey::kSpace;
        return stroke;
    case XK_BackSpace:
        stroke.key = ShortcutKey::kBackspace;
        return stroke;
    case XK_Delete:
        stroke.key = ShortcutKey::kDelete;
        return stroke;
    case XK_Left:
        stroke.key = ShortcutKey::kLeft;
        return stroke;
    case XK_Right:
        stroke.key = ShortcutKey::kRight;
        return stroke;
    case XK_Up:
        stroke.key = ShortcutKey::kUp;
        return stroke;
    case XK_Down:
        stroke.key = ShortcutKey::kDown;
        return stroke;
    case XK_Home:
        stroke.key = ShortcutKey::kHome;
        return stroke;
    case XK_End:
        stroke.key = ShortcutKey::kEnd;
        return stroke;
    case XK_Page_Up:
        stroke.key = ShortcutKey::kPageUp;
        return stroke;
    case XK_Page_Down:
        stroke.key = ShortcutKey::kPageDown;
        return stroke;
    default:
        break;
    }
    if (const char32_t marked = KeypadCharacterOfKeySym(symbol); marked != 0)
    {
        stroke.key       = ShortcutKey::kCharacter;
        stroke.character = marked;
        stroke.keypad    = true;
        return stroke;
    }
    // Latin-1's printable key symbols are their characters.
    if ((symbol > XK_space && symbol <= XK_asciitilde) || (symbol >= XK_nobreakspace && symbol <= XK_ydiaeresis))
    {
        stroke.key       = ShortcutKey::kCharacter;
        stroke.character = Shortcut::Lowered(static_cast<char32_t>(symbol));
    }
    return stroke;
}
} // namespace reckless::app
