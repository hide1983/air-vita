/*
 * AirVita - Mac sound on the Vita (see audio_vita.h)
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <math.h>

#include <psp2/audioout.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/processmgr.h>

#include "audio_vita.h"
#include "i18n.h"
#include "log.h"

#ifdef AIRVITA_HAVE_FFMPEG
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/frame.h>
#include <libavutil/mem.h>
#endif

#define AUDIO_RATE      44100
#define AUDIO_GRAIN     256              /* frames per sceAudioOutOutput (multiple of 64) */
#define RING_FRAMES     32768            /* ~743 ms, power of two */
#define RING_MASK       (RING_FRAMES - 1)
#define SLACK_MS        60               /* tolerated excess before catching up */
#define MAX_PACKET      8192
#define MAX_DECODED     8192             /* frames in one decoded AVFrame */
#define STATS_US        5000000ULL

#define MS_TO_FRAMES(ms) ((unsigned) ((ms) * AUDIO_RATE / 1000))
#define FRAMES_TO_MS(f)  ((unsigned) ((uint64_t) (f) * 1000 / AUDIO_RATE))

/* ------------------------------------------------------------------ */
/* ring buffer of interleaved S16 stereo frames                       */
/* ------------------------------------------------------------------ */

static int16_t ring[RING_FRAMES * 2];
static uint32_t ring_rd, ring_wr;          /* monotonic frame counters */
static SceKernelLwMutexWork ring_lock;

static int port = -1;
static SceUID thread_id = -1;
static volatile int running;
static unsigned target_frames;
static unsigned slack_frames;

static volatile int out_rate = AUDIO_RATE;      /* rate of the port */
static volatile int wanted_rate = AUDIO_RATE;   /* set by the decoder side */

static volatile float gain = 1.0f;
static volatile float volume_db = 0.0f;

/* statistics (written by the two threads, read for the log/overlay) */
static volatile unsigned st_underruns, st_dropped_frames, st_overflow_frames;
static volatile unsigned st_packets, st_errors, st_invalid;
static volatile int st_ct = -1;
static volatile bool st_playing;
static volatile unsigned st_fill;

static void ring_lock_acquire(void) { sceKernelLockLwMutex(&ring_lock, 1, NULL); }
static void ring_lock_release(void) { sceKernelUnlockLwMutex(&ring_lock, 1); }

static void ring_push(const int16_t *pcm, unsigned frames)
{
    ring_lock_acquire();
    uint32_t fill = ring_wr - ring_rd;
    if (fill + frames > RING_FRAMES - AUDIO_GRAIN) {
        /* the output side stalled: forget the oldest samples */
        uint32_t drop = fill + frames - (RING_FRAMES - AUDIO_GRAIN);
        ring_rd += drop;
        st_overflow_frames += drop;
    }
    for (unsigned i = 0; i < frames; i++) {
        uint32_t idx = (ring_wr + i) & RING_MASK;
        ring[idx * 2] = pcm[i * 2];
        ring[idx * 2 + 1] = pcm[i * 2 + 1];
    }
    ring_wr += frames;
    ring_lock_release();
}

/* ------------------------------------------------------------------ */
/* output thread                                                      */
/* ------------------------------------------------------------------ */

