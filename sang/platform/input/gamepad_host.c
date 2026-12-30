// SANG gamepad — portable host (package sang.platform.input, FFI C). Owns the slot table,
// the hot-plug generation counter and the FFI transport; the system backend
// (gamepad_linux.c / gamepad_win.c / gamepad_none.c) brings the devices.
// Everything runs on the main thread; no allocation, no lock, and no view
// crosses the FFI: every value is a plain u64.
//
// FFI transport: sang_gamepad_poll() polls the backend and returns the
// connected count; sang_gamepad_slot_word(slot, word) reads back one packed
// word of one slot (word 0..2), decoded in Blood by gamepad.blood:
//   word 0: buttons (bits 0..31) | connected (bit 32)
//   word 1: left_x | left_y | right_x | right_y (16 bits each, two's complement)
//   word 2: trigger_left (bits 0..15) | trigger_right (bits 16..31)
#include <string.h>

#include "gamepad.h"

static SangPadRaw g_slots[SANG_GAMEPAD_MAX];
static uint64_t g_generation = 1u;
static uint32_t g_mask = 0u;
static int g_open = 0;
static uint64_t g_polls = 0u;

static_assert(sizeof(SangPadRaw) == 20u, "SangPadRaw layout must stay 20 bytes");

// Packs one word of one slot (word 0..2, see the layout above).
static uint64_t pack_word(const SangPadRaw *s, uint64_t word) {
    switch (word) {
        case 0u:
            return (uint64_t)s->buttons | ((uint64_t)(s->connected & 1u) << 32);
        case 1u:
            return ((uint64_t)(uint16_t)s->left_x)
                | ((uint64_t)(uint16_t)s->left_y << 16)
                | ((uint64_t)(uint16_t)s->right_x << 32)
                | ((uint64_t)(uint16_t)s->right_y << 48);
        case 2u:
            return (uint64_t)s->trigger_left | ((uint64_t)s->trigger_right << 16);
        default:
            return 0u;
    }
}

// Polls the backend, updates the slot table and the hot-plug generation,
// and returns the number of connected devices. Reads back through
// sang_gamepad_slot_word.
uint64_t sang_gamepad_poll(void) {
    g_polls += 1u;
    if (!g_open) {
        // Retry the backend open about every 256 polls: a system without a
        // backend keeps reporting zero gamepads at almost no cost.
        if (g_polls % 256u != 1u) return 0u;
        g_open = sang_gamepad_device_open() ? 1 : 0;
        if (!g_open) return 0u;
    }
    SangPadRaw fresh[SANG_GAMEPAD_MAX];
    memset(fresh, 0, sizeof fresh);
    uint64_t count = sang_gamepad_device_poll(fresh, SANG_GAMEPAD_MAX);
    uint32_t mask = 0u;
    for (uint64_t i = 0; i < SANG_GAMEPAD_MAX; i++) {
        if (fresh[i].connected) mask |= (uint32_t)(1u << i);
    }
    if (mask != g_mask) {
        g_mask = mask;
        g_generation += 1u; // hot-plug: a device appeared or disappeared
    }
    memcpy(g_slots, fresh, sizeof g_slots);
    return count;
}

// One packed word (0..2) of one slot; 0 when out of range.
uint64_t sang_gamepad_slot_word(uint64_t slot, uint64_t word) {
    if (slot >= SANG_GAMEPAD_MAX || word > 2u) return 0u;
    return pack_word(&g_slots[slot], word);
}

// Generation counter: bumped on every connect/disconnect (hot-plug).
uint64_t sang_gamepad_generation(void) {
    return g_generation;
}

// Rumble one slot; low/high in 0..65535 (clamped here). Returns 1 when sent.
uint64_t sang_gamepad_rumble(uint64_t index, uint64_t low, uint64_t high) {
    if (index >= SANG_GAMEPAD_MAX) return 0u;
    if (!g_slots[index].connected) return 0u;
    uint64_t lo = low > 65535u ? 65535u : low;
    uint64_t hi = high > 65535u ? 65535u : high;
    return sang_gamepad_device_rumble(index, (uint16_t)lo, (uint16_t)hi) ? 1u : 0u;
}