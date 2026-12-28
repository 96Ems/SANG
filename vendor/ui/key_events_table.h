#ifndef UI_KEY_EVENTS_TABLE_H
#define UI_KEY_EVENTS_TABLE_H
// Shared expected-event table for the host key contract (lot 5 fix).
//
// Both hosts must reproduce this contract exactly; each host has a pure,
// windowless runner that checks its own machinery against this table:
//   - win/key_events_test_win.c   drives ui_win_key_events (win/key_win.c) and
//                                 simulates the WM_CHAR -> UI_EV_TEXT path;
//                                 run as a hard step of the Windows CI workflow.
//   - linux/key_events_test_linux.c validates the table against the reference
//                                 xkb machinery the Linux host consumes
//                                 (shell_linux.c itself is the unchanged reference).
//
// A scenario is one physical key press followed by its release, under a layout
// (KEYTAB_US / KEYTAB_FR) and a modifier state. The expected events are the
// exact UI_EV_* sequence: press events first, then the release event. Kind
// values come from ui_host_abi.h (UI_EV_KEY 7, UI_EV_TEXT 8, UI_EV_KEY_UP 18).
//
// Event fields: for UI_EV_TEXT, b is the expected character (a is unused); for
// UI_EV_KEY, a is the expected code; for UI_EV_KEY_UP, a is the expected code
// and b = 0 means the runners assert b against their own hardware code for the
// key (scan & 0xFF on Windows, the evdev code on Linux).
//
// Scenario fields: scan is the Windows set-1 scan code (bit 8 = extended key)
// and identifies the PHYSICAL key; vk is the virtual key Windows delivers in
// WM_KEYDOWN for that physical key under this layout (layout-resolved: on FR
// the physical W position delivers VK 0x5A, the key that types z). The Windows
// runner re-resolves it authoritatively via MapVirtualKeyEx(MAPVK_VSC_TO_VK_EX)
// and falls back to this value; evdev is the Linux evdev keycode (0 = search
// the keymap for xkb_name instead, used for the dead-key scenario); xkb_name is
// the expected keysym name for named keys and dead keys ("" otherwise); a name
// starting with "dead_" means the press types nothing (WM_DEADCHAR, not
// WM_CHAR) and the release identity is 0, like xkb_keysym_to_utf32 of a dead
// keysym. layout_ch is the character the active layout produces for the key
// (0 = nothing, dead keys included); fixed_ch = 1 makes the runners use layout_ch as-is instead of
// resolving it through the real layout machinery (used for the dead-key
// scenario, whose geometry is layout-image dependent). chord = Ctrl/Win held
// (never AltGr); altgr = the key types through AltGr. release_mods are the
// modifiers held at release time.
#include "ui_host_abi.h"

enum { KEYTAB_US = 0, KEYTAB_FR = 1 };

typedef struct {
    uint32_t kind;
    uint32_t mods;
    int32_t  a;
    int32_t  b;
} KeyTabEvent;

typedef struct {
    const char *name;
    int      layout;
    uint32_t vk;
    uint32_t scan;
    uint32_t evdev;
    const char *xkb_name;
    uint32_t mods;
    int      chord;
    int      altgr;
    uint32_t layout_ch;
    int      fixed_ch;
    uint32_t release_mods;
    KeyTabEvent expect[3];
} KeyTabScenario;

#define KT_TEXT(m, ch)   { UI_EV_TEXT,   m, 0, ch }
#define KT_KEY(m, code)  { UI_EV_KEY,    m, code, 0 }
#define KT_UP(m, code)   { UI_EV_KEY_UP, m, code, 0 }
#define KT_END           { 0, 0, 0, 0 }