static int audio_thread(SceSize args, void *argp)
{
    (void) args; (void) argp;
    static int16_t out[AUDIO_GRAIN * 2];
    bool playing = false;

    while (running) {
        if (wanted_rate != out_rate) {
            /* AirPlay (44.1 kHz) <-> Moonlight (48 kHz): the port follows */
            int r = sceAudioOutSetConfig(port, -1, wanted_rate, -1);
            LOG("audio: output %d Hz (0x%08X)", wanted_rate, r);
            out_rate = wanted_rate;
            playing = false;
        }
        ring_lock_acquire();
        uint32_t fill = ring_wr - ring_rd;

        if (!playing && fill >= target_frames && fill > 0) playing = true;

        if (playing && fill > target_frames + slack_frames) {
            /* Wi-Fi burst after a gap, or the Mac clock running faster than
             * ours: jump back to the target so the latency does not grow */
            uint32_t drop = fill - target_frames;
            ring_rd += drop;
            st_dropped_frames += drop;
            fill = target_frames;
        }

        unsigned n = 0;
        if (playing) {
            n = fill >= AUDIO_GRAIN ? AUDIO_GRAIN : fill;
            for (unsigned i = 0; i < n; i++) {
                uint32_t idx = (ring_rd + i) & RING_MASK;
                out[i * 2] = ring[idx * 2];
                out[i * 2 + 1] = ring[idx * 2 + 1];
            }
            ring_rd += n;
            if (n < AUDIO_GRAIN) {
                /* ran dry: refill up to the target before playing again */
                playing = false;
                st_underruns++;
            }
        }
        st_playing = playing;
        st_fill = ring_wr - ring_rd;
        ring_lock_release();

        if (n < AUDIO_GRAIN) memset(out + n * 2, 0, (AUDIO_GRAIN - n) * 2 * sizeof(int16_t));
        sceAudioOutOutput(port, out);   /* blocks for one grain (~5.8 ms) */
    }
    return sceKernelExitThread(0);
}

/* ------------------------------------------------------------------ */
/* decoder                                                            */
/* ------------------------------------------------------------------ */

static const char *ct_name(int ct)
{
    switch (ct) {
    case 1: return "PCM";
    case 2: return "ALAC";
    case 4: return "AAC-LC";
    case 8: return "AAC-ELD";
    case AUDIO_CT_OPUS: return "Opus";
    default: return "?";
    }
}

/* same sanity checks as UxPlay's audio_renderer.c */
static bool frame_looks_valid(const unsigned char *data, int ct)
{
    switch (ct) {
    case 8:
        switch (data[0]) {
        case 0x8c: case 0x8d: case 0x8e:
        case 0x80: case 0x81: case 0x82:
            return true;
        default:
            return false;
        }
    case 2: return data[0] == 0x20;
    case 4: return data[0] == 0xff;
    default: return true;
    }
}

#ifdef AIRVITA_HAVE_FFMPEG

/* codec configurations, from UxPlay's audio_renderer.c */
static const uint8_t asc_aac_eld[] = { 0xf8, 0xe8, 0x50, 0x00 };   /* ELD 44100/2, 480 spf */
static const uint8_t asc_aac_lc[] = { 0x12, 0x10 };                 /* LC 44100/2, 1024 spf */
/* OpusHead: version 1, 2 channels, no pre-skip, 48000 Hz, family 0 */
static const uint8_t opus_head[] = {
    'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, 2, 0, 0, 0x80, 0xbb, 0, 0, 0, 0, 0,
};
static const uint8_t alac_cookie[] = {                              /* ALAC 44100/16/2, 352 spf */
    0x00, 0x00, 0x00, 0x24, 0x61, 0x6c, 0x61, 0x63, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x01, 0x60, 0x00, 0x10, 0x28, 0x0a, 0x0e, 0x02, 0x00, 0xff,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xac, 0x44,
};

static AVCodecContext *dec;
static AVPacket *pkt;
static AVFrame *frm;
static int dec_ct = -1;
static int dec_failed_ct = -1;
static volatile int flush_requested;
static uint8_t packet_buf[MAX_PACKET + AV_INPUT_BUFFER_PADDING_SIZE];
static int16_t pcm_buf[MAX_DECODED * 2];
static uint64_t dec_time_us;
static unsigned dec_count;

static void decoder_close(void)
{
    if (dec) avcodec_free_context(&dec);
    if (pkt) av_packet_free(&pkt);
    if (frm) av_frame_free(&frm);
    dec_ct = -1;
}

