/*
 * AirVita: rewrite an H.264 SPS so the decoder outputs pictures immediately.
 *
 * Without VUI "bitstream_restriction" information a decoder must assume the
 * stream may reorder frames and keeps its whole DPB filled before it outputs
 * anything, which adds many frames of latency.  We add (or fix)
 * bitstream_restriction with max_num_reorder_frames = 0 and
 * max_dec_frame_buffering = max_num_ref_frames, like Moonlight does.
 *
 * It also removes long-term references from the slice headers.  iPads and
 * iPhones mark a picture as long-term every 10-20 frames and make the next
 * picture point at it explicitly (memory_management_control_operation 4/6,
 * ref_pic_list_modification with long_term_pic_num); the Vita's decoder then
 * stops returning pictures.  The picture pointed at is a picture still in
 * the short-term window, so the same reference is expressed with short-term
 * syntax: the decoded pictures are identical.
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

/* what the slice headers need from the SPS and the PPS */
static struct {
    int valid;
    uint32_t log2_max_frame_num, poc_type, log2_max_poc_lsb;
    int delta_pic_order_always_zero, frame_mbs_only, separate_colour_plane;
} g_sps;

#define MAX_PPS 16
static int g_single_ref;
static unsigned int g_multiref;
void h264_set_single_ref(int on) { g_single_ref = on; }
int h264_single_ref(void) { return g_single_ref; }
unsigned int h264_multiref_seen(void) { return g_multiref; }
static int g_refs_rewritten;   /* the current SPS was given 1 reference frame */

static struct {
    int valid;
    int entropy_coding_mode, bottom_field_pic_order_present, slice_groups, ref_idx_default;
    int weighted_pred, weighted_bipred_idc, deblocking_control_present;
    int redundant_pic_cnt_present;
} g_pps[MAX_PPS];

static void parse_pps(const uint8_t *nal, int nal_len)
{
    uint8_t rbsp[MAX_SPS];
    int rlen = unescape(nal, nal_len < MAX_SPS ? nal_len : MAX_SPS, rbsp, sizeof(rbsp));
    if (rlen < 2) return;
    br_t b = { rbsp, rlen, 0, 0 };
    br_u(&b, 8);
    uint32_t id = br_ue(&b);
    if (id >= MAX_PPS) return;
    br_ue(&b);                           /* seq_parameter_set_id */
    int entropy = br_u(&b, 1);
    int bottom = br_u(&b, 1);
    uint32_t groups = br_ue(&b);
    if (groups > 0) {                    /* slice groups: not handled, leave as is */
        g_pps[id].valid = 0;
        return;
    }
    uint32_t ref_idx_default = br_ue(&b);   /* num_ref_idx_l0_default_active_minus1 */
    br_ue(&b);
    int wp = br_u(&b, 1);
    int wb = br_u(&b, 2);
    br_se(&b); br_se(&b); br_se(&b);     /* pic_init_qp, pic_init_qs, chroma_qp_index_offset */
    int dbk = br_u(&b, 1);
    br_u(&b, 1);                         /* constrained_intra_pred */
    int red = br_u(&b, 1);
    if (b.error) { g_pps[id].valid = 0; return; }
    g_pps[id].valid = 1;
    g_pps[id].entropy_coding_mode = entropy;
    g_pps[id].bottom_field_pic_order_present = bottom;
    g_pps[id].slice_groups = 0;
    g_pps[id].ref_idx_default = (int) ref_idx_default;
    g_pps[id].weighted_pred = wp;
    g_pps[id].weighted_bipred_idc = wb;
    g_pps[id].deblocking_control_present = dbk;
    g_pps[id].redundant_pic_cnt_present = red;
}

/* long-term frame index -> frame_num of the picture marked with it */
#define MAX_LT 32
static int lt_frame_num[MAX_LT];
static unsigned int ltr_rewritten;

unsigned int h264_ltr_rewritten(void) { return ltr_rewritten; }

/* big bit writer for slices (heap buffer) */
typedef struct {
    uint8_t *d;
    int cap;     /* bytes */
    int pos;     /* bit position */
    int error;
} bws_t;

