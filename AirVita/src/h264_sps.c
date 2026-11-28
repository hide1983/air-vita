/*
 * AirVita: rewrite an H.264 SPS so the decoder outputs pictures immediately.
 *
 * Without VUI "bitstream_restriction" information a decoder must assume the
 * stream may reorder frames and keeps its whole DPB filled before it outputs
 * anything, which adds many frames of latency.  We add (or fix)
 * bitstream_restriction with max_num_reorder_frames = 0 and
 * max_dec_frame_buffering = max_num_ref_frames, like Moonlight does.
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

#include "h264_sps.h"

#define MAX_SPS 1024

typedef struct {
    const uint8_t *d;
    int len;     /* bytes */
    int pos;     /* bit position */
    int error;
} br_t;

static uint32_t br_u(br_t *b, int n)
{
    uint32_t v = 0;
    for (int i = 0; i < n; i++) {
        if (b->pos >= b->len * 8) {
            b->error = 1;
            return 0;
        }
        v = (v << 1) | ((b->d[b->pos >> 3] >> (7 - (b->pos & 7))) & 1);
        b->pos++;
    }
    return v;
}

static uint32_t br_ue(br_t *b)
{
    int zeros = 0;
    while (!b->error && br_u(b, 1) == 0) {
        if (++zeros > 31) {
            b->error = 1;
            return 0;
        }
    }
    if (zeros == 0) return 0;
    return ((1u << zeros) - 1) + br_u(b, zeros);
}

static int32_t br_se(br_t *b)
{
    uint32_t k = br_ue(b);
    return (k & 1) ? (int32_t) ((k + 1) / 2) : -(int32_t) (k / 2);
}

typedef struct {
    uint8_t d[MAX_SPS];
    int pos;     /* bit position */
    int error;
} bw_t;

static void bw_u(bw_t *w, uint32_t v, int n)
{
    for (int i = n - 1; i >= 0; i--) {
        if (w->pos >= MAX_SPS * 8) {
            w->error = 1;
            return;
        }
        int bit = (v >> i) & 1;
        uint8_t *p = &w->d[w->pos >> 3];
        if (bit) *p |= (uint8_t) (0x80 >> (w->pos & 7));
        else *p &= (uint8_t) ~(0x80 >> (w->pos & 7));
        w->pos++;
    }
}

static void bw_ue(bw_t *w, uint32_t v)
{
    uint32_t x = v + 1;
    int bits = 0;
    for (uint32_t t = x; t; t >>= 1) bits++;
    bw_u(w, 0, bits - 1);
    bw_u(w, x, bits);
}

static void bw_copy(bw_t *w, const br_t *src, int from, int to)
{
    for (int i = from; i < to; i++) {
        int bit = (src->d[i >> 3] >> (7 - (i & 7))) & 1;
        bw_u(w, (uint32_t) bit, 1);
    }
}

static void skip_scaling_list(br_t *b, int size)
{
    int last = 8, next = 8;
    for (int j = 0; j < size; j++) {
        if (next != 0) {
            int delta = br_se(b);
            next = (last + delta + 256) % 256;
        }
        last = (next == 0) ? last : next;
    }
}

static void skip_hrd(br_t *b)
{
    uint32_t cpb_cnt = br_ue(b) + 1;
    if (cpb_cnt > 32) {
        b->error = 1;
        return;
    }
    br_u(b, 4);
    br_u(b, 4);
    for (uint32_t i = 0; i < cpb_cnt; i++) {
        br_ue(b);
        br_ue(b);
        br_u(b, 1);
    }
    br_u(b, 5);
    br_u(b, 5);
    br_u(b, 5);
    br_u(b, 5);
}

/* remove emulation prevention bytes */
static int unescape(const uint8_t *src, int len, uint8_t *dst, int cap)
{
    int n = 0, zeros = 0;
    for (int i = 0; i < len; i++) {
        if (zeros >= 2 && src[i] == 0x03) {
            zeros = 0;
            continue;
        }
        if (n >= cap) return -1;
        dst[n++] = src[i];
        zeros = src[i] == 0 ? zeros + 1 : 0;
    }
    return n;
}