static int decoder_open(int ct)
{
    enum AVCodecID id;
    const uint8_t *extra;
    int extra_len;

    decoder_close();
    switch (ct) {
    case 8: id = AV_CODEC_ID_AAC;  extra = asc_aac_eld; extra_len = sizeof(asc_aac_eld); break;
    case 4: id = AV_CODEC_ID_AAC;  extra = asc_aac_lc;  extra_len = sizeof(asc_aac_lc);  break;
    case 2: id = AV_CODEC_ID_ALAC; extra = alac_cookie; extra_len = sizeof(alac_cookie); break;
    case AUDIO_CT_OPUS: id = AV_CODEC_ID_OPUS; extra = opus_head; extra_len = sizeof(opus_head); break;
    default:
        LOG("audio: format ct=%d not supported", ct);
        return -1;
    }

    const AVCodec *codec = avcodec_find_decoder(id);
    if (!codec) {
        LOG("audio: ffmpeg has no %s decoder", ct_name(ct));
        return -1;
    }
    dec = avcodec_alloc_context3(codec);
    pkt = av_packet_alloc();
    frm = av_frame_alloc();
    if (!dec || !pkt || !frm) goto fail;

    dec->extradata = av_mallocz(extra_len + AV_INPUT_BUFFER_PADDING_SIZE);
    if (!dec->extradata) goto fail;
    memcpy(dec->extradata, extra, extra_len);
    dec->extradata_size = extra_len;
    dec->sample_rate = ct == AUDIO_CT_OPUS ? 48000 : AUDIO_RATE;
    av_channel_layout_default(&dec->ch_layout, 2);
    dec->thread_count = 1;

    int ret = avcodec_open2(dec, codec, NULL);
    if (ret < 0) {
        LOG("audio: avcodec_open2(%s) failed: %d", ct_name(ct), ret);
        goto fail;
    }
    dec_ct = ct;
    LOG("audio: %s decoder ready (%s)", ct_name(ct), codec->name);
    return 0;

fail:
    decoder_close();
    return -1;
}

static inline int16_t clamp16(float v)
{
    if (v > 32767.0f) return 32767;
    if (v < -32768.0f) return -32768;
    return (int16_t) lrintf(v);
}

/* any decoded layout -> interleaved S16 stereo with the AirPlay volume */
static void push_decoded(const AVFrame *f)
{
    int ch = f->ch_layout.nb_channels;
    int n = f->nb_samples;
    if (ch < 1 || n <= 0) return;
    if (n > MAX_DECODED) n = MAX_DECODED;
    int r = ch > 1 ? 1 : 0;
    float g = gain;

    switch (f->format) {
    case AV_SAMPLE_FMT_FLTP: {
        const float *L = (const float *) f->data[0], *R = (const float *) f->data[r];
        for (int i = 0; i < n; i++) {
            pcm_buf[i * 2] = clamp16(L[i] * g * 32767.0f);
            pcm_buf[i * 2 + 1] = clamp16(R[i] * g * 32767.0f);
        }
        break;
    }
    case AV_SAMPLE_FMT_FLT: {
        const float *s = (const float *) f->data[0];
        for (int i = 0; i < n; i++) {
            pcm_buf[i * 2] = clamp16(s[i * ch] * g * 32767.0f);
            pcm_buf[i * 2 + 1] = clamp16(s[i * ch + r] * g * 32767.0f);
        }
        break;
    }
    case AV_SAMPLE_FMT_S16P: {
        const int16_t *L = (const int16_t *) f->data[0], *R = (const int16_t *) f->data[r];
        for (int i = 0; i < n; i++) {
            pcm_buf[i * 2] = clamp16(L[i] * g);
            pcm_buf[i * 2 + 1] = clamp16(R[i] * g);
        }
        break;
    }
    case AV_SAMPLE_FMT_S16: {
        const int16_t *s = (const int16_t *) f->data[0];
        for (int i = 0; i < n; i++) {
            pcm_buf[i * 2] = clamp16(s[i * ch] * g);
            pcm_buf[i * 2 + 1] = clamp16(s[i * ch + r] * g);
        }
        break;
    }
    case AV_SAMPLE_FMT_S32P: {
        const int32_t *L = (const int32_t *) f->data[0], *R = (const int32_t *) f->data[r];
        for (int i = 0; i < n; i++) {
            pcm_buf[i * 2] = clamp16((L[i] >> 16) * g);
            pcm_buf[i * 2 + 1] = clamp16((R[i] >> 16) * g);
        }
        break;
    }
    case AV_SAMPLE_FMT_S32: {
        const int32_t *s = (const int32_t *) f->data[0];
        for (int i = 0; i < n; i++) {
            pcm_buf[i * 2] = clamp16((s[i * ch] >> 16) * g);
            pcm_buf[i * 2 + 1] = clamp16((s[i * ch + r] >> 16) * g);
        }
        break;
    }
    default:
        st_errors++;
        return;
    }
    ring_push(pcm_buf, (unsigned) n);
}

