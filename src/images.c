/* KickVita - background picture loader.
 * Two threads download and decode (JPEG scaled while decoding, WebP scaled by libwebp, PNG); the main thread
 * makes the textures (the GPU memory must not be touched while a frame is drawn) and drops the least recently
 * drawn ones when the cache is full. */
#include "images.h"
#include "kick.h"
#include "httpio.h"          /* plog */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>
#include <unistd.h>
#include <jpeglib.h>
#include <png.h>
#include <webp/decode.h>
#include <webp/demux.h>
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_GIF
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_NO_THREAD_LOCALS      /* (the Vita's executable format has no thread-local storage) */
#include "stb_image.h"

#define SLOTS      104
#define MAX_TEX    84
#define WORKERS    2

enum { S_EMPTY, S_QUEUED, S_LOADING, S_DECODED, S_READY, S_FAILED };

typedef struct {
    char url[KICK_IMG_MAX];
    unsigned hash;
    int kind;
    volatile int state;
    unsigned last_used;        /* frame number */
    unsigned retry_at;         /* frame number (failed: try again later) */
    int fails;
    uint8_t *rgba;             /* S_DECODED: w*h*4 */
    int w, h;
    vita2d_texture *tex;       /* S_READY */
} Slot;

static Slot slots[SLOTS];
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;
static unsigned frame_no;
static volatile int paused;
static pthread_t threads[WORKERS];

static unsigned hash_str(const char *s)
{
    unsigned h = 2166136261u;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
    return h;
}

static int target_w(int kind) { return kind == IMG_THUMB ? 320 : kind == IMG_BANNER ? 192 : kind == IMG_EMOTE ? 56 : 96; }

/* ---------- decoders (worker threads) ---------- */
struct jerr { struct jpeg_error_mgr pub; jmp_buf jb; };
static void jpeg_fail(j_common_ptr c) { longjmp(((struct jerr *)c->err)->jb, 1); }

static uint8_t *decode_jpeg(const uint8_t *d, size_t n, int want, int *ow, int *oh)
{
    struct jpeg_decompress_struct ci;
    struct jerr je;
    uint8_t *volatile out = NULL;
    ci.err = jpeg_std_error(&je.pub);
    je.pub.error_exit = jpeg_fail;
    if (setjmp(je.jb)) { jpeg_destroy_decompress(&ci); free(out); return NULL; }
    jpeg_create_decompress(&ci);
    jpeg_mem_src(&ci, (unsigned char *)d, (unsigned long)n);
    jpeg_read_header(&ci, TRUE);
    ci.out_color_space = JCS_EXT_RGBA;
    ci.scale_num = 1;
    ci.scale_denom = 1;
    while (ci.scale_denom < 8 && (int)ci.image_width / (int)(ci.scale_denom * 2) >= want) ci.scale_denom *= 2;
    ci.dct_method = JDCT_IFAST;
    ci.do_fancy_upsampling = FALSE;
    jpeg_start_decompress(&ci);
    int w = (int)ci.output_width, h = (int)ci.output_height;
    if (w <= 0 || h <= 0 || w > 2048 || h > 2048) { jpeg_destroy_decompress(&ci); return NULL; }
    out = malloc((size_t)w * h * 4);
    if (!out) { jpeg_destroy_decompress(&ci); return NULL; }
    while (ci.output_scanline < ci.output_height) {
        JSAMPROW row = out + (size_t)ci.output_scanline * w * 4;
        jpeg_read_scanlines(&ci, &row, 1);
    }
    jpeg_finish_decompress(&ci);
    jpeg_destroy_decompress(&ci);
    *ow = w;
    *oh = h;
    return out;
}