static void bws_u(bws_t *w, uint32_t v, int n)
{
    for (int i = n - 1; i >= 0; i--) {
        if (w->pos >= w->cap * 8) {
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

static void bws_ue(bws_t *w, uint32_t v)
{
    uint32_t x = v + 1;
    int bits = 0;
    for (uint32_t t = x; t; t >>= 1) bits++;
    bws_u(w, 0, bits - 1);
    bws_u(w, x, bits);
}

static void bws_copy(bws_t *w, const br_t *src, int from, int to)
{
    for (int i = from; i < to; i++) {
        int bit = (src->d[i >> 3] >> (7 - (i & 7))) & 1;
        bws_u(w, (uint32_t) bit, 1);
    }
}

#define SLICE_P  0
#define SLICE_B  1
#define SLICE_I  2
#define SLICE_SP 3
#define SLICE_SI 4

static uint8_t *slice_in, *slice_out;
static int slice_cap;

/* Rewrite one coded slice (NAL type 1 or 5, escaped) without long-term
 * references.  Returns the new length, 0 when the slice needs no change,
 * -1 when it cannot be handled (left as it is). */
static int slice_strip_ltr(const uint8_t *nal, int nal_len, uint8_t *out, int out_cap)
{
    if (!g_sps.valid || g_sps.separate_colour_plane || nal_len < 2) return -1;
    int nal_type = nal[0] & 0x1F, ref_idc = (nal[0] >> 5) & 3, idr = nal_type == 5;

    /* the header is in the first bytes: parse it before unescaping it all */
    uint8_t head[256];
    int hlen = unescape(nal, nal_len < (int) sizeof(head) ? nal_len : (int) sizeof(head),
                        head, sizeof(head));
    if (hlen < 2) return -1;
    br_t b = { head, hlen, 0, 0 };
    br_u(&b, 8);
    br_ue(&b);                                   /* first_mb_in_slice */
    uint32_t slice_type = br_ue(&b) % 5;
    uint32_t pps_id = br_ue(&b);
    if (pps_id >= MAX_PPS || !g_pps[pps_id].valid) return -1;
    uint32_t frame_num = br_u(&b, g_sps.log2_max_frame_num);
    int field = 0;
    if (!g_sps.frame_mbs_only) {
        field = br_u(&b, 1);
        if (field) br_u(&b, 1);
    }
    if (field) return -1;                        /* fields: not handled */
    if (idr) br_ue(&b);                          /* idr_pic_id */
    if (g_sps.poc_type == 0) {
        br_u(&b, g_sps.log2_max_poc_lsb);
        if (g_pps[pps_id].bottom_field_pic_order_present) br_se(&b);
    } else if (g_sps.poc_type == 1 && !g_sps.delta_pic_order_always_zero) {
        br_se(&b);
        if (g_pps[pps_id].bottom_field_pic_order_present) br_se(&b);
    }
    if (g_pps[pps_id].redundant_pic_cnt_present) br_ue(&b);
    if (slice_type == SLICE_B) br_u(&b, 1);      /* direct_spatial_mv_pred */
    uint32_t ref_idx_l0 = (uint32_t) g_pps[pps_id].ref_idx_default;
    if (slice_type == SLICE_P || slice_type == SLICE_SP || slice_type == SLICE_B) {
        if (br_u(&b, 1)) {                       /* num_ref_idx_active_override */
            ref_idx_l0 = br_ue(&b);
            if (slice_type == SLICE_B) br_ue(&b);
        }
        /* with a single reference frame announced, a slice may only use the
         * previous picture */
        if (g_refs_rewritten && (ref_idx_l0 > 0 || slice_type == SLICE_B)) g_multiref++;
    }

    /* ref_pic_list_modification (list 0 only: B slices are left alone) */
    int mod_pos = b.pos;
    int mod_lt = 0, mod_n = 0;
    uint32_t mod_lt_num[8];
    if (slice_type != SLICE_I && slice_type != SLICE_SI) {
        if (slice_type == SLICE_B) return -1;
        if (br_u(&b, 1)) {
            for (;;) {
                uint32_t idc = br_ue(&b);
                if (b.error || idc > 3) return -1;
                if (idc == 3) break;
                uint32_t v = br_ue(&b);
                if (mod_n >= 8) return -1;
                if (idc == 2) mod_lt_num[mod_lt++] = v;
                mod_n++;
            }
            if (mod_lt != mod_n) {               /* mixed short/long-term: leave it */
                if (g_refs_rewritten) g_multiref++;
                return -1;
            }
        }
    }
    int mod_end = b.pos;
    if ((g_pps[pps_id].weighted_pred && (slice_type == SLICE_P || slice_type == SLICE_SP)) ||
        (g_pps[pps_id].weighted_bipred_idc == 1 && slice_type == SLICE_B))
        return -1;                               /* pred_weight_table: not handled */

    /* dec_ref_pic_marking */
    int mark_pos = b.pos, mark_lt = 0, mark_other = 0, idr_lt = 0, no_output = 0;
    int lt_marked = -1;
    if (ref_idc) {
        if (idr) {
            no_output = br_u(&b, 1);
            idr_lt = br_u(&b, 1);
        } else if (br_u(&b, 1)) {                /* adaptive_ref_pic_marking_mode */
            for (;;) {
                uint32_t op = br_ue(&b);
                if (b.error || op > 6) return -1;
                if (op == 0) break;
                if (op == 1 || op == 3) br_ue(&b);
                if (op == 2) br_ue(&b);
                if (op == 3 || op == 6) {
                    uint32_t idx = br_ue(&b);
                    if (op == 6) lt_marked = (int) idx;
                }
                if (op == 4) br_ue(&b);
                if (op == 2 || op == 3 || op == 4 || op == 6) mark_lt++;
                else mark_other++;                /* 1 (unmark short-term), 5 (reset) */
            }
        }
    }
    int mark_end = b.pos;
    if (b.error) return -1;

    /* remember which picture got which long-term index (as the decoder would) */
    if (idr) {
        for (int i = 0; i < MAX_LT; i++) lt_frame_num[i] = -1;
        if (idr_lt) lt_frame_num[0] = (int) frame_num;
    }
    if (lt_marked >= 0 && lt_marked < MAX_LT) lt_frame_num[lt_marked] = (int) frame_num;

    if (!idr_lt && !mod_lt && !(mark_lt && !mark_other)) return 0;   /* nothing to do */
    if (mark_lt && mark_other) return -1;

    /* the long-term pictures named in the list -> short-term picture numbers
     * (frames: picNum = FrameNumWrap; CurrPicNum = frame_num) */
    uint32_t max_frame_num = 1u << g_sps.log2_max_frame_num;
    uint32_t abs_diff[8];
    for (int i = 0; i < mod_lt; i++) {
        if (mod_lt_num[i] >= MAX_LT || lt_frame_num[mod_lt_num[i]] < 0) return -1;
        int32_t pic = lt_frame_num[mod_lt_num[i]];
        if ((uint32_t) pic > frame_num) pic -= (int32_t) max_frame_num;
        int32_t diff = (int32_t) frame_num - pic;
        if (diff < 1) return -1;
        if (diff > 1 && g_refs_rewritten) g_multiref++;
        abs_diff[i] = (uint32_t) diff;
    }

    /* the whole slice, unescaped */
    if (nal_len > slice_cap) {
        uint8_t *a = realloc(slice_in, nal_len), *c;
        if (!a) return -1;
        slice_in = a;
        c = realloc(slice_out, nal_len + 64);
        if (!c) return -1;
        slice_out = c;
        slice_cap = nal_len;
    }
    int rlen = unescape(nal, nal_len, slice_in, slice_cap);
    if (rlen < 2) return -1;
    br_t r = { slice_in, rlen, 0, 0 };

    /* the rest of the header, up to the slice data */
    r.pos = mark_end;
    if (g_pps[pps_id].entropy_coding_mode && slice_type != SLICE_I && slice_type != SLICE_SI)
        br_ue(&r);                               /* cabac_init_idc */
    br_se(&r);                                   /* slice_qp_delta */
    if (slice_type == SLICE_SP || slice_type == SLICE_SI) {
        if (slice_type == SLICE_SP) br_u(&r, 1);
        br_se(&r);
    }
    if (g_pps[pps_id].deblocking_control_present) {
        if (br_ue(&r) != 1) { br_se(&r); br_se(&r); }
    }
    int tail_pos = r.pos;
    if (r.error) return -1;

    bws_t w = { slice_out, slice_cap + 64, 0, 0 };
    memset(slice_out, 0, 64);
    bws_copy(&w, &r, 0, mod_pos);
    if (slice_type != SLICE_I && slice_type != SLICE_SI) {
        if (mod_lt) {
            bws_u(&w, 1, 1);                     /* ref_pic_list_modification_flag_l0 */
            uint32_t pred = frame_num;           /* picNumPred starts at CurrPicNum */
            for (int i = 0; i < mod_lt; i++) {
                int32_t target = (int32_t) frame_num - (int32_t) abs_diff[i];
                int32_t d = (int32_t) pred - target;
                if (d > 0) { bws_ue(&w, 0); bws_ue(&w, (uint32_t) d - 1); }
                else if (d < 0) { bws_ue(&w, 1); bws_ue(&w, (uint32_t) (-d) - 1); }
                else return -1;
                pred = (uint32_t) target;
            }
            bws_ue(&w, 3);
        } else {
            bws_copy(&w, &r, mod_pos, mod_end);
        }
    }
    bws_copy(&w, &r, mod_end, mark_pos);         /* (nothing: no weights) */
    if (ref_idc) {
        if (idr) {
            bws_u(&w, (uint32_t) no_output, 1);
            bws_u(&w, 0, 1);                     /* long_term_reference_flag */
        } else if (mark_lt) {
            bws_u(&w, 0, 1);                     /* adaptive_ref_pic_marking_mode: sliding window */
        } else {
            bws_copy(&w, &r, mark_pos, mark_end);
        }
    }
    bws_copy(&w, &r, mark_end, tail_pos);
    if (g_pps[pps_id].entropy_coding_mode) {
        /* CABAC: the slice data starts on a byte boundary */
        while (r.pos & 7) r.pos++;               /* old cabac_alignment_one_bits */
        while (w.pos & 7) bws_u(&w, 1, 1);       /* new ones */
        int from = r.pos / 8;
        if (w.error || w.pos / 8 + (rlen - from) > w.cap) return -1;
        memcpy(w.d + w.pos / 8, slice_in + from, rlen - from);
        w.pos += (rlen - from) * 8;
    } else {
        bws_copy(&w, &r, tail_pos, rlen * 8);    /* CAVLC: bit for bit, trailing bits included */
    }
    if (w.error || (w.pos & 7)) return -1;
    int n = escape(w.d, w.pos / 8, out, out_cap);
    if (n > 0) ltr_rewritten++;
    return n;
}

/* copy SPS bits [from, to), with max_num_ref_frames = 1 if one_ref */
static void copy_refs(bw_t *w, const br_t *b, int from, int to, int one_ref, int refs_pos, int refs_end)
{
    if (!one_ref) {
        bw_copy(w, b, from, to);
        return;
    }
    bw_copy(w, b, from, refs_pos);
    bw_ue(w, 1);
    bw_copy(w, b, refs_end, to);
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
    int separate_colour_plane = 0;
    if (p == 100 || p == 110 || p == 122 || p == 244 || p == 44 || p == 83 ||
        p == 86 || p == 118 || p == 128 || p == 138 || p == 139 || p == 134 || p == 135) {
        uint32_t chroma = br_ue(&b);
        if (chroma == 3) separate_colour_plane = br_u(&b, 1);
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
    uint32_t log2_max_frame_num = br_ue(&b) + 4;
    uint32_t log2_max_poc_lsb = 0;
    int delta_pic_order_always_zero = 0;
    si.poc_type = br_ue(&b);
    if (si.poc_type == 0) {
        log2_max_poc_lsb = br_ue(&b) + 4;
    } else if (si.poc_type == 1) {
        delta_pic_order_always_zero = br_u(&b, 1);
        br_se(&b);
        br_se(&b);
        uint32_t n = br_ue(&b);
        if (n > 255) return -1;
        for (uint32_t i = 0; i < n; i++) br_se(&b);
    }
    int refs_pos = b.pos;
    si.max_num_ref_frames = br_ue(&b);
    int refs_end = b.pos;
    si.orig_ref_frames = si.max_num_ref_frames;
    br_u(&b, 1);                         /* gaps_in_frame_num_allowed */
    br_ue(&b);                           /* width */
    br_ue(&b);                           /* height */
    int frame_mbs_only = br_u(&b, 1);
    if (!frame_mbs_only) br_u(&b, 1);    /* mb_adaptive_frame_field */
    br_u(&b, 1);                         /* direct_8x8_inference */
    if (br_u(&b, 1)) {                   /* frame_cropping */
        br_ue(&b); br_ue(&b); br_ue(&b); br_ue(&b);
    }
    int vui_flag_pos = b.pos;
    si.had_vui = br_u(&b, 1);
    if (b.error) return -1;
    if (log2_max_frame_num <= 16 && log2_max_poc_lsb <= 16) {
        g_sps.valid = 1;
        g_sps.log2_max_frame_num = log2_max_frame_num;
        g_sps.poc_type = si.poc_type;
        g_sps.log2_max_poc_lsb = log2_max_poc_lsb;
        g_sps.delta_pic_order_always_zero = delta_pic_order_always_zero;
        g_sps.frame_mbs_only = frame_mbs_only;
        g_sps.separate_colour_plane = separate_colour_plane;
    } else {
        g_sps.valid = 0;
    }

    bw_t w;
    memset(&w, 0, sizeof(w));
    int reorder = 0;
    int one_ref = g_single_ref && si.max_num_ref_frames > 1;
    g_refs_rewritten = one_ref;
    if (one_ref) si.max_num_ref_frames = 1;

    if (!si.had_vui) {
        copy_refs(&w, &b, 0, vui_flag_pos, one_ref, refs_pos, refs_end);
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
        copy_refs(&w, &b, 0, restriction_pos, one_ref, refs_pos, refs_end);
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
        int type = nal_len > 0 ? in[nal_start] & 0x1F : 0;
        if (type == 7) {
            written = h264_sps_low_latency(in + nal_start, nal_len, out + n, out_cap - n, info);
            if (written > 0 && sps_found) *sps_found = 1;
        } else if (type == 8) {
            parse_pps(in + nal_start, nal_len);
        } else if (type == 1 || type == 5) {
            written = slice_strip_ltr(in + nal_start, nal_len, out + n, out_cap - n);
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
