// Headless regression probe for the Windows DirectWrite text engine (win/text_win.c):
// native wrapped line breaks must match the host wrap rule at every scale, and the
// shaped-glyph width cache must keep close scales distinct. No window is created
// and no glyph is rasterized: DirectWrite shaping only.
#include "text_win.c"
#include <stdio.h>
#include <string.h>
#include <math.h>

// Width of one string in points through the public measure entry (slot 0 = Segoe UI).
static float mw(UiText *t, float sc, const char *s, uint64_t n, float pt) {
    return ui_text_measure(t, sc, (const uint8_t *)s, n, pt, 0u, NULL, 0u);
}

// The ordinary-word path of HostText.wrap, including its trailing-space rule:
// a run of spaces that would cross the limit breaks after the word that just fit.
static void host_break_spaces(uint64_t spaces, float space_w, float lim, float tail_w,
                              float *cur_w, uint32_t *lines) {
    if (spaces == 0u) return;
    float gap = space_w * (float)spaces;
    if (!(*cur_w + gap + tail_w > lim)) { *cur_w += gap; return; }
    uint64_t rem = spaces;
    while (rem > 0u) {
        uint64_t fit_sp;
        float room = fmaxf(lim - *cur_w, 0.0f);
        if (space_w > 0.0f) fit_sp = room >= space_w * (float)rem ? rem : (uint64_t)(room / space_w);
        else fit_sp = rem;
        if (fit_sp > 0u) { *cur_w += space_w * (float)(fit_sp - 1u); rem -= fit_sp; }
        else rem -= 1u;
        (*lines)++;
        *cur_w = 0.0f;
        if (rem == 0u || !(space_w * (float)rem + tail_w > lim)) break;
    }
    *cur_w = space_w * (float)rem;
}

static uint32_t host_lines(UiText *t, float sc, const char *text, float pt, float lim) {
    uint64_t len = strlen(text), w0 = 0u, spaces = 0u;
    float space_w = mw(t, sc, " ", 1u, pt), cur = 0.0f;
    uint32_t lines = 1u;
    for (uint64_t i = 0u; i <= len; i++) {
        if (i != len && text[i] != ' ') continue;
        float ww = mw(t, sc, text + w0, i - w0, pt);
        host_break_spaces(spaces, space_w, lim, ww, &cur, &lines);
        spaces = 0u;
        if (cur > 0.0f) cur += ww;
        else cur = ww;
        if (i < len) { spaces = 1u; w0 = i + 1u; }
    }
    host_break_spaces(spaces, space_w, lim, 0.0f, &cur, &lines);
    return lines;
}

// Line count the native drawer produces for the same paragraph and box.
static uint32_t native_lines(UiText *t, const char *text, float em_px, float box_w) {
    const ShapedGlyph *glyphs = NULL;
    float pw = 0.0f;
    uint32_t n = shape_cached(t, 0u, (const uint8_t *)text, (uint32_t)strlen(text), em_px, t->scale, &glyphs, &pw);
    uint32_t start = 0u, lines = 0u;
    while (start < n) {
        WinWrapBreak b = win_wrapped_break(glyphs, n, start, box_w);
        if (b.next <= start) return 1000u;
        lines++;
        start = b.next;
    }
    return lines;
}

