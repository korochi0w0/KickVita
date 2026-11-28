/* KickVita - drawing pieces shared by both layouts and the player */
#include "gfx.h"
#include "images.h"
#include "app.h"
#include "ui.h"
#include <psp2/touch.h>
#include <math.h>
#include <string.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>

static vita2d_texture *masks[NMASKS];
static vita2d_texture *logo;            /* app0:assets/logo.png: the app's mark (original fan-made art) */
static const unsigned MASK_COL[NMASKS] = { C_BG, C_SIDE, C_PANEL, C_PANEL_SEL, RGBA8(0, 0, 0, 255) };

/* a square with a round hole: drawn over a square picture it makes it round on that background */
static vita2d_texture *make_mask(unsigned col)
{
    const int S = 64;
    vita2d_texture *t = vita2d_create_empty_texture(S, S);
    if (!t) return NULL;
    unsigned stride = vita2d_texture_get_stride(t) / 4;
    unsigned *px = vita2d_texture_get_datap(t);
    unsigned rgb = col & 0x00FFFFFF;
    for (int y = 0; y < S; y++)
        for (int x = 0; x < S; x++) {
            float dx = x + 0.5f - S / 2.0f, dy = y + 0.5f - S / 2.0f;
            float d = sqrtf(dx * dx + dy * dy) - (S / 2.0f - 0.5f);
            float a = d <= -1 ? 0 : d >= 0 ? 1 : d + 1;
            px[y * stride + x] = rgb | ((unsigned)(a * 255) << 24);
        }
    vita2d_texture_set_filters(t, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
    return t;
}

void gfx_init(void)
{
    for (int i = 0; i < NMASKS; i++) masks[i] = make_mask(MASK_COL[i]);
    logo = img_load_app_png("app0:assets/logo.png");
    sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START);
}

unsigned name_color(const char *s)
{
    unsigned h = 5381;
    for (; s && *s; s++) h = h * 33 + (unsigned char)*s;
    static const unsigned pal[] = { RGBA8(83, 252, 24, 255), RGBA8(30, 180, 255, 255), RGBA8(255, 170, 40, 255),
                                    RGBA8(220, 80, 255, 255), RGBA8(255, 90, 120, 255), RGBA8(40, 220, 200, 255) };
    return pal[h % 6];
}

void draw_logo(int x, int y, int s)
{
    if (logo) {
        float k = (float)s / vita2d_texture_get_width(logo);
        vita2d_draw_texture_scale(logo, x, y, k, k);
        return;
    }
    ui_round_rect(x, y, s, s, s / 5, KICK_GREEN);
    float t = s * 0.36f, cx = x + s * 0.54f, cy = y + s / 2.0f;
    ui_fill_triangle(cx - t * 0.8f, cy - t, cx - t * 0.8f, cy + t, cx + t, cy, C_BG);
}

void draw_avatar(float cx, float cy, float r, const char *url, const char *name, const char *seed, int mask)
{
    vita2d_texture *t = url && url[0] ? img_get(url, IMG_AVATAR) : NULL;
    if (t) {
        float w = (float)vita2d_texture_get_width(t), h = (float)vita2d_texture_get_height(t);
        float side = w < h ? w : h;
        float sc = 2 * r / side;
        vita2d_draw_texture_part_scale(t, cx - r, cy - r, (w - side) / 2, (h - side) / 2, side, side, sc, sc);
        if (mask >= 0 && mask < NMASKS && masks[mask])
            vita2d_draw_texture_scale(masks[mask], cx - r - 0.5f, cy - r - 0.5f, (2 * r + 1) / 64.0f, (2 * r + 1) / 64.0f);
        return;
    }
    ui_circle(cx, cy, r, name_color(seed && seed[0] ? seed : name));
    char ini[2] = { (char)toupper((unsigned char)(name && name[0] ? name[0] : '?')), 0 };
    float sc = r / 17.0f;
    if (sc < 0.6f) sc = 0.6f;
    ui_text_center((int)cx, (int)(cy + r * 0.38f), C_BG, sc, ini);
}

