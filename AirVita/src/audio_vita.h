#ifndef AIRVITA_AUDIO_VITA_H
#define AIRVITA_AUDIO_VITA_H

/*
 * Mac sound on the Vita.
 *
 * AirPlay mirroring sends AAC-ELD (ct = 8, 44100 Hz stereo, 480 samples per
 * frame); audio-only AirPlay sends ALAC (ct = 2). Frames arrive already
 * decrypted from UxPlay's raop_rtp thread, are decoded with ffmpeg's
 * libavcodec and played on a 44.1 kHz BGM port through a small jitter buffer.
 */

/* buffer_ms: jitter buffer (latency) target, 20..500 ms */
int audio_init(int buffer_ms);
void audio_fini(void);

/* UxPlay raop_rtp thread: one compressed frame */
void audio_submit(const unsigned char *data, int len, unsigned char ct);

/* drop everything buffered (pause, seek, end of session) */
void audio_flush(void);

/* AirPlay volume in dB: -144 = mute, otherwise -30 .. 0 */
void audio_set_volume(float airplay_db);
float audio_get_volume(void);

/* one-line status for the overlay */
void audio_get_status(char *out, int out_len);

#endif
