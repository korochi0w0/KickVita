/* Host preview: a software stand-in for vita2d / VitaIPTV's ui.c / the player, so KickVita's real screen code
 * (views.c, gfx.c, watch.c) can draw into a 960x544 picture on a PC. Text uses DejaVu Sans (font.bin). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>
#include <stdarg.h>
#include <vita2d.h>
#include "app.h"
#include "gfx.h"
#include "ui.h"
#include "tsplayer.h"
#include "chat.h"
#include "images.h"
#include <psp2/touch.h>
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include "stb_image.h"
#include <psp2/power.h>
#include <psp2/kernel/processmgr.h>

#define W 960
#define H 544
uint32_t fb[W * H];
static int clip_on, cx0, cy0, cx1 = W, cy1 = H;
unsigned fake_now = 100000;

/* ---------- pixels ---------- */
static void blend(int x, int y, uint32_t c, float cov)
{
    if (x < 0 || y < 0 || x >= W || y >= H) return;
    if (clip_on && (x < cx0 || y < cy0 || x >= cx1 || y >= cy1)) return;
    float a = ((c >> 24) & 255) / 255.0f * cov;
    if (a <= 0) return;
    uint32_t d = fb[y * W + x];
    int r = (int)((c & 255) * a + (d & 255) * (1 - a));
    int g = (int)(((c >> 8) & 255) * a + ((d >> 8) & 255) * (1 - a));
    int b = (int)(((c >> 16) & 255) * a + ((d >> 16) & 255) * (1 - a));
    fb[y * W + x] = 0xFF000000u | (uint32_t)b << 16 | (uint32_t)g << 8 | (uint32_t)r;
}

void vita2d_draw_rectangle(float x, float y, float w, float h, unsigned int color)
{
    int x0 = (int)floorf(x + 0.5f), y0 = (int)floorf(y + 0.5f), x1 = (int)floorf(x + w + 0.5f), y1 = (int)floorf(y + h + 0.5f);
    for (int yy = y0; yy < y1; yy++) for (int xx = x0; xx < x1; xx++) blend(xx, yy, color, 1);
}

void vita2d_draw_line(float x0, float y0, float x1, float y1, unsigned int color)
{
    int n = (int)(fabsf(x1 - x0) > fabsf(y1 - y0) ? fabsf(x1 - x0) : fabsf(y1 - y0)) + 1;
    for (int i = 0; i <= n; i++) blend((int)(x0 + (x1 - x0) * i / n), (int)(y0 + (y1 - y0) * i / n), color, 1);
}

void vita2d_set_clip_rectangle(int x_min, int y_min, int x_max, int y_max) { cx0 = x_min; cy0 = y_min; cx1 = x_max; cy1 = y_max; }
void vita2d_enable_clipping(void) { clip_on = 1; }
void vita2d_disable_clipping(void) { clip_on = 0; }

/* ---------- textures ---------- */
typedef struct { vita2d_texture t; int w, h; uint32_t *px; } FT;
vita2d_texture *vita2d_create_empty_texture(unsigned int w, unsigned int h)
{
    FT *f = calloc(1, sizeof *f);
    f->w = (int)w; f->h = (int)h; f->px = calloc(w * h, 4);
    return &f->t;
}
void vita2d_free_texture(vita2d_texture *t) { FT *f = (FT *)t; if (f) { free(f->px); free(f); } }
unsigned int vita2d_texture_get_width(const vita2d_texture *t) { return (unsigned)((const FT *)t)->w; }
unsigned int vita2d_texture_get_height(const vita2d_texture *t) { return (unsigned)((const FT *)t)->h; }
unsigned int vita2d_texture_get_stride(const vita2d_texture *t) { return (unsigned)((const FT *)t)->w * 4; }
void *vita2d_texture_get_datap(const vita2d_texture *t) { return ((const FT *)t)->px; }
void vita2d_texture_set_filters(vita2d_texture *t, SceGxmTextureFilter a, SceGxmTextureFilter b) { (void)t; (void)a; (void)b; }

void vita2d_draw_texture_part_scale(const vita2d_texture *t, float x, float y, float tx, float ty, float tw, float th, float sx, float sy)
{
    const FT *f = (const FT *)t;
    int ow = (int)(tw * sx + 0.5f), oh = (int)(th * sy + 0.5f);
    for (int j = 0; j < oh; j++)
        for (int i = 0; i < ow; i++) {
            int u = (int)(tx + (i + 0.5f) / sx), v = (int)(ty + (j + 0.5f) / sy);
            if (u < 0 || v < 0 || u >= f->w || v >= f->h) continue;
            blend((int)x + i, (int)y + j, f->px[v * f->w + u], 1);
        }
}
void vita2d_draw_texture_scale(const vita2d_texture *t, float x, float y, float sx, float sy)
{
    const FT *f = (const FT *)t;
    vita2d_draw_texture_part_scale(t, x, y, 0, 0, (float)f->w, (float)f->h, sx, sy);
}

