/*
 * AirVita - drawing kit for the menus (see ui.h)
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "ui.h"

static unsigned int tick;

void ui_begin_frame(void) { tick++; }
unsigned int ui_tick(void) { return tick; }

unsigned int ui_alpha(unsigned int color, unsigned int alpha)
{
    if (alpha > 255) alpha = 255;
    return (color & 0x00FFFFFFu) | (alpha << 24);
}

static unsigned int lerp_color(unsigned int a, unsigned int b, float t)
{
    unsigned int out = 0;
    for (int shift = 0; shift < 32; shift += 8) {
        float ca = (float) ((a >> shift) & 0xFF), cb = (float) ((b >> shift) & 0xFF);
        unsigned int c = (unsigned int) (ca + (cb - ca) * t + 0.5f);
        out |= (c & 0xFF) << shift;
    }
    return out;
}

void ui_background(int over_video)
{
    if (over_video) {
        /* keep the Mac screen visible behind the menu */
        vita2d_draw_rectangle(0, 0, UI_W, UI_H, RGBA8(8, 11, 22, 205));
        return;
    }
    const unsigned int top = RGBA8(13, 18, 36, 255), bottom = RGBA8(30, 24, 66, 255);
    const int bands = 34;
    for (int i = 0; i < bands; i++) {
        float y0 = (float) UI_H * i / bands, y1 = (float) UI_H * (i + 1) / bands;
        vita2d_draw_rectangle(0, y0, UI_W, y1 - y0 + 1, lerp_color(top, bottom, (float) i / (bands - 1)));
    }
    /* two soft glows */
    vita2d_draw_fill_circle(880, -40, 300, RGBA8(99, 102, 241, 34));
    vita2d_draw_fill_circle(60, 600, 260, RGBA8(34, 211, 238, 18));
}

void ui_round_rect(float x, float y, float w, float h, float r, unsigned int color)
{
    if (w <= 0 || h <= 0) return;
    if (r * 2 > h) r = h / 2;
    if (r * 2 > w) r = w / 2;
    int rows = (int) r;
    for (int i = 0; i < rows; i++) {
        float dy = r - i - 0.5f;
        float inset = r - sqrtf(r * r - dy * dy);
        vita2d_draw_rectangle(x + inset, y + i, w - 2 * inset, 1, color);
        vita2d_draw_rectangle(x + inset, y + h - 1 - i, w - 2 * inset, 1, color);
    }
    vita2d_draw_rectangle(x, y + rows, w, h - 2 * rows, color);
}

void ui_text(vita2d_pgf *font, int x, int y, float scale, unsigned int color, const char *text)
{
    vita2d_pgf_draw_text(font, x, y, color, scale, text);
}

void ui_text_bold(vita2d_pgf *font, int x, int y, float scale, unsigned int color, const char *text)
{
    vita2d_pgf_draw_text(font, x, y, color, scale, text);
    vita2d_pgf_draw_text(font, x + 1, y, color, scale, text);
}

int ui_text_width(vita2d_pgf *font, float scale, const char *text)
{
    return vita2d_pgf_text_width(font, scale, text);
}

int ui_text_fit(vita2d_pgf *font, int x, int y, int max_w, float scale, unsigned int color, const char *text)
{
    char buf[192];
    snprintf(buf, sizeof(buf), "%s", text ? text : "");
    int w = vita2d_pgf_text_width(font, scale, buf);
    if (w > max_w) {
        int len = strlen(buf);
        while (len > 0) {
            /* back to the start of a UTF-8 character */
            do { len--; } while (len > 0 && ((unsigned char) buf[len] & 0xC0) == 0x80);
            buf[len] = 0;
            char tmp[200];
            snprintf(tmp, sizeof(tmp), "%s...", buf);
            w = vita2d_pgf_text_width(font, scale, tmp);
            if (w <= max_w) {
                snprintf(buf, sizeof(buf), "%.191s", tmp);
                break;
            }
        }
    }
    vita2d_pgf_draw_text(font, x, y, color, scale, buf);
    return w;
}

