/*
 * AirVita: H.264 hardware decoding (sceAvcdec) into vita2d textures.
 *
 * The AirPlay mirror thread calls video_submit() with Annex-B access units
 * (SPS/PPS already prepended by UxPlay).  Frames are decoded straight into
 * one of three textures; the main thread draws the most recent one.
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#include <stdio.h>
#include <stdlib.h>
#include <malloc.h>
#include <string.h>
#include <pthread.h>

#include <psp2/kernel/sysmem.h>
#include <psp2/sysmodule.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/videodec.h>
#include <psp2/gxm.h>
#include <vita2d.h>

#include "video_vita.h"
#include "h264_sps.h"
#include "log.h"

#define NUM_TEXTURES   3
#define ES_BUFFER_SIZE (4 * 1024 * 1024)
#define REF_FRAMES     5
#define SCREEN_W       960
#define SCREEN_H       544
#define ALIGN(x, a)    (((x) + ((a) - 1)) & ~((a) - 1))

static vita2d_texture *textures[NUM_TEXTURES];
static int latest = -1;       /* last fully decoded texture */
static int displaying = -1;   /* texture used by the frame being drawn */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static SceAvcdecCtrl decoder;
static SceUID decoder_block = -1;
static void *es_buffer;
static int decoder_ready;
static int library_ready;

static volatile int src_width, src_height;
static volatile unsigned int frames_ok, frames_err;

static int dec_width, dec_height;

static int dec_refs;          /* reference frames the decoder was made for */
static int want_refs;         /* reference frames the stream asked for last */
static int base_width, base_height, base_refs;   /* decoder made at start (textures' size) */

int video_max_width(void)  { return dec_width; }
int video_max_height(void) { return dec_height; }

/* memory types the decoder's frame buffer may need */
static const struct { int type; const char *name; } memtypes[] = {
    { SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, "CDRAM" },
    { SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW, "PHYCONT_NC" },
    { SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_RW, "PHYCONT" },
    { SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, "MAIN" },
};

/* library + decoder for w x h pictures and refs reference frames; 0 = ready */
static int decoder_create(int w, int h, int refs)
{
    SceVideodecQueryInitInfoHwAvcdec init;
    memset(&init, 0, sizeof(init));
    init.size = sizeof(init);
    init.horizontal = w;
    init.vertical = h;
    init.numOfRefFrames = refs;
    init.numOfStreams = 1;
    int ret = sceVideodecInitLibrary(SCE_VIDEODEC_TYPE_HW_AVCDEC, &init);
    LOG("video: sceVideodecInitLibrary %dx%d refs %d -> 0x%08X", w, h, refs, ret);
    if (ret < 0) return -1;
    library_ready = 1;

    SceAvcdecQueryDecoderInfo query;
    memset(&query, 0, sizeof(query));
    query.horizontal = init.horizontal;
    query.vertical = init.vertical;
    query.numOfRefFrames = init.numOfRefFrames;

    SceAvcdecDecoderInfo info;
    memset(&info, 0, sizeof(info));
    ret = sceAvcdecQueryDecoderMemSize(SCE_VIDEODEC_TYPE_HW_AVCDEC, &query, &info);
    LOG("video: sceAvcdecQueryDecoderMemSize -> 0x%08X (%u bytes)", ret, info.frameMemSize);
    if (ret >= 0) {
        unsigned int frame_mem = ALIGN(info.frameMemSize, 1024 * 1024);
        for (unsigned int t = 0; t < sizeof(memtypes) / sizeof(memtypes[0]); t++) {
            decoder_block = sceKernelAllocMemBlock("airvita_decoder", memtypes[t].type,
                                                   frame_mem, NULL);
            if (decoder_block < 0) {
                LOG("video: alloc %s %u bytes -> 0x%08X", memtypes[t].name, frame_mem, decoder_block);
                continue;
            }
            memset(&decoder, 0, sizeof(decoder));
            sceKernelGetMemBlockBase(decoder_block, &decoder.frameBuf.pBuf);
            decoder.frameBuf.size = frame_mem;
            ret = sceAvcdecCreateDecoder(SCE_VIDEODEC_TYPE_HW_AVCDEC, &decoder, &query);
            LOG("video: sceAvcdecCreateDecoder (%s) -> 0x%08X", memtypes[t].name, ret);
            if (ret >= 0) {
                decoder_ready = 1;
                dec_width = w;
                dec_height = h;
                dec_refs = refs;
                return 0;
            }
            sceKernelFreeMemBlock(decoder_block);
            decoder_block = -1;
        }
    }
    sceVideodecTermLibrary(SCE_VIDEODEC_TYPE_HW_AVCDEC);
    library_ready = 0;
    return -1;
}

