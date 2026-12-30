// SANG gamepad — Windows backend: XInput, loaded at runtime (xinput1_4,
// xinput1_3, xinput9_1_0) so no import library is needed and a system
// without XInput simply reports zero devices. Hot-plug is native:
// XInputGetState reports ERROR_DEVICE_NOT_CONNECTED for empty slots.
//
// NOTE: this file is compiled only on Windows (package.blood windows
// c_sources). It has NOT been compiled or tested on the Linux reference
// workspace; the Linux backend (gamepad_linux.c) is the validated one.
#ifdef _WIN32

#include <windows.h>
#include <string.h>

#include "gamepad.h"

// Minimal XInput declarations (avoids depending on the SDK header).
typedef struct {
    WORD wButtons;
    BYTE bLeftTrigger;
    BYTE bRightTrigger;
    SHORT sThumbLX;
    SHORT sThumbLY;
    SHORT sThumbRX;
    SHORT sThumbRY;
} SangXInputGamepad;

typedef struct {
    DWORD dwPacketNumber;
    SangXInputGamepad Gamepad;
} SangXInputState;

typedef struct {
    WORD wLeftMotorSpeed;
    WORD wRightMotorSpeed;
} SangXInputVibration;

typedef DWORD(WINAPI *SangXInputGetStateFn)(DWORD, SangXInputState *);
typedef DWORD(WINAPI *SangXInputSetStateFn)(DWORD, SangXInputVibration *);

#define SANG_XB_DPAD_UP 0x0001u
#define SANG_XB_DPAD_DOWN 0x0002u
#define SANG_XB_DPAD_LEFT 0x0004u
#define SANG_XB_DPAD_RIGHT 0x0008u
#define SANG_XB_START 0x0010u
#define SANG_XB_BACK 0x0020u
#define SANG_XB_LTHUMB 0x0040u
#define SANG_XB_RTHUMB 0x0080u
#define SANG_XB_LSHOULDER 0x0100u
#define SANG_XB_RSHOULDER 0x0200u
#define SANG_XB_A 0x1000u
#define SANG_XB_B 0x2000u
#define SANG_XB_X 0x4000u
#define SANG_XB_Y 0x8000u

static HMODULE g_dll = NULL;
static SangXInputGetStateFn g_get_state = NULL;
static SangXInputSetStateFn g_set_state = NULL;
static int g_tried = 0;

int sang_gamepad_device_open(void) {
    if (g_tried) return g_get_state != NULL ? 1 : 0;
    g_tried = 1;
    const char *names[3] = { "xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll" };
    for (int i = 0; i < 3; i++) {
        g_dll = LoadLibraryA(names[i]);
        if (g_dll != NULL) break;
    }
    if (g_dll == NULL) return 0;
    g_get_state = (SangXInputGetStateFn)GetProcAddress(g_dll, "XInputGetState");
    g_set_state = (SangXInputSetStateFn)GetProcAddress(g_dll, "XInputSetState");
    if (g_get_state == NULL) {
        FreeLibrary(g_dll);
        g_dll = NULL;
        return 0;
    }
    return 1;
}

void sang_gamepad_device_close(void) {
    if (g_dll != NULL) { FreeLibrary(g_dll); g_dll = NULL; }
    g_get_state = NULL;
    g_set_state = NULL;
    g_tried = 0;
}

uint64_t sang_gamepad_device_poll(SangPadRaw *out, uint64_t cap) {
    if (cap > SANG_GAMEPAD_MAX) cap = SANG_GAMEPAD_MAX;
    for (uint64_t i = 0; i < cap; i++) memset(&out[i], 0, sizeof out[i]);
    if (g_get_state == NULL) return 0u;
    uint64_t count = 0u;
    for (uint64_t i = 0; i < cap; i++) {
        SangXInputState st;
        memset(&st, 0, sizeof st);
        if (g_get_state((DWORD)i, &st) != ERROR_SUCCESS) continue;
        SangPadRaw *s = &out[i];
        s->connected = 1u;
        WORD b = st.Gamepad.wButtons;
        if (b & SANG_XB_A) s->buttons |= (1u << SANG_PAD_A);
        if (b & SANG_XB_B) s->buttons |= (1u << SANG_PAD_B);
        if (b & SANG_XB_X) s->buttons |= (1u << SANG_PAD_X);
        if (b & SANG_XB_Y) s->buttons |= (1u << SANG_PAD_Y);
        if (b & SANG_XB_LSHOULDER) s->buttons |= (1u << SANG_PAD_LB);
        if (b & SANG_XB_RSHOULDER) s->buttons |= (1u << SANG_PAD_RB);
        if (b & SANG_XB_BACK) s->buttons |= (1u << SANG_PAD_BACK);
        if (b & SANG_XB_START) s->buttons |= (1u << SANG_PAD_START);
        if (b & SANG_XB_LTHUMB) s->buttons |= (1u << SANG_PAD_LS);
        if (b & SANG_XB_RTHUMB) s->buttons |= (1u << SANG_PAD_RS);
        if (b & SANG_XB_DPAD_UP) s->buttons |= (1u << SANG_PAD_DPAD_UP);
        if (b & SANG_XB_DPAD_DOWN) s->buttons |= (1u << SANG_PAD_DPAD_DOWN);
        if (b & SANG_XB_DPAD_LEFT) s->buttons |= (1u << SANG_PAD_DPAD_LEFT);
        if (b & SANG_XB_DPAD_RIGHT) s->buttons |= (1u << SANG_PAD_DPAD_RIGHT);
        s->left_x = st.Gamepad.sThumbLX;
        s->left_y = st.Gamepad.sThumbLY;
        s->right_x = st.Gamepad.sThumbRX;
        s->right_y = st.Gamepad.sThumbRY;
        s->trigger_left = (uint16_t)((uint16_t)st.Gamepad.bLeftTrigger * 257u);
        s->trigger_right = (uint16_t)((uint16_t)st.Gamepad.bRightTrigger * 257u);
        count += 1u;
    }
    return count;
}

int sang_gamepad_device_rumble(uint64_t index, uint16_t low, uint16_t high) {
    if (index >= SANG_GAMEPAD_MAX || g_set_state == NULL) return 0;
    SangXInputVibration v;
    v.wLeftMotorSpeed = (WORD)(low >> 8);   // low-frequency (strong) motor
    v.wRightMotorSpeed = (WORD)(high >> 8); // high-frequency (weak) motor
    return g_set_state((DWORD)index, &v) == ERROR_SUCCESS ? 1 : 0;
}

#endif