/* add emulation prevention bytes */
static int escape(const uint8_t *src, int len, uint8_t *dst, int cap)
{
    int n = 0, zeros = 0;
    for (int i = 0; i < len; i++) {
        if (zeros >= 2 && src[i] <= 0x03) {
            if (n >= cap) return -1;
            dst[n++] = 0x03;
            zeros = 0;
        }
        if (n >= cap) return -1;
        dst[n++] = src[i];
        zeros = src[i] == 0 ? zeros + 1 : 0;
    }
    return n;
}

int h264_sps_low_latency(const uint8_t *nal, int nal_len, uint8_t *out, int out_cap,
                         h264_sps_info_t *info)
{
    uint8_t rbsp[MAX_SPS];
    if (nal_len < 4 || (nal[0] & 0x1F) != 7) return -1;
    int rlen = unescape(nal, nal_len, rbsp, sizeof(rbsp));
    if (rlen < 4) return -1;

    br_t b = { rbsp, rlen, 0, 0 };
    h264_sps_info_t si;
    memset(&si, 0, sizeof(si));

    br_u(&b, 8);                         /* NAL header */
    si.profile_idc = br_u(&b, 8);
    br_u(&b, 8);                         /* constraint flags */
    si.level_idc = br_u(&b, 8);
    br_ue(&b);                           /* seq_parameter_set_id */
    int p = si.profile_idc;
    if (p == 100 || p == 110 || p == 122 || p == 244 || p == 44 || p == 83 ||
        p == 86 || p == 118 || p == 128 || p == 138 || p == 139 || p == 134 || p == 135) {
        uint32_t chroma = br_ue(&b);
        if (chroma == 3) br_u(&b, 1);
        br_ue(&b);
        br_ue(&b);
        br_u(&b, 1);
        if (br_u(&b, 1)) {               /* seq_scaling_matrix_present_flag */
            int lists = chroma != 3 ? 8 : 12;
            for (int i = 0; i < lists; i++) {
                if (br_u(&b, 1)) skip_scaling_list(&b, i < 6 ? 16 : 64);
            }
        }
    }
    br_ue(&b);                           /* log2_max_frame_num_minus4 */
    si.poc_type = br_ue(&b);
    if (si.poc_type == 0) {
        br_ue(&b);
    } else if (si.poc_type == 1) {
        br_u(&b, 1);
        br_se(&b);
        br_se(&b);
        uint32_t n = br_ue(&b);
        if (n > 255) return -1;
        for (uint32_t i = 0; i < n; i++) br_se(&b);
    }
    si.max_num_ref_frames = br_ue(&b);
    br_u(&b, 1);                         /* gaps_in_frame_num_allowed */
    br_ue(&b);                           /* width */
    br_ue(&b);                           /* height */
    if (!br_u(&b, 1)) br_u(&b, 1);       /* frame_mbs_only / mb_adaptive */
    br_u(&b, 1);                         /* direct_8x8_inference */
    if (br_u(&b, 1)) {                   /* frame_cropping */
        br_ue(&b); br_ue(&b); br_ue(&b); br_ue(&b);
    }
    int vui_flag_pos = b.pos;
    si.had_vui = br_u(&b, 1);
    if (b.error) return -1;

    bw_t w;
    memset(&w, 0, sizeof(w));
    int reorder = 0;

    if (!si.had_vui) {
        bw_copy(&w, &b, 0, vui_flag_pos);
        bw_u(&w, 1, 1);                  /* vui_parameters_present_flag */
        bw_u(&w, 0, 8);                  /* aspect, overscan, signal, chroma_loc,
                                            timing, nal_hrd, vcl_hrd, pic_struct */
    } else {
        if (br_u(&b, 1)) {               /* aspect_ratio_info_present */
            if (br_u(&b, 8) == 255) { br_u(&b, 16); br_u(&b, 16); }
        }
        if (br_u(&b, 1)) br_u(&b, 1);    /* overscan */
        if (br_u(&b, 1)) {               /* video_signal_type */
            br_u(&b, 3); br_u(&b, 1);
            if (br_u(&b, 1)) { br_u(&b, 8); br_u(&b, 8); br_u(&b, 8); }
        }
        if (br_u(&b, 1)) { br_ue(&b); br_ue(&b); }    /* chroma_loc */
        if (br_u(&b, 1)) { br_u(&b, 32); br_u(&b, 32); br_u(&b, 1); } /* timing */
        int nal_hrd = br_u(&b, 1);
        if (nal_hrd) skip_hrd(&b);
        int vcl_hrd = br_u(&b, 1);
        if (vcl_hrd) skip_hrd(&b);
        if (nal_hrd || vcl_hrd) br_u(&b, 1);           /* low_delay_hrd */
        br_u(&b, 1);                                   /* pic_struct_present */
        int restriction_pos = b.pos;
        si.had_restriction = br_u(&b, 1);
        if (si.had_restriction) {
            br_u(&b, 1);
            br_ue(&b); br_ue(&b); br_ue(&b); br_ue(&b);
            si.orig_reorder = br_ue(&b);
            si.orig_dec_buffering = br_ue(&b);
            reorder = (int) si.orig_reorder;   /* never claim less reordering than the encoder */
        }
        if (b.error) return -1;
        bw_copy(&w, &b, 0, restriction_pos);
    }

    uint32_t buffering = si.max_num_ref_frames;
    if (buffering < (uint32_t) reorder) buffering = reorder;
    if (buffering < 1) buffering = 1;

    bw_u(&w, 1, 1);                      /* bitstream_restriction_flag */
    bw_u(&w, 1, 1);                      /* motion_vectors_over_pic_boundaries */
    bw_ue(&w, 2);                        /* max_bytes_per_pic_denom (default) */
    bw_ue(&w, 1);                        /* max_bits_per_mb_denom (default) */
    bw_ue(&w, 16);                       /* log2_max_mv_length_horizontal */
    bw_ue(&w, 16);                       /* log2_max_mv_length_vertical */
    bw_ue(&w, (uint32_t) reorder);       /* max_num_reorder_frames */
    bw_ue(&w, buffering);                /* max_dec_frame_buffering */
    bw_u(&w, 1, 1);                      /* rbsp_stop_one_bit */
    while (w.pos & 7) bw_u(&w, 0, 1);
    if (w.error) return -1;

    si.new_reorder = reorder;
    si.new_dec_buffering = buffering;
    if (info) *info = si;
    return escape(w.d, w.pos / 8, out, out_cap);
}

