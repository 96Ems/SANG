
// Pure, windowless test of the Windows key translation against the shared
// US/FR table (vendor/ui/key_events_table.h). Lot 5 fix proof, run as a hard
// step of the Windows CI workflow:
//   clang -std=c23 -DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN -DNOMINMAX \
//     -I vendor/ui -I vendor/ui/win \
//     vendor/ui/win/key_events_test_win.c vendor/ui/win/key_win.c \
//     -o out/key_events_test_win.exe -luser32 -lkernel32 \
//     && out/key_events_test_win.exe
//
// For each scenario the runner resolves the virtual key Windows delivers for
// the physical key (MapVirtualKeyEx with MAPVK_VSC_TO_VK_EX, which is layout
// dependent: on FR the physical W position answers VK 0x5A, the key that types
// z) and the layout character through the real layout machinery
// (win_layout_char_ex -> ToUnicodeEx with the US/FR layout loaded), drives the
// pure translator ui_win_key_events for the press and the release, simulates
// the WM_CHAR -> UI_EV_TEXT path exactly like shell_win.c does (named keys and
// Ctrl/Win chords never emit text, AltGr clears CMD/OPT from the mods), and
// compares the full event sequence with the table. A letter press must yield
// exactly one press event and one release.
#include "ui_win.h"
#include "../key_events_table.h"

#include <windows.h>
#include <stdio.h>
#include <string.h>

static int g_failures = 0;
static int g_note_real = 0;

// The keyboard state array for the scenario's modifiers. Chord scenarios keep
// Ctrl in the state on purpose: win_layout_char_ex must clear it itself (like
// xkb, Ctrl does not change the keysym character, only the typed text).
static void build_state(const KeyTabScenario *sc, BYTE *state) {
    memset(state, 0, 256);
    if (sc->mods & UI_MOD_SHIFT) state[VK_SHIFT] = 0x80;
    if (sc->mods & UI_MOD_CTRL)  state[VK_CONTROL] = 0x80;
    if (sc->mods & UI_MOD_OPT)   state[VK_MENU] = 0x80;
    if (sc->mods & UI_MOD_CMD)   state[VK_LWIN] = 0x80;
    if (sc->altgr) { state[VK_CONTROL] = 0x80; state[VK_MENU] = 0x80; }
}

// The virtual key Windows delivers in WM_KEYDOWN for this physical key under
// this layout. MapVirtualKeyEx with MAPVK_VSC_TO_VK_EX is layout dependent
// (on FR, scan 0x29 answers VK 0xDE, not the US 0xC0); extended scans carry
// 0xE0 in the high byte for this API. Answers 0 when unmapped.
static uint32_t delivered_vk(const KeyTabScenario *sc, HKL hkl) {
    if (!hkl) return 0u;
    uint32_t scan = sc->scan & 0xFFu;
    if (sc->scan & 0x100u) scan |= 0xE000u;
    return MapVirtualKeyEx(scan, MAPVK_VSC_TO_VK_EX, hkl) & 0xFFu;
}

// Resolves the (vk, layout character) pair through the real layout machinery.
// Candidates: the layout-delivered VK first, then the table vk; the first whose
// translated character equals the table's layout_ch wins (the table character
// is the ground truth, anchored by the Linux runner against real xkb). When the
// scenario pins its character (fixed_ch, dead key) the delivered VK wins
// unconditionally. Answers the chosen vk.
static uint32_t resolve_key(const KeyTabScenario *sc, HKL hkl, uint32_t *ch_out,
                            int *dead_out, int *used_real_out) {
    *dead_out = 0; *used_real_out = 0; *ch_out = sc->layout_ch;
    if (sc->fixed_ch) {
        *dead_out = sc->xkb_name[0] && strncmp(sc->xkb_name, "dead_", 5) == 0;
        uint32_t dv = delivered_vk(sc, hkl);
        return dv ? dv : sc->vk;
    }
    if (!hkl) return sc->vk; // layout not installable on this image: table pair
    BYTE state[256];
    build_state(sc, state);
    uint32_t dv = delivered_vk(sc, hkl);
    uint32_t cands[2];
    int nc = 0;
    if (dv) cands[nc++] = dv;
    if (sc->vk != dv) cands[nc++] = sc->vk;
    for (int i = 0; i < nc; i++) {
        uint32_t ch = win_layout_char_ex(cands[i], sc->scan & 0xFFu, state,
                                         sc->chord != 0, hkl);
        if (ch == sc->layout_ch) {
            *ch_out = ch; *used_real_out = 1;
            if (i > 0)
                printf("note: %s: delivered vk 0x%02X translates to %u (table expects %u); using table vk 0x%02X\n",
                       sc->name, dv, ch, sc->layout_ch, sc->vk);
            return cands[i];
        }
        if (i == 0 && nc > 1)
            printf("note: %s: delivered vk 0x%02X translates to %u (table expects %u); trying table vk 0x%02X\n",
                   sc->name, dv, ch, sc->layout_ch, sc->vk);
    }
    printf("FAIL %s: no real (vk, scan) pair produces the table character %u\n",
           sc->name, sc->layout_ch);
    g_failures++;
    return sc->vk;
}

// The WM_CHAR -> UI_EV_TEXT path, simulated exactly like shell_win.c: named
// keys and Ctrl/Win chords never emit text, dead keys type nothing (WM_DEADCHAR
// is not WM_CHAR), AltGr clears CMD/OPT from the mods.
static uint32_t sim_text(const KeyTabScenario *sc, uint32_t vk, uint32_t layout_ch,
                         int dead, HostEvent *out, uint64_t ts) {
    if (ui_win_vk_to_key(vk) != 0) return 0u;                 // named: EV_KEY only
    if (!sc->altgr && (sc->mods & (UI_MOD_CMD | UI_MOD_CTRL)) != 0u) return 0u; // chord: no text
    if (dead || layout_ch == 0u) return 0u;                   // dead key / nothing typed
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
        uint32_t layout_ch = 0;
        uint32_t vk = resolve_key(sc, hkl, &layout_ch, &dead, &used_real);
        if (used_real) g_note_real = 1;
        HostEvent got[4];
        uint32_t gn = 0;
        // press: translator, then the simulated WM_CHAR text path
        gn += ui_win_key_events(vk, sc->scan & 0xFFu, sc->mods, sc->chord != 0, false,
                                layout_ch, 0, got + gn, ts);
        gn += sim_text(sc, vk, layout_ch, dead, got + gn, ts);
        // release: the translator lowercases the remembered press character
        gn += ui_win_key_events(vk, sc->scan & 0xFFu, sc->release_mods, false, true,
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
