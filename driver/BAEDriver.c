/* BAE Core Audio plug-in: the "BAE" output device. SPDX-License-Identifier: MPL-2.0
 *
 * One output device with one stereo float stream. Apps play to it; it hands what it receives
 * to baed through shared memory (shared/bae_shm.h), as ETA's plug-in does to etad, and baed runs
 * BAE's effects and sends the result to the receiver (design: docs/designs/eta-bae.md, revision 6).
 * No process tap, so no "record system audio" permission.
 * Written from scratch against AudioServerPlugIn.h, following the structure of ETA's own
 * plug-in (ETA/mac/Driver/ETADriver.c, MIT, ETA Audio LLC); no Apple sample or GPL code.
 *
 * Threads: the HAL's property threads take g.mu; the IO thread (GetZeroTimeStamp,
 * DoIOOperation) touches only the clock, which nothing else writes while IO runs.
 * The clock runs at nominal * (1 + ppb / 1e9). baed sets ppb in the shared memory so apps play at
 * the DAC's pace; each 16,384-frame lap takes the offset in force when it starts.
 * ponytail: no volume, no controls. */
#include "bae_shm.h"
#include <CoreAudio/AudioServerPlugIn.h>
#include <dispatch/dispatch.h>
#include <mach/mach_time.h>
#include <unistd.h>
#include <xpc/xpc.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <string.h>

enum { kObjPlugIn = kAudioObjectPlugInObject, kObjDevice = 2, kObjStream = 3 };
#define DEVICE_UID "com.etaaudio.bae.device"
#define MODEL_UID  "com.etaaudio.bae.model"
#define PERIOD     16384u   /* frames per zero timestamp */

static const Float64 kRates[] = { 44100, 48000, 88200, 96000, 176400, 192000 };
#define NRATES (sizeof kRates / sizeof kRates[0])

static struct {
    pthread_mutex_t mu;
    AudioServerPlugInHostRef host;
    Float64 rate;            /* under mu; changed only by PerformDeviceConfigurationChange */
    bool active;
    atomic_uint io_clients;
    /* clock: set at StartIO and on a rate change, advanced on the IO thread */
    double ticks_per_frame;
    double lap_host;          /* host time the current lap started (fractional ticks: no drift) */
    uint64_t lap_sample;
    _Atomic(bae_shm *) shm;   /* from baed; NULL until attached */
    /* attaching: the background queue only */
    dispatch_queue_t q;
    dispatch_source_t timer;
    xpc_connection_t conn;
    bool attached;
    _Atomic bool standby;     /* shown in the device's name; the timer copies it from the shm */
    uint64_t next_attach;
} g = { .mu = PTHREAD_MUTEX_INITIALIZER, .rate = 48000, .active = true };

static AudioStreamBasicDescription asbd(Float64 rate)
{
    return (AudioStreamBasicDescription){
        .mSampleRate = rate, .mFormatID = kAudioFormatLinearPCM, .mFormatFlags = kAudioFormatFlagsNativeFloatPacked,
        .mBytesPerPacket = 8, .mFramesPerPacket = 1, .mBytesPerFrame = 8, .mChannelsPerFrame = 2, .mBitsPerChannel = 32 };
}

static bool rate_ok(Float64 r)
{
    for (size_t i = 0; i < NRATES; i++) if (kRates[i] == r) return true;
    return false;
}

static void clock_reset(Float64 rate)
{
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    g.ticks_per_frame = 1e9 / rate * tb.denom / tb.numer;
    g.lap_host = (double)mach_absolute_time();
    g.lap_sample = 0;
}

/* ---- baed ---- */

static void shm_publish(bae_shm *s)
{
    if (!s) return;
    pthread_mutex_lock(&g.mu);
    atomic_store(&s->rate, (uint32_t)g.rate);
    pthread_mutex_unlock(&g.mu);
    atomic_store(&s->running, atomic_load(&g.io_clients) > 0);
}

/* ponytail: a region replaced after baed restarts is never unmapped (1 MiB each time), so the IO
 * thread can't touch freed memory; unmap after two IO cycles, as ETA's driver does, if it matters. */
