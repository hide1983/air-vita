#ifndef AIRVITA_VIDEO_VITA_H
#define AIRVITA_VIDEO_VITA_H

#include <stdint.h>

/* Largest stream the hardware decoder is set up for */
#define VIDEO_MAX_WIDTH  1920
#define VIDEO_MAX_HEIGHT 1088

int video_init(void);

/* enable/disable empty-unit pulls (default on) */
void video_set_pull(int enabled);

/* decoder size actually obtained (valid after video_init) */
int video_max_width(void);
int video_max_height(void);
void video_fini(void);

/* Called from the AirPlay mirror thread with one Annex-B access unit. */
void video_submit(const unsigned char *data, int len, uint64_t capture_local_ns);

/* Forget the current picture (end of mirroring). */
void video_reset(void);

/* Source size announced by the Mac (may be 0 before the first frame). */
void video_set_source_size(int width, int height);

/* Main thread: draw the latest decoded picture fitted to the 960x544 screen.
 * Returns 1 if a picture was drawn. */
int video_draw(void);

/* Statistics for the overlay */
void video_get_stats(unsigned int *frames, unsigned int *errors, int *width, int *height);

#endif