/* ---------- font ---------- */
typedef struct { float adv; int ox, oy, w, h; uint8_t *a; } G;
static G glyph[95];
static void font_load(void)
{
    static int done;
    if (done) return;
    done = 1;
    FILE *f = fopen("font.bin", "rb");
    if (!f) { fprintf(stderr, "font.bin missing\n"); exit(1); }
    for (int i = 0; i < 95; i++) {
        struct { float adv; int ox, oy, w, h; } __attribute__((packed)) hd;
        if (fread(&hd, sizeof hd, 1, f) != 1) exit(1);
        glyph[i].adv = hd.adv; glyph[i].ox = hd.ox; glyph[i].oy = hd.oy; glyph[i].w = hd.w; glyph[i].h = hd.h;
        if (hd.w && hd.h) { glyph[i].a = malloc((size_t)hd.w * hd.h); if (fread(glyph[i].a, (size_t)hd.w * hd.h, 1, f) != 1) exit(1); }
    }
    fclose(f);
}
#define FONT_PX 36.0f
#define EM 17.5f          /* PGF size at scale 1.0 */
static int gi(unsigned char c) { return c >= 32 && c < 127 ? c - 32 : '?' - 32; }

int ui_text_w(float scale, const char *s)
{
    font_load();
    float k = EM * scale / FONT_PX, w = 0;
    for (; *s; s++) if ((unsigned char)*s < 0x80 || ((unsigned char)*s & 0xC0) == 0xC0) w += glyph[gi((unsigned char)*s)].adv * k;
    return (int)(w + 0.5f);
}

void ui_text(int x, int y, unsigned col, float scale, const char *s)
{
    font_load();
    float k = EM * scale / FONT_PX, pen = (float)x;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c >= 0x80 && (c & 0xC0) != 0xC0) continue;       /* UTF-8 continuation */
        const G *g = &glyph[gi(c)];
        int ow = (int)ceilf(g->w * k), oh = (int)ceilf(g->h * k);
        float gx = pen + g->ox * k, gy = y + g->oy * k;
        for (int j = 0; j < oh; j++)
            for (int i = 0; i < ow; i++) {
                int u = (int)(i / k), v = (int)(j / k);
                if (u >= g->w || v >= g->h) continue;
                float cov = g->a[v * g->w + u] / 255.0f;
                if (cov > 0) blend((int)gx + i, (int)gy + j, col, cov);
            }
        pen += g->adv * k;
    }
}

void ui_fit_copy(char *buf, size_t cap, float scale, const char *s, int maxw)
{
    snprintf(buf, cap, "%s", s);
    if (ui_text_w(scale, buf) <= maxw) return;
    size_t n = strlen(buf);
    while (n > 0) {
        buf[--n] = 0;
        char t[600];
        snprintf(t, sizeof t, "%s...", buf);
        if (ui_text_w(scale, t) <= maxw) { snprintf(buf, cap, "%s", t); return; }
    }
}
void ui_text_fit(int x, int y, unsigned col, float scale, const char *s, int maxw) { char b[600]; ui_fit_copy(b, sizeof b, scale, s, maxw); ui_text(x, y, col, scale, b); }
void ui_text_center(int cx, int y, unsigned col, float scale, const char *s) { ui_text(cx - ui_text_w(scale, s) / 2, y, col, scale, s); }

