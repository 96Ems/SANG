// SANG gamepad — Linux backend: evdev (/dev/input/event*), hot-plug by
// periodic rescan, FF_RUMBLE vibration. See gamepad.h for the contract.
//
// Devices are opened non-blocking, O_RDWR when possible (force feedback needs
// write access) and O_RDONLY otherwise (no rumble then). A rescan runs every
// SANG_EV_RESCAN_POLLS polls (about once per second at 60 fps): new event
// nodes that look like gamepads are opened into free slots, nodes that
// vanished are closed (read fails with ENODEV). Opening needs read permission
// on the node (usually group "input"); nodes that cannot be opened are
// skipped, so a session without permission simply sees zero gamepads.
// The devices are never grabbed: the desktop keeps seeing them.
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "gamepad.h"

#define SANG_EV_RESCAN_POLLS 64u
#define SANG_PATH_CAP 64u

typedef struct {
    int used;
    int fd;
    int writable;
    char path[SANG_PATH_CAP];
    SangPadRaw state;                  // persistent: events only arrive on change
    struct input_absinfo abs[ABS_CNT]; // captured at open, for normalization
    int has_ff;
    int ff_id;                         // uploaded FF_RUMBLE effect id, -1 when none
} PadDev;

static PadDev g_devs[SANG_GAMEPAD_MAX];
static uint64_t g_polls = 0u;

// evdev button code -> SANG_PAD_* bit, -1 when not a gamepad button.
static int button_bit(uint16_t code) {
    switch (code) {
        case BTN_SOUTH: return SANG_PAD_A;
        case BTN_EAST: return SANG_PAD_B;
        case BTN_NORTH: return SANG_PAD_X;
        case BTN_WEST: return SANG_PAD_Y;
        case BTN_TL: return SANG_PAD_LB;
        case BTN_TR: return SANG_PAD_RB;
        case BTN_SELECT: return SANG_PAD_BACK;
        case BTN_START: return SANG_PAD_START;
        case BTN_THUMBL: return SANG_PAD_LS;
        case BTN_THUMBR: return SANG_PAD_RS;
        default: return -1;
    }
}

// Normalizes an absolute axis to -32768..32767 using the absinfo captured at
// open; invert flips the direction (stick Y: up must be positive).
static int16_t norm_stick(const PadDev *d, uint16_t axis, int32_t value, int invert) {
    const struct input_absinfo *a = &d->abs[axis];
    if (a->maximum <= a->minimum) return 0;
    int64_t span = (int64_t)(a->maximum - a->minimum);
    int64_t v = (int64_t)(value - a->minimum) * 65535ll / span; // 0..65535
    if (invert) v = 65535ll - v;
    v -= 32768ll;
    if (v < -32768ll) v = -32768ll;
    if (v > 32767ll) v = 32767ll;
    return (int16_t)v;
}

// Normalizes a trigger axis to 0..65535 (rest = minimum = 0).
static uint16_t norm_trigger(const PadDev *d, uint16_t axis, int32_t value) {
    const struct input_absinfo *a = &d->abs[axis];
    if (a->maximum <= a->minimum) return 0u;
    int64_t v = (int64_t)(value - a->minimum) * 65535ll / (int64_t)(a->maximum - a->minimum);
    if (v < 0ll) v = 0ll;
    if (v > 65535ll) v = 65535ll;
    return (uint16_t)v;
}