static uint8_t *decode_webp(const uint8_t *d, size_t n, int want, int *ow, int *oh)
{
    WebPDecoderConfig cfg;
    if (!WebPInitDecoderConfig(&cfg)) return NULL;
    if (WebPGetFeatures(d, n, &cfg.input) != VP8_STATUS_OK) return NULL;
    WebPDemuxer *dmx = NULL;
    WebPIterator iter;
    int have_iter = 0;
    if (cfg.input.has_animation) {              /* animated (emotes): the first picture */
        WebPData wd = { d, n };
        dmx = WebPDemux(&wd);
        if (!dmx || !WebPDemuxGetFrame(dmx, 1, &iter)) { if (dmx) WebPDemuxDelete(dmx); return NULL; }
        have_iter = 1;
        d = iter.fragment.bytes;
        n = iter.fragment.size;
        if (WebPGetFeatures(d, n, &cfg.input) != VP8_STATUS_OK) { WebPDemuxReleaseIterator(&iter); WebPDemuxDelete(dmx); return NULL; }
    }
    int w = cfg.input.width, h = cfg.input.height;
    if (w <= 0 || h <= 0) { if (have_iter) { WebPDemuxReleaseIterator(&iter); WebPDemuxDelete(dmx); } return NULL; }
    if (w > want) {
        cfg.options.use_scaling = 1;
        cfg.options.scaled_width = want;
        cfg.options.scaled_height = (int)((long long)h * want / w);
        if (cfg.options.scaled_height < 1) cfg.options.scaled_height = 1;
        w = cfg.options.scaled_width;
        h = cfg.options.scaled_height;
    }
    cfg.options.bypass_filtering = 1;
    cfg.options.no_fancy_upsampling = 1;
    cfg.output.colorspace = MODE_RGBA;
    int dec = WebPDecode(d, n, &cfg);
    if (have_iter) { WebPDemuxReleaseIterator(&iter); WebPDemuxDelete(dmx); }
    if (dec != VP8_STATUS_OK) { WebPFreeDecBuffer(&cfg.output); return NULL; }
    uint8_t *out = malloc((size_t)w * h * 4);
    if (out) {
        for (int y = 0; y < h; y++)
            memcpy(out + (size_t)y * w * 4, cfg.output.u.RGBA.rgba + (size_t)y * cfg.output.u.RGBA.stride, (size_t)w * 4);
    }
    WebPFreeDecBuffer(&cfg.output);
    *ow = w;
    *oh = h;
    return out;
}

static uint8_t *decode_png(const uint8_t *d, size_t n, int *ow, int *oh)
{
    png_image im;
    memset(&im, 0, sizeof im);
    im.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&im, d, n)) return NULL;
    im.format = PNG_FORMAT_RGBA;
    if (im.width > 1024 || im.height > 1024) { png_image_free(&im); return NULL; }
    uint8_t *out = malloc(PNG_IMAGE_SIZE(im));
    if (!out || !png_image_finish_read(&im, NULL, out, 0, NULL)) { free(out); png_image_free(&im); return NULL; }
    *ow = (int)im.width;
    *oh = (int)im.height;
    return out;
}

/* box-shrink to at most `want` wide (big PNGs / JPEGs that could not be scaled enough while decoding) */
static uint8_t *shrink(uint8_t *src, int *w, int *h, int want)
{
    if (*w <= want * 3 / 2) return src;
    int f = (*w + want - 1) / want;
    int nw = *w / f, nh = *h / f;
    if (nw < 1 || nh < 1) return src;
    uint8_t *dst = malloc((size_t)nw * nh * 4);
    if (!dst) return src;
    for (int y = 0; y < nh; y++)
        for (int x = 0; x < nw; x++) {
            unsigned acc[4] = { 0 };
            for (int yy = 0; yy < f; yy++) {
                const uint8_t *s = src + ((size_t)(y * f + yy) * *w + (size_t)x * f) * 4;
                for (int xx = 0; xx < f; xx++, s += 4) { acc[0] += s[0]; acc[1] += s[1]; acc[2] += s[2]; acc[3] += s[3]; }
            }
            uint8_t *o = dst + ((size_t)y * nw + x) * 4;
            for (int k = 0; k < 4; k++) o[k] = (uint8_t)(acc[k] / (f * f));
        }
    free(src);
    *w = nw;
    *h = nh;
    return dst;
}