// The break rule itself, on a synthetic glyph run, independent of font metrics.
static int check_break_order(void) {
    ShapedGlyph g[7];
    memset(g, 0, sizeof g);
    const float advs[7] = {5.0f, 5.0f, 3.0f, 5.0f, 5.0f, 3.0f, 5.0f};
    for (uint32_t i = 0u; i < 7u; i++) {
        g[i].adv = advs[i];
        g[i].u16_cluster = (i == 2u || i == 5u) ? UI_CLUSTER_SPACE : 0u;
    }
    // Box 12: "aa" (10) fits, the trailing space (3) crosses it. The break must
    // land on that space (end=2, next=3): the word that fit keeps the line and
    // the space is consumed. Testing the advance before recording the space
    // would lose the break opportunity.
    WinWrapBreak b1 = win_wrapped_break(g, 7u, 0u, 12.0f);
    if (b1.end != 2u || b1.next != 3u) return 40;
    // Box 13: the space fits exactly; the next word overflows. Same break.
    WinWrapBreak b2 = win_wrapped_break(g, 7u, 0u, 13.0f);
    if (b2.end != 2u || b2.next != 3u) return 41;
    // Box 23: "aa bb" (23) fits exactly; the second space crosses. Break there.
    WinWrapBreak b3 = win_wrapped_break(g, 7u, 0u, 23.0f);
    if (b3.end != 5u || b3.next != 6u) return 42;
    // No space before the overflow: hard break at the overflowing glyph.
    ShapedGlyph h[4];
    memset(h, 0, sizeof h);
    for (uint32_t i = 0u; i < 4u; i++) h[i].adv = 5.0f;
    WinWrapBreak b4 = win_wrapped_break(h, 4u, 0u, 12.0f);
    if (b4.end != 2u || b4.next != 2u) return 43;
    // Everything fits: one line to the end.
    WinWrapBreak b5 = win_wrapped_break(g, 7u, 0u, 100.0f);
    if (b5.end != 7u || b5.next != 7u) return 44;
    return 0;
}

static int check_wrap(float sc) {
    const char *text = "Adds to each hit carried before the percentages. Does not count for burning and acid. 25 at most.";
    const char *marker = "percentages.";
    const char *hit = strstr(text, marker);
    if (!hit) return 10;
    uint64_t prefix = (uint64_t)(hit - text) + strlen(marker);
    float pt = 11.5f;
    UiText *t = ui_text_create(sc);
    if (!t) return 11;
    if (!t->slots[0].set) { ui_text_destroy(t); return 12; }
    // Limit set so the space after "percentages." straddles the box edge: the
    // trailing-space rule decides whether that space breaks after the word.
    float prefix_w = mw(t, sc, text, prefix, pt);
    float space_w = mw(t, sc, " ", 1u, pt);
    float lim = prefix_w + 0.5f * space_w;
    uint32_t expected = host_lines(t, sc, text, pt, lim);
    uint32_t actual = native_lines(t, text, pt * sc, lim * sc);
    printf("wrap scale=%.3f prefix=%.6f space=%.6f lim=%.6f expected=%u actual=%u\n",
           sc, prefix_w, space_w, lim, expected, actual);
    ui_text_destroy(t);
    return expected == actual ? 0 : 20;
}

// The width cache of one UiText must answer like a fresh UiText at each scale,
// including scales close enough to share a quantized em (1.0 vs 1.01).
static int check_cache(void) {
    const char *text = "MMMM";
    float scales[] = {0.8f, 1.0f, 1.01f, 1.2f, 1.6f};
    UiText *cached = ui_text_create(1.0f);
    if (!cached) return 30;
    if (!cached->slots[0].set) { ui_text_destroy(cached); return 33; }
    int rc = 0;
    for (unsigned i = 0u; i < sizeof(scales) / sizeof(scales[0]); i++) {
        float sc = scales[i];
        float got = ui_text_measure(cached, sc, (const uint8_t *)text, 4u, 11.5f, 0u, NULL, 0u);
        UiText *fresh = ui_text_create(sc);
        if (!fresh) { ui_text_destroy(cached); return 31; }
        float want = ui_text_measure(fresh, sc, (const uint8_t *)text, 4u, 11.5f, 0u, NULL, 0u);
        printf("cache scale=%.3f got=%.9f want=%.9f\n", sc, got, want);
        if (fabsf(got - want) > 0.0001f) rc = 32;
        ui_text_destroy(fresh);
    }
    ui_text_destroy(cached);
    return rc;
}

int main(void) {
    int rc = check_break_order();
    float scales[] = {0.8f, 1.0f, 1.2f, 1.6f};
    for (unsigned i = 0u; i < sizeof(scales) / sizeof(scales[0]); i++) {
        int one = check_wrap(scales[i]);
        if (one != 0 && rc == 0) rc = one;
    }
    int cache_rc = check_cache();
    if (cache_rc != 0 && rc == 0) rc = cache_rc;
    printf("RESULT rc=%d\n", rc);
    return rc;
}
