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

/* ct value for the built-in Moonlight client: Opus stereo, 48 kHz */
#define AUDIO_CT_OPUS 100

/* UxPlay raop_rtp thread (or Moonlight's audio thread): one compressed frame.
 * The output switches to 48 kHz for Opus and back to 44.1 kHz for AirPlay. */
void audio_submit(const unsigned char *data, int len, unsigned char ct);

/* 1 once audio_init() succeeded */
int audio_ready(void);

/* drop everything buffered (pause, seek, end of session) */
void audio_flush(void);

/* AirPlay volume in dB: -144 = mute, otherwise -30 .. 0 */
void audio_set_volume(float airplay_db);
float audio_get_volume(void);

/* one-line status for the overlay */
void audio_get_status(char *out, int out_len);
/* short state for the menu */
enum { AUDIO_ST_MISSING = 0, AUDIO_ST_OFF, AUDIO_ST_WAIT, AUDIO_ST_FILL, AUDIO_ST_PLAY };
int audio_get_state(void);

#endif
