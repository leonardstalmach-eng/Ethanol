/* ethanol_sound: the game's sound follows the Mac's sound output.
 *
 * Wine reads the list of outputs once, when a program starts, and keeps the default of that moment. If that output goes
 * away (a Bluetooth headset that drops out or moves to a phone), Wine still opens its streams there: every call works,
 * but nothing ever takes the sound. The game sees a full buffer and builds its output again, four times a second, for good.
 *
 * Here every output stream plays on the Mac's current output instead, and moves along when that changes.
 * Recording is left alone.
 *
 * Loaded with DYLD_INSERT_LIBRARIES. ETHANOL_SOUND=0 turns it off; ETHANOL_SOUND_DEVICE=<UID> names an output to use while
 * it is there; ETHANOL_SOUND_LOG=<file> appends what was done. */
#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define UNITS 32
static struct { AudioUnit unit; int capture, running; AudioDeviceID on; } units[UNITS];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER; /* also keeps a unit from going away while it is moved */
static pthread_once_t listening = PTHREAD_ONCE_INIT;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t change_lock = PTHREAD_MUTEX_INITIALIZER;
static int changes;

static int off(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("ETHANOL_SOUND"); v = e && !strcmp(e, "0"); }
    return v;
}

static void note(const char *what, long a, long b) {
    const char *f = getenv("ETHANOL_SOUND_LOG");
    FILE *o = f ? fopen(f, "a") : NULL;
    if (!o) return;
    fprintf(o, "sound[%d] %s %ld %ld\n", getpid(), what, a, b);
    fclose(o);
}

static AudioDeviceID device_of(CFStringRef uid) {
    AudioObjectPropertyAddress a = { kAudioHardwarePropertyTranslateUIDToDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    AudioDeviceID id = kAudioObjectUnknown;
    UInt32 n = sizeof(id);
    return AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, sizeof(uid), &uid, &n, &id) ? kAudioObjectUnknown : id;
}

static AudioDeviceID current_output(void) {
    AudioObjectPropertyAddress a = { kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    AudioDeviceID id = kAudioObjectUnknown;
    UInt32 n = sizeof(id);
    const char *want = getenv("ETHANOL_SOUND_DEVICE");
    if (want && *want) {
        CFStringRef uid = CFStringCreateWithCString(NULL, want, kCFStringEncodingUTF8);
        if (uid) { id = device_of(uid); CFRelease(uid); }
        if (id != kAudioObjectUnknown) return id;
    }
    return AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, NULL, &n, &id) ? kAudioObjectUnknown : id;
}

static int find(AudioUnit u) { /* with the lock held */
    for (int i = 0; i < UNITS; i++) if (units[i].unit == u) return i;
    return -1;
}

/* Moves every playing stream to the current output. Not from CoreAudio's own thread: stopping a unit waits for it. */
static void *mover(void *unused) {
    (void)unused;
    pthread_setname_np("ethanol-sound");
    for (int seen = 0;;) {
        pthread_mutex_lock(&change_lock);
        while (seen == changes) pthread_cond_wait(&changed, &change_lock);
        seen = changes;
        pthread_mutex_unlock(&change_lock);
        pthread_mutex_lock(&lock);
        AudioDeviceID to = current_output();
        for (int i = 0; to != kAudioObjectUnknown && i < UNITS; i++) {
            if (!units[i].unit || units[i].capture || units[i].on == kAudioObjectUnknown || units[i].on == to) continue;
            if (units[i].running) AudioOutputUnitStop(units[i].unit);
            OSStatus s = AudioUnitSetProperty(units[i].unit, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0, &to, sizeof(to));
            OSStatus r = units[i].running ? AudioOutputUnitStart(units[i].unit) : noErr;
            note("moved from, to", units[i].on, to);
            if (s || r) note("  failed", s, r);
            if (!s) units[i].on = to;
        }
        pthread_mutex_unlock(&lock);
    }
    return NULL;
}

static OSStatus on_change(AudioObjectID o, UInt32 n, const AudioObjectPropertyAddress *a, void *unused) {
    (void)o; (void)n; (void)a; (void)unused;
    pthread_mutex_lock(&change_lock);
    changes++;
    pthread_cond_signal(&changed);
    pthread_mutex_unlock(&change_lock);
    return noErr;
}