// Applies one input event to the persistent slot state. Stick Y is inverted
// so that up is positive (XInput convention); hats map to the dpad bits.
static void apply_event(PadDev *d, const struct input_event *ev) {
    if (ev->type == EV_KEY) {
        int bit = button_bit(ev->code);
        if (bit >= 0) {
            if (ev->value) d->state.buttons |= (uint32_t)(1u << bit);
            else d->state.buttons &= ~(uint32_t)(1u << bit);
        }
    } else if (ev->type == EV_ABS) {
        switch (ev->code) {
            case ABS_X: d->state.left_x = norm_stick(d, ABS_X, ev->value, 0); break;
            case ABS_Y: d->state.left_y = norm_stick(d, ABS_Y, ev->value, 1); break;
            case ABS_RX: d->state.right_x = norm_stick(d, ABS_RX, ev->value, 0); break;
            case ABS_RY: d->state.right_y = norm_stick(d, ABS_RY, ev->value, 1); break;
            case ABS_Z: d->state.trigger_left = norm_trigger(d, ABS_Z, ev->value); break;
            case ABS_RZ: d->state.trigger_right = norm_trigger(d, ABS_RZ, ev->value); break;
            case ABS_HAT0X:
                d->state.buttons &= ~((uint32_t)(1u << SANG_PAD_DPAD_LEFT) | (uint32_t)(1u << SANG_PAD_DPAD_RIGHT));
                if (ev->value < 0) d->state.buttons |= (uint32_t)(1u << SANG_PAD_DPAD_LEFT);
                if (ev->value > 0) d->state.buttons |= (uint32_t)(1u << SANG_PAD_DPAD_RIGHT);
                break;
            case ABS_HAT0Y:
                d->state.buttons &= ~((uint32_t)(1u << SANG_PAD_DPAD_UP) | (uint32_t)(1u << SANG_PAD_DPAD_DOWN));
                if (ev->value < 0) d->state.buttons |= (uint32_t)(1u << SANG_PAD_DPAD_UP);
                if (ev->value > 0) d->state.buttons |= (uint32_t)(1u << SANG_PAD_DPAD_DOWN);
                break;
            default: break;
        }
    }
}

// Drains every pending event into the slot state. Returns 0 when the device
// is still there, -1 when it is gone (unplugged: ENODEV).
static int drain(PadDev *d) {
    struct input_event ev;
    for (;;) {
        ssize_t n = read(d->fd, &ev, sizeof ev);
        if (n == (ssize_t)sizeof ev) { apply_event(d, &ev); continue; }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
        if (n == 0) return 0;
        return -1;
    }
}

// True when the node looks like a gamepad: EV_KEY with a gamepad button and
// EV_ABS with X/Y axes (keyboards and mice are excluded).
static int looks_like_gamepad(int fd) {
    unsigned long evbits[(EV_CNT + 63) / 64] = {0};
    unsigned long keybits[(KEY_CNT + 63) / 64] = {0};
    unsigned long absbits[(ABS_CNT + 63) / 64] = {0};
    if (ioctl(fd, EVIOCGBIT(0, sizeof evbits), evbits) < 0) return 0;
    if (!(evbits[EV_KEY / 64] & (1ul << (EV_KEY % 64)))) return 0;
    if (!(evbits[EV_ABS / 64] & (1ul << (EV_ABS % 64)))) return 0;
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keybits), keybits) < 0) return 0;
    if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof absbits), absbits) < 0) return 0;
    int has_btn = (keybits[BTN_SOUTH / 64] & (1ul << (BTN_SOUTH % 64))) != 0;
    int has_xy = (absbits[ABS_X / 64] & (1ul << (ABS_X % 64))) &&
                 (absbits[ABS_Y / 64] & (1ul << (ABS_Y % 64)));
    return has_btn && has_xy;
}

static void close_slot(PadDev *d) {
    if (d->used) {
        close(d->fd);
        memset(d, 0, sizeof *d);
        d->fd = -1;
        d->ff_id = -1;
    }
}