void draw_picture(int x, int y, int w, int h, const char *url, int kind, int dim)
{
    vita2d_texture *t = url && url[0] ? img_get(url, kind) : NULL;
    if (t) {
        float tw = (float)vita2d_texture_get_width(t), th = (float)vita2d_texture_get_height(t);
        /* fill the box, cropping what sticks out */
        float sx = w / tw, sy = h / th, s = sx > sy ? sx : sy;
        float cw = w / s, ch = h / s;
        vita2d_draw_texture_part_scale(t, x, y, (tw - cw) / 2, (th - ch) / 2, cw, ch, s, s);
        if (dim) vita2d_draw_rectangle(x, y, w, h, RGBA8(0, 0, 0, 110));
    } else {
        vita2d_draw_rectangle(x, y, w, h, C_THUMB);
        if (url && url[0]) {      /* loading: a soft moving shine */
            unsigned ph = now_ms() / 8 % (unsigned)(w + 120);
            int sx = x - 60 + (int)ph;
            for (int i = 0; i < 60; i += 6) {
                int a = 18 - (i > 30 ? i - 30 : 30 - i) / 2;
                int xx = sx + i;
                if (xx >= x && xx < x + w - 6 && a > 0) vita2d_draw_rectangle(xx, y, 6, h, RGBA8(255, 255, 255, a));
            }
        }
    }
}

int draw_pill(int x, int y, const char *txt, float scale, unsigned fg, unsigned bg)
{
    int tw = ui_text_w(scale, txt);
    int h = (int)(22 * scale + 2), w = tw + (int)(16 * scale);
    ui_round_rect(x, y, w, h, h / 2 > 8 ? 8 : h / 2, bg);
    ui_text(x + (int)(8 * scale), y + (int)(h * 0.73f), fg, scale, txt);
    return w;
}

int draw_live_badge(int x, int y, float scale)
{
    int w = (int)(40 * scale), h = (int)(20 * scale);
    ui_round_rect(x, y, w, h, (int)(4 * scale), LIVE_RED);
    ui_text_center(x + w / 2, y + (int)(15 * scale), C_WHITE, 0.72f * scale, "LIVE");
    return w;
}

void draw_spinner(int cx, int cy, int r)
{
    unsigned t = now_ms();
    for (int i = 0; i < 8; i++) {
        float a = (float)i / 8 * 6.2831853f + (t / 110 % 8) * 0.785398f;
        ui_circle(cx + r * cosf(a), cy + r * sinf(a), r / 5.0f + 1, RGBA8(83, 252, 24, 50 + i * 25));
    }
}

void draw_focus(int x, int y, int w, int h, int radius)
{
    (void)radius;
    const int b = 3;
    vita2d_draw_rectangle(x - b, y - b, w + 2 * b, b, KICK_GREEN);
    vita2d_draw_rectangle(x - b, y + h, w + 2 * b, b, KICK_GREEN);
    vita2d_draw_rectangle(x - b, y, b, h, KICK_GREEN);
    vita2d_draw_rectangle(x + w, y, b, h, KICK_GREEN);
}

/* ---------- touch ---------- */
#define MAXZ 160
static struct { short x, y, w, h; short id; int arg; } zones[MAXZ];
static int nz;

void zones_clear(void) { nz = 0; }

void zone_add(int x, int y, int w, int h, int id, int arg)
{
    if (nz >= MAXZ || w <= 0 || h <= 0) return;
    zones[nz].x = (short)x; zones[nz].y = (short)y; zones[nz].w = (short)w; zones[nz].h = (short)h;
    zones[nz].id = (short)id; zones[nz].arg = arg;
    nz++;
}

int zone_hit(int x, int y, int *arg)
{
    for (int i = nz - 1; i >= 0; i--)        /* the last drawn is on top */
        if (x >= zones[i].x && x < zones[i].x + zones[i].w && y >= zones[i].y && y < zones[i].y + zones[i].h) {
            if (arg) *arg = zones[i].arg;
            return zones[i].id;
        }
    return Z_NONE;
}

void touch_read(Touch *t)
{
    static int was_down, sx, sy, ly, moved;
    static unsigned t0;
    SceTouchData td;
    memset(&td, 0, sizeof td);
    sceTouchPeek(SCE_TOUCH_PORT_FRONT, &td, 1);
    t->tapped = 0;
    t->drag_dy = 0;
    int down = td.reportNum > 0;
    int x = down ? td.report[0].x / 2 : t->x, y = down ? td.report[0].y / 2 : t->y;   /* 1920x1088 -> 960x544 */
    if (down && !was_down) { sx = x; sy = y; ly = y; moved = 0; t0 = now_ms(); t->dragging = 0; }
    if (down && was_down) {
        if (abs(x - sx) > 14 || abs(y - sy) > 14) moved = 1;
        if (moved && abs(y - sy) > 14) t->dragging = 1;
        if (t->dragging) t->drag_dy = y - ly;
        ly = y;
    }
    if (!down && was_down) {
        if (!moved && now_ms() - t0 < 600) { t->tapped = 1; t->tap_x = sx; t->tap_y = sy; }
        t->dragging = 0;
    }
    t->down = down;
    t->x = x;
    t->y = y;
    was_down = down;
}