static void decoder_destroy(void)
{
    if (decoder_ready) {
        sceAvcdecDeleteDecoder(&decoder);
        decoder_ready = 0;
    }
    if (library_ready) {
        sceVideodecTermLibrary(SCE_VIDEODEC_TYPE_HW_AVCDEC);
        library_ready = 0;
    }
    if (decoder_block >= 0) sceKernelFreeMemBlock(decoder_block);
    decoder_block = -1;
}

int video_init(void)
{
    int ret;

    ret = sceSysmoduleLoadModule(SCE_SYSMODULE_AVCDEC);
    LOG("video: load AVCDEC module 0x%08X", ret);

    /* try the largest decoder first, fall back to smaller ones */
    static const struct { int w, h, refs; } modes[] = {
        /* the hardware decoder holds about 2 x refs + 1 pictures before
         * output, and the Mac stream uses a single reference frame, so try
         * the smallest reference count first */
        { 1280, 720, 1 }, { 1280, 720, 2 }, { 1280, 720, 3 }, { 1280, 720, 5 },
        { 960, 544, 1 },  { 960, 544, 2 },  { 960, 544, 3 },  { 960, 544, 5 },
    };
    for (unsigned int m = 0; m < sizeof(modes) / sizeof(modes[0]) && !decoder_ready; m++)
        decoder_create(modes[m].w, modes[m].h, modes[m].refs);
    if (!decoder_ready) return -1;
    want_refs = base_refs = dec_refs;
    base_width = dec_width;
    base_height = dec_height;

    /* compressed input: plain heap memory, like Moonlight */
    es_buffer = memalign(256, ES_BUFFER_SIZE);
    if (!es_buffer) {
        LOG("video: ES buffer allocation failed");
        return -1;
    }

    for (int i = 0; i < NUM_TEXTURES; i++) {
        /* X8 format: alpha written by the decoder is ignored, picture is opaque */
        textures[i] = vita2d_create_empty_texture_format(dec_width, dec_height,
                                                         SCE_GXM_TEXTURE_FORMAT_X8U8U8U8_1BGR);
        if (!textures[i]) {
            LOG("video: texture %d allocation failed", i);
            return -1;
        }
        vita2d_texture_set_filters(textures[i], SCE_GXM_TEXTURE_FILTER_LINEAR,
                                   SCE_GXM_TEXTURE_FILTER_LINEAR);
    }

    LOG("video: decoder ready (%dx%d)", dec_width, dec_height);
    return 0;
}

void video_fini(void)
{
    decoder_destroy();
    free(es_buffer);
    es_buffer = NULL;
    vita2d_wait_rendering_done();
    for (int i = 0; i < NUM_TEXTURES; i++) {
        if (textures[i]) vita2d_free_texture(textures[i]);
        textures[i] = NULL;
    }
}

void video_set_source_size(int width, int height)
{
    src_width = width;
    src_height = height;
}

/* empty-unit pull state, defined with the pulls below */
static int pull_armed, pull_off, pull_err_run, pull_floor;

void video_reset(void)
{
    pthread_mutex_lock(&lock);
    latest = -1;
    pthread_mutex_unlock(&lock);
    src_width = src_height = 0;
    frames_err = 0;
    pull_armed = 0;
    pull_off = 0;
    pull_err_run = 0;
    pull_floor = 0;
}