/* find the next Annex-B start code; returns offset of the NAL payload or -1 */
static int next_nal(const uint8_t *d, int len, int from, int *sc_start)
{
    for (int i = from; i + 3 <= len; i++) {
        if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) {
            *sc_start = (i > 0 && d[i - 1] == 0) ? i - 1 : i;
            return i + 3;
        }
    }
    return -1;
}

int h264_au_low_latency(const uint8_t *in, int len, uint8_t *out, int out_cap,
                        h264_sps_info_t *info, int *sps_found)
{
    int n = 0, sc, nal_start;
    if (sps_found) *sps_found = 0;
    nal_start = next_nal(in, len, 0, &sc);
    if (nal_start < 0) {
        if (len > out_cap) return -1;
        memcpy(out, in, len);
        return len;
    }
    /* anything before the first start code is copied as-is */
    if (sc > out_cap) return -1;
    memcpy(out, in, sc);
    n = sc;

    while (nal_start >= 0) {
        int next_sc = len;
        int next_start = next_nal(in, len, nal_start, &next_sc);
        int nal_end = next_start >= 0 ? next_sc : len;
        int nal_len = nal_end - nal_start;

        if (n + 4 > out_cap) return -1;
        out[n++] = 0; out[n++] = 0; out[n++] = 0; out[n++] = 1;

        int written = -1;
        if (nal_len > 0 && (in[nal_start] & 0x1F) == 7) {
            written = h264_sps_low_latency(in + nal_start, nal_len, out + n, out_cap - n, info);
            if (written > 0 && sps_found) *sps_found = 1;
        }
        if (written <= 0) {
            if (n + nal_len > out_cap) return -1;
            memcpy(out + n, in + nal_start, nal_len);
            written = nal_len;
        }
        n += written;
        nal_start = next_start;
    }
    return n;
}