static void attach(bae_shm *s)
{
    long page = sysconf(_SC_PAGESIZE);
    for (size_t o = 0; o < sizeof *s; o += (size_t)page) (void)((volatile uint8_t *)s)[o];   /* no page faults on the IO thread */
    shm_publish(s);
    atomic_store(&g.shm, s);
    g.attached = true;
}

#ifdef BAE_DRIVER_TEST
void bae_driver_test_attach(bae_shm *s) { attach(s); }
#else
static uint64_t now_ns(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }

static void attach_failed(void)
{
    g.attached = false;
    g.next_attach = now_ns() + 1000000000ull;
}

static void try_attach(void)
{
    if (g.conn) { xpc_connection_cancel(g.conn); xpc_release(g.conn); }
    xpc_connection_t c = xpc_connection_create_mach_service(BAE_XPC_DRIVER, g.q, 0);
    g.conn = c;
    xpc_connection_set_event_handler(c, ^(xpc_object_t e) {
        if (xpc_get_type(e) == XPC_TYPE_ERROR && c == g.conn) attach_failed();   /* baed gone: retry */
    });
    xpc_connection_resume(c);
    xpc_object_t msg = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_string(msg, "type", "attach");
    g.next_attach = now_ns() + 1000000000ull;   /* if no reply comes, try again */
    xpc_connection_send_message_with_reply(c, msg, g.q, ^(xpc_object_t rep) {
        if (c != g.conn) return;
        xpc_object_t m = xpc_get_type(rep) == XPC_TYPE_DICTIONARY ? xpc_dictionary_get_value(rep, "shmem") : NULL;
        void *addr = NULL;
        size_t size = m && xpc_get_type(m) == XPC_TYPE_SHMEM ? xpc_shmem_map(m, &addr) : 0;
        bae_shm *s = addr;
        if (size < sizeof *s || s->magic != BAE_SHM_MAGIC || s->version != BAE_SHM_VERSION) {
            if (size) munmap(addr, size);
            attach_failed();   /* not baed, or another version of it */
            return;
        }
        attach(s);
    });
    xpc_release(msg);
}

static void start_attaching(void)
{
    g.q = dispatch_queue_create("com.etaaudio.bae.driver", DISPATCH_QUEUE_SERIAL);
    g.timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, g.q);
    dispatch_source_set_timer(g.timer, dispatch_time(DISPATCH_TIME_NOW, 0), 100 * NSEC_PER_MSEC, 10 * NSEC_PER_MSEC);
    dispatch_source_set_event_handler(g.timer, ^{
        if (!g.attached && now_ns() >= g.next_attach) try_attach();
        bae_shm *s = atomic_load(&g.shm);
        bool sb = s && atomic_load(&s->standby);
        if (sb != atomic_exchange(&g.standby, sb) && g.host) {
            AudioObjectPropertyAddress name = { kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
            g.host->PropertiesChanged(g.host, kObjDevice, 1, &name);
        }
    });
    dispatch_resume(g.timer);
}
#endif

/* ---- properties ---- */

#define SCALAR(T, expr) do { *size = sizeof(T); if (out) { if (cap < sizeof(T)) return kAudioHardwareBadPropertySizeError; *(T *)out = (expr); } return 0; } while (0)
#define ARRAY(T, arr, cnt) do { UInt32 need_ = (UInt32)((cnt) * sizeof(T)); if (!out) { *size = need_; return 0; } \
    UInt32 k_ = cap < need_ ? cap / (UInt32)sizeof(T) * (UInt32)sizeof(T) : need_; if (k_) memcpy(out, (arr), k_); *size = k_; return 0; } while (0)
#define CFSTR_OUT(s) SCALAR(CFStringRef, (s))

