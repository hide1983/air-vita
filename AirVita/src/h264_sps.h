#ifndef AIRVITA_H264_SPS_H
#define AIRVITA_H264_SPS_H

#include <stdint.h>

typedef struct {
    uint32_t profile_idc, level_idc, poc_type, max_num_ref_frames;
    int had_vui, had_restriction;
    uint32_t orig_reorder, orig_dec_buffering;
    uint32_t new_reorder, new_dec_buffering;
} h264_sps_info_t;

/* Rewrite one SPS NAL (starting with the NAL header byte, escaped).
 * Returns the new length, or -1 if the SPS could not be parsed. */
int h264_sps_low_latency(const uint8_t *nal, int nal_len, uint8_t *out, int out_cap,
                         h264_sps_info_t *info);

/* Copy an Annex-B access unit, rewriting any SPS it contains.
 * Returns the output length or -1 if out_cap is too small. */
int h264_au_low_latency(const uint8_t *in, int len, uint8_t *out, int out_cap,
                        h264_sps_info_t *info, int *sps_found);

#endif
