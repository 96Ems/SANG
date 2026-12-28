// Pure Win32 key translation for the ui host (pkg/ui/win/key_win.c).
//
// Lot 5 fix: reproduces the Linux host contract (vendor/ui/linux/shell_linux.c
// key_down_sym_repeat / key_up) exactly, as pure functions so a windowless test
// can drive them against the shared US/FR table (vendor/ui/key_events_table.h):
//   - named key: one UI_EV_KEY on press, one UI_EV_KEY_UP on release;
//   - plain character key: no press event here (the single UI_EV_TEXT arrives
//     from WM_CHAR with the ACTIVE LAYOUT character, MOD_REPEAT included), and
//     one UI_EV_KEY_UP on release whose a is the lowercased layout character
//     remembered at press (same identity even if Shift changed in between) and
//     whose b is the hardware scan code;
//   - Ctrl/Win chord: one UI_EV_KEY with the lowercased layout character;
//   - dead keys and AltGr: a character or nothing, like xkb;
//   - modifier releases name the xkb keysym codes (Shift_L 0xFFE1, Control_L
//     0xFFE3, Alt_L 0xFFE9, Super_L 0xFFEB and right-hand twins), as Linux does.
//
// Layout independence (AZERTY vs QWERTY) is the GAME's job (default keys of both
// layouts + settings), not the host's: the host always reports the character of
// the active layout.
#include "ui_win.h"

#include <windows.h>

int32_t ui_win_vk_to_key(uint32_t vk) {
    switch (vk) {
        case VK_TAB:    return UI_KEY_TAB;
        case VK_RETURN: return UI_KEY_ENTER;
        case VK_ESCAPE: return UI_KEY_ESCAPE;
        case VK_SPACE:  return UI_KEY_SPACE;
        case VK_BACK:   return UI_KEY_BACKSPACE;
        case VK_UP:     return UI_KEY_UP;
        case VK_DOWN:   return UI_KEY_DOWN;
        case VK_LEFT:   return UI_KEY_LEFT;
        case VK_RIGHT:  return UI_KEY_RIGHT;
        case VK_F1:     return UI_KEY_F1;
        case VK_F2:     return UI_KEY_F2;
        case VK_F3:     return UI_KEY_F3;
        case VK_F4:     return UI_KEY_F4;
        case VK_F5:     return UI_KEY_F5;
        case VK_F6:     return UI_KEY_F6;
        case VK_F7:     return UI_KEY_F7;
        case VK_F8:     return UI_KEY_F8;
        case VK_F9:     return UI_KEY_F9;
        case VK_F10:    return UI_KEY_F10;
        case VK_F11:    return UI_KEY_F11;
        case VK_F12:    return UI_KEY_F12;
        case VK_DELETE: return UI_KEY_DELETE;
        case VK_HOME:   return UI_KEY_HOME;
        case VK_END:    return UI_KEY_END;
        case VK_PRIOR:  return UI_KEY_PAGE_UP;
        case VK_NEXT:   return UI_KEY_PAGE_DOWN;
        default:        return 0;
    }
}

static int32_t win_lower(int32_t ch) {
    return (ch >= 'A' && ch <= 'Z') ? ch + 32 : ch;
}

// xkb keysym UTF-32 codes for modifier keys, as the Linux host key_up emits
// them (Shift_L 0xFFE1, Control_L 0xFFE3, Alt_L 0xFFE9, Super_L 0xFFEB and
// their right-hand twins).
static int32_t win_modifier_code(uint32_t vk) {
    switch (vk) {
        case VK_LSHIFT: case VK_SHIFT: return 0xFFE1; // Shift_L
        case VK_RSHIFT: return 0xFFE2;                 // Shift_R
        case VK_LCONTROL: case VK_CONTROL: return 0xFFE3; // Control_L
        case VK_RCONTROL: return 0xFFE4;                 // Control_R
        case VK_LMENU: case VK_MENU: return 0xFFE9;       // Alt_L
        case VK_RMENU: return 0xFFEA;                     // Alt_R
        case VK_LWIN: return 0xFFEB;                      // Super_L
        case VK_RWIN: return 0xFFEC;                      // Super_R
        default: return 0;
    }
}

