// FFmpeg 0046: MP4's 'dav1' sample entry (AV1 Dolby Vision; profile 10.0
// files such as the ones in Dolby's own delivery kit carry it) through the
// patched mov demuxer and mp4 muxer.
//
//   - A file whose AV1 sample entry is 'dav1' opens as AV1, with its Dolby
//     Vision configuration, its picture size from av1C and every sample.
//     Without the isom_tags.c line it opened with no codec at all, which is
//     what mpv reported as "Failed to initialize a decoder for codec ''".
//   - The muxer writes a 'dav1' entry when asked for one (the movenc.c line),
//     and that file reads back the same way.
//   - 'av01' files are unchanged.
//
// The AV1 samples are test_mediacodec_shed_av1_sample.h's 64x64 stream.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libavformat/avformat.h"
#include "libavutil/dovi_meta.h"
#include "libavutil/mem.h"
#include "libavutil/opt.h"

#include "test_mediacodec_shed_av1_sample.h"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; fprintf(stderr, "FAIL: " __VA_ARGS__); fputc('\n', stderr); } } while (0)

static void die(const char *what) { fprintf(stderr, "%s\n", what); exit(2); }

static int leb128(const uint8_t *p, int size, int *len)
{
    unsigned v = 0;
    for (int i = 0; i < 8 && i < size; i++) {
        v |= (unsigned)(p[i] & 0x7f) << (7 * i);
        if (!(p[i] & 0x80)) {
            *len = i + 1;
            return (int)v;
        }
    }
    return -1;
}

// The temporal units (each starts at a temporal delimiter) and the sequence
// header OBU of the first one.
static int starts[128], nb_units, seq_pos, seq_size;
static void split(void)
{
    int pos = 0;
    while (pos < (int)sizeof(av1_sample)) {
        int type = (av1_sample[pos] >> 3) & 0xf, hdr = 1 + ((av1_sample[pos] >> 2) & 1), len, sz;
        if (!(av1_sample[pos] & 2))
            die("an OBU without a size field");
        if (type == 2) {
            if (nb_units == 128)
                die("too many temporal units");
            starts[nb_units++] = pos;
        }
        sz = leb128(av1_sample + pos + hdr, sizeof(av1_sample) - pos - hdr, &len);
        if (sz < 0)
            die("a bad OBU size");
        if (type == 1 && !seq_size)
            seq_pos = pos, seq_size = hdr + len + sz;
        pos += hdr + len + sz;
    }
    if (nb_units < 10 || !seq_size)
        die("the AV1 sample does not split");
}

// Writes the sample as MP4 with the given sample entry; 0 or an AVERROR.
static int write_mp4(const char *path, uint32_t tag)
{
    AVFormatContext *oc = NULL;
    AVStream *st;
    AVPacket *pkt = av_packet_alloc();
    AVDOVIDecoderConfigurationRecord *dovi;
    size_t dovi_size;
    int ret;

    if (!pkt || avformat_alloc_output_context2(&oc, NULL, "mp4", path) < 0)
        die("no mp4 muxer");
    oc->strict_std_compliance = FF_COMPLIANCE_UNOFFICIAL;   // dvvC is written only then
    st = avformat_new_stream(oc, NULL);
    st->time_base = (AVRational){ 1, 24 };
    st->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
    st->codecpar->codec_id = AV_CODEC_ID_AV1;
    st->codecpar->codec_tag = tag;
    st->codecpar->width = st->codecpar->height = 64;
    st->codecpar->extradata = av_mallocz(seq_size + AV_INPUT_BUFFER_PADDING_SIZE);
    memcpy(st->codecpar->extradata, av1_sample + seq_pos, seq_size);
    st->codecpar->extradata_size = seq_size;
    dovi = av_dovi_alloc(&dovi_size);
    dovi->dv_version_major = 1;
    dovi->dv_profile = 10;
    dovi->dv_level = 1;
    dovi->rpu_present_flag = 1;
    dovi->bl_present_flag = 1;
    dovi->dv_bl_signal_compatibility_id = 0;
    if (!av_packet_side_data_add(&st->codecpar->coded_side_data, &st->codecpar->nb_coded_side_data,
                                 AV_PKT_DATA_DOVI_CONF, dovi, dovi_size, 0))
        die("no side data");

    if ((ret = avio_open(&oc->pb, path, AVIO_FLAG_WRITE)) < 0)
        die("cannot open the output");
    ret = avformat_write_header(oc, NULL);
    for (int i = 0; ret >= 0 && i < nb_units; i++) {
        int end = i + 1 < nb_units ? starts[i + 1] : (int)sizeof(av1_sample);
        if (av_new_packet(pkt, end - starts[i]) < 0)
            die("no packet");
        memcpy(pkt->data, av1_sample + starts[i], end - starts[i]);
        pkt->pts = pkt->dts = i;
        pkt->duration = 1;
        pkt->flags = i == 0 ? AV_PKT_FLAG_KEY : 0;
        ret = av_interleaved_write_frame(oc, pkt);
    }
    if (ret >= 0)
        ret = av_write_trailer(oc);
    avio_closep(&oc->pb);
    avformat_free_context(oc);
    av_packet_free(&pkt);
    return ret;
}