// Scans /dev/input for new gamepads and opens them into free slots.
static void rescan(void) {
    DIR *dir = opendir("/dev/input");
    if (dir == NULL) return;
    struct dirent *de;
    char path[SANG_PATH_CAP];
    while ((de = readdir(dir)) != NULL) {
        if (strncmp(de->d_name, "event", 5) != 0) continue;
        snprintf(path, sizeof path, "/dev/input/%s", de->d_name);
        int known = 0;
        for (uint64_t i = 0; i < SANG_GAMEPAD_MAX; i++) {
            if (g_devs[i].used && strcmp(g_devs[i].path, path) == 0) known = 1;
        }
        if (known) continue;
        int fd = open(path, O_RDWR | O_NONBLOCK);
        int writable = 1;
        if (fd < 0) { fd = open(path, O_RDONLY | O_NONBLOCK); writable = 0; }
        if (fd < 0) continue;
        if (!looks_like_gamepad(fd)) { close(fd); continue; }
        int slot = -1;
        for (uint64_t i = 0; i < SANG_GAMEPAD_MAX; i++) {
            if (!g_devs[i].used) { slot = (int)i; break; }
        }
        if (slot < 0) { close(fd); continue; }
        PadDev *d = &g_devs[slot];
        memset(d, 0, sizeof *d);
        d->used = 1;
        d->fd = fd;
        d->writable = writable;
        d->ff_id = -1;
        strncpy(d->path, path, SANG_PATH_CAP - 1u);
        for (int a = 0; a < ABS_CNT; a++) {
            if (ioctl(fd, EVIOCGABS(a), &d->abs[a]) < 0) memset(&d->abs[a], 0, sizeof d->abs[a]);
        }
        unsigned long ffbits[(FF_CNT + 63) / 64] = {0};
        if (writable && ioctl(fd, EVIOCGBIT(EV_FF, sizeof ffbits), ffbits) >= 0 &&
            (ffbits[FF_RUMBLE / 64] & (1ul << (FF_RUMBLE % 64)))) {
            d->has_ff = 1;
        }
        if (drain(d) < 0) { close_slot(d); continue; } // sync with current state
    }
    closedir(dir);
}

int sang_gamepad_device_open(void) {
    for (uint64_t i = 0; i < SANG_GAMEPAD_MAX; i++) close_slot(&g_devs[i]);
    g_polls = 0u;
    rescan();
    return 1; // the backend runs, even with zero devices plugged
}

void sang_gamepad_device_close(void) {
    for (uint64_t i = 0; i < SANG_GAMEPAD_MAX; i++) close_slot(&g_devs[i]);
}

uint64_t sang_gamepad_device_poll(SangPadRaw *out, uint64_t cap) {
    if (cap > SANG_GAMEPAD_MAX) cap = SANG_GAMEPAD_MAX;
    for (uint64_t i = 0; i < cap; i++) memset(&out[i], 0, sizeof out[i]);
    g_polls += 1u;
    if (g_polls % SANG_EV_RESCAN_POLLS == 1u) rescan();
    uint64_t count = 0u;
    for (uint64_t i = 0; i < SANG_GAMEPAD_MAX; i++) {
        PadDev *d = &g_devs[i];
        if (!d->used) continue;
        if (drain(d) < 0) { close_slot(d); continue; } // unplugged
        if (i < cap) {
            out[i] = d->state;
            out[i].connected = 1u;
        }
        count += 1u;
    }
    return count;
}

int sang_gamepad_device_rumble(uint64_t index, uint16_t low, uint16_t high) {
    if (index >= SANG_GAMEPAD_MAX) return 0;
    PadDev *d = &g_devs[index];
    if (!d->used || !d->has_ff) return 0;
    if (low == 0u && high == 0u) {
        if (d->ff_id < 0) return 1; // nothing playing: already silent
        struct input_event ev;
        memset(&ev, 0, sizeof ev);
        ev.type = EV_FF;
        ev.code = (uint16_t)d->ff_id;
        ev.value = 0;
        return write(d->fd, &ev, sizeof ev) == (ssize_t)sizeof ev ? 1 : 0;
    }
    struct ff_effect eff;
    memset(&eff, 0, sizeof eff);
    eff.type = FF_RUMBLE;
    eff.id = (int16_t)d->ff_id; // -1: the kernel assigns a fresh id
    eff.u.rumble.strong_magnitude = low;  // low-frequency (strong) motor
    eff.u.rumble.weak_magnitude = high;   // high-frequency (weak) motor
    eff.replay.length = 60000u; // ms; stopped explicitly by a (0, 0) call
    eff.replay.delay = 0u;
    if (ioctl(d->fd, EVIOCSFF, &eff) < 0) return 0;
    d->ff_id = eff.id;
    struct input_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = EV_FF;
    ev.code = (uint16_t)eff.id;
    ev.value = 1;
    return write(d->fd, &ev, sizeof ev) == (ssize_t)sizeof ev ? 1 : 0;
}