// The character the active layout produces for this key right now, 0 when the
// key types nothing. Dead keys answer 0 too: xkb_keysym_to_utf32 returns 0 for
// dead keysyms, so the Linux host remembers 0 and its key_up emits UI_EV_KEY_UP
// with a = 0 (its key_up has no zero check); the press itself types nothing
// (WM_DEADCHAR, not WM_CHAR). Flag bit 0 keeps ToUnicode from mutating the
// keyboard state, so this probe never eats a pending dead key.
//
// chord clears Ctrl and Win from the keyboard state before translating: like
// xkb, they do not change the keysym character, only the typed text, and
// ToUnicode would otherwise answer a control code (Ctrl+A -> 0x01) instead of
// the layout character. AltGr is never a chord (it types text), so its Ctrl
// stays and the AltGr level character (euro, ...) is still produced. hkl != NULL
// translates through that layout (ToUnicodeEx); NULL uses the thread layout.
uint32_t win_layout_char_ex(uint32_t vk, uint32_t scan, const BYTE *state, bool chord, HKL hkl) {
    BYTE masked[256];
    memcpy(masked, state, sizeof(masked));
    if (chord) {
        masked[VK_CONTROL] = 0; masked[VK_LCONTROL] = 0; masked[VK_RCONTROL] = 0;
        masked[VK_LWIN] = 0;    masked[VK_RWIN] = 0;
    }
    wchar_t buf[8];
    memset(buf, 0, sizeof(buf));
    int n = hkl ? ToUnicodeEx(vk, scan, masked, buf, 8, 1u, hkl)
                : ToUnicode(vk, scan, masked, buf, 8, 1u);
    if (n <= 0) return 0u; // dead key or no translation: 0, like xkb
    return (uint32_t)buf[0];
}

uint32_t win_layout_char(uint32_t vk, uint32_t scan, bool chord) {
    BYTE state[256];
    if (!GetKeyboardState(state)) return 0u;
    return win_layout_char_ex(vk, scan, state, chord, NULL);
}

// Pure key translation, lot 5 fix (see the file header for the contract).
// layout_ch is the character the active layout produces for the key at press
// time (win_layout_char; dead keys included); stored_ch is what the press
// remembered (release only). chord is true when Ctrl or Win is held and the
// key is not typing AltGr text. Answers the number of events written to out.
uint32_t ui_win_key_events(uint32_t vk, uint32_t scan, uint32_t mods, bool chord, bool is_up,
                           uint32_t layout_ch, int32_t stored_ch, HostEvent *out, uint64_t ts) {
    int32_t named = ui_win_vk_to_key(vk);
    if (is_up) {
        int32_t code = named;
        if (code == 0) code = win_modifier_code(vk);
        if (code == 0) code = win_lower(stored_ch);
        // Linux key_up emits unconditionally, a possibly 0 (dead keys, keys with
        // no keysym): reproduce that exactly rather than dropping the release.
        out[0] = (HostEvent){ .kind = UI_EV_KEY_UP, .mods = mods, .a = code,
                              .b = (int32_t)(scan & 0xFFu), .t_ns = ts };
        return 1u;
    }
    if (named != 0) {
        out[0] = (HostEvent){ .kind = UI_EV_KEY, .mods = mods, .a = named, .t_ns = ts };
        return 1u;
    }
    if (chord) {
        // Ctrl or Win chord: one UI_EV_KEY with the lowercased character of the
        // active layout (Ctrl does not change the keysym, only the text).
        int32_t ch = win_lower((int32_t)layout_ch);
        if (ch <= 0 || ch >= 0xF700) {
            // Fallback for keys ToUnicode cannot translate: US-position letter/digit.
            if (vk >= (uint32_t)'A' && vk <= (uint32_t)'Z') ch = (int32_t)vk + 32;
            else if (vk >= (uint32_t)'0' && vk <= (uint32_t)'9') ch = (int32_t)vk;
            else return 0u;
        }
        out[0] = (HostEvent){ .kind = UI_EV_KEY, .mods = mods, .a = ch, .t_ns = ts };
        return 1u;
    }
    return 0u; // plain key: the single UI_EV_TEXT comes from WM_CHAR
}