/* Size (out == NULL) or data of one property. */
static OSStatus prop(AudioObjectID obj, const AudioObjectPropertyAddress *a, UInt32 qs, const void *q, UInt32 cap, UInt32 *size, void *out)
{
    pthread_mutex_lock(&g.mu);
    Float64 rate = g.rate;
    bool active = g.active;
    pthread_mutex_unlock(&g.mu);
    AudioObjectID none[1] = { 0 }, dev[1] = { kObjDevice }, str[1] = { kObjStream };
    bool output = a->mScope != kAudioObjectPropertyScopeInput;
    switch (obj) {
    case kObjPlugIn:
        switch (a->mSelector) {
        case kAudioObjectPropertyBaseClass:    SCALAR(AudioClassID, kAudioObjectClassID);
        case kAudioObjectPropertyClass:        SCALAR(AudioClassID, kAudioPlugInClassID);
        case kAudioObjectPropertyOwner:        SCALAR(AudioObjectID, kAudioObjectUnknown);
        case kAudioObjectPropertyManufacturer: CFSTR_OUT(CFSTR("ETA Audio"));
        case kAudioObjectPropertyOwnedObjects:
        case kAudioPlugInPropertyDeviceList:   ARRAY(AudioObjectID, dev, 1);
        case kAudioPlugInPropertyTranslateUIDToDevice: {
            if (qs < sizeof(CFStringRef) || !q) return kAudioHardwareBadPropertySizeError;
            CFStringRef uid = *(const CFStringRef *)q;
            SCALAR(AudioObjectID, uid && CFStringCompare(uid, CFSTR(DEVICE_UID), 0) == kCFCompareEqualTo ? kObjDevice : kAudioObjectUnknown);
        }
        case kAudioPlugInPropertyResourceBundle: CFSTR_OUT(CFSTR(""));
        default: return kAudioHardwareUnknownPropertyError;
        }
    case kObjDevice: {
        AudioValueRange rates[NRATES];
        for (size_t i = 0; i < NRATES; i++) rates[i] = (AudioValueRange){ kRates[i], kRates[i] };
        UInt32 stereo[2] = { 1, 2 };
        switch (a->mSelector) {
        case kAudioObjectPropertyBaseClass:            SCALAR(AudioClassID, kAudioObjectClassID);
        case kAudioObjectPropertyClass:                SCALAR(AudioClassID, kAudioDeviceClassID);
        case kAudioObjectPropertyOwner:                SCALAR(AudioObjectID, kObjPlugIn);
        case kAudioObjectPropertyName:                 CFSTR_OUT(atomic_load(&g.standby) ? CFSTR("BAE (standby)") : CFSTR("BAE"));
        case kAudioObjectPropertyManufacturer:         CFSTR_OUT(CFSTR("ETA Audio"));
        case kAudioObjectPropertyOwnedObjects:         ARRAY(AudioObjectID, str, output ? 1 : 0);
        case kAudioObjectPropertyControlList:          ARRAY(AudioObjectID, none, 0);
        case kAudioDevicePropertyDeviceUID:            CFSTR_OUT(CFSTR(DEVICE_UID));
        case kAudioDevicePropertyModelUID:             CFSTR_OUT(CFSTR(MODEL_UID));
        case kAudioDevicePropertyTransportType:        SCALAR(UInt32, kAudioDeviceTransportTypeVirtual);
        case kAudioDevicePropertyRelatedDevices:       ARRAY(AudioObjectID, dev, 1);
        case kAudioDevicePropertyClockDomain:          SCALAR(UInt32, 0);
        case kAudioDevicePropertyDeviceIsAlive:        SCALAR(UInt32, 1);
        case kAudioDevicePropertyDeviceIsRunning:      SCALAR(UInt32, atomic_load(&g.io_clients) > 0);
        case kAudioDevicePropertyDeviceCanBeDefaultDevice:
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice: SCALAR(UInt32, output);
        case kAudioDevicePropertyLatency:              SCALAR(UInt32, 0);
        case kAudioDevicePropertyStreams:              ARRAY(AudioObjectID, str, output ? 1 : 0);
        case kAudioDevicePropertySafetyOffset:         SCALAR(UInt32, 0);
        case kAudioDevicePropertyNominalSampleRate:    SCALAR(Float64, rate);
        case kAudioDevicePropertyAvailableNominalSampleRates: ARRAY(AudioValueRange, rates, NRATES);
        case kAudioDevicePropertyIsHidden:             SCALAR(UInt32, 0);
        case kAudioDevicePropertyPreferredChannelsForStereo: ARRAY(UInt32, stereo, 2);
        case kAudioDevicePropertyZeroTimeStampPeriod:  SCALAR(UInt32, PERIOD);
        case kAudioDevicePropertyClockIsStable:        SCALAR(UInt32, 1);
        default: return kAudioHardwareUnknownPropertyError;
        }
    }
    case kObjStream: {
        AudioStreamRangedDescription fm[NRATES];
        for (size_t i = 0; i < NRATES; i++) fm[i] = (AudioStreamRangedDescription){ asbd(kRates[i]), { kRates[i], kRates[i] } };
        switch (a->mSelector) {
        case kAudioObjectPropertyBaseClass:            SCALAR(AudioClassID, kAudioObjectClassID);
        case kAudioObjectPropertyClass:                SCALAR(AudioClassID, kAudioStreamClassID);
        case kAudioObjectPropertyOwner:                SCALAR(AudioObjectID, kObjDevice);
        case kAudioObjectPropertyOwnedObjects:         ARRAY(AudioObjectID, none, 0);
        case kAudioObjectPropertyName:                 CFSTR_OUT(CFSTR("BAE output"));
        case kAudioStreamPropertyIsActive:             SCALAR(UInt32, active);
        case kAudioStreamPropertyDirection:            SCALAR(UInt32, 0);   /* output */
        case kAudioStreamPropertyTerminalType:         SCALAR(UInt32, kAudioStreamTerminalTypeLine);
        case kAudioStreamPropertyStartingChannel:      SCALAR(UInt32, 1);
        case kAudioStreamPropertyLatency:              SCALAR(UInt32, 0);
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat:       SCALAR(AudioStreamBasicDescription, asbd(rate));
        case kAudioStreamPropertyAvailableVirtualFormats:
        case kAudioStreamPropertyAvailablePhysicalFormats: ARRAY(AudioStreamRangedDescription, fm, NRATES);
        default: return kAudioHardwareUnknownPropertyError;
        }
    }
    default:
        return kAudioHardwareBadObjectError;
    }
}