// The fourcc of the file's (one) video sample entry, from inside its stsd.
static long entry_offset(const uint8_t *buf, long size)
{
    for (long i = 0; i + 16 + 8 <= size; i++)
        if (!memcmp(buf + i, "stsd", 4))
            return i + 4 + 4 + 4 + 4;   // version/flags, entry count, the entry's size
    return -1;
}

static uint8_t *load(const char *path, long *size)
{
    FILE *f = fopen(path, "rb");
    uint8_t *buf;
    if (!f || fseek(f, 0, SEEK_END) || (*size = ftell(f)) <= 0 || fseek(f, 0, SEEK_SET))
        die("cannot read the file back");
    buf = malloc(*size);
    if (!buf || fread(buf, 1, *size, f) != (size_t)*size)
        die("cannot read the file back");
    fclose(f);
    return buf;
}

static void retag(const char *from, const char *to, const char *tag)
{
    long size, at;
    uint8_t *buf = load(from, &size);
    FILE *f;
    at = entry_offset(buf, size);
    if (at < 0 || memcmp(buf + at, "av01", 4))
        die("the av01 file has no av01 sample entry where expected");
    memcpy(buf + at, tag, 4);
    if (!(f = fopen(to, "wb")) || fwrite(buf, 1, size, f) != (size_t)size || fclose(f))
        die("cannot write the retagged file");
    free(buf);
}

static void read_back(const char *path, const char *name, uint32_t tag, int dovi_expected)
{
    AVFormatContext *ic = NULL;
    AVPacket *pkt = av_packet_alloc();
    AVCodecParameters *par;
    const AVPacketSideData *sd;
    int ret, packets = 0, bytes = 0;

    if ((ret = avformat_open_input(&ic, path, NULL, NULL)) < 0) {
        CHECK(0, "%s: the file does not open (%d)", name, ret);
        av_packet_free(&pkt);
        return;
    }
    avformat_find_stream_info(ic, NULL);
    CHECK(ic->nb_streams == 1, "%s: %u streams, 1 written", name, ic->nb_streams);
    par = ic->streams[0]->codecpar;
    CHECK(par->codec_id == AV_CODEC_ID_AV1, "%s: codec %s, not av1", name, avcodec_get_name(par->codec_id));
    CHECK(par->codec_tag == tag, "%s: sample entry 0x%08x, 0x%08x expected", name, par->codec_tag, tag);
    CHECK(par->width == 64 && par->height == 64, "%s: %dx%d, 64x64 written", name, par->width, par->height);
    CHECK(par->extradata_size > 4 && (par->extradata[0] & 0x80), "%s: no av1C read (%d bytes)", name, par->extradata_size);
    sd = av_packet_side_data_get(par->coded_side_data, par->nb_coded_side_data, AV_PKT_DATA_DOVI_CONF);
    if (dovi_expected) {
        const AVDOVIDecoderConfigurationRecord *d = sd ? (const void *)sd->data : NULL;
        CHECK(d && d->dv_profile == 10 && d->bl_present_flag && d->rpu_present_flag
              && d->dv_bl_signal_compatibility_id == 0,
              "%s: the Dolby Vision configuration (profile 10.0) is not read", name);
    }
    while (av_read_frame(ic, pkt) >= 0) {
        packets++;
        bytes += pkt->size;
        av_packet_unref(pkt);
    }
    CHECK(packets == nb_units, "%s: %d packets read, %d written", name, packets, nb_units);
    CHECK(bytes > (int)sizeof(av1_sample) / 2, "%s: only %d bytes read", name, bytes);
    avformat_close_input(&ic);
    av_packet_free(&pkt);
}

int main(int argc, char **argv)
{
    char av01[1024], dav1[1024], retagged[1024];
    const uint32_t AV01 = MKTAG('a', 'v', '0', '1'), DAV1 = MKTAG('d', 'a', 'v', '1');
    int ret;

    if (argc != 2)
        die("usage: test_mov_dav1_sample_entry <dir>");
    av_log_set_level(AV_LOG_ERROR);
    split();
    snprintf(av01, sizeof(av01), "%s/av01.mp4", argv[1]);
    snprintf(dav1, sizeof(dav1), "%s/dav1.mp4", argv[1]);
    snprintf(retagged, sizeof(retagged), "%s/retagged.mp4", argv[1]);

    // 'av01' as before.
    ret = write_mp4(av01, AV01);
    CHECK(ret >= 0, "av01: the muxer refuses it (%d)", ret);
    if (ret >= 0) {
        read_back(av01, "av01", AV01, 1);
        // The same file with its sample entry renamed 'dav1', as a Dolby
        // Vision profile 10.0 file has it: the reading half alone.
        retag(av01, retagged, "dav1");
        read_back(retagged, "av01 renamed dav1", DAV1, 1);
    }

    // The muxer's half: -tag:v dav1.
    ret = write_mp4(dav1, DAV1);
    CHECK(ret >= 0, "dav1: the muxer refuses the dav1 tag (%d)", ret);
    if (ret >= 0)
        read_back(dav1, "dav1", DAV1, 1);

    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("dav1 sample entry: read as AV1 with its Dolby Vision configuration, written on request; av01 unchanged (%d samples)\n",
           nb_units);
    return 0;
}
