/*
 * Audio cushion for the title's spatial output under Wine.
 *
 * Wine's ISpatialAudioClient opens a shared event-driven stream of 3 x 10 ms and writes one
 * 10 ms block per event. The event is auto-reset, so when the title's mixer is late the ticks
 * it missed merge into one and those blocks are never made up: the cushion stays short for
 * the rest of the session and every later delay plays silence (a pop). When the timer then
 * runs fast to catch up, a full 30 ms buffer rejects the block and the title rebuilds its
 * whole output.
 *
 * Here the stream gets a larger buffer, and while less than GTA6_AUDIO_CUSHION_MS is queued
 * the title's event is signalled again GTA6_AUDIO_ASK_MS after each write, so it hands over the next
 * block early. (Not at once: its mixer starts on a block when the one before is taken, and needs a few
 * milliseconds for it.) The cushion is therefore real audio, filled at start and refilled after a stall.
 *
 * The title mixes ahead on another thread. When that one is late, the output thread finds nothing and sends 10 ms of
 * silence, and the sound it should have been follows right after: nothing is lost, but the hole is heard as a crackle.
 * Such a block (all zero, right after sound, with GTA6_AUDIO_HOLES_MS still queued) is left out here. The cushion
 * covers the time and is made up again. GTA6_AUDIO_HOLES_MS=0 lets the holes through.
 *
 * Streams the title opens itself (video, chat) are left alone. GTA6_AUDIO_CUSHION_MS=0 only counts.
 *
 * GTA6_AUDIO_TAP=<file> keeps what the title sends to the output, for finding crackles: every 40 s one file
 * <file>.<n>.f32 (32-bit floats, channels interleaved) is written off the audio thread, eight at most.
 */
#ifndef GTA6_AUDIO_CUSHION_H
#define GTA6_AUDIO_CUSHION_H
#include <mmdeviceapi.h>
#include <audioclient.h>

typedef struct {
    IAudioClient *client;
    IAudioRenderClient *render;
    HANDLE event;
    UINT32 rate, bufsize, asked;
    LONG64 last_qpc;
    UINT32 channels;
    float *block;
    int sounding; /* the last block that went out was not silence */
} AudioStream;

#define AUDIO_STREAMS 8
static AudioStream g_aud[AUDIO_STREAMS];
static CRITICAL_SECTION g_aud_lock;
static volatile LONG g_aud_ready = 0;
static UINT32 g_aud_cushion_ms = 80;
static LONG64 g_aud_qpf = 1;
static HMODULE g_aud_mmdevapi = NULL;
static volatile LONG64 g_aud_writes = 0, g_aud_dry = 0, g_aud_refills = 0, g_aud_rejects = 0, g_aud_opens = 0;
static volatile LONG g_aud_min_ms = 9999, g_aud_max_gap_ms = 0;

static char g_aud_tap[MAX_PATH];
static float *g_aud_tap_buf[2];
static volatile LONG g_aud_tap_n[2], g_aud_tap_now = 0, g_aud_tap_files = 0;
static volatile LONG64 g_aud_over = 0, g_aud_left_out = 0, g_aud_holes = 0;
static UINT32 g_aud_holes_ms = 15, g_aud_ask_ms = 2;
static HANDLE g_aud_kick = NULL;
static volatile LONG g_aud_ask = -1; /* the stream to ask again */
static volatile LONG g_aud_peak = 0; /* thousandths */
#define AUD_TAP_FLOATS (48000 * 2 * 40)

static HRESULT (STDMETHODCALLTYPE *o_ac_init)(IAudioClient *, AUDCLNT_SHAREMODE, DWORD, REFERENCE_TIME, REFERENCE_TIME, const WAVEFORMATEX *, LPCGUID);
static HRESULT (STDMETHODCALLTYPE *o_ac_event)(IAudioClient *, HANDLE);
static HRESULT (STDMETHODCALLTYPE *o_ac_service)(IAudioClient *, REFIID, void **);
static HRESULT (STDMETHODCALLTYPE *o_rc_get)(IAudioRenderClient *, UINT32, BYTE **);
static HRESULT (STDMETHODCALLTYPE *o_rc_release)(IAudioRenderClient *, UINT32, DWORD);

static AudioStream *aud_by_client(IAudioClient *c) {
    for (int i = 0; i < AUDIO_STREAMS; ++i) if (g_aud[i].client == c) return &g_aud[i];
    return NULL;
}

