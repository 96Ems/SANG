#include "pkg/ui/linux/text_linux.c"
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
float ui_text_measure(UiText *t, float scale, const uint8_t *text, uint64_t text_len, float size_pt, uint32_t weight, const uint8_t *family, uint64_t family_len);
void ui_text_test_note_face(const UiText *t, uint32_t face, const uint8_t *spec, uint64_t spec_len, uint32_t weight, bool registered);

static void bind_face(UiText *t, const char *font) {
    if (!ui_text_register_face(t, 20u, (const uint8_t *)font, strlen(font), 0u)) return;
    ui_text_test_note_face(t, 20u, (const uint8_t *)font, strlen(font), 0u, true);
}
static float mw(UiText *t, float sc, const char *s, uint64_t n, float pt) {
    return ui_text_measure(t, sc, (const uint8_t *)s, n, pt, 20u, NULL, 0u);
}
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
// The ordinary-word path of HostText.wrap, including its trailing-space rule.
static uint32_t host_lines(UiText *t, float sc, const char *text, float pt, float lim) {
    uint64_t len = strlen(text), w0 = 0u, spaces = 0u;
    float space_w = mw(t, sc, " ", 1u, pt), cur = 0.0f;
    uint32_t lines = 1u;
    for (uint64_t i = 0; i <= len; i++) {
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
static uint32_t native_lines(UiText *t, SizedFont *f, SizedFont *fb, const char *text, float box_w) {
    float pw = 0.0f;
    uint32_t n = shape(t, f, fb, (const uint8_t *)text, (uint32_t)strlen(text), &pw);
    uint32_t start = 0u, lines = 0u;
    while (start < n) {
        WrapBreak b = wrapped_break(t, (const uint8_t *)text, 0u, n, start, box_w);
        if (b.next <= start) return 1000u;
        lines++;
        start = b.next;
    }
    return lines;
}
static int check_wrap(const char *font, float sc) {
    const char *text = "Adds to each hit carried before the percentages. Does not count for burning and acid. 25 at most.";
    const char *marker = "percentages.";
    const char *hit = strstr(text, marker);
    if (!hit) return 10;
    uint64_t prefix = (uint64_t)(hit - text) + strlen(marker);
    float pt = 11.5f;
    UiText *t = ui_text_create(sc);
    if (!t) return 11;
    bind_face(t, font);
    float prefix_w = mw(t, sc, text, prefix, pt);
    float space_w = mw(t, sc, " ", 1u, pt);
    float lim = prefix_w + 0.5f * space_w;
    uint32_t expected = host_lines(t, sc, text, pt, lim);
    uint16_t sm = (uint16_t)llround((double)pt * 16.0);
    SizedFont *f = get_font(t, 20u, sm);
    SizedFont *fb = get_font(t, FALLBACK_SLOT, sm);
    uint32_t actual = native_lines(t, f, fb, text, lim * sc);
    printf("wrap scale=%.3f prefix=%.6f space=%.6f lim=%.6f expected=%u actual=%u\n",
           sc, prefix_w, space_w, lim, expected, actual);
    ui_text_destroy(t);
    return expected == actual ? 0 : 20;
}
static int check_cache(const char *font) {
    const char *text = "MMMM";
    float scales[] = {0.8f, 1.0f, 1.01f, 1.2f, 1.6f};
    UiText *cached = ui_text_create(1.0f);
    if (!cached) return 30;
    bind_face(cached, font);
    int rc = 0;
    for (unsigned i = 0; i < sizeof(scales)/sizeof(scales[0]); i++) {
        float sc = scales[i];
        float got = ui_text_measure(cached, sc, (const uint8_t *)text, 4u, 11.5f, 20u, NULL, 0u);
        UiText *fresh = ui_text_create(sc);
        if (!fresh) return 31;
        bind_face(fresh, font);
        float want = ui_text_measure(fresh, sc, (const uint8_t *)text, 4u, 11.5f, 20u, NULL, 0u);
        printf("cache scale=%.3f got=%.9f want=%.9f\n", sc, got, want);
        if (fabsf(got - want) > 0.0001f) rc = 32;
        ui_text_destroy(fresh);
    }
    ui_text_destroy(cached);
    return rc;
}
int main(int argc, char **argv) {
    const char *font = argc > 1 ? argv[1] : NULL;
    if (!font) return 2;
    float scales[] = {0.8f, 1.0f, 1.2f, 1.6f};
    int rc = 0;
    for (unsigned i = 0; i < sizeof(scales)/sizeof(scales[0]); i++) {
        int one = check_wrap(font, scales[i]);
        if (one != 0) rc = one;
    }
    int cache_rc = check_cache(font);
    if (cache_rc != 0) rc = cache_rc;
    printf("RESULT rc=%d\n", rc);
    return rc;
}