int ui_wrap(UiWrap *w, float scale, const char *s, int maxw, int maxlines)
{
    w->n = 0;
    const char *p = s;
    while (*p && w->n < maxlines) {
        while (*p == ' ') p++;
        char line[256] = "";
        const char *best = NULL;
        const char *q = p;
        while (*q) {
            const char *e = q;
            while (*e && *e != ' ') e++;
            char t[256];
            snprintf(t, sizeof t, "%.*s", (int)(e - p), p);
            if (ui_text_w(scale, t) > maxw && best) break;
            snprintf(line, sizeof line, "%s", t);
            best = e;
            q = *e ? e + 1 : e;
            if (ui_text_w(scale, t) > maxw) break;
        }
        if (w->n == maxlines - 1 && *best) { char t[256]; ui_fit_copy(t, sizeof t, scale, p, maxw); snprintf(line, sizeof line, "%s", t); best = p + strlen(p); }
        snprintf(w->line[w->n++], 256, "%s", line);
        p = best ? best : p + strlen(p);
    }
    return w->n;
}
int ui_text_wrap(int x, int y, unsigned col, float scale, const char *s, int maxw, int line_h, int maxlines, int center)
{
    UiWrap w;
    int n = ui_wrap(&w, scale, s, maxw, maxlines);
    for (int i = 0; i < n; i++) {
        if (center) ui_text_center(x + maxw / 2, y + i * line_h, col, scale, w.line[i]);
        else ui_text(x, y + i * line_h, col, scale, w.line[i]);
    }
    return n;
}

/* ---------- shapes ---------- */
void ui_circle(float cx, float cy, float r, unsigned col)
{
    for (int y = (int)(cy - r - 1); y <= (int)(cy + r + 1); y++)
        for (int x = (int)(cx - r - 1); x <= (int)(cx + r + 1); x++) {
            float d = sqrtf((x + 0.5f - cx) * (x + 0.5f - cx) + (y + 0.5f - cy) * (y + 0.5f - cy));
            float cov = r + 0.5f - d;
            if (cov > 0) blend(x, y, col, cov > 1 ? 1 : cov);
        }
}
void ui_round_rect(int x, int y, int w, int h, int r, unsigned col)
{
    if (r * 2 > h) r = h / 2;
    if (r * 2 > w) r = w / 2;
    for (int yy = y; yy < y + h; yy++)
        for (int xx = x; xx < x + w; xx++) {
            float dx = 0, dy = 0;
            if (xx < x + r) dx = x + r - (xx + 0.5f); else if (xx >= x + w - r) dx = xx + 0.5f - (x + w - r);
            if (yy < y + r) dy = y + r - (yy + 0.5f); else if (yy >= y + h - r) dy = yy + 0.5f - (y + h - r);
            float cov = 1;
            if (dx > 0 && dy > 0) { float d = sqrtf(dx * dx + dy * dy); cov = r + 0.5f - d; if (cov <= 0) continue; if (cov > 1) cov = 1; }
            blend(xx, yy, col, cov);
        }
}
void ui_fill_triangle(float x0, float y0, float x1, float y1, float x2, float y2, unsigned col)
{
    float minx = fminf(x0, fminf(x1, x2)), maxx = fmaxf(x0, fmaxf(x1, x2)), miny = fminf(y0, fminf(y1, y2)), maxy = fmaxf(y0, fmaxf(y1, y2));
    for (int y = (int)miny; y <= (int)maxy; y++)
        for (int x = (int)minx; x <= (int)maxx; x++) {
            float px = x + 0.5f, py = y + 0.5f;
            float d1 = (px - x1) * (y0 - y1) - (x0 - x1) * (py - y1), d2 = (px - x2) * (y1 - y2) - (x1 - x2) * (py - y2), d3 = (px - x0) * (y2 - y0) - (x2 - x0) * (py - y0);
            int neg = d1 < 0 || d2 < 0 || d3 < 0, pos = d1 > 0 || d2 > 0 || d3 > 0;
            if (!(neg && pos)) blend(x, y, col, 1);
        }
}
void ui_star(float cx, float cy, float r, unsigned col) { ui_circle(cx, cy, r * 0.7f, col); }
void ui_check(float cx, float cy, float r, unsigned col)
{
    for (int t = -1; t <= 1; t++) { vita2d_draw_line(cx - r, cy + t, cx - r / 3, cy + r * 0.6f + t, col); vita2d_draw_line(cx - r / 3, cy + r * 0.6f + t, cx + r, cy - r * 0.7f + t, col); }
}
int ui_button(int x, int cy, int btn)
{
    const unsigned g = RGBA8(200, 205, 208, 255);
    switch (btn) {
    case UI_BTN_CROSS: case UI_BTN_CIRCLE: case UI_BTN_TRIANGLE: case UI_BTN_SQUARE: {
        static const unsigned colz[] = { RGBA8(120, 160, 255, 255), RGBA8(255, 100, 110, 255), RGBA8(70, 220, 160, 255), RGBA8(240, 130, 220, 255) };
        ui_circle(x + 9, cy, 9, RGBA8(60, 64, 68, 255));
        unsigned c = colz[btn];
        if (btn == UI_BTN_CROSS) { vita2d_draw_line(x + 5, cy - 4, x + 13, cy + 4, c); vita2d_draw_line(x + 13, cy - 4, x + 5, cy + 4, c); }
        else if (btn == UI_BTN_CIRCLE) { ui_circle(x + 9, cy, 4.5f, c); ui_circle(x + 9, cy, 3, RGBA8(60, 64, 68, 255)); }
        else if (btn == UI_BTN_TRIANGLE) { vita2d_draw_line(x + 9, cy - 5, x + 4, cy + 4, c); vita2d_draw_line(x + 9, cy - 5, x + 14, cy + 4, c); vita2d_draw_line(x + 4, cy + 4, x + 14, cy + 4, c); }
        else { vita2d_draw_line(x + 5, cy - 4, x + 13, cy - 4, c); vita2d_draw_line(x + 13, cy - 4, x + 13, cy + 4, c); vita2d_draw_line(x + 13, cy + 4, x + 5, cy + 4, c); vita2d_draw_line(x + 5, cy + 4, x + 5, cy - 4, c); }
        return 18;
    }
    case UI_BTN_L: case UI_BTN_R: ui_round_rect(x, cy - 9, 24, 18, 6, RGBA8(60, 64, 68, 255)); ui_text(x + 7, cy + 5, g, 0.7f, btn == UI_BTN_L ? "L" : "R"); return 24;
    case UI_BTN_START: case UI_BTN_SELECT: ui_round_rect(x, cy - 7, 20, 14, 7, RGBA8(60, 64, 68, 255)); return 20;
    default: ui_round_rect(x, cy - 9, 22, 18, 4, RGBA8(60, 64, 68, 255)); return 22;
    }
}

