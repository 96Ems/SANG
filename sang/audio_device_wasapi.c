// SANG audio — Windows output (WASAPI, shared mode, event-driven buffer).
//
// Implements audio_device.h for Windows. open prepares a 48 kHz float stereo
// output on the default render device, start begins to pull blocks from the
// device thread, close joins that thread. The buffer is event-driven
// (AUDCLNT_STREAMFLAGS_EVENTCALLBACK + SetEventHandle): the thread waits on
// the event and writes exactly one SANG_AUDIO_BLOCK block per wake-up, like
// audio_alsa.c writes full blocks — the mixer never advances partially.
//
// Shared mode plays the device mix format; this device requires it to be
// 48 kHz / 32-bit float / stereo (the standard Windows mix format). On a
// machine whose mix format differs, open fails cleanly (returns 0, nothing
// left to clean) and the host falls back to null mode: no crash, and no
// resampler smuggled into the real-time path.
//
// The default device is watched through IMMNotificationClient: when it
// changes, the thread re-opens the stream on the new default device with the
// same latency. If the new device cannot be opened, the thread stops and
// close() still joins cleanly.
//
// COM: open initializes COM on the calling thread (COINIT_MULTITHREADED) and
// the device thread initializes it too; close undoes what open did.
//
// GUIDs: the SDK declares the WASAPI GUIDs extern in mmdeviceapi.h and
// audioclient.h, and their definitions live in uuid.lib, which the Blood
// package Link does not use. initguid.h does not help here (those headers do
// not define their GUIDs through DEFINE_GUID under the Microsoft SDK), so the
// public constant values are defined below with internal linkage: no SDK
// library needed, no duplicate-symbol risk. Values from the public SDK
// headers (also mirrored in the Wine headers).
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <mmreg.h>
#include <objbase.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <stdatomic.h>
#include <string.h>
#include "audio_device.h"

static const GUID sang_clsid_mmdevice_enumerator =
    { 0xBCDE0395u, 0xE52Fu, 0x467Cu, { 0x8Eu, 0x3Du, 0xC4u, 0x57u, 0x92u, 0x91u, 0x69u, 0x2Eu } };
static const GUID sang_iid_immdevice_enumerator =
    { 0xA95664D2u, 0x9614u, 0x4F35u, { 0xA7u, 0x46u, 0xDEu, 0x8Du, 0xB6u, 0x36u, 0x17u, 0xE6u } };
static const GUID sang_iid_audio_client =
    { 0x1CB9AD4Cu, 0xDBFAu, 0x4C32u, { 0xB1u, 0x78u, 0xC2u, 0xF5u, 0x68u, 0xA7u, 0x03u, 0xB2u } };
static const GUID sang_iid_audio_render_client =
    { 0xF294ACFCu, 0x3146u, 0x4483u, { 0xA7u, 0xBFu, 0xADu, 0xDCu, 0xA7u, 0xC2u, 0x60u, 0xE2u } };
static const GUID sang_iid_immnotification_client =
    { 0x7991EEC9u, 0x7E89u, 0x4D85u, { 0x83u, 0x90u, 0x6Cu, 0x70u, 0x3Cu, 0xECu, 0x60u, 0xC0u } };
static const GUID sang_iid_unknown =
    { 0x00000000u, 0x0000u, 0x0000u, { 0xC0u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x46u } };

typedef struct {
    const IMMNotificationClientVtbl *lpVtbl;
    LONG refs;
} SangNotify;

static struct {
    IMMDeviceEnumerator *enumerator;
    IMMDevice *device;
    IAudioClient *client;
    IAudioRenderClient *render;
    HANDLE event;
    HANDLE thread;
    WAVEFORMATEX *mix;              /* CoTaskMemAlloc'd by GetMixFormat */
    UINT32 buffer_frames;
    uint64_t latency_us;
    _Atomic int running;
    _Atomic int reopen;             /* default device changed */
    int com_init;                   /* open initialized COM on its thread */
    int started;
} g_wasapi;

static SangNotify g_notify;

/* --- IMMNotificationClient sink: only the default-device change matters --- */