/* statistics, logged every ~2 seconds */
static SceUInt64 st_window_start, st_last_arrival;
static unsigned int st_frames, st_bursts, st_bytes;
static unsigned int total_in, total_out;   /* access units given / pictures returned */
static SceUInt64 st_decode_total, st_decode_max, st_gap_max;
/* end-to-end delay (Mac capture -> Vita), from the AirPlay clock sync */
static int64_t st_lat_in_total, st_lat_in_max, st_lat_out_total, st_lat_out_max;
static unsigned int st_lat_count;

uint64_t get_local_time(void);   /* UxPlay: local clock in ns */

/* time each access unit spends inside the decoder (local clock only) */
#define HOLD_FIFO 64
static SceUInt64 hold_fifo[HOLD_FIFO];
static unsigned int hold_head, hold_tail;
static SceUInt64 st_hold_total, st_hold_max;
static unsigned int st_hold_count;
/* empty-unit pull state (see pull_pending_pictures) */
static int pull_enabled = 1;     /* user setting ("pull" in config.txt) */
static int pull_armed;           /* only once the decoder has handed a picture */
static int pull_off;             /* refused 3 times in a row: off until the next stream */
static int pull_err_run;
static int pull_floor = 0;
static SceUInt64 pull_last_probe;
static unsigned int st_pull_ok, st_pull_empty, st_pull_err, pull_err_total;


static void stats_latency(uint64_t capture_ns, uint64_t received_ns, uint64_t decoded_ns)
{
    if (!capture_ns) return;      /* clocks not synchronised yet */
    int64_t in = (int64_t) (received_ns - capture_ns) / 1000;   /* us */
    int64_t out = (int64_t) (decoded_ns - capture_ns) / 1000;
    if (in < -1000000 || in > 10000000) return;  /* implausible: bad sync */
    st_lat_in_total += in;
    st_lat_out_total += out;
    if (in > st_lat_in_max) st_lat_in_max = in;
    if (out > st_lat_out_max) st_lat_out_max = out;
    st_lat_count++;
}

static void stats_frame(SceUInt64 arrival, SceUInt64 decode_us, int len)
{
    if (!st_window_start) st_window_start = arrival;
    if (st_last_arrival) {
        SceUInt64 gap = arrival - st_last_arrival;
        if (gap < 4000) st_bursts++;          /* < 4 ms after the previous frame */
        if (gap > st_gap_max) st_gap_max = gap;
    }
    st_last_arrival = arrival;
    st_frames++;
    st_bytes += len;
    st_decode_total += decode_us;
    if (decode_us > st_decode_max) st_decode_max = decode_us;

    SceUInt64 window = arrival - st_window_start;
    if (window >= 2000000) {
        LOG("stats: %.1f fps, %u kbit/s, decode avg %.1f ms max %.1f ms, "
            "bursts %u/%u, max gap %.0f ms, errors %u, held by decoder %d, long-term refs removed %u",
            st_frames * 1000000.0 / window, (unsigned int) (st_bytes * 8000ULL / window),
            st_decode_total / 1000.0 / st_frames, st_decode_max / 1000.0,
            st_bursts, st_frames, st_gap_max / 1000.0, frames_err, (int) (total_in - total_out),
            h264_ltr_rewritten());
        if (st_hold_count)
            LOG("decoder hold: avg %.0f ms max %.0f ms (time from arrival to display-ready)",
                st_hold_total / 1000.0 / st_hold_count, st_hold_max / 1000.0);
        st_hold_total = st_hold_max = 0;
        st_hold_count = 0;
        LOG("pulls: %u ok, %u empty, %u refused, floor %d%s", st_pull_ok, st_pull_empty,
            st_pull_err, pull_floor, !pull_enabled ? " (disabled)" : pull_off ? " (off)" : !pull_armed ? " (not yet)" : "");
        st_pull_ok = st_pull_empty = st_pull_err = 0;
        if (st_lat_count)
            LOG("clock check (Mac/Vita sync, may be offset): capture -> received avg %.0f ms max %.0f ms, "
                "-> decoded avg %.0f ms max %.0f ms",
                st_lat_in_total / 1000.0 / st_lat_count, st_lat_in_max / 1000.0,
                st_lat_out_total / 1000.0 / st_lat_count, st_lat_out_max / 1000.0);
        else
            LOG("latency: clocks not synchronised yet");
        st_lat_in_total = st_lat_in_max = st_lat_out_total = st_lat_out_max = 0;
        st_lat_count = 0;
        st_window_start = arrival;
        st_frames = st_bursts = st_bytes = 0;
        st_decode_total = st_decode_max = st_gap_max = 0;
    }
}

