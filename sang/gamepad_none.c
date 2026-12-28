// SANG gamepad — systems without a backend yet: the device open fails and
// the host reports zero gamepads. Blood-side injection (gamepads_inject)
// keeps working for tests on any system.
#include "gamepad.h"

int sang_gamepad_device_open(void) { return 0; }

void sang_gamepad_device_close(void) {}

uint64_t sang_gamepad_device_poll(SangPadRaw *out, uint64_t cap) {
    (void)out;
    (void)cap;
    return 0u;
}

int sang_gamepad_device_rumble(uint64_t index, uint16_t low, uint16_t high) {
    (void)index;
    (void)low;
    (void)high;
    return 0;
}