static void listen(void) {
    pthread_t t;
    if (pthread_create(&t, NULL, mover, NULL)) return;
    pthread_detach(t);
    AudioObjectPropertyAddress a = { kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    AudioObjectAddPropertyListener(kAudioObjectSystemObject, &a, on_change, NULL);
    a.mSelector = kAudioHardwarePropertyDevices;
    AudioObjectAddPropertyListener(kAudioObjectSystemObject, &a, on_change, NULL);
}

static OSStatus set_property(AudioUnit u, AudioUnitPropertyID id, AudioUnitScope scope, AudioUnitElement el, const void *data, UInt32 size) {
    if (off() || !data) return AudioUnitSetProperty(u, id, scope, el, data, size);
    if (id == kAudioOutputUnitProperty_EnableIO && scope == kAudioUnitScope_Input && el == 1 && size >= sizeof(UInt32) && *(const UInt32 *)data) {
        pthread_mutex_lock(&lock);
        int i = find(u);
        if (i < 0 && (i = find(NULL)) >= 0) units[i].unit = u;
        if (i >= 0) units[i].capture = 1;
        pthread_mutex_unlock(&lock);
    } else if (id == kAudioOutputUnitProperty_CurrentDevice && size == sizeof(AudioDeviceID)) {
        pthread_once(&listening, listen);
        pthread_mutex_lock(&lock);
        int i = find(u);
        if (i < 0 && (i = find(NULL)) >= 0) { memset(&units[i], 0, sizeof units[i]); units[i].unit = u; }
        AudioDeviceID to = i >= 0 && !units[i].capture ? current_output() : kAudioObjectUnknown;
        OSStatus s;
        if (to == kAudioObjectUnknown) s = AudioUnitSetProperty(u, id, scope, el, data, size);
        else {
            if (to != *(const AudioDeviceID *)data) note("opened on, instead of", to, *(const AudioDeviceID *)data);
            s = AudioUnitSetProperty(u, id, scope, el, &to, sizeof(to));
            units[i].on = to;
        }
        pthread_mutex_unlock(&lock);
        return s;
    }
    return AudioUnitSetProperty(u, id, scope, el, data, size);
}

static void mark(AudioUnit u, int running) {
    pthread_mutex_lock(&lock);
    int i = find(u);
    if (i >= 0) units[i].running = running;
    pthread_mutex_unlock(&lock);
}
static OSStatus unit_start(AudioUnit u) { mark(u, 1); return AudioOutputUnitStart(u); }
static OSStatus unit_stop(AudioUnit u) { mark(u, 0); return AudioOutputUnitStop(u); }
static OSStatus dispose(AudioComponentInstance u) {
    pthread_mutex_lock(&lock);
    int i = u ? find(u) : -1;
    if (i >= 0) memset(&units[i], 0, sizeof units[i]);
    pthread_mutex_unlock(&lock);
    return AudioComponentInstanceDispose(u);
}

/* Wine asks for its output by UID, also for the format. For one that is gone, the current output answers. */
static OSStatus get_property(AudioObjectID o, const AudioObjectPropertyAddress *a, UInt32 qn, const void *q, UInt32 *n, void *out) {
    OSStatus s = AudioObjectGetPropertyData(o, a, qn, q, n, out);
    if (off() || o != kAudioObjectSystemObject || !a || !out || !q) return s;
    AudioDeviceID *id = NULL;
    CFStringRef uid = NULL;
    if (a->mSelector == kAudioHardwarePropertyTranslateUIDToDevice && qn == sizeof(uid)) { id = out; uid = *(const CFStringRef *)q; }
    if (!id || !uid || (!s && *id != kAudioObjectUnknown) || CFStringHasSuffix(uid, CFSTR(":input"))) return s;
    AudioDeviceID to = current_output();
    if (to == kAudioObjectUnknown) return s;
    note("answered for a missing output with", to, 0);
    *id = to;
    return noErr;
}

#define SWAP(new, old) { (const void *)(new), (const void *)(old) }
__attribute__((used, section("__DATA,__interpose"))) static const struct { const void *new, *old; } swaps[] = {
    SWAP(set_property, AudioUnitSetProperty), SWAP(unit_start, AudioOutputUnitStart), SWAP(unit_stop, AudioOutputUnitStop),
    SWAP(dispose, AudioComponentInstanceDispose), SWAP(get_property, AudioObjectGetPropertyData),
};
