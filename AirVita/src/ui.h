#ifndef AIRVITA_UI_H
#define AIRVITA_UI_H

/*
 * Small drawing kit for AirVita's menus (vita2d): dark theme, rounded
 * cards, pills, switches, progress bars, status orb, spinner.
 * Rounded shapes are drawn as scanlines so translucent colors stay even.
 */

#include <vita2d.h>

#define UI_W 960
#define UI_H 544

/* theme */
#define UI_TEXT        RGBA8(241, 245, 249, 255)
#define UI_MUTED       RGBA8(148, 163, 184, 255)
#define UI_DIM         RGBA8(100, 116, 139, 255)
#define UI_CARD        RGBA8(30, 41, 59, 225)
#define UI_TILE        RGBA8(39, 51, 75, 235)
#define UI_TILE_DOWN   RGBA8(58, 74, 106, 245)
#define UI_TRACK       RGBA8(71, 85, 105, 255)
#define UI_ACCENT      RGBA8(99, 102, 241, 255)
#define UI_ACCENT_DOWN RGBA8(129, 140, 248, 255)
#define UI_CYAN        RGBA8(34, 211, 238, 255)
#define UI_OK          RGBA8(34, 197, 94, 255)
#define UI_WARN        RGBA8(245, 158, 11, 255)
#define UI_BAD         RGBA8(239, 68, 68, 255)
#define UI_PILL        RGBA8(255, 255, 255, 22)

/* call once per frame before drawing (animations) */
void ui_begin_frame(void);
unsigned int ui_tick(void);

unsigned int ui_alpha(unsigned int color, unsigned int alpha);

/* full-screen background: gradient, or a dark veil over the video */
void ui_background(int over_video);

void ui_round_rect(float x, float y, float w, float h, float r, unsigned int color);

void ui_text(vita2d_pgf *font, int x, int y, float scale, unsigned int color, const char *text);
void ui_text_bold(vita2d_pgf *font, int x, int y, float scale, unsigned int color, const char *text);
int ui_text_width(vita2d_pgf *font, float scale, const char *text);
/* cut with "..." to fit max_w; returns the drawn width */
int ui_text_fit(vita2d_pgf *font, int x, int y, int max_w, float scale, unsigned int color, const char *text);
void ui_text_centered(vita2d_pgf *font, int x, int w, int y, float scale, unsigned int color, const char *text);
/* word-wrapped paragraph, optionally centered in [x, x + w]; returns the number of lines */
int ui_text_wrap(vita2d_pgf *font, int x, int y, int w, int line_h, float scale, unsigned int color,
                 const char *text, int centered, int max_lines);

/* rounded label with a colored dot (dot = 0: no dot); returns its width */
int ui_pill(vita2d_pgf *font, int x, int y, int max_w, unsigned int dot, const char *text);
int ui_pill_width(vita2d_pgf *font, int max_w, unsigned int dot, const char *text);

void ui_progress(float x, float y, float w, float h, float p, unsigned int track, unsigned int fill);
void ui_switch(float x, float y, int on);
/* status orb; pulse = animated ring */
void ui_orb(float cx, float cy, unsigned int color, int pulse);
/* three bouncing dots */
void ui_spinner(float x, float y, unsigned int color);

#endif
