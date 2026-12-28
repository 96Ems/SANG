// Pure, windowless validation of the shared US/FR key table against the
// reference xkb machinery the Linux host consumes. shell_linux.c is the
// unchanged reference implementation of the contract; this runner checks that
// the table itself matches what xkb actually produces for each scenario:
//   - named scenarios: the keysym name for the evdev code under the layout and
//     modifiers must be the table xkb_name;
//   - the layout character must match the table layout_ch (through
//     xkb_state_key_get_utf32, or xkb_keysym_to_utf32 for chord and dead-key
//     scenarios, mirroring how shell_linux.c reads them);
//   - the release identity (lowercased xkb_keysym_to_utf32 of the keysym) must
//     equal the expected UI_EV_KEY_UP a whenever that value is non-zero.
// evdev = 0 means: search the keymap for a key producing xkb_name (used for the
// dead-key scenario, whose geometry is layout dependent).
//
// Build & run on Linux:
//   clang -std=c23 -I vendor/ui vendor/ui/linux/key_events_test_linux.c \
//     -lxkbcommon -o /tmp/key_events_test_linux && /tmp/key_events_test_linux
#include "../key_events_table.h"

#include <xkbcommon/xkbcommon.h>
#include <stdio.h>
#include <string.h>

static int g_failures = 0;

static int32_t lower32(uint32_t ch) {
    return (ch >= 'A' && ch <= 'Z') ? (int32_t)ch + 32 : (int32_t)ch;
}

int main(void) {
    struct xkb_context *ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (!ctx) { printf("FAIL: no xkb context\n"); return 1; }
    struct xkb_keymap *maps[2] = { NULL, NULL };
    const char *layout_names[2] = { "us", "fr" };
    for (uint32_t i = 0; i < k_key_events_table_count; i++) {
        const KeyTabScenario *sc = &k_key_events_table[i];
        int li = sc->layout == KEYTAB_FR ? 1 : 0;
        if (!maps[li]) {
            struct xkb_rule_names names = {
                .rules = "evdev", .model = NULL, .layout = layout_names[li],
                .variant = NULL, .options = NULL,
            };
            maps[li] = xkb_keymap_new_from_names(ctx, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
            if (!maps[li]) { printf("FAIL %s: no %s keymap\n", sc->name, layout_names[li]); g_failures++; continue; }
        }
        struct xkb_keymap *km = maps[li];
        // Resolve the key code: the table carries evdev codes, xkb keycodes are
        // evdev + 8; evdev = 0 means search the keymap for xkb_name.
        uint32_t code = sc->evdev ? sc->evdev + 8u : 0u;
        if (code == 0u && sc->xkb_name[0]) {
            xkb_keycode_t min = xkb_keymap_min_keycode(km), max = xkb_keymap_max_keycode(km);
            for (xkb_keycode_t kc = min; kc <= max; kc++) {
                const xkb_keysym_t *syms = NULL;
                int n = xkb_keymap_key_get_syms_by_level(km, kc, 0, 0, &syms);
                for (int j = 0; j < n; j++) {
                    char nm[64];
                    xkb_keysym_get_name(syms[j], nm, sizeof(nm));
                    if (strcmp(nm, sc->xkb_name) == 0) { code = (uint32_t)kc; break; }
                }
                if (code) break;
            }
            if (!code) { printf("FAIL %s: no key produces %s on %s\n", sc->name, sc->xkb_name, layout_names[li]); g_failures++; continue; }
        }
        struct xkb_state *st = xkb_state_new(km);
        xkb_mod_mask_t depressed = 0;
        if (sc->mods & UI_MOD_SHIFT) depressed |= 1u << xkb_keymap_mod_get_index(km, XKB_MOD_NAME_SHIFT);
        if (sc->mods & UI_MOD_CMD) depressed |= 1u << xkb_keymap_mod_get_index(km, XKB_MOD_NAME_CTRL);
        if (sc->altgr) depressed |= 1u << xkb_keymap_mod_get_index(km, "Mod5"); // AltGr = ISO_Level3_Shift -> Mod5
        xkb_state_update_mask(st, depressed, 0, 0, 0, 0, 0);
        xkb_keysym_t sym = xkb_state_key_get_one_sym(st, (xkb_keycode_t)code);
        char name[64];
        xkb_keysym_get_name(sym, name, sizeof(name));
        int dead = sc->xkb_name[0] && strncmp(sc->xkb_name, "dead_", 5) == 0;
        int ok = 1;
        // 1. named keysym
        if (sc->xkb_name[0] && strcmp(name, sc->xkb_name) != 0) {
            printf("FAIL %s: keysym %s != table %s\n", sc->name, name, sc->xkb_name);
            ok = 0;
        }
        // 2. layout character (state utf32 for text, keysym utf32 for chord/dead)
        uint32_t want_ch = sc->layout_ch;
        uint32_t got_ch = (sc->chord || dead) ? xkb_keysym_to_utf32(sym) : xkb_state_key_get_utf32(st, (xkb_keycode_t)code);
        if (got_ch != want_ch) {
            printf("FAIL %s: layout char %u != table %u (keysym %s)\n", sc->name, got_ch, want_ch, name);
            ok = 0;
        }
        // 3. release identity: lowercased keysym utf32 vs the expected KEY_UP a
        uint32_t ident = xkb_keysym_to_utf32(sym);
        if (ident) {
            int32_t want_a = 0;
            for (uint32_t k = 0; k < 3u && sc->expect[k].kind != 0u; k++)
                if (sc->expect[k].kind == UI_EV_KEY_UP) want_a = sc->expect[k].a;
            if (want_a && lower32(ident) != want_a) {
                printf("FAIL %s: release identity %d != table %d\n", sc->name, lower32(ident), want_a);
                ok = 0;
            }
        }
        printf("%s %s\n", ok ? "PASS" : "FAIL", sc->name);
        if (!ok) g_failures++;
        xkb_state_unref(st);
    }
    printf("%s: %u scenarios, %d failures\n",
           g_failures ? "KEY TABLE VALIDATION FAILED" : "KEY TABLE VALIDATION OK",
           (unsigned)k_key_events_table_count, g_failures);
    return g_failures ? 1 : 0;
}
