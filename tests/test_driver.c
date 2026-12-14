/* BAE driver checks without coreaudiod: properties, rate changes, the clock. SPDX-License-Identifier: MPL-2.0
 * Run: make check (built with the address and undefined-behaviour sanitizers). */
#include "bae_shm.h"
#include <CoreAudio/AudioServerPlugIn.h>
#include <stdlib.h>
void bae_driver_test_attach(bae_shm *s);
#include <assert.h>
#include <mach/mach_time.h>
#include <stdio.h>
#include <unistd.h>

void *BAE_Create(CFAllocatorRef alloc, CFUUIDRef type);

static AudioObjectPropertyAddress addr(AudioObjectPropertySelector s)
{
    return (AudioObjectPropertyAddress){ s, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
}

int main(void)
{
    AudioServerPlugInDriverRef d = BAE_Create(NULL, kAudioServerPlugInTypeUUID);
    assert(d && (*d)->Initialize(d, NULL) == 0);
    assert(BAE_Create(NULL, kAudioServerPlugInDriverInterfaceUUID) == NULL);

    /* The plug-in lists one device and finds it by UID. */
    AudioObjectPropertyAddress a = addr(kAudioPlugInPropertyDeviceList);
    AudioObjectID ids[4]; UInt32 size = 0;
    assert((*d)->GetPropertyData(d, kAudioObjectPlugInObject, 0, &a, 0, NULL, sizeof ids, &size, ids) == 0);
    assert(size == sizeof(AudioObjectID) && ids[0] == 2);
    CFStringRef uid = CFSTR("com.etaaudio.bae.device");
    AudioObjectID found = 0;
    a = addr(kAudioPlugInPropertyTranslateUIDToDevice);
    assert((*d)->GetPropertyData(d, kAudioObjectPlugInObject, 0, &a, sizeof uid, &uid, sizeof found, &size, &found) == 0 && found == 2);

    /* Name, UID, an output stream, no controls, six rates. */
    CFStringRef s = NULL;
    a = addr(kAudioObjectPropertyName);
    assert((*d)->GetPropertyData(d, 2, 0, &a, 0, NULL, sizeof s, &size, &s) == 0 && CFStringCompare(s, CFSTR("BAE"), 0) == kCFCompareEqualTo);
    a = addr(kAudioDevicePropertyDeviceUID);
    assert((*d)->GetPropertyData(d, 2, 0, &a, 0, NULL, sizeof s, &size, &s) == 0 && CFStringCompare(s, uid, 0) == kCFCompareEqualTo);
    a = (AudioObjectPropertyAddress){ kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain };
    assert((*d)->GetPropertyData(d, 2, 0, &a, 0, NULL, sizeof ids, &size, ids) == 0 && size == sizeof(AudioObjectID) && ids[0] == 3);
    a = (AudioObjectPropertyAddress){ kAudioDevicePropertyStreams, kAudioObjectPropertyScopeInput, kAudioObjectPropertyElementMain };
    assert((*d)->GetPropertyData(d, 2, 0, &a, 0, NULL, sizeof ids, &size, ids) == 0 && size == 0);   /* never a recording device */
    a = addr(kAudioObjectPropertyControlList);
    assert((*d)->GetPropertyData(d, 2, 0, &a, 0, NULL, sizeof ids, &size, ids) == 0 && size == 0);
    a = addr(kAudioDevicePropertyAvailableNominalSampleRates);
    assert((*d)->GetPropertyDataSize(d, 2, 0, &a, 0, NULL, &size) == 0 && size == 6 * sizeof(AudioValueRange));

    /* Stream format: stereo interleaved 32-bit float. */
    AudioStreamBasicDescription f;
    a = addr(kAudioStreamPropertyVirtualFormat);
    assert((*d)->GetPropertyData(d, 3, 0, &a, 0, NULL, sizeof f, &size, &f) == 0);
    assert(f.mChannelsPerFrame == 2 && f.mBitsPerChannel == 32 && (f.mFormatFlags & kAudioFormatFlagIsFloat) && f.mBytesPerFrame == 8);

    /* Rates: settable; an unlisted one is refused; the change lands through the configuration path. */
    Boolean settable = false;
    a = addr(kAudioDevicePropertyNominalSampleRate);
    assert((*d)->IsPropertySettable(d, 2, 0, &a, &settable) == 0 && settable);
    Float64 r = 22050;
    assert((*d)->SetPropertyData(d, 2, 0, &a, 0, NULL, sizeof r, &r) != 0);
    assert((*d)->PerformDeviceConfigurationChange(d, 2, 96000, NULL) == 0);
    assert((*d)->GetPropertyData(d, 2, 0, &a, 0, NULL, sizeof r, &size, &r) == 0 && r == 96000);
    assert((*d)->PerformDeviceConfigurationChange(d, 2, 12345, NULL) != 0);

    /* Unknown objects and properties are errors, not crashes. */
    a = addr(kAudioObjectPropertyName);
    assert((*d)->GetPropertyData(d, 99, 0, &a, 0, NULL, sizeof s, &size, &s) != 0);
    a = addr('zzzz');
    assert(!(*d)->HasProperty(d, 2, 0, &a));

    /* Clock: zero timestamps advance by whole periods at the nominal rate. */
    assert((*d)->StartIO(d, 2, 1) == 0);
    Float64 s0, s1; UInt64 h0, h1, seed;
    (*d)->GetZeroTimeStamp(d, 2, 1, &s0, &h0, &seed);
    usleep(400000);   /* 0.4 s at 96 kHz = 38,400 frames: at least two 16,384-frame periods */
    (*d)->GetZeroTimeStamp(d, 2, 1, &s1, &h1, &seed);
    assert(s1 - s0 >= 2 * 16384 && (UInt64)(s1 - s0) % 16384 == 0 && h1 > h0);
    mach_timebase_info_data_t tb; mach_timebase_info(&tb);
    double secs = (double)(h1 - h0) * tb.numer / tb.denom / 1e9, rate = (s1 - s0) / secs;
    assert(rate > 95990 && rate < 96010);
    /* Attached to baed's memory: the device says its rate and that IO runs, WriteMix fills the ring,
     * and the clock follows ppb: +1000 ppm runs 1000 ppm fast. */
    bae_shm *shm = calloc(1, sizeof *shm);
    shm->magic = BAE_SHM_MAGIC; shm->version = BAE_SHM_VERSION;
    bae_driver_test_attach(shm);
    assert(atomic_load(&shm->rate) == 96000 && atomic_load(&shm->running) == 1);
    float mix[2 * 64];
    for (int i = 0; i < 128; i++) mix[i] = (float)i;
    assert((*d)->DoIOOperation(d, 2, 3, 1, kAudioServerPlugInIOOperationWriteMix, 64, &(AudioServerPlugInIOCycleInfo){ 0 }, mix, NULL) == 0);
    assert(atomic_load(&shm->ring.wpos) == 64 && shm->ring.buf[127] == 127.0f);
    atomic_store(&shm->ppb, 1000000);
    (*d)->StopIO(d, 2, 1);
    assert(atomic_load(&shm->running) == 0);
    assert((*d)->StartIO(d, 2, 1) == 0);
    (*d)->GetZeroTimeStamp(d, 2, 1, &s0, &h0, &seed);
    usleep(1200000);
    (*d)->GetZeroTimeStamp(d, 2, 1, &s1, &h1, &seed);
    secs = (double)(h1 - h0) * tb.numer / tb.denom / 1e9; rate = (s1 - s0) / secs;
    assert(rate > 96060 && rate < 96130);   /* 96 kHz + 1000 ppm = 96,096 */
    atomic_store(&shm->ppb, 0);

    a = addr(kAudioDevicePropertyDeviceIsRunning);
    UInt32 running = 0;
    assert((*d)->GetPropertyData(d, 2, 0, &a, 0, NULL, sizeof running, &size, &running) == 0 && running == 1);
    (*d)->StopIO(d, 2, 1);
    (*d)->StopIO(d, 2, 1);   /* an extra stop doesn't wrap the count */
    assert((*d)->GetPropertyData(d, 2, 0, &a, 0, NULL, sizeof running, &size, &running) == 0 && running == 0);

    puts("test_driver: ok");
    return 0;
}