static void decode_packet(const unsigned char *data, int len)
{
    memcpy(packet_buf, data, len);
    memset(packet_buf + len, 0, AV_INPUT_BUFFER_PADDING_SIZE);
    pkt->data = packet_buf;
    pkt->size = len;

    SceUInt64 t0 = sceKernelGetProcessTimeWide();
    int ret = avcodec_send_packet(dec, pkt);
    if (ret < 0) {
        st_errors++;
    } else {
        while (avcodec_receive_frame(dec, frm) == 0) {
            push_decoded(frm);
            av_frame_unref(frm);
        }
    }
    dec_time_us += sceKernelGetProcessTimeWide() - t0;
    dec_count++;
}

#endif /* AIRVITA_HAVE_FFMPEG */

/* ------------------------------------------------------------------ */
/* public API                                                         */
/* ------------------------------------------------------------------ */

int audio_init(int buffer_ms)
{
    if (buffer_ms < 20) buffer_ms = 20;
    if (buffer_ms > 500) buffer_ms = 500;
    target_frames = MS_TO_FRAMES(buffer_ms);
    slack_frames = MS_TO_FRAMES(SLACK_MS);

#ifndef AIRVITA_HAVE_FFMPEG
    LOG("audio: built without ffmpeg (vdpm ffmpeg), the sound stays on the Mac");
    return -1;
#else
    sceKernelCreateLwMutex(&ring_lock, "airvita_audio_ring", 0, 0, NULL);
    ring_rd = ring_wr = 0;

    port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_BGM, AUDIO_GRAIN, AUDIO_RATE,
                               SCE_AUDIO_OUT_MODE_STEREO);
    if (port < 0) {
        LOG("audio: sceAudioOutOpenPort failed: 0x%08X", port);
        sceKernelDeleteLwMutex(&ring_lock);
        return -1;
    }
    int vol[2] = { SCE_AUDIO_VOLUME_0DB, SCE_AUDIO_VOLUME_0DB };
    sceAudioOutSetVolume(port, SCE_AUDIO_VOLUME_FLAG_L_CH | SCE_AUDIO_VOLUME_FLAG_R_CH, vol);

    running = 1;
    /* a bit above the default user priority so the sound never starves */
    thread_id = sceKernelCreateThread("airvita_audio", audio_thread, 0x10000100 - 16, 0x4000, 0, 0, NULL);
    if (thread_id < 0 || sceKernelStartThread(thread_id, 0, NULL) < 0) {
        LOG("audio: cannot start the output thread: 0x%08X", thread_id);
        running = 0;
        sceAudioOutReleasePort(port);
        port = -1;
        sceKernelDeleteLwMutex(&ring_lock);
        return -1;
    }
    LOG("audio: output %d Hz, grain %d, buffer %d ms", AUDIO_RATE, AUDIO_GRAIN, buffer_ms);
    return 0;
#endif
}

void audio_fini(void)
{
    if (port < 0) return;
    running = 0;
    if (thread_id >= 0) {
        sceKernelWaitThreadEnd(thread_id, NULL, NULL);   /* ends within one grain */
        sceKernelDeleteThread(thread_id);
        thread_id = -1;
    }
    sceAudioOutReleasePort(port);
    port = -1;
#ifdef AIRVITA_HAVE_FFMPEG
    decoder_close();
#endif
    sceKernelDeleteLwMutex(&ring_lock);
}