static void *worker(void *arg)
{
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_lock);
        int pick = -1;
        while (pick < 0) {
            if (!paused) {
                unsigned best = 0;
                for (int i = 0; i < SLOTS; i++)
                    if (slots[i].state == S_QUEUED && (pick < 0 || slots[i].last_used > best)) { pick = i; best = slots[i].last_used; }
            }
            if (pick < 0) pthread_cond_wait(&g_cv, &g_lock);
        }
        Slot *s = &slots[pick];
        s->state = S_LOADING;
        char url[KICK_IMG_MAX];
        snprintf(url, sizeof url, "%s", s->url);
        int kind = s->kind;
        pthread_mutex_unlock(&g_lock);

        char *body = NULL, err[160];
        size_t len = 0;
        uint8_t *rgba = NULL;
        int w = 0, h = 0;
        int r = kick_get_url(url, &body, &len, err, sizeof err);
        if (r == KICK_OK && len > 12) {
            const uint8_t *b = (const uint8_t *)body;
            if (b[0] == 0xFF && b[1] == 0xD8) rgba = decode_jpeg(b, len, target_w(kind), &w, &h);
            else if (!memcmp(b, "RIFF", 4) && !memcmp(b + 8, "WEBP", 4)) rgba = decode_webp(b, len, target_w(kind), &w, &h);
            else if (b[0] == 0x89 && b[1] == 'P') rgba = decode_png(b, len, &w, &h);
            else if (!memcmp(b, "GIF8", 4)) {
                int comp = 0;
                stbi_uc *px = stbi_load_from_memory(b, (int)len, &w, &h, &comp, 4);
                if (px && w > 0 && h > 0 && w <= 1024 && h <= 1024) {
                    rgba = malloc((size_t)w * h * 4);
                    if (rgba) memcpy(rgba, px, (size_t)w * h * 4);
                }
                if (px) stbi_image_free(px);
            }
            if (rgba) rgba = shrink(rgba, &w, &h, target_w(kind));
        }
        free(body);

        pthread_mutex_lock(&g_lock);
        if (s->state == S_LOADING && !strcmp(s->url, url)) {
            if (rgba) { s->rgba = rgba; s->w = w; s->h = h; s->state = S_DECODED; s->fails = 0; rgba = NULL; }
            else { s->state = S_FAILED; s->fails++; s->retry_at = frame_no + 60 * 20 * s->fails; }
        }
        pthread_mutex_unlock(&g_lock);
        free(rgba);
    }
    return NULL;
}

void img_init(void)
{
    memset(slots, 0, sizeof slots);
    for (int i = 0; i < WORKERS; i++) {
        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setstacksize(&at, 192 * 1024);
        pthread_create(&threads[i], &at, worker, NULL);
        pthread_attr_destroy(&at);
    }
}

void img_pause(int p)
{
    pthread_mutex_lock(&g_lock);
    paused = p;
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_lock);
}

vita2d_texture *img_get(const char *url, int kind)
{
    if (!url || !url[0]) return NULL;
    unsigned h = hash_str(url);
    pthread_mutex_lock(&g_lock);
    int free_i = -1, lru = -1;
    for (int i = 0; i < SLOTS; i++) {
        Slot *s = &slots[i];
        if (s->state != S_EMPTY && s->hash == h && s->kind == kind && !strcmp(s->url, url)) {
            s->last_used = frame_no;
            vita2d_texture *t = NULL;
            if (s->state == S_READY) t = s->tex;
            else if (s->state == S_FAILED && frame_no >= s->retry_at && s->fails < 4) { s->state = S_QUEUED; pthread_cond_signal(&g_cv); }
            pthread_mutex_unlock(&g_lock);
            return t;
        }
        if (s->state == S_EMPTY && free_i < 0) free_i = i;
        /* reusable: queued-but-not-drawn-lately or failed ones (not one being loaded, not a texture in use) */
        if ((s->state == S_QUEUED || s->state == S_FAILED) && s->last_used + 2 < frame_no && (lru < 0 || s->last_used < slots[lru].last_used)) lru = i;
    }
    int i = free_i >= 0 ? free_i : lru;
    if (i >= 0) {
        Slot *s = &slots[i];
        memset(s, 0, sizeof *s);
        snprintf(s->url, sizeof s->url, "%s", url);
        s->hash = h;
        s->kind = kind;
        s->last_used = frame_no;
        s->state = S_QUEUED;
        pthread_cond_signal(&g_cv);
    }
    pthread_mutex_unlock(&g_lock);
    return NULL;
}