/*
 * Empty-unit pulls.  The Vita decoder keeps a picture back each time a
 * decode call returns none, and never gives those back on its own.  Calling
 * sceAvcdecDecode with an empty access unit returns a pending picture
 * (technique found by the vitaki / wiliwili developers).  As they do: a NULL
 * buffer of size 0, and only once the decoder has handed its first picture
 * (before that it refuses with 0x80620007).  A pull that
 * returns nothing costs several milliseconds, so we learn the smallest
 * hold the decoder accepts ("floor") and only pull above it, probing one
 * lower every few seconds.
 */
#define MAX_PULLS_PER_FRAME 8
#define PULL_PROBE_US 5000000

void video_set_pull(int enabled)
{
    pull_enabled = enabled;
}

static int pick_target(void)
{
    int target = 0;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < NUM_TEXTURES; i++) {
        if (i != latest && i != displaying) {
            target = i;
            break;
        }
    }
    pthread_mutex_unlock(&lock);
    return target;
}

static void record_output(unsigned int count)
{
    total_out += count;
    SceUInt64 now = sceKernelGetProcessTimeWide();
    for (unsigned int i = 0; i < count && hold_tail != hold_head; i++) {
        SceUInt64 held = now - hold_fifo[hold_tail++ % HOLD_FIFO];
        st_hold_total += held;
        if (held > st_hold_max) st_hold_max = held;
        st_hold_count++;
    }
}

static void pull_pending_pictures(void)
{
    if (!pull_enabled || !pull_armed || pull_off) return;
    SceUInt64 now = sceKernelGetProcessTimeWide();
    if (pull_floor > 0 && now - pull_last_probe > PULL_PROBE_US) {
        pull_floor--;               /* try to go lower from time to time */
        pull_last_probe = now;
    }
    for (int pulls = 0; pulls < MAX_PULLS_PER_FRAME; pulls++) {
        int held = (int) (total_in - total_out);
        if (held <= pull_floor) return;

        int target = pick_target();
        SceAvcdecAu au;
        memset(&au, 0, sizeof(au));
        au.es.pBuf = NULL;
        au.es.size = 0;
        au.dts.lower = au.dts.upper = 0xFFFFFFFF;
        au.pts.lower = au.pts.upper = 0xFFFFFFFF;

        SceAvcdecPicture picture;
        SceAvcdecPicture *pictures[1] = { &picture };
        memset(&picture, 0, sizeof(picture));
        picture.size = sizeof(picture);
        picture.frame.pixelType = SCE_AVCDEC_PIXELFORMAT_RGBA8888;
        picture.frame.framePitch = vita2d_texture_get_stride(textures[target]) / 4;
        picture.frame.frameWidth = dec_width;
        picture.frame.frameHeight = dec_height;
        picture.frame.pPicture[0] = vita2d_texture_get_datap(textures[target]);

        SceAvcdecArrayPicture array;
        memset(&array, 0, sizeof(array));
        array.numOfElm = 1;
        array.pPicture = pictures;

        int ret = sceAvcdecDecode(&decoder, &au, &array);
        if (ret < 0) {
            st_pull_err++;
            if (++pull_err_total <= 5)
                LOG("video: empty-unit pull refused 0x%08X (hold %d)", ret, held);
            if (++pull_err_run >= 3) {
                pull_off = 1;
                LOG("video: empty-unit pulls off until the next stream");
            }
            return;
        }
        pull_err_run = 0;
        if (array.numOfOutput == 0) {
            st_pull_empty++;
            pull_floor = held;      /* the decoder will not go below this */
            pull_last_probe = now;
            return;
        }
        st_pull_ok++;
        frames_ok++;
        record_output(array.numOfOutput);
        pthread_mutex_lock(&lock);
        latest = target;
        pthread_mutex_unlock(&lock);
    }
}