void audio_submit(const unsigned char *data, int len, unsigned char ct)
{
    if (port < 0 || !data || len <= 0) return;
#ifdef AIRVITA_HAVE_FFMPEG
    static SceUInt64 last_stats;

    if (ct != dec_ct) {
        if (ct == dec_failed_ct) return;
        int rate = ct == AUDIO_CT_OPUS ? 48000 : AUDIO_RATE;
        if (rate != wanted_rate) {
            ring_lock_acquire();
            ring_rd = ring_wr;          /* samples of the other rate */
            ring_lock_release();
            wanted_rate = rate;
        }
        if (decoder_open(ct) < 0) {
            dec_failed_ct = ct;
            return;
        }
        dec_failed_ct = -1;
        st_ct = ct;
    }
    if (flush_requested) {
        flush_requested = 0;
        avcodec_flush_buffers(dec);
    }
    st_packets++;
    if (len > MAX_PACKET || !frame_looks_valid(data, ct)) {
        if (st_invalid++ < 5) LOG("audio: invalid %s frame skipped (len %d, first byte 0x%02x)",
                                  ct_name(ct), len, data[0]);
        return;
    }
    decode_packet(data, len);

    SceUInt64 now = sceKernelGetProcessTimeWide();
    if (now - last_stats >= STATS_US) {
        if (last_stats) {
            LOG("audio: %s %u pkts, %u errors, buffer %u ms (target %u), underruns %u, "
                "caught up %u ms, overflow %u ms, decode %u us/pkt, volume %.1f dB",
                ct_name(ct), st_packets, st_errors, FRAMES_TO_MS(st_fill), FRAMES_TO_MS(target_frames),
                st_underruns, FRAMES_TO_MS(st_dropped_frames), FRAMES_TO_MS(st_overflow_frames),
                dec_count ? (unsigned) (dec_time_us / dec_count) : 0, (double) volume_db);
        }
        last_stats = now;
        dec_time_us = 0;
        dec_count = 0;
    }
#else
    (void) ct;
#endif
}

int audio_ready(void)
{
    return port >= 0;
}

void audio_flush(void)
{
    if (port < 0) return;
    ring_lock_acquire();
    ring_rd = ring_wr;
    ring_lock_release();
#ifdef AIRVITA_HAVE_FFMPEG
    flush_requested = 1;
#endif
}

void audio_set_volume(float db)
{
    float g;
    if (db <= -144.0f || db <= -30.0f) {
        g = 0.0f;                                   /* mute / slider at the bottom */
    } else if (db >= 0.0f) {
        g = 1.0f;
    } else {
        g = powf(10.0f, db / 20.0f);                /* AirPlay sends dB attenuation */
    }
    volume_db = db;
    gain = g;
}

float audio_get_volume(void)
{
    return volume_db;
}

void audio_get_status(char *out, int out_len)
{
#ifndef AIRVITA_HAVE_FFMPEG
    snprintf(out, out_len, "%s", TR("Son : non compilé (installer ffmpeg avec vdpm), le son reste sur le Mac",
                                    "Sound: not built (install ffmpeg with vdpm), sound stays on the Mac"));
#else
    if (port < 0) {
        snprintf(out, out_len, "%s", TR("Son : désactivé", "Sound: off"));
    } else if (st_ct < 0) {
        snprintf(out, out_len, "%s", TR("Son : en attente (Mac : Réglages > Son > Sortie > cet écran)",
                                        "Sound: waiting (Mac: Settings > Sound > Output > this screen)"));
    } else {
        snprintf(out, out_len, TR("Son : %s, tampon %u ms, %s%s", "Sound: %s, buffer %u ms, %s%s"),
                 ct_name(st_ct), FRAMES_TO_MS(st_fill),
                 st_playing ? TR("lecture", "playing") : TR("remplissage", "filling"),
                 gain == 0.0f ? TR(" (muet)", " (muted)") : "");
    }
#endif
}

int audio_get_state(void)
{
#ifndef AIRVITA_HAVE_FFMPEG
    return AUDIO_ST_MISSING;
#else
    if (port < 0) return AUDIO_ST_OFF;
    if (st_ct < 0) return AUDIO_ST_WAIT;
    return st_playing ? AUDIO_ST_PLAY : AUDIO_ST_FILL;
#endif
}
