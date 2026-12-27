// Pure, windowless test of the Windows key translation against the shared
// US/FR table (vendor/ui/key_events_table.h). Lot 5 fix proof, run as a hard
// step of the Windows CI workflow:
//   clang -std=c23 -DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN -DNOMINMAX \
//     -I vendor/ui -I vendor/ui/win \
//     vendor/ui/win/key_events_test_win.c vendor/ui/win/key_win.c \
//     -o out/key_events_test_win.exe && out/key_events_test_win.exe
//
// For each scenario the runner resolves the layout character through the real
// layout machinery (ToUnicodeEx with the US/FR layout loaded) when the scenario
// does not pin it (fixed_ch), drives the pure translator ui_win_key_events for
// the press and the release, simulates the WM_CHAR -> UI_EV_TEXT path exactly
// like shell_win.c does (named keys and Ctrl/Win chords never emit text, AltGr
// clears CMD/OPT from the mods), and compares the full event sequence with the
// table. A letter press must yield exactly one press event and one release.
#include "ui_win.h"
#include "../key_events_table.h"

#include <windows.h>
#include <stdio.h>
#include <string.h>

static int g_failures = 0;
static int g_note_real = 0;

// The character the layout produces for the key, resolved through the real
// layout machinery when possible. chord scenarios clear Ctrl/Win from the state
// (Ctrl does not change the keysym character, only the typed text). Answers 0
// when the key types nothing; dead keys answer their dead character and set
// *dead.
static uint32_t resolve_char(const KeyTabScenario *sc, HKL hkl, int *dead, int *used_real) {
    *dead = 0;
    *used_real = 0;
    if (sc->fixed_ch) {
        *dead = sc->xkb_name[0] && strncmp(sc->xkb_name, "dead_", 5) == 0;
        return sc->layout_ch;
    }
    if (!hkl) return sc->layout_ch; // layout not installable on this image: use the table
    BYTE state[256];
    memset(state, 0, sizeof(state));
    uint32_t mods = sc->mods;
    if (sc->chord) mods &= ~(UI_MOD_CMD | UI_MOD_CTRL); // Ctrl does not change the keysym char
    if (mods & UI_MOD_SHIFT) state[VK_SHIFT] = 0x80;
    if (mods & UI_MOD_CMD) state[VK_CONTROL] = 0x80;
    if (mods & UI_MOD_OPT) state[VK_MENU] = 0x80;
    if (sc->altgr) { state[VK_CONTROL] = 0x80; state[VK_MENU] = 0x80; }
    wchar_t buf[8];
    memset(buf, 0, sizeof(buf));
    int n = ToUnicodeEx(sc->vk, sc->scan & 0xFFu, state, buf, 8, 1u, hkl);
    if (n <= 0) { if (n < 0) *dead = 1; return 0u; } // dead keys answer 0, like win_layout_char
    *used_real = 1;
    return (uint32_t)buf[0];
}

// The WM_CHAR -> UI_EV_TEXT path, simulated exactly like shell_win.c: named
// keys and Ctrl/Win chords never emit text, dead keys type nothing (WM_DEADCHAR
// is not WM_CHAR), AltGr clears CMD/OPT from the mods.
static uint32_t sim_text(const KeyTabScenario *sc, uint32_t layout_ch, int dead, HostEvent *out, uint64_t ts) {
    if (ui_win_vk_to_key(sc->vk) != 0) return 0u;                 // named: EV_KEY only
    if (!sc->altgr && (sc->mods & (UI_MOD_CMD | UI_MOD_CTRL)) != 0u) return 0u; // chord: no text
    if (dead || layout_ch == 0u) return 0u;                       // dead key / nothing typed
    uint32_t m = sc->mods;
    if (sc->altgr) m &= ~(UI_MOD_CMD | UI_MOD_OPT);
    out[0] = (HostEvent){ .kind = UI_EV_TEXT, .mods = m, .b = (int32_t)layout_ch, .t_ns = ts };
    return 1u;
}

static int ev_eq(const KeyTabEvent *e, const HostEvent *ev, uint32_t scan) {
    if ((uint32_t)ev->kind != e->kind) return 0;
    if ((uint32_t)ev->mods != e->mods) return 0;
    if (e->kind == UI_EV_TEXT) return ev->b == e->b;
    if (ev->a != e->a) return 0;
    if (e->kind == UI_EV_KEY_UP) {
        int32_t want_b = e->b != 0 ? e->b : (int32_t)(scan & 0xFFu);
        return ev->b == want_b;
    }
    return 1;
}

int main(void) {
    HKL hkl_us = LoadKeyboardLayoutA("00000409", KLF_NOTELLSHELL);
    HKL hkl_fr = LoadKeyboardLayoutA("0000040C", KLF_NOTELLSHELL);
    if (!hkl_fr) printf("note: FR layout not installable on this image; FR scenarios use the table characters\n");
    uint64_t ts = 1000u;
    for (uint32_t i = 0; i < k_key_events_table_count; i++) {
        const KeyTabScenario *sc = &k_key_events_table[i];
        HKL hkl = sc->layout == KEYTAB_FR ? hkl_fr : hkl_us;
        int dead = 0, used_real = 0;
        uint32_t layout_ch = resolve_char(sc, hkl, &dead, &used_real);
        if (used_real && !sc->fixed_ch && layout_ch != sc->layout_ch) {
            printf("FAIL %-14s layout char %u != table %u (real layout machinery)\n",
                   sc->name, layout_ch, sc->layout_ch);
            g_failures++;
            continue;
        }
        if (used_real) g_note_real = 1;
        HostEvent got[4];
        uint32_t gn = 0;
        // press: translator, then the simulated WM_CHAR text path
        gn += ui_win_key_events(sc->vk, sc->scan & 0xFFu, sc->mods, sc->chord, false,
                                layout_ch, 0, got + gn, ts);
        gn += sim_text(sc, layout_ch, dead, got + gn, ts);
        // release: the translator lowercases the remembered press character
        gn += ui_win_key_events(sc->vk, sc->scan & 0xFFu, sc->release_mods, false, true,
                                0u, (int32_t)layout_ch, got + gn, ts);
        uint32_t want = 0;
        while (want < 3u && sc->expect[want].kind != 0u) want++;
        int ok = gn == want;
        for (uint32_t k = 0; ok && k < want; k++) ok = ev_eq(&sc->expect[k], &got[k], sc->scan);
        if (!ok) {
            g_failures++;
            printf("FAIL %s: got %u events, want %u\n", sc->name, gn, want);
            for (uint32_t k = 0; k < gn; k++)
                printf("  got  kind=%u mods=%u a=%d b=%d\n", (unsigned)got[k].kind, (unsigned)got[k].mods, (int)got[k].a, (int)got[k].b);
            for (uint32_t k = 0; k < want; k++)
                printf("  want kind=%u mods=%u a=%d b=%d\n", (unsigned)sc->expect[k].kind, (unsigned)sc->expect[k].mods, (int)sc->expect[k].a, (int)sc->expect[k].b);
        } else {
            printf("PASS %s\n", sc->name);
        }
    }
    printf("%s: %u scenarios, %d failures%s\n",
           g_failures ? "KEY CONTRACT TEST FAILED" : "KEY CONTRACT TEST OK",
           (unsigned)k_key_events_table_count, g_failures,
           g_note_real ? " (layout chars verified through the real layout machinery)" : "");
    return g_failures ? 1 : 0;
}