/* ---------- system ---------- */
int sceTouchPeek(SceUInt32 port, SceTouchData *d, SceUInt32 n) { (void)port; (void)n; memset(d, 0, sizeof *d); return 0; }
int sceTouchSetSamplingState(SceUInt32 port, SceTouchSamplingState s) { (void)port; (void)s; return 0; }
int sceKernelPowerTick(SceKernelPowerTickType t) { (void)t; return 0; }
void plog(const char *fmt, ...) { (void)fmt; }

/* ---------- pictures: drawn stand-ins, "loaded" at once ---------- */
static unsigned hs(const char *s) { unsigned h = 2166136261u; for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u; return h; }
#define NPIC 128
static struct { char url[KICK_IMG_MAX]; vita2d_texture *t; } pics[NPIC];
static int npics;
vita2d_texture *img_get(const char *url, int kind)
{
    if (!url || !url[0]) return NULL;
    for (int i = 0; i < npics; i++) if (!strcmp(pics[i].url, url)) return pics[i].t;
    if (npics >= NPIC) return NULL;
    unsigned h = hs(url);
    if (kind == IMG_EMOTE) {
        vita2d_texture *t = vita2d_create_empty_texture(56, 56);
        uint32_t *px = vita2d_texture_get_datap(t);
        static const uint32_t cols[] = { 0xFF35C8FF, 0xFF1FD0FF, 0xFF60E070, 0xFF6060FF, 0xFFE0A040 };
        uint32_t c = cols[h % 5];
        for (int y = 0; y < 56; y++) for (int x = 0; x < 56; x++) {
            float dx = x - 27.5f, dy = y - 27.5f, d = sqrtf(dx * dx + dy * dy);
            uint32_t v = d < 26 ? c : 0;
            if ((fabsf(dx + 10) < 4 && fabsf(dy + 8) < 6) || (fabsf(dx - 10) < 4 && fabsf(dy + 8) < 6)) v = 0xFF202020;
            if (dy > 6 && dy < 14 && fabsf(dx) < 15 && d < 22) v = 0xFF202020;
            px[y * 56 + x] = v;
        }
        snprintf(pics[npics].url, sizeof pics[npics].url, "%s", url);
        pics[npics++].t = t;
        return t;
    }
    int w = kind == IMG_THUMB ? 320 : kind == IMG_BANNER ? 150 : 64, hh = kind == IMG_THUMB ? 180 : kind == IMG_BANNER ? 200 : 64;
    vita2d_texture *t = vita2d_create_empty_texture((unsigned)w, (unsigned)hh);
    uint32_t *px = vita2d_texture_get_datap(t);
    int r0 = 40 + (int)(h % 140), g0 = 40 + (int)((h >> 8) % 140), b0 = 40 + (int)((h >> 16) % 140);
    for (int y = 0; y < hh; y++)
        for (int x = 0; x < w; x++) {
            float fx = (float)x / w, fy = (float)y / hh;
            float s = 0.55f + 0.45f * sinf(fx * 6.0f + (h % 7) + fy * 3.0f) * cosf(fy * 4.0f + (h % 5));
            if (kind == IMG_THUMB) {   /* a "person at a desk": a dark band and a lighter blob */
                float dx = fx - 0.5f - ((int)(h % 30) - 15) / 100.0f, dy = fy - 0.62f;
                if (dx * dx * 3 + dy * dy * 1.6f < 0.06f) s = 1.25f;
                if (fy > 0.86f) s *= 0.5f;
            }
            if (kind == IMG_AVATAR) s = 0.9f + 0.3f * ((x / 8 + y / 8) % 2);
            int r = (int)(r0 * s), g = (int)(g0 * s), b = (int)(b0 * s);
            if (r > 255) r = 255; if (g > 255) g = 255; if (b > 255) b = 255;
            px[y * w + x] = 0xFF000000u | (uint32_t)b << 16 | (uint32_t)g << 8 | (uint32_t)r;
        }
    snprintf(pics[npics].url, sizeof pics[npics].url, "%s", url);
    pics[npics++].t = t;
    return t;
}
void img_flush(void) {}
void img_pause(int p) { (void)p; }
void img_forget_thumbs(void) {}