/* A new stream announces how many reference frames it uses (SPS): the Mac
 * uses one, an iPad or an iPhone several.  A decoder made for fewer cannot
 * decode anything after the first picture, so make it again for this
 * stream, at the same size (the textures stay valid).  Called with an access
 * unit that starts with SPS/PPS + IDR, so the new decoder starts clean. */
static void decoder_adapt(int refs)
{
    if (refs < 1) refs = 1;
    if (refs > 16) refs = 16;
    if (refs == want_refs) return;
    want_refs = refs;
    if (refs == dec_refs && dec_width == base_width && dec_height == base_height) return;
    int old_refs = dec_refs, old_w = dec_width, old_h = dec_height;
    decoder_destroy();

    /* sizes to try: the textures' size, then just the stream's (less memory,
     * e.g. an iPad's 960x720 instead of 1280x720) */
    int sw = ALIGN(src_width, 16), sh = ALIGN(src_height, 16);
    int sizes[2][2] = { { base_width, base_height }, { sw, sh } };
    int nsizes = (sw > 0 && sh > 0 && sw <= base_width && sh <= base_height
                  && (sw != base_width || sh != base_height)) ? 2 : 1;
    static const int steps[] = { 1, 2, 3, 4, 5, 6, 8, 10, 12, 14, 16 };
    for (int z = 0; z < nsizes; z++) {
        for (unsigned int i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
            if (steps[i] < refs) continue;
            if (decoder_create(sizes[z][0], sizes[z][1], steps[i]) == 0) {
                LOG("video: decoder made again: %dx%d, %d reference frames (stream: %d; before: %dx%d, %d)",
                    dec_width, dec_height, steps[i], refs, old_w, old_h, old_refs);
                goto done;
            }
            break;   /* more reference frames at this size will not fit either */
        }
    }
    LOG("video: no decoder for %d reference frames, back to %dx%d, %d", refs, old_w, old_h, old_refs);
    if (decoder_create(old_w, old_h, old_refs) < 0) LOG("video: decoder lost");
done:
    pull_armed = 0;
    pull_off = 0;
    pull_err_run = 0;
    pull_floor = 0;
    frames_err = 0;
}

