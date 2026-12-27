// The output device chosen on a Mac (--audio-device=avfoundation/<UID>), for
// decoded sound and for a compressed stream (patch 0446). The other device is
// an aggregate one over the default output, which only this process sees; it is
// taken away again, as one that is unplugged. Silence only. The harnesses are
// test_ao_avfoundation_fallback.m's (-DCOMPRESSED) and
// test_ao_avfoundation_resume.m's. Run scripts/test_ao_chosen_device.sh.
#define main harness_main
#ifdef COMPRESSED
#include "test_ao_avfoundation_fallback.m"
#define GONE logged(MSGL_WARN, "is not there")
#else
#include "test_ao_avfoundation_resume.m"
#define GONE logged("is not there")
#endif
#undef main

#define CHOSEN "pluet.test.chosen-device"

static AudioObjectID make_device(void)
{
    char uid[256];
    if (!ao_avfoundation_route_id(uid, sizeof(uid)))
        return kAudioObjectUnknown;
    NSString *sub = [NSString stringWithUTF8String:uid];
    AudioObjectID device = kAudioObjectUnknown;
    AudioHardwareCreateAggregateDevice((CFDictionaryRef)@{
        @kAudioAggregateDeviceUIDKey: @CHOSEN,
        @kAudioAggregateDeviceNameKey: @"chosen",
        @kAudioAggregateDeviceIsPrivateKey: @1,
        @kAudioAggregateDeviceSubDeviceListKey: @[@{@kAudioSubDeviceUIDKey: sub}],
        @kAudioAggregateDeviceMainSubDeviceKey: sub,
    }, &device);
    // There once the system knows it by its UID, as every device an app can
    // offer; a slow machine takes a moment.
    AudioObjectPropertyAddress by_uid = {kAudioHardwarePropertyTranslateUIDToDevice,
                                         kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    CFStringRef chosen = CFSTR(CHOSEN);
    for (int n = 0; device != kAudioObjectUnknown && n < 500; n++) {
        AudioObjectID found = kAudioObjectUnknown;
        UInt32 size = sizeof(found);
        if (!AudioObjectGetPropertyData(kAudioObjectSystemObject, &by_uid, sizeof(chosen), &chosen, &size, &found)
            && found != kAudioObjectUnknown)
            break;
        usleep(10000);
    }
    return device;
}

// The device the output that opens for `format` plays on (nil: the default).
static NSString *device_of(int format, char *device)
{
    struct ao *ao = calloc(1, sizeof(*ao));
    struct priv *p = calloc(1, sizeof(*p));
    *p = *(const struct priv *)audio_out_avfoundation.priv_defaults;
    ao->priv = p;
    ao->format = format;
    ao->samplerate = 48000;
    ao->channels.num = 2;
    ao->device = device;
    atomic_store(&ao->gain, 1.0f);
    CHECK(audio_out_avfoundation.init(ao) >= 0, "the output opens");
    NSString *uid = p->spdif ? p->player.audioOutputDeviceUniqueID : p->renderer.audioOutputDeviceUniqueID;
    uid = [[uid copy] autorelease];
    audio_out_avfoundation.uninit(ao);
    return uid;
}

int main(void)
{
    @autoreleasepool {
        AudioObjectID device = make_device();
        if (device == kAudioObjectUnknown) {
            puts("skipped: this Mac has no output, or makes no second one");
            return 0;
        }
        struct { int format; const char *name; } kinds[] = {
#ifdef COMPRESSED
            {AF_FORMAT_S_AC3, "Dolby Digital"}, {AF_FORMAT_S_EAC3, "Dolby Digital Plus"},
#else
            {AF_FORMAT_FLOAT, "decoded sound"},
#endif
        };
        const int num = MP_ARRAY_SIZE(kinds);
        for (int n = 0; n < num; n++) {
            NSString *uid = device_of(kinds[n].format, CHOSEN);
            CHECK([uid isEqualToString:@CHOSEN], "%s plays on the device that was chosen (%s)",
                  kinds[n].name, uid.UTF8String);
            CHECK(!device_of(kinds[n].format, NULL), "%s follows the default with none chosen", kinds[n].name);
        }
        AudioHardwareDestroyAggregateDevice(device);
        for (int n = 0; n < 200 && !GONE; n++) {
            usleep(10000);
            device_of(kinds[0].format, CHOSEN);
        }
        for (int n = 0; n < num; n++) {
            NSString *uid = device_of(kinds[n].format, CHOSEN);
            CHECK(!uid, "%s: the default while the chosen one is gone (%s)", kinds[n].name, uid.UTF8String);
        }
        device = make_device();
        if (device != kAudioObjectUnknown) {
            for (int n = 0; n < num; n++)
                CHECK([device_of(kinds[n].format, CHOSEN) isEqualToString:@CHOSEN],
                      "%s: back when it is there again", kinds[n].name);
            AudioHardwareDestroyAggregateDevice(device);
        }
    }
    #ifdef COMPRESSED
    const char *what = "a compressed stream";
#else
    const char *what = "decoded sound";
#endif
    printf("%s: %s\n", what, failures ? "FAILED" : "all passed");
    return failures != 0;
}