/* ---------- player ---------- */
static TspStatus st;
static vita2d_texture *frame;
int fake_player_state = TSP_PLAYING;
const TspStatus *tsp_status(void)
{
    st.state = fake_player_state;
    st.hls_h = 720; st.fps10 = 600; st.width = 1280; st.height = 720;
    st.hls_nv = 5;
    int hh[5] = { 160, 360, 480, 720, 1080 };
    for (int i = 0; i < 5; i++) st.hls_vh[i] = hh[i];
    st.net_kbs = 640; st.need_kbs = 420; st.audio_rate = 48000; st.audio_ch = 2; st.shown = 4000;
    return &st;
}
vita2d_texture *tsp_frame(int *w, int *h)
{
    if (!frame) {
        frame = img_get("https://video.example/frame", IMG_THUMB);
    }
    *w = 320; *h = 180;
    return fake_player_state == TSP_PLAYING ? frame : NULL;
}
void tsp_stop(void) {}
int tsp_start(const char *url) { (void)url; return 0; }
void tsp_set_options(int a, int b) { (void)a; (void)b; }
void tsp_set_hls_bw(long bw) { (void)bw; }
void tsp_set_hls_start(int ms) { (void)ms; }
int tsp_hls_started_ms(void) { return 0; }
void tsp_pause(int on) { (void)on; }

/* ---------- chat ---------- */
static const char *CU[] = { "nightowl", "KEKWfan", "sneaky_pete", "Mod_Ana", "vitaenjoyer", "lurker99", "GGwp", "frostbyte" };
static const unsigned CC[] = { 0xFF5555, 0x55FF99, 0x66AAFF, 0xFFCC33, 0xCC77FF, 0, 0x33DDDD, 0xFF88CC };
static const char *CT[] = { "LETS GOOO [emote:1:PogU] [emote:1:PogU]", "that was insane [emote:2:KEKW]", "watching this on my PS Vita lol [emote:3:EZ]",
                            "no way he hits that", "[emote:2:KEKW] [emote:2:KEKW] [emote:2:KEKW]", "hello from Brazil", "W stream [emote:4:Heart]",
                            "first time here, this is great", "[emote:5:OMEGALUL]", "the audio is so clean", "run it back [emote:1:PogU]", "gg" };