void video_submit(const unsigned char *data, int len, uint64_t capture_local_ns)
{
    if (!decoder_ready || len <= 0) return;
    SceUInt64 arrival = sceKernelGetProcessTimeWide();
    uint64_t received_ns = get_local_time();
    /* a slice needed more than the previous picture: give the stream its own
     * reference count again, from its next key frame on */
    static unsigned int multiref_seen;
    if (h264_multiref_seen() != multiref_seen) {
        multiref_seen = h264_multiref_seen();
        if (h264_single_ref()) {
            LOG("video: the stream uses several reference frames: its own count from the next key frame");
            h264_set_single_ref(0);
        }
    }
    if (len > ES_BUFFER_SIZE) {
        frames_err++;
        return;
    }

    /* pick a texture that is neither the newest picture nor on screen */
    int target = pick_target();

    /* copy the access unit, rewriting the SPS for zero decoder delay */
    h264_sps_info_t si;
    int sps_found = 0;
    int es_len = h264_au_low_latency(data, len, es_buffer, ES_BUFFER_SIZE, &si, &sps_found);
    if (es_len < 0) {
        memcpy(es_buffer, data, len);
        es_len = len;
    }
    if (sps_found) {
        static h264_sps_info_t last;
        if (memcmp(&last, &si, sizeof(si))) {
            LOG("video: SPS profile %u level %u poc_type %u refs %u -> %u vui %d restriction %d "
                "(reorder %u buffering %u) -> reorder %u buffering %u",
                si.profile_idc, si.level_idc, si.poc_type, si.orig_ref_frames, si.max_num_ref_frames, si.had_vui,
                si.had_restriction, si.orig_reorder, si.orig_dec_buffering,
                si.new_reorder, si.new_dec_buffering);
            last = si;
        }
        decoder_adapt((int) si.max_num_ref_frames);
        if (!decoder_ready) return;
    }
    total_in++;
    hold_fifo[hold_head++ % HOLD_FIFO] = arrival;
    if (hold_head - hold_tail > HOLD_FIFO) hold_tail = hold_head - HOLD_FIFO;

    SceAvcdecAu au;
    memset(&au, 0, sizeof(au));
    au.es.pBuf = es_buffer;
    au.es.size = es_len;
    au.dts.lower = 0xFFFFFFFF;
    au.dts.upper = 0xFFFFFFFF;
    au.pts.lower = 0xFFFFFFFF;
    au.pts.upper = 0xFFFFFFFF;

    SceAvcdecPicture picture;
    SceAvcdecPicture *pictures[1] = { &picture };
    memset(&picture, 0, sizeof(picture));
    picture.size = sizeof(picture);
    picture.frame.pixelType = SCE_AVCDEC_PIXELFORMAT_RGBA8888;
    picture.frame.framePitch = vita2d_texture_get_stride(textures[target]) / 4;
    picture.frame.frameWidth = dec_width;
    picture.frame.frameHeight = dec_height;
    picture.frame.pPicture[0] = vita2d_texture_get_datap(textures[target]);

    SceAvcdecArrayPicture array;
    memset(&array, 0, sizeof(array));
    array.numOfElm = 1;
    array.pPicture = pictures;

    int ret = sceAvcdecDecode(&decoder, &au, &array);
    if (ret >= 0 && array.numOfOutput > 0)
        stats_latency(capture_local_ns, received_ns, get_local_time());
    stats_frame(arrival, sceKernelGetProcessTimeWide() - arrival, len);
    if (ret < 0) {
        if ((frames_err++ % 60) == 0) {
            LOG("video: sceAvcdecDecode 0x%08X (%d bytes)", ret, len);
        }
        return;
    }
    if (array.numOfOutput > 0) {
        frames_ok++;
        pull_armed = 1;
        record_output(array.numOfOutput);
        pthread_mutex_lock(&lock);
        latest = target;
        pthread_mutex_unlock(&lock);
    }
    pull_pending_pictures();
}

int video_draw(void)
{
    pthread_mutex_lock(&lock);
    int idx = latest;
    displaying = idx;
    pthread_mutex_unlock(&lock);
    if (idx < 0) return 0;

    int w = src_width > 0 ? src_width : SCREEN_W;
    int h = src_height > 0 ? src_height : SCREEN_H;
    if (w > dec_width) w = dec_width;
    if (h > dec_height) h = dec_height;

    /* fit inside 960x544, keep the aspect ratio, center */
    float sx = (float) SCREEN_W / w;
    float sy = (float) SCREEN_H / h;
    float s = sx < sy ? sx : sy;
    float dw = w * s, dh = h * s;
    float x = (SCREEN_W - dw) / 2.0f;
    float y = (SCREEN_H - dh) / 2.0f;
    vita2d_draw_texture_part_scale(textures[idx], x, y, 0, 0, w, h, s, s);
    return 1;
}

/* Call after vita2d_end_drawing()+swap: the GPU may read the texture until
 * the frame is finished, so it stays reserved until the next video_draw(). */

void video_get_stats(unsigned int *frames, unsigned int *errors, int *width, int *height)
{
    if (frames) *frames = frames_ok;
    if (errors) *errors = frames_err;
    if (width) *width = src_width;
    if (height) *height = src_height;
}