static Boolean HasProperty(AudioServerPlugInDriverRef d, AudioObjectID obj, pid_t pid, const AudioObjectPropertyAddress *a)
{
    (void)d; (void)pid;
    UInt32 size;
    CFStringRef probe = CFSTR(DEVICE_UID);
    return prop(obj, a, sizeof probe, &probe, 0, &size, NULL) == 0;
}

static OSStatus IsPropertySettable(AudioServerPlugInDriverRef d, AudioObjectID obj, pid_t pid, const AudioObjectPropertyAddress *a, Boolean *out)
{
    if (!HasProperty(d, obj, pid, a)) return kAudioHardwareUnknownPropertyError;
    *out = (obj == kObjDevice && a->mSelector == kAudioDevicePropertyNominalSampleRate) ||
           (obj == kObjStream && (a->mSelector == kAudioStreamPropertyIsActive || a->mSelector == kAudioStreamPropertyVirtualFormat ||
                                  a->mSelector == kAudioStreamPropertyPhysicalFormat));
    return 0;
}

static OSStatus GetPropertyDataSize(AudioServerPlugInDriverRef d, AudioObjectID obj, pid_t pid, const AudioObjectPropertyAddress *a,
                                    UInt32 qs, const void *q, UInt32 *out)
{
    (void)d; (void)pid;
    CFStringRef probe = CFSTR(DEVICE_UID);   /* TranslateUIDToDevice sizes without a real qualifier */
    return prop(obj, a, q ? qs : sizeof probe, q ? q : &probe, 0, out, NULL);
}

static OSStatus GetPropertyData(AudioServerPlugInDriverRef d, AudioObjectID obj, pid_t pid, const AudioObjectPropertyAddress *a,
                                UInt32 qs, const void *q, UInt32 cap, UInt32 *size, void *out)
{
    (void)d; (void)pid;
    return prop(obj, a, qs, q, cap, size, out);
}

/* Rate changes go through the HAL, which stops IO and calls PerformDeviceConfigurationChange. */
static OSStatus request_rate(Float64 rate)
{
    if (!rate_ok(rate)) return kAudioDeviceUnsupportedFormatError;
    pthread_mutex_lock(&g.mu);
    bool same = rate == g.rate;
    pthread_mutex_unlock(&g.mu);
    if (same || !g.host) return 0;
    return g.host->RequestDeviceConfigurationChange(g.host, kObjDevice, (UInt64)rate, NULL);
}

