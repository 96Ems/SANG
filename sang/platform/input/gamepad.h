// SANG gamepad — the line between the portable host (gamepad_host.c) and the
// input of one system (gamepad_linux.c evdev, gamepad_win.c XInput,
// gamepad_none.c stub). A new system brings one file that implements the
// device functions below; nothing else of the gamepad changes.
// All calls happen on the main thread; the host never allocates per poll.
#ifndef SANG_GAMEPAD_H
#define SANG_GAMEPAD_H

#include <stdint.h>

// Maximum number of gamepad slots exposed to Blood.
#define SANG_GAMEPAD_MAX 4u

// Button bit positions, identical on every system (XInput order). The raw
// state carries one bit per button in `buttons`.
enum {
    SANG_PAD_A = 0u,
    SANG_PAD_B = 1u,
    SANG_PAD_X = 2u,
    SANG_PAD_Y = 3u,
    SANG_PAD_LB = 4u,
    SANG_PAD_RB = 5u,
    SANG_PAD_BACK = 6u,
    SANG_PAD_START = 7u,
    SANG_PAD_LS = 8u,
    SANG_PAD_RS = 9u,
    SANG_PAD_DPAD_UP = 10u,
    SANG_PAD_DPAD_DOWN = 11u,
    SANG_PAD_DPAD_LEFT = 12u,
    SANG_PAD_DPAD_RIGHT = 13u
};

// Raw state of one slot, before dead zones. Axes follow the XInput
// convention: sticks in -32768..32767 with up/right positive, triggers in
// 0..65535. Mirrored in Blood as gamepad.blood GamepadRaw (a pure Blood type
// used for injection); the FFI transport packs this struct into u64 words
// (see gamepad_host.c).
typedef struct {
    uint32_t buttons;                         // bit mask over SANG_PAD_*
    int16_t left_x, left_y, right_x, right_y; // -32768..32767, up/right positive
    uint16_t trigger_left, trigger_right;     // 0..65535
    uint32_t connected;                       // 1 when a device occupies the slot
} SangPadRaw;

// --- Implemented by the system backend, called by the host (main thread) ---

// Prepares the backend and scans for devices. Returns 1 when the backend
// runs (even with zero devices plugged), 0 when unavailable on this system.
int sang_gamepad_device_open(void);
void sang_gamepad_device_close(void);

// Fills out[0..cap) with the current raw state of every slot (zeroed for
// empty slots) and returns the number of connected devices. Hot-plug: the
// backend notices connections and disconnections between calls.
uint64_t sang_gamepad_device_poll(SangPadRaw *out, uint64_t cap);

// Rumble one slot; low is the low-frequency (strong) motor, high the
// high-frequency (weak) one, both 0..65535; (0, 0) stops.
// Returns 1 when the request was sent, 0 when the slot is empty or rumble
// is unsupported by the device.
int sang_gamepad_device_rumble(uint64_t index, uint16_t low, uint16_t high);

#endif