void ui_text_centered(vita2d_pgf *font, int x, int w, int y, float scale, unsigned int color, const char *text)
{
    int tw = vita2d_pgf_text_width(font, scale, text);
    if (tw > w - 16) {
        ui_text_fit(font, x + 8, y, w - 16, scale, color, text);
        return;
    }
    vita2d_pgf_draw_text(font, x + (w - tw) / 2, y, color, scale, text);
}

int ui_text_wrap(vita2d_pgf *font, int x, int y, int w, int line_h, float scale, unsigned int color,
                 const char *text, int centered, int max_lines)
{
    char line[192];
    int lines = 0;
    const char *p = text ? text : "";
    while (*p && lines < max_lines) {
        while (*p == ' ') p++;
        /* take as many words as fit */
        int len = 0, best = 0;
        while (p[len]) {
            int next = len;
            while (p[next] && p[next] != ' ') next++;
            if (next >= (int) sizeof(line) - 1) break;
            memcpy(line, p, next);
            line[next] = 0;
            if (vita2d_pgf_text_width(font, scale, line) > w && best > 0) break;
            best = next;
            len = next;
            if (!p[len]) break;
            len++;   /* the space */
        }
        if (best == 0) {            /* one very long word */
            best = (int) strlen(p);
            if (best > (int) sizeof(line) - 1) best = sizeof(line) - 1;
        }
        memcpy(line, p, best);
        line[best] = 0;
        int yy = y + lines * line_h;
        if (lines == max_lines - 1 && p[best]) {
            ui_text_fit(font, x, yy, w, scale, color, p);   /* last line: cut with ... */
        } else if (centered) {
            ui_text_centered(font, x, w, yy, scale, color, line);
        } else {
            ui_text_fit(font, x, yy, w, scale, color, line);
        }
        lines++;
        p += best;
    }
    return lines;
}

#define PILL_H 30
#define PILL_SCALE 0.68f

int ui_pill_width(vita2d_pgf *font, int max_w, unsigned int dot, const char *text)
{
    int w = vita2d_pgf_text_width(font, PILL_SCALE, text) + 28 + (dot ? 16 : 0);
    return w > max_w ? max_w : w;
}

int ui_pill(vita2d_pgf *font, int x, int y, int max_w, unsigned int dot, const char *text)
{
    int w = ui_pill_width(font, max_w, dot, text);
    ui_round_rect(x, y, w, PILL_H, PILL_H / 2, UI_PILL);
    int tx = x + 14;
    if (dot) {
        vita2d_draw_fill_circle(x + 19, y + PILL_H / 2, 5, dot);
        tx += 16;
    }
    ui_text_fit(font, tx, y + 21, w - (tx - x) - 12, PILL_SCALE, UI_TEXT, text);
    return w;
}

void ui_progress(float x, float y, float w, float h, float p, unsigned int track, unsigned int fill)
{
    if (p < 0) p = 0;
    if (p > 1) p = 1;
    ui_round_rect(x, y, w, h, h / 2, track);
    if (p > 0) ui_round_rect(x, y, w * p < h ? h : w * p, h, h / 2, fill);
}

void ui_switch(float x, float y, int on)
{
    ui_round_rect(x, y, 46, 26, 13, on ? UI_ACCENT : UI_TRACK);
    vita2d_draw_fill_circle(on ? x + 33 : x + 13, y + 13, 10, UI_TEXT);
}

void ui_orb(float cx, float cy, unsigned int color, int pulse)
{
    if (pulse) {
        float t = (float) (tick % 90) / 90.0f;          /* 1.5 s cycle */
        vita2d_draw_fill_circle(cx, cy, 14 + 16 * t, ui_alpha(color, (unsigned int) (110 * (1 - t))));
    }
    vita2d_draw_fill_circle(cx, cy, 20, ui_alpha(color, 55));
    vita2d_draw_fill_circle(cx, cy, 11, color);
}

void ui_spinner(float x, float y, unsigned int color)
{
    for (int i = 0; i < 3; i++) {
        float phase = (float) ((tick + i * 8) % 36) / 36.0f;
        float a = phase < 0.5f ? phase * 2 : (1 - phase) * 2;
        vita2d_draw_fill_circle(x + i * 14, y, 4, ui_alpha(color, (unsigned int) (80 + 175 * a)));
    }
}
