// The chroma place vo_avfoundation writes to an uploaded 4:2:0 frame (patch
// 0350), against the real CoreVideo.
#include <assert.h>
#include <stdio.h>

#include <CoreFoundation/CoreFoundation.h>
#include <CoreVideo/CoreVideo.h>

// libplacebo's enum pl_chroma_location
enum {
    PL_CHROMA_UNKNOWN, PL_CHROMA_LEFT, PL_CHROMA_CENTER, PL_CHROMA_TOP_LEFT,
    PL_CHROMA_TOP_CENTER, PL_CHROMA_BOTTOM_LEFT, PL_CHROMA_BOTTOM_CENTER,
};

#include "avf_chroma_place.inc"

static int is(CVPixelBufferRef b, CFStringRef want)
{
    CFTypeRef have = CVBufferGetAttachment(b, kCVImageBufferChromaLocationTopFieldKey, NULL);
    return want ? have && CFEqual(have, want) : !have;
}

int main(void)
{
    assert(CFEqual(avf_chroma_place(PL_CHROMA_TOP_LEFT), kCVImageBufferChromaLocation_TopLeft));
    assert(CFEqual(avf_chroma_place(PL_CHROMA_CENTER), kCVImageBufferChromaLocation_Center));
    assert(CFEqual(avf_chroma_place(PL_CHROMA_TOP_CENTER), kCVImageBufferChromaLocation_Top));
    assert(CFEqual(avf_chroma_place(PL_CHROMA_BOTTOM_LEFT), kCVImageBufferChromaLocation_BottomLeft));
    assert(CFEqual(avf_chroma_place(PL_CHROMA_BOTTOM_CENTER), kCVImageBufferChromaLocation_Bottom));
    // MPEG-2's and unknown: no tag, as before.
    assert(!avf_chroma_place(PL_CHROMA_LEFT));
    assert(!avf_chroma_place(PL_CHROMA_UNKNOWN));

    CVPixelBufferRef b;
    assert(!CVPixelBufferCreate(NULL, 64, 64, kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange, NULL, &b));
    assert(is(b, NULL));
    avf_tag_chroma_place(b, NULL);
    assert(is(b, NULL));
    avf_tag_chroma_place(b, kCVImageBufferChromaLocation_TopLeft);
    assert(is(b, kCVImageBufferChromaLocation_TopLeft));
    // A pool's buffer comes back for another stream.
    avf_tag_chroma_place(b, kCVImageBufferChromaLocation_Center);
    assert(is(b, kCVImageBufferChromaLocation_Center));
    avf_tag_chroma_place(b, NULL);
    assert(is(b, NULL));
    CVPixelBufferRelease(b);
    puts("test_avf_chroma_place: ok");
    return 0;
}
