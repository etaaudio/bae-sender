/* BAE Core Audio plug-in: the "BAE" output device. SPDX-License-Identifier: MPL-2.0
 *
 * One output device with one stereo float stream. Apps play to it; it discards what it
 * receives. BAE Player takes the audio with a process tap of this device, runs BAE's
 * effects and plays the result into ETA (design: docs/designs/eta-bae.md, "The BAE driver").
 * Written from scratch against AudioServerPlugIn.h, following the structure of ETA's own
 * plug-in (ETA/mac/Driver/ETADriver.c, MIT, ETA Audio LLC); no Apple sample or GPL code.
 *
 * Threads: the HAL's property threads take g.mu; the IO thread (GetZeroTimeStamp,
 * DoIOOperation) touches only the clock, which nothing else writes while IO runs.
 * The clock runs at nominal * (1 + ppb / 1e9). BAE Player, as BAE's own ETA sender, sets ppb
 * through the custom property 'bppb' so apps play at the DAC's pace, as ETA's plug-in does for
 * etad; each 16,384-frame lap takes the offset in force when it starts.
 * ponytail: no volume, no controls; 'bppb' is the only channel to BAE Player. */
#include <CoreAudio/AudioServerPlugIn.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <string.h>

enum { kObjPlugIn = kAudioObjectPlugInObject, kObjDevice = 2, kObjStream = 3 };
#define DEVICE_UID "com.etaaudio.bae.device"
#define MODEL_UID  "com.etaaudio.bae.model"
#define PERIOD     16384u   /* frames per zero timestamp */
#define kPropPPB   'bppb'   /* custom: the clock's rate offset, parts per billion (CFNumber, SInt64) */
#define PPB_CAP    1000000  /* +/-1000 ppm, far past any real DAC */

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
    _Atomic int64_t ppb;      /* from BAE Player ('bppb') */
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
        case kAudioObjectPropertyName:                 CFSTR_OUT(CFSTR("BAE"));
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
        case kAudioObjectPropertyCustomPropertyInfoList: {
            AudioServerPlugInCustomPropertyInfo info[1] = { { kPropPPB, kAudioServerPlugInCustomPropertyDataTypeCFPropertyList,
                                                              kAudioServerPlugInCustomPropertyDataTypeNone } };
            ARRAY(AudioServerPlugInCustomPropertyInfo, info, 1);
        }
        case kPropPPB: {
            SInt64 v = atomic_load(&g.ppb);
            SCALAR(CFPropertyListRef, out ? CFNumberCreate(NULL, kCFNumberSInt64Type, &v) : NULL);   /* the caller releases it */
        }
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
    *out = (obj == kObjDevice && (a->mSelector == kAudioDevicePropertyNominalSampleRate || a->mSelector == kPropPPB)) ||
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
    if (obj == kObjDevice && a->mSelector == kPropPPB) {
        if (size < sizeof(CFPropertyListRef)) return kAudioHardwareBadPropertySizeError;
        CFPropertyListRef v = *(const CFPropertyListRef *)data;
        SInt64 ppb = 0;
        if (!v || CFGetTypeID(v) != CFNumberGetTypeID() || !CFNumberGetValue((CFNumberRef)v, kCFNumberSInt64Type, &ppb))
            return kAudioHardwareIllegalOperationError;
        atomic_store(&g.ppb, ppb > PPB_CAP ? PPB_CAP : ppb < -PPB_CAP ? -PPB_CAP : ppb);
        return 0;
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
    return 0;
}

static OSStatus StopIO(AudioServerPlugInDriverRef d, AudioObjectID dev, UInt32 client)
{
    (void)d; (void)dev; (void)client;
    unsigned n = atomic_load(&g.io_clients);
    while (n && !atomic_compare_exchange_weak(&g.io_clients, &n, n - 1)) {}
    return 0;
}

/* One zero timestamp every PERIOD frames. A lap lasts PERIOD frames at nominal * (1 + ppb / 1e9),
 * with the ppb in force when the lap starts. */
static OSStatus GetZeroTimeStamp(AudioServerPlugInDriverRef d, AudioObjectID dev, UInt32 client, Float64 *sample, UInt64 *host, UInt64 *seed)
{
    (void)d; (void)dev; (void)client;
    double now = (double)mach_absolute_time();
    for (;;) {
        double lap = g.ticks_per_frame * PERIOD / (1.0 + (double)atomic_load_explicit(&g.ppb, memory_order_relaxed) * 1e-9);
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

/* WriteMix: the mixed output. BAE Player's tap has its copy; the device keeps nothing. */
static OSStatus DoIOOperation(AudioServerPlugInDriverRef d, AudioObjectID dev, AudioObjectID stream, UInt32 client, UInt32 op,
                              UInt32 frames, const AudioServerPlugInIOCycleInfo *c, void *buf, void *buf2)
{
    (void)d; (void)dev; (void)stream; (void)client; (void)op; (void)frames; (void)c; (void)buf; (void)buf2;
    return 0;
}

/* ---- plug-in object ---- */

static OSStatus Initialize(AudioServerPlugInDriverRef d, AudioServerPlugInHostRef host)
{
    (void)d;
    g.host = host;
    clock_reset(g.rate);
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
