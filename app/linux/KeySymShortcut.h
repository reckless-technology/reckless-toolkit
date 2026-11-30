#pragma once

#include "MenuBar.h"

// X's headers last: they define macros (None, Bool, Status, Always) that would reach into the headers above.
#include <X11/X.h>
#include <X11/keysym.h>

namespace reckless::app
{
/** The shortcut a key symbol and the modifier state of its press name, as the shortcuts match it: the symbol unshifted
    (the press's first, with no modifier applied) - letters, digits and the other Latin-1 characters by the character,
    the numeric keypad's plus and minus as '+' and '-', the function keys and the editing and moving keys by name - and
    Control as the primary modifier, Shift, and Mod1 as Alt.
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
    case XK_KP_Enter:
        stroke.key = ShortcutKey::kReturn;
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
    case XK_KP_Add: // the keypad's plus and minus type the characters, as the main keys' do
        stroke.key       = ShortcutKey::kCharacter;
        stroke.character = U'+';
        return stroke;
    case XK_KP_Subtract:
        stroke.key       = ShortcutKey::kCharacter;
        stroke.character = U'-';
        return stroke;
    default:
        break;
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