static HRESULT STDMETHODCALLTYPE sang_notify_query_interface(IMMNotificationClient *This, REFIID riid, void **ppv) {
    if (ppv == NULL) { return E_POINTER; }
    if (IsEqualGUID(riid, &sang_iid_unknown) || IsEqualGUID(riid, &sang_iid_immnotification_client)) {
        *ppv = This;
        InterlockedIncrement(&((SangNotify *)This)->refs);
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE sang_notify_add_ref(IMMNotificationClient *This) {
    return (ULONG)InterlockedIncrement(&((SangNotify *)This)->refs);
}
static ULONG STDMETHODCALLTYPE sang_notify_release(IMMNotificationClient *This) {
    return (ULONG)InterlockedDecrement(&((SangNotify *)This)->refs);
}
static HRESULT STDMETHODCALLTYPE sang_notify_state_changed(IMMNotificationClient *This, LPCWSTR id, DWORD state) {
    (void)This; (void)id; (void)state;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sang_notify_added(IMMNotificationClient *This, LPCWSTR id) {
    (void)This; (void)id;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sang_notify_removed(IMMNotificationClient *This, LPCWSTR id) {
    (void)This; (void)id;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sang_notify_default_changed(IMMNotificationClient *This, EDataFlow flow, ERole role, LPCWSTR id) {
    (void)This; (void)id;
    if (flow == eRender && role == eConsole) {
        atomic_store_explicit(&g_wasapi.reopen, 1, memory_order_release);
    }
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE sang_notify_property_changed(IMMNotificationClient *This, LPCWSTR id, const PROPERTYKEY key) {
    (void)This; (void)id; (void)key;
    return S_OK;
}

static const IMMNotificationClientVtbl sang_notify_vtbl = {
    .QueryInterface = sang_notify_query_interface,
    .AddRef = sang_notify_add_ref,
    .Release = sang_notify_release,
    .OnDeviceStateChanged = sang_notify_state_changed,
    .OnDeviceAdded = sang_notify_added,
    .OnDeviceRemoved = sang_notify_removed,
    .OnDefaultDeviceChanged = sang_notify_default_changed,
    .OnPropertyValueChanged = sang_notify_property_changed,
};

/* --- helpers --- */

static uint64_t sang_wasapi_now_ms(void) {
    LARGE_INTEGER freq, now;
    if (!QueryPerformanceFrequency(&freq) || freq.QuadPart <= 0) { return 0u; }
    if (!QueryPerformanceCounter(&now)) { return 0u; }
    return (uint64_t)(now.QuadPart * 1000 / freq.QuadPart);
}

/* The mix format must be 48 kHz / 32-bit float / stereo (see the header). */
static int sang_wasapi_format_ok(const WAVEFORMATEX *w) {
    static const GUID sub_float = { 0x00000003u, 0x0000u, 0x0010u,
        { 0x80u, 0x00u, 0x00u, 0xAAu, 0x00u, 0x38u, 0x9Bu, 0x71u } };
    if (w == NULL) { return 0; }
    if (w->nSamplesPerSec != SANG_AUDIO_RATE || w->nChannels != 2u || w->wBitsPerSample != 32u) { return 0; }
    if (w->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) { return 1; }
    if (w->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        const WAVEFORMATEXTENSIBLE *x = (const WAVEFORMATEXTENSIBLE *)w;
        return memcmp(&x->SubFormat, &sub_float, sizeof(GUID)) == 0;
    }
    return 0;
}

static void sang_wasapi_release_stream(void) {
    if (g_wasapi.render != NULL) {
        g_wasapi.render->lpVtbl->Release(g_wasapi.render);
        g_wasapi.render = NULL;
    }
    if (g_wasapi.client != NULL) {
        g_wasapi.client->lpVtbl->Release(g_wasapi.client);
        g_wasapi.client = NULL;
    }
    if (g_wasapi.device != NULL) {
        g_wasapi.device->lpVtbl->Release(g_wasapi.device);
        g_wasapi.device = NULL;
    }
    if (g_wasapi.mix != NULL) {
        CoTaskMemFree(g_wasapi.mix);
        g_wasapi.mix = NULL;
    }
    g_wasapi.buffer_frames = 0u;
}

/* (Re)initialize the stream on the current device at the given latency.
   Does not start the stream. */
static int sang_wasapi_configure(uint64_t latency_us) {
    IAudioClient *client = g_wasapi.client;
    IAudioRenderClient *render = NULL;
    UINT32 frames = 0u;
    REFERENCE_TIME hns = (REFERENCE_TIME)(latency_us * 10u);
    HRESULT hr;
    if (client == NULL || g_wasapi.mix == NULL || g_wasapi.event == NULL) { return 0; }
    (void)client->lpVtbl->Stop(client);
    if (g_wasapi.render != NULL) {
        g_wasapi.render->lpVtbl->Release(g_wasapi.render);
        g_wasapi.render = NULL;
    }
    hr = client->lpVtbl->Initialize(client, AUDCLNT_SHAREMODE_SHARED,
                                    AUDCLNT_STREAMFLAGS_EVENTCALLBACK, hns, 0,
                                    g_wasapi.mix, NULL);
    if (FAILED(hr)) { return 0; }
    hr = client->lpVtbl->SetEventHandle(client, g_wasapi.event);
    if (FAILED(hr)) { return 0; }
    hr = client->lpVtbl->GetBufferSize(client, &frames);
    if (FAILED(hr) || frames < SANG_AUDIO_BLOCK) { return 0; }
    hr = client->lpVtbl->GetService(client, &sang_iid_audio_render_client, (void **)&render);
    if (FAILED(hr) || render == NULL) { return 0; }
    g_wasapi.render = render;
    g_wasapi.buffer_frames = frames;
    g_wasapi.latency_us = latency_us;
    return 1;
}

/* Reconfigure and start the stream; on failure keep the previous latency
   rather than dying. Used by the renegotiation and the device reopen. */
static int sang_wasapi_restart_stream(uint64_t latency_us) {
    if (g_wasapi.client == NULL) { return 0; }
    if (!sang_wasapi_configure(latency_us)) {
        if (!sang_wasapi_configure(g_wasapi.latency_us)) { return 0; }
    }
    return SUCCEEDED(g_wasapi.client->lpVtbl->Start(g_wasapi.client));
}

/* Re-open the stream on the new default render device (same latency). */
static int sang_wasapi_reopen(void) {
    IMMDevice *device = NULL;
    IAudioClient *client = NULL;
    WAVEFORMATEX *mix = NULL;
    HRESULT hr;
    sang_wasapi_release_stream();
    hr = g_wasapi.enumerator->lpVtbl->GetDefaultAudioEndpoint(g_wasapi.enumerator, eRender, eConsole, &device);
    if (FAILED(hr) || device == NULL) { return 0; }
    hr = device->lpVtbl->Activate(device, &sang_iid_audio_client, CLSCTX_ALL, NULL, (void **)&client);
    if (FAILED(hr) || client == NULL) {
        device->lpVtbl->Release(device);
        return 0;
    }
    hr = client->lpVtbl->GetMixFormat(client, &mix);
    if (FAILED(hr) || !sang_wasapi_format_ok(mix)) {
        if (mix != NULL) { CoTaskMemFree(mix); }
        client->lpVtbl->Release(client);
        device->lpVtbl->Release(device);
        return 0;
    }
    g_wasapi.device = device;
    g_wasapi.client = client;
    g_wasapi.mix = mix;
    return sang_wasapi_restart_stream(g_wasapi.latency_us);
}

static DWORD WINAPI sang_wasapi_thread(LPVOID arg) {
    float block[SANG_AUDIO_BLOCK * 2u];
    (void)arg;
    (void)CoInitializeEx(NULL, COINIT_MULTITHREADED);
    while (atomic_load_explicit(&g_wasapi.running, memory_order_acquire)) {
        uint64_t written = 0u;
        uint64_t misses = 0u;
        UINT32 padding = 0u;
        HRESULT hr;
        if (atomic_exchange_explicit(&g_wasapi.reopen, 0, memory_order_acq_rel)) {
            if (!sang_wasapi_reopen()) {
                atomic_store_explicit(&g_wasapi.running, 0, memory_order_release);
                break;
            }
        }
        (void)WaitForSingleObject(g_wasapi.event, 1000u);
        if (!atomic_load_explicit(&g_wasapi.running, memory_order_acquire)) { break; }
        if (g_wasapi.client == NULL || g_wasapi.render == NULL) { break; }
        hr = g_wasapi.client->lpVtbl->GetCurrentPadding(g_wasapi.client, &padding);
        if (FAILED(hr)) {
            misses = 1u;
        } else if (padding <= g_wasapi.buffer_frames
                   && g_wasapi.buffer_frames - padding >= SANG_AUDIO_BLOCK) {
            BYTE *data = NULL;
            hr = g_wasapi.render->lpVtbl->GetBuffer(g_wasapi.render, SANG_AUDIO_BLOCK, &data);
            if (SUCCEEDED(hr) && data != NULL) {
                sang_audio_host_block(block);
                memcpy(data, block, SANG_AUDIO_BLOCK * 2u * sizeof(float));
                hr = g_wasapi.render->lpVtbl->ReleaseBuffer(g_wasapi.render, SANG_AUDIO_BLOCK, 0);
                if (SUCCEEDED(hr)) {
                    written = SANG_AUDIO_BLOCK;
                    padding += SANG_AUDIO_BLOCK;
                } else {
                    misses = 1u;
                }
            } else {
                misses = 1u;
            }
        }
        {
            uint64_t lat = sang_audio_host_written(sang_wasapi_now_ms(), written, misses, padding);
            if (lat != 0u && written > 0u) {
                (void)sang_wasapi_restart_stream(lat);
            }
        }
    }
    CoUninitialize();
    return 0;
}

/* --- audio_device.h --- */

int sang_audio_device_open(uint64_t latency_us) {
    HRESULT hr;
    IMMDevice *device = NULL;
    IAudioClient *client = NULL;
    WAVEFORMATEX *mix = NULL;
    if (g_wasapi.client != NULL) { return 1; }   /* already open */
    hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) { return 0; }
    g_wasapi.com_init = SUCCEEDED(hr) ? 1 : 0;
    hr = CoCreateInstance(&sang_clsid_mmdevice_enumerator, NULL, CLSCTX_ALL,
                          &sang_iid_immdevice_enumerator, (void **)&g_wasapi.enumerator);
    if (FAILED(hr) || g_wasapi.enumerator == NULL) { goto fail; }
    g_notify.lpVtbl = &sang_notify_vtbl;
    g_notify.refs = 1;
    hr = g_wasapi.enumerator->lpVtbl->RegisterEndpointNotificationCallback(
        g_wasapi.enumerator, (IMMNotificationClient *)&g_notify);
    if (FAILED(hr)) { goto fail; }
    hr = g_wasapi.enumerator->lpVtbl->GetDefaultAudioEndpoint(g_wasapi.enumerator, eRender, eConsole, &device);
    if (FAILED(hr) || device == NULL) { goto fail; }   /* no output device: clean failure */
    hr = device->lpVtbl->Activate(device, &sang_iid_audio_client, CLSCTX_ALL, NULL, (void **)&client);
    if (FAILED(hr) || client == NULL) { goto fail; }
    hr = client->lpVtbl->GetMixFormat(client, &mix);
    if (FAILED(hr) || !sang_wasapi_format_ok(mix)) { goto fail; }
    g_wasapi.event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (g_wasapi.event == NULL) { goto fail; }
    g_wasapi.device = device;
    g_wasapi.client = client;
    g_wasapi.mix = mix;
    g_wasapi.latency_us = latency_us;
    if (!sang_wasapi_configure(latency_us)) { goto fail; }
    return 1;

fail:
    if (mix != NULL && mix != g_wasapi.mix) { CoTaskMemFree(mix); }
    if (client != NULL && client != g_wasapi.client) { client->lpVtbl->Release(client); }
    if (device != NULL && device != g_wasapi.device) { device->lpVtbl->Release(device); }
    sang_audio_device_close();
    return 0;
}

int sang_audio_device_start(void) {
    if (g_wasapi.client == NULL || g_wasapi.started) { return 0; }
    if (FAILED(g_wasapi.client->lpVtbl->Start(g_wasapi.client))) { return 0; }
    atomic_store_explicit(&g_wasapi.running, 1, memory_order_release);
    g_wasapi.thread = CreateThread(NULL, 0, sang_wasapi_thread, NULL, 0, NULL);
    if (g_wasapi.thread == NULL) {
        atomic_store_explicit(&g_wasapi.running, 0, memory_order_release);
        (void)g_wasapi.client->lpVtbl->Stop(g_wasapi.client);
        return 0;
    }
    g_wasapi.started = 1;
    return 1;
}

void sang_audio_device_close(void) {
    if (g_wasapi.started) {
        atomic_store_explicit(&g_wasapi.running, 0, memory_order_release);
        if (g_wasapi.event != NULL) { (void)SetEvent(g_wasapi.event); }
        if (g_wasapi.thread != NULL) {
            (void)WaitForSingleObject(g_wasapi.thread, INFINITE);
            CloseHandle(g_wasapi.thread);
            g_wasapi.thread = NULL;
        }
        g_wasapi.started = 0;
    }
    if (g_wasapi.client != NULL) { (void)g_wasapi.client->lpVtbl->Stop(g_wasapi.client); }
    sang_wasapi_release_stream();
    if (g_wasapi.enumerator != NULL) {
        (void)g_wasapi.enumerator->lpVtbl->UnregisterEndpointNotificationCallback(
            g_wasapi.enumerator, (IMMNotificationClient *)&g_notify);
        g_wasapi.enumerator->lpVtbl->Release(g_wasapi.enumerator);
        g_wasapi.enumerator = NULL;
    }
    if (g_wasapi.event != NULL) {
        CloseHandle(g_wasapi.event);
        g_wasapi.event = NULL;
    }
    if (g_wasapi.com_init) {
        CoUninitialize();
        g_wasapi.com_init = 0;
    }
    atomic_store_explicit(&g_wasapi.reopen, 0, memory_order_release);
}

int sang_audio_device_reopen(uint64_t latency_us) {
    /* Main thread only, after a durable loss: tear everything down,
       then open and start again. open() cleans up after itself on
       failure, so a failed reopen leaves nothing behind. */
    sang_audio_device_close();
    if (!sang_audio_device_open(latency_us)) { return 0; }
    return sang_audio_device_start();
}