static void drop(Slot *s)
{
    if (s->tex) vita2d_free_texture(s->tex);
    free(s->rgba);
    memset(s, 0, sizeof *s);
}

void img_pump(void)
{
    frame_no++;
    pthread_mutex_lock(&g_lock);
    int ready = 0, made = 0;
    for (int i = 0; i < SLOTS; i++) if (slots[i].state == S_READY) ready++;
    for (int i = 0; i < SLOTS && made < 3; i++) {     /* a few per frame: no hitch */
        Slot *s = &slots[i];
        if (s->state != S_DECODED) continue;
        while (ready >= MAX_TEX) {                      /* make room: the least recently drawn texture */
            int lru = -1;
            for (int k = 0; k < SLOTS; k++)
                if (slots[k].state == S_READY && slots[k].last_used + 1 < frame_no && (lru < 0 || slots[k].last_used < slots[lru].last_used)) lru = k;
            if (lru < 0) break;
            drop(&slots[lru]);
            ready--;
        }
        if (ready >= MAX_TEX) break;
        vita2d_texture *t = vita2d_create_empty_texture((unsigned)s->w, (unsigned)s->h);
        if (!t) { free(s->rgba); s->rgba = NULL; s->state = S_FAILED; s->fails++; s->retry_at = frame_no + 600; continue; }
        unsigned stride = vita2d_texture_get_stride(t);
        uint8_t *dst = vita2d_texture_get_datap(t);
        for (int y = 0; y < s->h; y++) memcpy(dst + (size_t)y * stride, s->rgba + (size_t)y * s->w * 4, (size_t)s->w * 4);
        vita2d_texture_set_filters(t, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
        free(s->rgba);
        s->rgba = NULL;
        s->tex = t;
        s->state = S_READY;
        ready++;
        made++;
    }
    pthread_mutex_unlock(&g_lock);
}

void img_flush(void)
{
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < SLOTS; i++) {
        Slot *s = &slots[i];
        if (s->state == S_LOADING) continue;            /* the worker finishes it; its result is kept as decoded */
        drop(s);
    }
    pthread_mutex_unlock(&g_lock);
}

void img_forget_thumbs(void)
{
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < SLOTS; i++) {
        Slot *s = &slots[i];
        if (s->kind != IMG_THUMB || s->state == S_LOADING) continue;
        /* a texture may be in the frame being drawn: only those not drawn in the last frames */
        if (s->state == S_READY && s->last_used + 1 >= frame_no) continue;
        drop(s);
    }
    pthread_mutex_unlock(&g_lock);
}

vita2d_texture *img_load_app_png(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = n > 0 && n < 4 * 1024 * 1024 ? malloc((size_t)n) : NULL;
    if (!d || fread(d, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(d); return NULL; }
    fclose(f);
    int w = 0, h = 0;
    uint8_t *rgba = decode_png(d, (size_t)n, &w, &h);
    free(d);
    if (!rgba) return NULL;
    vita2d_texture *t = vita2d_create_empty_texture((unsigned)w, (unsigned)h);
    if (t) {
        unsigned stride = vita2d_texture_get_stride(t);
        uint8_t *dst = vita2d_texture_get_datap(t);
        for (int y = 0; y < h; y++) memcpy(dst + (size_t)y * stride, rgba + (size_t)y * w * 4, (size_t)w * 4);
        vita2d_texture_set_filters(t, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
    }
    free(rgba);
    return t;
}
