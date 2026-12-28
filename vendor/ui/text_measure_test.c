#include "pkg/ui/linux/wgpu_linux.c"
void ui_text_test_note_face(const UiText *t, uint32_t face, const uint8_t *spec, uint64_t spec_len, uint32_t weight, bool registered) {
    ui_measure_note_face(t, face, spec, spec_len, weight, registered);
}