static HRESULT STDMETHODCALLTYPE h_ac_init(IAudioClient *This, AUDCLNT_SHAREMODE mode, DWORD flags,
        REFERENCE_TIME dur, REFERENCE_TIME per, const WAVEFORMATEX *fmt, LPCGUID sess) {
    HMODULE from = NULL;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCSTR)__builtin_return_address(0), &from);
    int spatial = from && from == g_aud_mmdevapi && mode == AUDCLNT_SHAREMODE_SHARED &&
                  (flags & AUDCLNT_STREAMFLAGS_EVENTCALLBACK) && fmt;
    REFERENCE_TIME want = dur;
    if (spatial && g_aud_cushion_ms) {
        REFERENCE_TIME need = (REFERENCE_TIME)(g_aud_cushion_ms * 2 + 40) * 10000;
        if (want < need) want = need;
    }
    HRESULT hr = o_ac_init(This, mode, flags, want, per, fmt, sess);
    if (spatial) {
        UINT32 n = 0;
        if (SUCCEEDED(hr)) This->lpVtbl->GetBufferSize(This, &n);
        EnterCriticalSection(&g_aud_lock);
        AudioStream *s = aud_by_client(This);
        if (!s) s = &g_aud[InterlockedIncrement64(&g_aud_opens) % AUDIO_STREAMS];
        else InterlockedIncrement64(&g_aud_opens);
        if (s->event) CloseHandle(s->event);
        memset(s, 0, sizeof(*s));
        s->client = This; s->rate = fmt->nSamplesPerSec; s->bufsize = n; s->channels = fmt->wBitsPerSample == 32 ? fmt->nChannels : 0;
        LeaveCriticalSection(&g_aud_lock);
        shim_log("AUDIO: spatial stream opened #%lld hr=0x%08lx rate=%lu ch=%u buffer=%u frames cushion=%u ms",
                 (long long)g_aud_opens, (unsigned long)hr, (unsigned long)fmt->nSamplesPerSec,
                 (unsigned)fmt->nChannels, (unsigned)n, (unsigned)g_aud_cushion_ms);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE h_ac_event(IAudioClient *This, HANDLE ev) {
    HRESULT hr = o_ac_event(This, ev);
    EnterCriticalSection(&g_aud_lock);
    AudioStream *s = aud_by_client(This);
    if (s && SUCCEEDED(hr)) {
        /* our own handle: the helper thread may still ask while the title closes the stream */
        if (s->event) CloseHandle(s->event);
        s->event = NULL;
        DuplicateHandle(GetCurrentProcess(), ev, GetCurrentProcess(), &s->event, 0, FALSE, DUPLICATE_SAME_ACCESS);
    }
    LeaveCriticalSection(&g_aud_lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE h_ac_service(IAudioClient *This, REFIID riid, void **out) {
    HRESULT hr = o_ac_service(This, riid, out);
    static const GUID kRender = {0xF294ACFC,0x3146,0x4483,{0xA7,0xBF,0xAD,0xDC,0xA7,0xC2,0x60,0xE2}};
    if (SUCCEEDED(hr) && out && *out && memcmp(riid, &kRender, sizeof(GUID)) == 0) {
        EnterCriticalSection(&g_aud_lock);
        for (int i = 0; i < AUDIO_STREAMS; ++i) if (g_aud[i].render == (IAudioRenderClient *)*out) g_aud[i].render = NULL;
        AudioStream *s = aud_by_client(This);
        if (s) s->render = (IAudioRenderClient *)*out;
        LeaveCriticalSection(&g_aud_lock);
    }
    return hr;
}

static int aud_find(IAudioRenderClient *rc, AudioStream *copy) {
    for (int i = 0; i < AUDIO_STREAMS; ++i) if (g_aud[i].render == rc) { *copy = g_aud[i]; return i; }
    return -1;
}

static HRESULT STDMETHODCALLTYPE h_rc_get(IAudioRenderClient *This, UINT32 frames, BYTE **data) {
    HRESULT hr = o_rc_get(This, frames, data);
    AudioStream s;
    int i = frames ? aud_find(This, &s) : -1;
    if (i >= 0) { g_aud[i].block = SUCCEEDED(hr) && data ? (float *)*data : NULL; if (FAILED(hr)) InterlockedIncrement64(&g_aud_rejects); }
    return hr;
}

static void aud_look(const AudioStream *s, UINT32 frames) {
    UINT32 n = frames * s->channels;
    float top = 0;
    for (UINT32 k = 0; k < n; ++k) { float v = s->block[k] < 0 ? -s->block[k] : s->block[k]; if (v > top) top = v; if (v > 1.f) g_aud_over++; }
    LONG peak = (LONG)(top * 1000);
    if (peak > g_aud_peak) g_aud_peak = peak;
    LONG w = g_aud_tap_now;
    if (g_aud_tap_buf[w] && g_aud_tap_n[w] + (LONG)n <= AUD_TAP_FLOATS) {
        memcpy(g_aud_tap_buf[w] + g_aud_tap_n[w], s->block, n * sizeof(float));
        g_aud_tap_n[w] += (LONG)n;
    }
}

static DWORD WINAPI aud_ask_thread(LPVOID arg) {
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    for (;;) {
        WaitForSingleObject(g_aud_kick, INFINITE);
        Sleep(g_aud_ask_ms);
        LONG i = InterlockedExchange(&g_aud_ask, -1);
        if (i < 0) continue;
        EnterCriticalSection(&g_aud_lock);
        if (g_aud[i].event) SetEvent(g_aud[i].event);
        LeaveCriticalSection(&g_aud_lock);
    }
    return 0;
}
static void aud_ask_again(int i) {
    InterlockedIncrement64(&g_aud_refills);
    InterlockedExchange(&g_aud_ask, i);
    SetEvent(g_aud_kick);
}

/* The title's mixer thread makes 256 frames (5.33 ms), then naps for 4 ms less the time that took, whole
 * milliseconds. That leaves it hardly faster than the sound plays: with every core busy the nap runs over, its queue
 * empties and the output thread finds nothing. A full queue already makes it wait 1 ms and look again, so the nap
 * after a block can be 1 ms as well: the instruction that would replace the 1 in EBP by the longer nap goes.
 * GTA6_AUDIO_PACE=0 keeps the title's nap. Called while the title's code is writable. */
static void aud_pace(BYTE *text, DWORD text_rva, SIZE_T text_sz) {
    static const BYTE one[5] = {0xBD, 1, 0, 0, 0}, nap[4] = {0xC5, 0xFA, 0x2C, 0xE8}, nop[4] = {0x0F, 0x1F, 0x40, 0x00};
    const DWORD at_one = 0x1E95166, at_nap = 0x1E951A5; /* mov ebp, 1 / vcvttss2si ebp, xmm0 */
    char v[8] = {0};
    if (GetEnvironmentVariableA("GTA6_AUDIO_PACE", v, sizeof(v)) && v[0] == '0') return;
    int fits = at_one >= text_rva && at_nap + sizeof(nap) <= text_rva + text_sz &&
               !memcmp(text + (at_one - text_rva), one, sizeof(one)) && !memcmp(text + (at_nap - text_rva), nap, sizeof(nap));
    if (fits) memcpy(text + (at_nap - text_rva), nop, sizeof(nop));
    shim_log("AUDIO: the mixer's nap %s", fits ? "is 1 ms" : "is left alone: another build of the title");
}

static int aud_empty(const AudioStream *s, UINT32 frames) {
    const UINT32 *v = (const UINT32 *)s->block; /* +0 or -0 throughout */
    for (UINT32 k = 0, n = frames * s->channels; k < n; ++k) if (v[k] & 0x7fffffff) return 0;
    return 1;
}

static HRESULT STDMETHODCALLTYPE h_rc_release(IAudioRenderClient *This, UINT32 frames, DWORD flags) {
    AudioStream t;
    int j = frames ? aud_find(This, &t) : -1;
    if (j >= 0 && t.block && t.channels) {
        g_aud[j].block = NULL;
        int empty = aud_empty(&t, frames);
        UINT32 queued = 0;
        if (empty && t.sounding) {
            if (g_aud_holes_ms && SUCCEEDED(t.client->lpVtbl->GetCurrentPadding(t.client, &queued)) && (UINT64)queued * 1000 >= (UINT64)g_aud_holes_ms * t.rate) {
                InterlockedIncrement64(&g_aud_left_out);
                HRESULT none = o_rc_release(This, 0, 0);
                aud_ask_again(j);
                return none;
            }
            InterlockedIncrement64(&g_aud_holes);
        }
        g_aud[j].sounding = !empty;
        aud_look(&t, frames);
    }
    HRESULT hr = o_rc_release(This, frames, flags);
    AudioStream s;
    int i = (SUCCEEDED(hr) && frames) ? aud_find(This, &s) : -1;
    if (i < 0 || !s.rate) return hr;
    UINT32 pad = 0;
    if (FAILED(s.client->lpVtbl->GetCurrentPadding(s.client, &pad))) return hr;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (s.last_qpc) {
        LONG gap = (LONG)((now.QuadPart - s.last_qpc) * 1000 / g_aud_qpf);
        LONG before = pad > frames ? (LONG)((UINT64)(pad - frames) * 1000 / s.rate) : 0;
        InterlockedIncrement64(&g_aud_writes);
        if (pad <= frames) InterlockedIncrement64(&g_aud_dry);
        if (before < g_aud_min_ms) g_aud_min_ms = before;
        if (gap > g_aud_max_gap_ms) g_aud_max_gap_ms = gap;
    }
    g_aud[i].last_qpc = now.QuadPart;
    if (g_aud_cushion_ms && s.event && pad + frames <= s.bufsize &&
        (UINT64)pad * 1000 < (UINT64)g_aud_cushion_ms * s.rate) {
        aud_ask_again(i);
    }
    return hr;
}

static void aud_patch(void **slot, void *fn, void **orig) {
    DWORD old;
    if (*slot == fn) return;
    *orig = *slot;
    if (VirtualProtect(slot, sizeof(void *), PAGE_READWRITE, &old)) {
        *slot = fn;
        VirtualProtect(slot, sizeof(void *), old, &old);
    }
}

static DWORD WINAPI aud_install_thread(LPVOID arg) {
    (void)arg;
    static const GUID kEnumClsid = {0xBCDE0395,0xE52F,0x467C,{0x8E,0x3D,0xC4,0x57,0x92,0x91,0x69,0x2E}};
    static const GUID kEnumIid   = {0xA95664D2,0x9614,0x4F35,{0xA7,0x46,0xDE,0x8D,0xB6,0x36,0x17,0xE6}};
    static const GUID kClientIid = {0x1CB9AD4C,0xDBFA,0x4C32,{0xB1,0x78,0xC2,0xF5,0x68,0xA7,0x03,0xB2}};
    static const GUID kRenderIid = {0xF294ACFC,0x3146,0x4483,{0xA7,0xBF,0xAD,0xDC,0xA7,0xC2,0x60,0xE2}};
    HMODULE ole = LoadLibraryA("ole32.dll");
    HRESULT (WINAPI *init)(LPVOID, DWORD) = (void *)GetProcAddress(ole, "CoInitializeEx");
    void (WINAPI *uninit)(void) = (void *)GetProcAddress(ole, "CoUninitialize");
    HRESULT (WINAPI *create)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID *) = (void *)GetProcAddress(ole, "CoCreateInstance");
    void (WINAPI *cofree)(LPVOID) = (void *)GetProcAddress(ole, "CoTaskMemFree");
    if (!init || !uninit || !create || !cofree) return 0;
    if (FAILED(init(NULL, COINIT_MULTITHREADED))) return 0;
    IMMDeviceEnumerator *en = NULL; IMMDevice *dev = NULL; IAudioClient *ac = NULL; IAudioRenderClient *rc = NULL;
    WAVEFORMATEX *fmt = NULL;
    HRESULT hr = create(&kEnumClsid, NULL, CLSCTX_INPROC_SERVER, &kEnumIid, (void **)&en);
    if (SUCCEEDED(hr)) hr = en->lpVtbl->GetDefaultAudioEndpoint(en, eRender, eConsole, &dev);
    if (SUCCEEDED(hr)) hr = dev->lpVtbl->Activate(dev, &kClientIid, CLSCTX_INPROC_SERVER, NULL, (void **)&ac);
    if (SUCCEEDED(hr)) hr = ac->lpVtbl->GetMixFormat(ac, &fmt);
    if (SUCCEEDED(hr)) hr = ac->lpVtbl->Initialize(ac, AUDCLNT_SHAREMODE_SHARED, 0, 1000000, 0, fmt, NULL);
    if (SUCCEEDED(hr)) hr = ac->lpVtbl->GetService(ac, &kRenderIid, (void **)&rc);
    if (SUCCEEDED(hr)) {
        g_aud_mmdevapi = GetModuleHandleA("mmdevapi.dll");
        LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_aud_qpf = f.QuadPart;
        aud_patch((void **)&ac->lpVtbl->Initialize, (void *)h_ac_init, (void **)&o_ac_init);
        aud_patch((void **)&ac->lpVtbl->SetEventHandle, (void *)h_ac_event, (void **)&o_ac_event);
        aud_patch((void **)&ac->lpVtbl->GetService, (void *)h_ac_service, (void **)&o_ac_service);
        aud_patch((void **)&rc->lpVtbl->GetBuffer, (void *)h_rc_get, (void **)&o_rc_get);
        aud_patch((void **)&rc->lpVtbl->ReleaseBuffer, (void *)h_rc_release, (void **)&o_rc_release);
        g_aud_ready = 1;
    }
    shim_log("AUDIO: cushion hooks %s hr=0x%08lx target=%u ms", g_aud_ready ? "installed" : "NOT installed",
             (unsigned long)hr, (unsigned)g_aud_cushion_ms);
    if (fmt) cofree(fmt);
    if (rc) rc->lpVtbl->Release(rc);
    if (ac) ac->lpVtbl->Release(ac);
    if (dev) dev->lpVtbl->Release(dev);
    if (en) en->lpVtbl->Release(en);
    uninit();
    return 0;
}

/* Called before the title opens its output. */
static void aud_install(void) {
    static volatile LONG once = 0;
    if (InterlockedCompareExchange(&once, 1, 0) != 0) return;
    char v[16] = {0};
    if (GetEnvironmentVariableA("GTA6_AUDIO_CUSHION_MS", v, sizeof(v)) > 0) {
        int ms = atoi(v);
        g_aud_cushion_ms = (UINT32)(ms < 0 ? 0 : ms > 200 ? 200 : ms);
    }
    if (GetEnvironmentVariableA("GTA6_AUDIO_HOLES_MS", v, sizeof(v)) > 0) g_aud_holes_ms = (UINT32)(atoi(v) < 0 ? 0 : atoi(v));
    if (GetEnvironmentVariableA("GTA6_AUDIO_ASK_MS", v, sizeof(v)) > 0) g_aud_ask_ms = (UINT32)(atoi(v) < 0 ? 0 : atoi(v) > 9 ? 9 : atoi(v));
    if (GetEnvironmentVariableA("GTA6_AUDIO_TAP", g_aud_tap, sizeof(g_aud_tap)) > 0 && strlen(g_aud_tap) < sizeof(g_aud_tap) - 16)
        for (int i = 0; i < 2; ++i) g_aud_tap_buf[i] = calloc(AUD_TAP_FLOATS, sizeof(float));
    InitializeCriticalSection(&g_aud_lock);
    g_aud_kick = CreateEventA(NULL, FALSE, FALSE, NULL);
    HANDLE a = CreateThread(NULL, 0, aud_ask_thread, NULL, 0, NULL);
    if (a) CloseHandle(a);
    HANDLE t = CreateThread(NULL, 0, aud_install_thread, NULL, 0, NULL);
    if (t) { WaitForSingleObject(t, 3000); CloseHandle(t); }
}

static void aud_report(void) {
    if (!g_aud_ready) return;
    LONG mn = InterlockedExchange(&g_aud_min_ms, 9999), gap = InterlockedExchange(&g_aud_max_gap_ms, 0);
    shim_log("AUDIO: opens=%lld writes=%lld dry=%lld rejected=%lld refills=%lld | last 5 s: lowest cushion %ld ms, longest gap %ld ms, loudest %ld/1000, over full scale %lld, late blocks left out %lld, holes %lld",
             (long long)g_aud_opens, (long long)g_aud_writes, (long long)g_aud_dry, (long long)g_aud_rejects,
             (long long)g_aud_refills, (long)(mn == 9999 ? -1 : mn), (long)gap, (long)InterlockedExchange(&g_aud_peak, 0), (long long)g_aud_over, (long long)g_aud_left_out, (long long)g_aud_holes);
    LONG w = g_aud_tap_now;
    if (g_aud_tap_buf[w] && g_aud_tap_n[w] > AUD_TAP_FLOATS - 48000 * 2 * 6 && g_aud_tap_files < 8) {
        g_aud_tap_now = !w; /* the audio thread goes on in the other half */
        Sleep(50);
        char name[MAX_PATH + 16];
        snprintf(name, sizeof(name), "%s.%ld.f32", g_aud_tap, (long)g_aud_tap_files++);
        FILE *f = fopen(name, "wb");
        if (f) { fwrite(g_aud_tap_buf[w], sizeof(float), (size_t)g_aud_tap_n[w], f); fclose(f); }
        shim_log("AUDIO: tap %s: %ld floats", name, (long)g_aud_tap_n[w]);
        g_aud_tap_n[w] = 0;
    }
}
#endif