static OSStatus SetPropertyData(AudioServerPlugInDriverRef d, AudioObjectID obj, pid_t pid, const AudioObjectPropertyAddress *a,
                                UInt32 qs, const void *q, UInt32 size, const void *data)
{
    (void)d; (void)pid; (void)qs; (void)q;
    if (obj == kObjDevice && a->mSelector == kAudioDevicePropertyNominalSampleRate) {
        if (size < sizeof(Float64)) return kAudioHardwareBadPropertySizeError;
        return request_rate(*(const Float64 *)data);
    }
    if (obj == kObjStream && (a->mSelector == kAudioStreamPropertyVirtualFormat || a->mSelector == kAudioStreamPropertyPhysicalFormat)) {
        if (size < sizeof(AudioStreamBasicDescription)) return kAudioHardwareBadPropertySizeError;
        const AudioStreamBasicDescription *f = data, want = asbd(f->mSampleRate);
        if (f->mFormatID != want.mFormatID || f->mFormatFlags != want.mFormatFlags || f->mChannelsPerFrame != 2 || f->mBitsPerChannel != 32)
            return kAudioDeviceUnsupportedFormatError;
        return request_rate(f->mSampleRate);
    }
    if (obj == kObjStream && a->mSelector == kAudioStreamPropertyIsActive) {
        if (size < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
        pthread_mutex_lock(&g.mu);
        g.active = *(const UInt32 *)data != 0;
        pthread_mutex_unlock(&g.mu);
        return 0;
    }
    return kAudioHardwareUnsupportedOperationError;
}

static OSStatus PerformDeviceConfigurationChange(AudioServerPlugInDriverRef d, AudioObjectID dev, UInt64 action, void *info)
{
    (void)d; (void)dev; (void)info;
    Float64 rate = (Float64)action;
    if (!rate_ok(rate)) return kAudioDeviceUnsupportedFormatError;
    pthread_mutex_lock(&g.mu);
    g.rate = rate;
    clock_reset(rate);   /* IO is stopped during a configuration change */
    pthread_mutex_unlock(&g.mu);
    shm_publish(atomic_load(&g.shm));
    return 0;
}

static OSStatus AbortDeviceConfigurationChange(AudioServerPlugInDriverRef d, AudioObjectID dev, UInt64 action, void *info)
{
    (void)d; (void)dev; (void)action; (void)info;
    return 0;
}

/* ---- IO ---- */

static OSStatus StartIO(AudioServerPlugInDriverRef d, AudioObjectID dev, UInt32 client)
{
    (void)d; (void)dev; (void)client;
    if (atomic_fetch_add(&g.io_clients, 1) == 0) {
        pthread_mutex_lock(&g.mu);
        clock_reset(g.rate);
        pthread_mutex_unlock(&g.mu);
    }
    shm_publish(atomic_load(&g.shm));
    return 0;
}

static OSStatus StopIO(AudioServerPlugInDriverRef d, AudioObjectID dev, UInt32 client)
{
    (void)d; (void)dev; (void)client;
    unsigned n = atomic_load(&g.io_clients);
    while (n && !atomic_compare_exchange_weak(&g.io_clients, &n, n - 1)) {}
    shm_publish(atomic_load(&g.shm));
    return 0;
}

/* One zero timestamp every PERIOD frames. A lap lasts PERIOD frames at nominal * (1 + ppb / 1e9),
 * with the ppb in force when the lap starts. */
static OSStatus GetZeroTimeStamp(AudioServerPlugInDriverRef d, AudioObjectID dev, UInt32 client, Float64 *sample, UInt64 *host, UInt64 *seed)
{
    (void)d; (void)dev; (void)client;
    double now = (double)mach_absolute_time();
    bae_shm *s = atomic_load_explicit(&g.shm, memory_order_acquire);
    for (;;) {
        int64_t ppb = s ? atomic_load_explicit(&s->ppb, memory_order_relaxed) : 0;
        if (ppb > BAE_PPB_CAP || ppb < -BAE_PPB_CAP) ppb = ppb > 0 ? BAE_PPB_CAP : -BAE_PPB_CAP;
        double lap = g.ticks_per_frame * PERIOD / (1.0 + (double)ppb * 1e-9);
        if (g.lap_host + lap > now) break;
        g.lap_host += lap;
        g.lap_sample += PERIOD;
    }
    *sample = (Float64)g.lap_sample;
    *host = (UInt64)g.lap_host;
    *seed = 1;
    return 0;
}

static OSStatus WillDoIOOperation(AudioServerPlugInDriverRef d, AudioObjectID dev, UInt32 client, UInt32 op, Boolean *will, Boolean *inplace)
{
    (void)d; (void)dev; (void)client;
    *will = op == kAudioServerPlugInIOOperationWriteMix;
    *inplace = true;
    return 0;
}

static OSStatus BeginEndIO(AudioServerPlugInDriverRef d, AudioObjectID dev, UInt32 client, UInt32 op, UInt32 frames, const AudioServerPlugInIOCycleInfo *c)
{
    (void)d; (void)dev; (void)client; (void)op; (void)frames; (void)c;
    return 0;
}

/* WriteMix: the mixed output, into the ring for baed. Before baed attaches, it goes nowhere. */
static OSStatus DoIOOperation(AudioServerPlugInDriverRef d, AudioObjectID dev, AudioObjectID stream, UInt32 client, UInt32 op,
                              UInt32 frames, const AudioServerPlugInIOCycleInfo *c, void *buf, void *buf2)
{
    (void)d; (void)dev; (void)stream; (void)client; (void)c; (void)buf2;
    bae_shm *s = atomic_load_explicit(&g.shm, memory_order_acquire);
    if (s && op == kAudioServerPlugInIOOperationWriteMix && buf) bae_ring_write(&s->ring, buf, frames);
    return 0;
}

/* ---- plug-in object ---- */

static OSStatus Initialize(AudioServerPlugInDriverRef d, AudioServerPlugInHostRef host)
{
    (void)d;
    g.host = host;
    clock_reset(g.rate);
#ifndef BAE_DRIVER_TEST
    start_attaching();
#endif
    return 0;
}

static OSStatus CreateDevice(AudioServerPlugInDriverRef d, CFDictionaryRef desc, const AudioServerPlugInClientInfo *ci, AudioObjectID *out)
{
    (void)d; (void)desc; (void)ci; (void)out;
    return kAudioHardwareUnsupportedOperationError;
}

static OSStatus DestroyDevice(AudioServerPlugInDriverRef d, AudioObjectID dev)
{
    (void)d; (void)dev;
    return kAudioHardwareUnsupportedOperationError;
}

static OSStatus Client(AudioServerPlugInDriverRef d, AudioObjectID dev, const AudioServerPlugInClientInfo *ci)
{
    (void)d; (void)dev; (void)ci;
    return 0;
}

static AudioServerPlugInDriverInterface iface;
static AudioServerPlugInDriverInterface *iface_ptr = &iface;
static AudioServerPlugInDriverRef driver_ref = &iface_ptr;

static HRESULT QueryInterface(void *d, REFIID uuid, LPVOID *out)
{
    (void)d;
    CFUUIDRef req = CFUUIDCreateFromUUIDBytes(NULL, uuid);
    bool ok = CFEqual(req, IUnknownUUID) || CFEqual(req, kAudioServerPlugInDriverInterfaceUUID);
    CFRelease(req);
    *out = ok ? driver_ref : NULL;
    return ok ? S_OK : E_NOINTERFACE;
}

static ULONG AddRef(void *d) { (void)d; return 1; }    /* a single static object */
static ULONG Release(void *d) { (void)d; return 1; }

static AudioServerPlugInDriverInterface iface = {
    NULL, QueryInterface, AddRef, Release, Initialize, CreateDevice, DestroyDevice, Client, Client,
    PerformDeviceConfigurationChange, AbortDeviceConfigurationChange, HasProperty, IsPropertySettable,
    GetPropertyDataSize, GetPropertyData, SetPropertyData, StartIO, StopIO, GetZeroTimeStamp,
    WillDoIOOperation, BeginEndIO, DoIOOperation, BeginEndIO,
};

/* Named in Info.plist CFPlugInFactories. */
__attribute__((visibility("default"))) void *BAE_Create(CFAllocatorRef alloc, CFUUIDRef type)
{
    (void)alloc;
    return CFEqual(type, kAudioServerPlugInTypeUUID) ? driver_ref : NULL;
}