static const KeyTabScenario k_key_events_table[] = {
    // --- US layout -----------------------------------------------------------
    { "us-a-plain",  KEYTAB_US, 0x41, 0x1E,  30, "",          0, 0, 0,  97, 0, 0,
      { KT_TEXT(0, 97), KT_UP(0, 97), KT_END } },
    { "us-a-shift",  KEYTAB_US, 0x41, 0x1E,  30, "",          2, 0, 0,  65, 0, 0,
      { KT_TEXT(2, 65), KT_UP(0, 97), KT_END } }, // release lowercased although Shift went up first
    { "us-a-ctrl",   KEYTAB_US, 0x41, 0x1E,  30, "",          1, 1, 0,  97, 0, 1,
      { KT_KEY(1, 97), KT_UP(1, 97), KT_END } }, // chord: one EV_KEY, no EV_TEXT
    { "us-left",     KEYTAB_US, 0x25, 0x14B, 105, "Left",     0, 0, 0,   0, 0, 0,
      { KT_KEY(0, 63234), KT_UP(0, 63234), KT_END } },
    { "us-f1",       KEYTAB_US, 0x70, 0x3B,  59, "F1",        0, 0, 0,   0, 0, 0,
      { KT_KEY(0, 0xF704), KT_UP(0, 0xF704), KT_END } },
    { "us-space",    KEYTAB_US, 0x20, 0x39,  57, "space",     0, 0, 0,  32, 0, 0,
      { KT_KEY(0, 32), KT_UP(0, 32), KT_END } }, // named: no EV_TEXT double-emit
    { "us-return",   KEYTAB_US, 0x0D, 0x1C,  28, "Return",    0, 0, 0,  13, 0, 0,
      { KT_KEY(0, 13), KT_UP(0, 13), KT_END } },
    { "us-tab",      KEYTAB_US, 0x09, 0x0F,  15, "Tab",       0, 0, 0,   9, 0, 0,
      { KT_KEY(0, 9), KT_UP(0, 9), KT_END } },
    { "us-shift",    KEYTAB_US, 0x10, 0x2A,  42, "Shift_L",   0, 0, 0,   0, 0, 0,
      { KT_UP(0, 0xFFE1), KT_END } }, // press: nothing (EV_MODS is maybe_push_mods' job)
    { "us-ctrl",     KEYTAB_US, 0x11, 0x1D,  29, "Control_L", 0, 0, 0,   0, 0, 0,
      { KT_UP(0, 0xFFE3), KT_END } },
    { "us-w-phys",   KEYTAB_US, 0x57, 0x11,  17, "",          0, 0, 0, 119, 0, 0,
      { KT_TEXT(0, 119), KT_UP(0, 119), KT_END } },
    // --- FR layout (azerty): the host reports the ACTIVE LAYOUT character ------
    { "fr-w-phys",   KEYTAB_FR, 0x5A, 0x11,  17, "",          0, 0, 0, 122, 0, 0,
      { KT_TEXT(0, 122), KT_UP(0, 122), KT_END } }, // physical W position types z on FR
    { "fr-z-phys",   KEYTAB_FR, 0x57, 0x2C,  44, "",          0, 0, 0, 119, 0, 0,
      { KT_TEXT(0, 119), KT_UP(0, 119), KT_END } }, // physical Z position types w on FR
    { "fr-q-phys",   KEYTAB_FR, 0x41, 0x10,  16, "",          0, 0, 0,  97, 0, 0,
      { KT_TEXT(0, 97), KT_UP(0, 97), KT_END } },  // physical Q position types a on FR
    { "fr-1-plain",  KEYTAB_FR, 0x31, 0x02,   2, "",          0, 0, 0,  38, 0, 0,
      { KT_TEXT(0, 38), KT_UP(0, 38), KT_END } },  // FR digit row unshifted: &
    { "fr-1-shift",  KEYTAB_FR, 0x31, 0x02,   2, "",          2, 0, 0,  49, 0, 0,
      { KT_TEXT(2, 49), KT_UP(0, 49), KT_END } },  // shifted: 1; release keeps the press identity
    { "fr-altgr-e",  KEYTAB_FR, 0x45, 0x12,  18, "",          5, 0, 1, 0x20AC, 0, 5,
      { KT_TEXT(0, 0x20AC), KT_UP(5, 0x20AC), KT_END } }, // AltGr+E = euro, one text event
    { "fr-dead",     KEYTAB_FR, 0xDE, 0x28,   0, "dead_circumflex", 0, 0, 0,  0, 1, 0,
      { KT_UP(0, 0), KT_END } }, // dead key: press types nothing, release is EV_KEY_UP a = 0 (xkb)
};
static const uint32_t k_key_events_table_count =
    (uint32_t)(sizeof(k_key_events_table) / sizeof(k_key_events_table[0]));

#endif