int chat_snapshot(ChatLine *out, int max)
{
    int n = max < 26 ? max : 26;
    for (int i = 0; i < n; i++) {
        snprintf(out[i].id, sizeof out[i].id, "msg-%d", i);
        snprintf(out[i].user, sizeof out[i].user, "%s", CU[i % 8]);
        snprintf(out[i].text, sizeof out[i].text, "%s", CT[(i * 5) % 12]);
        out[i].color = CC[i % 8];
    }
    return n;
}
void chat_status(char *out, int cap) { snprintf(out, cap, "%s", ""); }
void chat_poke(void) {}
int kick_emote_at(const char *s, char *id, int idcap, char *name, int namecap, int *len)
{
    if (strncmp(s, "[emote:", 7)) return 0;
    const char *a = s + 7, *c2 = strchr(a, ':'), *e = strchr(a, ']');
    if (!c2 || !e || c2 > e) return 0;
    snprintf(id, idcap, "%.*s", (int)(c2 - a), a);
    snprintf(name, namecap, "%.*s", (int)(e - c2 - 1), c2 + 1);
    *len = (int)(e - s + 1);
    return 1;
}
KickAuth auth = { 1, 1, 1, "VitaFan", "http://localhost:8787/login", "" };
volatile int auth_checked = 1;
char chat_send_text[600], chat_send_slug[KICK_SLUG_MAX], chat_send_reply[64];
long long chat_send_uid;
volatile int chat_send_done;
int chat_send_ok;
char chat_send_err[200];
vita2d_texture *img_load_app_png(const char *path)
{
    char p[256];
    snprintf(p, sizeof p, "/home/claude/kickvita/%s", path + 5);   /* app0:... */
    int w, h, c;
    unsigned char *px = stbi_load(p, &w, &h, &c, 4);
    if (!px) return NULL;
    vita2d_texture *t = vita2d_create_empty_texture((unsigned)w, (unsigned)h);
    memcpy(vita2d_texture_get_datap(t), px, (size_t)w * h * 4);
    stbi_image_free(px);
    return t;
}
void chat_start(long long id) { (void)id; }
void chat_stop(void) {}

/* ---------- app (what data.c / main.c provide on the Vita) ---------- */
const int QUALITY_H[NQUALITY] = { 720, 1080, 720, 480, 360, 160 };
const char *const QUALITY_NAME[NQUALITY] = { "Auto", "1080p", "720p60", "480p", "360p", "160p" };
Settings settings = { 0, "", Q_AUTO, 1, LAYOUT_TV, 0 };
pthread_mutex_t g_data = PTHREAD_MUTEX_INITIALIZER;
KickChannel favs[MAX_FAV];  int nfav;  ListState favs_st;
KickChannel top[MAX_LIST];  int ntop;  ListState top_st;
KickCategory cats[MAX_CATS]; int ncats; ListState cats_st; int cats_page, cats_more = 1;
KickChannel catstreams[MAX_LIST]; int ncatstreams; ListState catstreams_st; int catstreams_for;
KickChannel results[MAX_LIST]; int nresults; ListState results_st;
char search_q[128];
KickChannel chanpage; KickVideo vids[MAX_VIDS], clipsv[MAX_VIDS]; int nvids, nclips; ListState chanpage_st; char chanpage_for[KICK_SLUG_MAX];
char status_err[256];
int status_block;
KickChannel resolved; char resolved_playback[KICK_URL_MAX]; char resolved_slug[KICK_SLUG_MAX];
int resolve_rc; char resolve_err[256]; volatile int resolve_done;
char test_result[400]; volatile int test_done;
char note[256]; int note_err; unsigned note_until;
unsigned BTN_OK = 0x4000, BTN_BACK = 0x2000;
int HINT_OK = UI_BTN_CROSS, HINT_BACK = UI_BTN_CIRCLE;

int tv_mode(void) { return settings.layout != LAYOUT_HANDHELD; }
int fav_index(const char *slug) { for (int i = 0; i < nfav; i++) if (!strcmp(favs[i].slug, slug)) return i; return -1; }
void toggle_fav(const KickChannel *c, char *msg, int cap) { (void)c; snprintf(msg, cap, "ok"); }
void add_fav_slug(const char *s) { (void)s; }
void post_job(int t, const char *a) { (void)t; (void)a; }
int job_busy(int t) { (void)t; return 0; }
unsigned now_ms(void) { return fake_now; }
int wifi_up(void) { return 1; }
void fmt_viewers(int v, char *out, int cap)
{
    if (v >= 1000000) snprintf(out, cap, "%d.%dM", v / 1000000, (v / 100000) % 10);
    else if (v >= 10000) snprintf(out, cap, "%dK", v / 1000);
    else if (v >= 1000) snprintf(out, cap, "%d.%dK", v / 1000, (v / 100) % 10);
    else snprintf(out, cap, "%d", v);
}
void set_note(int err, const char *fmt, ...) { va_list ap; va_start(ap, fmt); vsnprintf(note, sizeof note, fmt, ap); va_end(ap); note_err = err; note_until = fake_now + 4000; }
void app_watch(const KickChannel *c) { (void)c; }
void app_watch_video(const KickVideo *v, const KickChannel *c) { (void)v; (void)c; }
void app_ime(int p) { (void)p; }
void app_settings(void) {}
const char *kick_last_route(void) { return "bridge"; }
