/* KickVita - Kick.com API access.
 *
 * Kick's web API sits behind Cloudflare, which often refuses clients whose TLS does not look like a browser's.
 * The console tries Kick directly first; when it is refused (or the user chose it) the same request goes to the
 * KickVita bridge on the local network (bridge/kick_bridge.py), which repeats it with a browser-identical TLS
 * fingerprint and hands the answer back over plain HTTP. Only these small requests (JSON, preview pictures) go
 * through the bridge: the video comes straight from Kick's video servers (Amazon IVS) to the console. */
#include "kick.h"
#include "curlio.h"
#include "httpio.h"          /* plog */
#include "cJSON.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <pthread.h>

#define BODY_MAX (3 * 1024 * 1024)
#define CHROME_UA "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/142.0.0.0 Safari/537.36"

static int g_mode = KICK_NET_AUTO;
static char g_bridge[128];
static volatile int g_sticky_bridge;      /* Auto: Kick refused us once this session, go to the bridge first */
static const char *volatile g_route = "";
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

void kick_set_net(int mode, const char *bridge_addr)
{
    pthread_mutex_lock(&g_lock);
    g_mode = mode >= 0 && mode < KICK_NET_MODES ? mode : KICK_NET_AUTO;
    snprintf(g_bridge, sizeof g_bridge, "%s", bridge_addr ? bridge_addr : "");
    char *p = g_bridge;                    /* accept "http://host:port/" too */
    while (*p == ' ') memmove(p, p + 1, strlen(p));
    if (!strncmp(p, "http://", 7)) memmove(p, p + 7, strlen(p + 7) + 1);
    size_t n = strlen(p);
    while (n && (p[n - 1] == '/' || p[n - 1] == ' ')) p[--n] = 0;
    if (n && !strchr(p, ':')) snprintf(p + n, sizeof g_bridge - n, ":8787");
    g_sticky_bridge = 0;
    pthread_mutex_unlock(&g_lock);
}

const char *kick_net_name(int mode)
{
    switch (mode) {
    case KICK_NET_DIRECT: return "Direct only";
    case KICK_NET_BRIDGE: return "Bridge only";
    default:              return "Auto (direct, then bridge)";
    }
}

const char *kick_last_route(void) { return g_route; }

/* ---------- HTTP body collection ---------- */
typedef struct { char *buf; size_t len, cap; int over; } Body;

static int body_cb(void *ctx, const uint8_t *d, size_t n)
{
    Body *b = ctx;
    if (b->len + n + 1 > BODY_MAX) { b->over = 1; return 1; }
    if (b->len + n + 1 > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 16384;
        while (nc < b->len + n + 1) nc *= 2;
        char *nb = realloc(b->buf, nc);
        if (!nb) { b->over = 1; return 1; }
        b->buf = nb; b->cap = nc;
    }
    memcpy(b->buf + b->len, d, n);
    b->len += n;
    b->buf[b->len] = 0;
    return 0;
}

static int no_stop(void *ctx) { (void)ctx; return 0; }

static int looks_html(const char *s, size_t n)
{
    size_t i = 0;
    while (i < n && isspace((unsigned char)s[i])) i++;
    return i < n && s[i] == '<';
}

static int is_image(const char *url)
{
    return strstr(url, "files.kick.com") || strstr(url, "images.kick.com") || strstr(url, "/thumbnail");
}

static int fetch(const char *url, int is_bridge, int image, char **out, size_t *len, int *status, char *err, size_t errsz)
{
    Body b = { 0 };
    CioRequest rq;
    memset(&rq, 0, sizeof rq);
    rq.url = url;
    rq.connect_timeout_s = 10;
    rq.idle_timeout_s = 15;
    rq.data = body_cb;
    rq.stop = no_stop;
    rq.ctx = &b;
    rq.accept = image ? "image/jpeg,image/webp,image/png,image/*;q=0.8" : "application/json, text/plain, */*";
    if (!is_bridge) {
        rq.ua = CHROME_UA;
        rq.referer = "https://kick.com/";
        rq.extra_headers = strstr(url, "://kick.com")
            ? "Accept-Language: en-US,en;q=0.9\r\n"
              "sec-ch-ua: \"Chromium\";v=\"142\", \"Not:A-Brand\";v=\"24\"\r\nsec-ch-ua-mobile: ?0\r\nsec-ch-ua-platform: \"Windows\"\r\n"
              "Sec-Fetch-Dest: empty\r\nSec-Fetch-Mode: cors\r\nSec-Fetch-Site: same-origin\r\n"
            : "Accept-Language: en-US,en;q=0.9\r\nOrigin: https://kick.com\r\n"
              "sec-ch-ua: \"Chromium\";v=\"142\", \"Not:A-Brand\";v=\"24\"\r\nsec-ch-ua-mobile: ?0\r\nsec-ch-ua-platform: \"Windows\"\r\n"
              "Sec-Fetch-Dest: empty\r\nSec-Fetch-Mode: cors\r\nSec-Fetch-Site: same-site\r\n";
    } else {
        rq.ua = "KickVita/1.2";
        rq.extra_headers = "X-KickVita: 1\r\n";
    }
    *status = 0;
    err[0] = 0;
    int r = cio_get(&rq, status, err, errsz);
    if (b.over) { free(b.buf); snprintf(err, errsz, "Answer too large"); return KICK_ERR_PARSE; }
    if (r < 0 && *status == 0) {
        free(b.buf);
        if (!err[0]) snprintf(err, errsz, "No answer (%d)", r);
        return KICK_ERR_NET;
    }
    if (!b.buf) { b.buf = calloc(1, 1); b.len = 0; }
    *out = b.buf;
    *len = b.len;
    return KICK_OK;
}

static int classify(int status, const char *body, size_t len, int image, char *err, size_t errsz)
{
    int html = !image && looks_html(body, len);
    if (status == 200 && !html) return KICK_OK;
    if (status == 404) { snprintf(err, errsz, "Not found"); return KICK_ERR_NOTFOUND; }
    if (status == 403 || status == 429 || status == 503 || (status == 200 && html)) {
        snprintf(err, errsz, "Kick refused the request (HTTP %d, browser check)", status);
        return KICK_ERR_BLOCK;
    }
    if (status == 502 || status == 504) { snprintf(err, errsz, "Bridge could not reach Kick (HTTP %d)", status); return KICK_ERR_NET; }
    snprintf(err, errsz, "HTTP %d", status);
    return KICK_ERR_NET;
}

static const char *short_path(const char *url)
{
    const char *p = strstr(url, "://");
    p = p ? strchr(p + 3, '/') : NULL;
    return p ? p : url;
}

static int get_via(int bridge, const char *abs_url, char **out, size_t *len, char *err, size_t errsz)
{
    int image = is_image(abs_url) != 0;
    char *url = malloc(KICK_URL_MAX * 3 + 256);
    if (!url) { snprintf(err, errsz, "Out of memory"); return KICK_ERR_NET; }
    if (bridge) {
        pthread_mutex_lock(&g_lock);
        int have = g_bridge[0] != 0;
        char br[128];
        snprintf(br, sizeof br, "%s", g_bridge);
        pthread_mutex_unlock(&g_lock);
        if (!have) { free(url); snprintf(err, errsz, "No bridge address set (Settings)"); return KICK_ERR_NOBRIDGE; }
        int k = snprintf(url, KICK_URL_MAX * 3 + 256, "http://%s/fetch?u=", br);
        kick_urlencode(abs_url, url + k, KICK_URL_MAX * 3 + 256 - k);
    } else {
        snprintf(url, KICK_URL_MAX * 3 + 256, "%s", abs_url);
    }
    int status = 0;
    char *body = NULL;
    size_t blen = 0;
    int r = fetch(url, bridge, image, &body, &blen, &status, err, errsz);
    free(url);
    const char *sp = short_path(abs_url);
    if (r != KICK_OK) {
        plog("kick: %s %.80s -> %s", bridge ? "bridge" : "direct", sp, err);
        if (bridge && r == KICK_ERR_NET) {
            char e2[160];
            snprintf(e2, sizeof e2, "Bridge not answering: %s", err);
            snprintf(err, errsz, "%s", e2);
        }
        return r;
    }
    r = classify(status, body, blen, image, err, errsz);
    if (!image || r != KICK_OK)
        plog("kick: %s %.80s -> HTTP %d, %u bytes%s", bridge ? "bridge" : "direct", sp, status, (unsigned)blen,
             r == KICK_ERR_BLOCK ? " (blocked)" : "");
    if (r != KICK_OK && r != KICK_ERR_NOTFOUND) { free(body); return r; }
    *out = body;
    *len = blen;
    if (!image) g_route = bridge ? "bridge" : "direct";
    return r;
}

int kick_get_url(const char *url, char **out, size_t *len, char *err, size_t errsz)
{
    *out = NULL;
    *len = 0;
    pthread_mutex_lock(&g_lock);
    int mode = g_mode;
    int have_bridge = g_bridge[0] != 0;
    pthread_mutex_unlock(&g_lock);

    if (mode == KICK_NET_DIRECT) return get_via(0, url, out, len, err, errsz);
    if (mode == KICK_NET_BRIDGE) return get_via(1, url, out, len, err, errsz);

    /* Auto */
    if (g_sticky_bridge && have_bridge) {
        int r = get_via(1, url, out, len, err, errsz);
        if (r != KICK_ERR_NET) return r;
        /* bridge gone: try Kick directly again */
    }
    int r = get_via(0, url, out, len, err, errsz);
    if ((r == KICK_ERR_BLOCK || r == KICK_ERR_NET) && have_bridge) {
        char e1[160];
        snprintf(e1, sizeof e1, "%s", err);
        int r2 = get_via(1, url, out, len, err, errsz);
        if (r2 == KICK_OK || r2 == KICK_ERR_NOTFOUND) {
            if (r == KICK_ERR_BLOCK) g_sticky_bridge = 1;
            return r2;
        }
        if (r == KICK_ERR_BLOCK) {
            char e2[160];
            snprintf(e2, sizeof e2, "%s", err);
            snprintf(err, errsz, "%s; %s", e1, e2);
        }
        return r == KICK_ERR_BLOCK ? KICK_ERR_BLOCK : r2;
    }
    if (r == KICK_ERR_BLOCK && !have_bridge)
        snprintf(err, errsz, "Kick blocked the direct connection. Run the KickVita bridge on a PC and set its address in Settings.");
    return r;
}

int kick_get(const char *path, char **out, size_t *len, char *err, size_t errsz)
{
    char url[1024];
    snprintf(url, sizeof url, "https://kick.com%s", path);
    return kick_get_url(url, out, len, err, errsz);
}

int kick_bridge_ping(char *err, size_t errsz)
{
    char url[256];
    pthread_mutex_lock(&g_lock);
    int have = g_bridge[0] != 0;
    snprintf(url, sizeof url, "http://%s/ping", g_bridge);
    pthread_mutex_unlock(&g_lock);
    if (!have) { snprintf(err, errsz, "No bridge address set"); return KICK_ERR_NOBRIDGE; }
    char *body = NULL;
    size_t len = 0;
    int status = 0;
    int r = fetch(url, 1, 0, &body, &len, &status, err, errsz);
    if (r != KICK_OK) return r;
    int ok = status == 200 && body && strstr(body, "kickvita-bridge");
    if (ok && !strstr(body, "fetch")) {
        snprintf(err, errsz, "The bridge is an old version: please update kick_bridge.py");
        ok = 0;
    } else if (!ok) snprintf(err, errsz, "Something answered, but not the KickVita bridge (HTTP %d)", status);
    free(body);
    return ok ? KICK_OK : KICK_ERR_NET;
}

/* ---------- JSON helpers ---------- */
static cJSON *jget(const cJSON *o, const char *k)
{
    return o && cJSON_IsObject(o) ? cJSON_GetObjectItemCaseSensitive(o, k) : NULL;
}

static cJSON *jpath(const cJSON *o, const char *a, const char *b) { return jget(jget(o, a), b); }

static void jstr(const cJSON *v, char *out, size_t cap)
{
    if (cap && v && cJSON_IsString(v) && v->valuestring) snprintf(out, cap, "%s", v->valuestring);
}

static long long jnum(const cJSON *v, long long def)
{
    if (v && cJSON_IsNumber(v)) return (long long)v->valuedouble;
    if (v && cJSON_IsString(v) && v->valuestring && isdigit((unsigned char)v->valuestring[0])) return atoll(v->valuestring);
    return def;
}

static int jbool(const cJSON *v, int def)
{
    if (!v) return def;
    if (cJSON_IsBool(v)) return cJSON_IsTrue(v);
    if (cJSON_IsNumber(v)) return v->valuedouble != 0;
    return def;
}

static void category_of(const cJSON *ls, char *out, size_t cap, int *id)
{
    const cJSON *cats = jget(ls, "categories");
    const cJSON *c = NULL;
    if (cats && cJSON_IsArray(cats) && cJSON_GetArraySize(cats) > 0) c = cJSON_GetArrayItem(cats, 0);
    if (!c || !jget(c, "name")) c = jget(ls, "category");
    jstr(jget(c, "name"), out, cap);
    if (id) *id = (int)jnum(jget(c, "id"), 0);
}

static void clean_title(char *s)
{
    for (char *p = s; *p; p++) if (*p == '\n' || *p == '\r' || *p == '\t') *p = ' ';
    size_t n = strlen(s);
    while (n && s[n - 1] == ' ') s[--n] = 0;
    char *p = s;
    while (*p == ' ') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    /* collapse runs of spaces */
    char *w = s;
    for (char *r = s; *r; r++) if (!(*r == ' ' && w > s && w[-1] == ' ')) *w++ = *r;
    *w = 0;
}

static void lower(char *s) { for (; *s; s++) *s = (char)tolower((unsigned char)*s); }

void kick_normalize_slug(const char *in, char *out, size_t cap)
{
    const char *p = in;
    while (*p == ' ') p++;
    const char *k = strstr(p, "kick.com/");
    if (k) p = k + 9;
    if (*p == '@') p++;
    size_t n = 0;
    for (; *p && n + 1 < cap; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '/' || c == '?' || c == '#' || c == ' ' || c == '\r' || c == '\n') break;
        out[n++] = (char)tolower(c);
    }
    out[n] = 0;
}

void kick_urlencode(const char *in, char *out, size_t cap)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && n + 4 < cap; p++) {
        if (isalnum(*p) || *p == '-' || *p == '_' || *p == '.' || *p == '~') out[n++] = (char)*p;
        else { out[n++] = '%'; out[n++] = hex[*p >> 4]; out[n++] = hex[*p & 15]; }
    }
    out[n] = 0;
}

void kick_thumb_url(long long channel_id, char *out, size_t cap)
{
    if (channel_id > 0) snprintf(out, cap, "https://web.kick.com/api/v1/channels/%lld/thumbnail.jpeg?height=720", channel_id);
    else if (cap) out[0] = 0;
}

static void avatar_of(const cJSON *o, char *out, size_t cap)
{
    jstr(jget(o, "profile_pic"), out, cap);
    if (!out[0]) jstr(jget(o, "profilepic"), out, cap);
    if (!out[0]) jstr(jget(o, "profile_picture"), out, cap);
}

/* ---------- channel ---------- */
static void fill_channel(const cJSON *root, KickChannel *ch, char *playback, size_t pcap)
{
    jstr(jget(root, "slug"), ch->slug, sizeof ch->slug);
    lower(ch->slug);
    ch->user_id = jnum(jget(root, "user_id"), jnum(jpath(root, "user", "id"), 0));
    jstr(jpath(root, "user", "username"), ch->name, sizeof ch->name);
    if (!ch->name[0]) snprintf(ch->name, sizeof ch->name, "%s", ch->slug);
    avatar_of(jget(root, "user"), ch->avatar, sizeof ch->avatar);
    ch->channel_id = jnum(jget(root, "id"), 0);
    ch->chatroom_id = jnum(jpath(root, "chatroom", "id"), 0);
    const cJSON *ls = jget(root, "livestream");
    ch->live = 0;
    ch->viewers = 0;
    ch->title[0] = ch->category[0] = 0;
    if (ls && cJSON_IsObject(ls)) {
        ch->live = jbool(jget(ls, "is_live"), 1);
        jstr(jget(ls, "session_title"), ch->title, sizeof ch->title);
        ch->viewers = (int)jnum(jget(ls, "viewer_count"), jnum(jget(ls, "viewers"), 0));
        ch->mature = jbool(jget(ls, "is_mature"), 0);
        jstr(jget(ls, "language"), ch->language, sizeof ch->language);
        category_of(ls, ch->category, sizeof ch->category, &ch->category_id);
    }
    if (ch->live == 1) kick_thumb_url(ch->channel_id, ch->thumb, sizeof ch->thumb);
    else ch->thumb[0] = 0;
    if (playback && pcap) { playback[0] = 0; jstr(jget(root, "playback_url"), playback, pcap); }
    clean_title(ch->title);
}

int kick_channel(const char *slug_in, KickChannel *ch, char *playback, size_t pcap, char *err, size_t errsz)
{
    char slug[KICK_SLUG_MAX], path[160];
    kick_normalize_slug(slug_in, slug, sizeof slug);
    if (!slug[0]) { snprintf(err, errsz, "No channel name"); return KICK_ERR_NOTFOUND; }
    snprintf(path, sizeof path, "/api/v2/channels/%s", slug);
    char *body;
    size_t len;
    int r = kick_get(path, &body, &len, err, errsz);
    if (r == KICK_ERR_NOTFOUND) { free(body); snprintf(err, errsz, "Channel \"%s\" not found", slug); return r; }
    if (r != KICK_OK) return r;
    cJSON *root = cJSON_ParseWithLength(body, len);
    free(body);
    if (!root || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        snprintf(err, errsz, "Kick sent something unexpected");
        return KICK_ERR_PARSE;
    }
    KickChannel c;
    memset(&c, 0, sizeof c);
    fill_channel(root, &c, playback, pcap);
    cJSON_Delete(root);
    if (!c.slug[0]) snprintf(c.slug, sizeof c.slug, "%s", slug);
    if (!c.name[0]) snprintf(c.name, sizeof c.name, "%s", slug);
    /* the playback link can be missing on the channel object; the livestream endpoint has it (Streamlink's way) */
    if (playback && c.live == 1 && !playback[0]) {
        snprintf(path, sizeof path, "/api/v2/channels/%s/livestream", slug);
        if (kick_get(path, &body, &len, err, errsz) == KICK_OK) {
            cJSON *lr = cJSON_ParseWithLength(body, len);
            jstr(jpath(lr, "data", "playback_url"), playback, pcap);
            cJSON_Delete(lr);
            free(body);
        }
    }
    if (playback && playback[0]) plog("kick: %s playback link, %u characters", slug, (unsigned)strlen(playback));
    *ch = c;
    return KICK_OK;
}

/* one live-stream entry from a listing: web.kick.com/api/v1/livestreams (channel{slug,username,profile_pic},
 * title, category{}) or the older kick.com/stream/... lists (channel{slug,user{username}}, session_title, categories[]) */
static int fill_listing(const cJSON *it, KickChannel *c)
{
    memset(c, 0, sizeof *c);
    const cJSON *chn = jget(it, "channel");
    jstr(jget(chn, "slug"), c->slug, sizeof c->slug);
    if (!c->slug[0]) jstr(jget(it, "channel_slug"), c->slug, sizeof c->slug);
    lower(c->slug);
    jstr(jget(chn, "username"), c->name, sizeof c->name);
    if (!c->name[0]) jstr(jpath(chn, "user", "username"), c->name, sizeof c->name);
    if (!c->name[0]) snprintf(c->name, sizeof c->name, "%s", c->slug);
    avatar_of(chn, c->avatar, sizeof c->avatar);
    if (!c->avatar[0]) avatar_of(jget(chn, "user"), c->avatar, sizeof c->avatar);
    jstr(jget(it, "title"), c->title, sizeof c->title);
    if (!c->title[0]) jstr(jget(it, "session_title"), c->title, sizeof c->title);
    c->viewers = (int)jnum(jget(it, "viewer_count"), jnum(jget(it, "viewers"), 0));
    category_of(it, c->category, sizeof c->category, &c->category_id);
    jstr(jget(it, "language"), c->language, sizeof c->language);
    c->mature = jbool(jget(it, "is_mature"), 0);
    c->channel_id = jnum(jget(chn, "id"), jnum(jget(it, "channel_id"), 0));
    c->live = 1;
    jstr(jpath(it, "thumbnail", "src"), c->thumb, sizeof c->thumb);
    if (!c->thumb[0] || strstr(c->thumb, ".webp")) kick_thumb_url(c->channel_id, c->thumb, sizeof c->thumb);
    clean_title(c->title);
    return c->slug[0] != 0;
}

static const cJSON *list_array(const cJSON *root)
{
    if (cJSON_IsArray(root)) return root;
    const cJSON *d = jget(root, "data");
    if (cJSON_IsArray(d)) return d;
    const cJSON *dd = jget(d, "livestreams");
    if (cJSON_IsArray(dd)) return dd;
    dd = jget(root, "livestreams");
    if (cJSON_IsArray(dd)) return dd;
    return NULL;
}

static void sort_by_viewers(KickChannel *a, int n)
{
    for (int i = 1; i < n; i++) {
        KickChannel t = a[i];
        int j = i - 1;
        while (j >= 0 && a[j].viewers < t.viewers) { a[j + 1] = a[j]; j--; }
        a[j + 1] = t;
    }
}

static int parse_list(const char *url, KickChannel *out, int max, char *err, size_t errsz, int *rc)
{
    char *body;
    size_t len;
    int r = kick_get_url(url, &body, &len, err, errsz);
    *rc = r;
    if (r != KICK_OK) { if (r == KICK_ERR_NOTFOUND) free(body); return -1; }
    cJSON *root = cJSON_ParseWithLength(body, len);
    free(body);
    const cJSON *arr = list_array(root);
    int n = 0;
    if (arr) {
        const cJSON *it;
        cJSON_ArrayForEach(it, arr) {
            if (n >= max) break;
            if (fill_listing(it, &out[n])) n++;
        }
    }
    cJSON_Delete(root);
    if (!arr) { snprintf(err, errsz, "Kick sent an unexpected list"); *rc = KICK_ERR_PARSE; return -1; }
    sort_by_viewers(out, n);
    return n;
}

int kick_livestreams(int category_id, KickChannel *out, int max, char *err, size_t errsz)
{
    char url[256];
    int rc = 0;
    if (category_id > 0) snprintf(url, sizeof url, "https://web.kick.com/api/v1/livestreams?limit=%d&sort=viewer_count_desc&category_id=%d", max > 30 ? 30 : max, category_id);
    else snprintf(url, sizeof url, "https://web.kick.com/api/v1/livestreams?limit=%d&sort=viewer_count_desc", max > 30 ? 30 : max);
    int n = parse_list(url, out, max, err, errsz, &rc);
    if (n >= 0) return n;
    if (rc == KICK_ERR_BLOCK || rc == KICK_ERR_NOBRIDGE) return rc;
    if (category_id > 0) return rc;
    /* older endpoint */
    n = parse_list("https://kick.com/stream/featured-livestreams/en?page=1", out, max, err, errsz, &rc);
    return n >= 0 ? n : rc;
}

/* "url 1200w, url 900w" -> the smallest picture at least `want` pixels wide */
static void pick_srcset(const char *set, int want, char *out, size_t cap)
{
    int best_w = 0, best_ok = 0;
    const char *p = set;
    while (p && *p) {
        while (*p == ' ' || *p == ',') p++;
        const char *ue = p;
        while (*ue && *ue != ' ' && *ue != ',') ue++;
        if (ue == p) break;
        int w = 0;
        const char *q = ue;
        while (*q == ' ') q++;
        if (isdigit((unsigned char)*q)) w = atoi(q);
        int ok = w >= want;
        if (!best_w || (ok && (!best_ok || w < best_w)) || (!ok && !best_ok && w > best_w)) {
            size_t n = (size_t)(ue - p);
            if (n < cap) { memcpy(out, p, n); out[n] = 0; best_w = w ? w : 1; best_ok = ok; }
        }
        p = strchr(ue, ',');
    }
}

int kick_categories(KickCategory *out, int max, int page, char *err, size_t errsz)
{
    char path[128];
    snprintf(path, sizeof path, "/api/v1/subcategories?limit=%d&page=%d", max > 32 ? 32 : max, page < 1 ? 1 : page);
    char *body;
    size_t len;
    int r = kick_get(path, &body, &len, err, errsz);
    if (r != KICK_OK) { if (r == KICK_ERR_NOTFOUND) free(body); return r; }
    cJSON *root = cJSON_ParseWithLength(body, len);
    free(body);
    const cJSON *arr = jget(root, "data");
    if (!cJSON_IsArray(arr)) arr = cJSON_IsArray(root) ? root : NULL;
    if (!arr) { cJSON_Delete(root); snprintf(err, errsz, "Kick sent an unexpected category list"); return KICK_ERR_PARSE; }
    int n = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, arr) {
        if (n >= max) break;
        KickCategory *c = &out[n];
        memset(c, 0, sizeof *c);
        c->id = (int)jnum(jget(it, "id"), 0);
        jstr(jget(it, "name"), c->name, sizeof c->name);
        jstr(jget(it, "slug"), c->slug, sizeof c->slug);
        c->viewers = (int)jnum(jget(it, "viewers"), 0);
        const cJSON *b = jget(it, "banner");
        const cJSON *resp = jget(b, "responsive");
        if (cJSON_IsString(resp) && resp->valuestring) pick_srcset(resp->valuestring, 200, c->banner, sizeof c->banner);
        if (!c->banner[0]) jstr(jget(b, "url"), c->banner, sizeof c->banner);
        if (!c->banner[0] && cJSON_IsString(b)) jstr(b, c->banner, sizeof c->banner);
        if (c->id && c->name[0]) n++;
    }
    cJSON_Delete(root);
    return n;
}

int kick_search(const char *query, KickChannel *out, int max, char *err, size_t errsz)
{
    char q[192], path[300];
    kick_urlencode(query, q, sizeof q);
    snprintf(path, sizeof path, "/api/search?searched_word=%s", q);
    char *body;
    size_t len;
    int n = 0;
    int r = kick_get(path, &body, &len, err, errsz);
    if (r == KICK_OK) {
        cJSON *root = cJSON_ParseWithLength(body, len);
        free(body);
        const cJSON *arr = jget(root, "channels");
        if (!cJSON_IsArray(arr)) arr = jpath(root, "data", "channels");
        if (cJSON_IsArray(arr)) {
            const cJSON *it;
            cJSON_ArrayForEach(it, arr) {
                if (n >= max) break;
                KickChannel *c = &out[n];
                memset(c, 0, sizeof *c);
                jstr(jget(it, "slug"), c->slug, sizeof c->slug);
                if (!c->slug[0]) continue;
                lower(c->slug);
                jstr(jget(it, "username"), c->name, sizeof c->name);
                if (!c->name[0]) jstr(jpath(it, "user", "username"), c->name, sizeof c->name);
                if (!c->name[0]) snprintf(c->name, sizeof c->name, "%s", c->slug);
                avatar_of(jget(it, "user"), c->avatar, sizeof c->avatar);
                if (!c->avatar[0]) avatar_of(it, c->avatar, sizeof c->avatar);
                c->live = jbool(jget(it, "is_live"), jbool(jget(it, "isLive"), -1));
                const cJSON *ls = jget(it, "livestream");
                if (ls && cJSON_IsObject(ls)) {
                    if (c->live < 0) c->live = jbool(jget(ls, "is_live"), 1);
                    jstr(jget(ls, "session_title"), c->title, sizeof c->title);
                    c->viewers = (int)jnum(jget(ls, "viewer_count"), 0);
                    category_of(ls, c->category, sizeof c->category, &c->category_id);
                }
                c->channel_id = jnum(jget(it, "id"), 0);
                if (c->live == 1) kick_thumb_url(c->channel_id, c->thumb, sizeof c->thumb);
                clean_title(c->title);
                n++;
            }
        }
        cJSON_Delete(root);
    } else if (r == KICK_ERR_NOTFOUND) {
        free(body);
    } else if (r == KICK_ERR_BLOCK || r == KICK_ERR_NOBRIDGE) {
        return r;
    }
    /* the search endpoint moves around; an exact channel name always works */
    if (n == 0) {
        KickChannel c;
        char e2[160];
        if (kick_channel(query, &c, NULL, 0, e2, sizeof e2) == KICK_OK) { out[0] = c; return 1; }
        if (r != KICK_OK && r != KICK_ERR_NOTFOUND) return r;
    }
    return n;
}

/* ---------- chat ---------- */
static unsigned parse_color(const char *s)
{
    if (!s || s[0] != '#' || strlen(s) < 7) return 0;
    return (unsigned)strtoul(s + 1, NULL, 16) & 0xFFFFFF;
}

int kick_emote_at(const char *s, char *id, int idcap, char *name, int namecap, int *len)
{
    if (strncmp(s, "[emote:", 7)) return 0;
    const char *a = s + 7, *c2 = strchr(a, ':'), *e = strchr(a, ']');
    if (!c2 || !e || c2 > e || c2 == a || e - c2 < 2 || e - s > 120) return 0;
    for (const char *q = a; q < c2; q++) if (!isdigit((unsigned char)*q)) return 0;
    snprintf(id, idcap, "%.*s", (int)(c2 - a), a);
    snprintf(name, namecap, "%.*s", (int)(e - c2 - 1), c2 + 1);
    *len = (int)(e - s + 1);
    return 1;
}

static void flatten(const char *in, char *out, size_t cap)
{
    size_t n = 0;
    for (const char *p = in; *p && n + 1 < cap; p++) out[n++] = (*p == '\n' || *p == '\r' || *p == '\t') ? ' ' : *p;
    out[n] = 0;
}

int kick_chat_poll(long long channel_id, KickChatCb cb, void *ctx, char *err, size_t errsz)
{
    if (channel_id <= 0) { snprintf(err, errsz, "No chat for this channel"); return KICK_ERR_NOTFOUND; }
    char path[128];
    snprintf(path, sizeof path, "/api/v2/channels/%lld/messages", channel_id);
    char *body;
    size_t len;
    int r = kick_get(path, &body, &len, err, errsz);
    if (r == KICK_ERR_NOTFOUND) { free(body); return r; }
    if (r != KICK_OK) return r;
    cJSON *root = cJSON_ParseWithLength(body, len);
    free(body);
    const cJSON *arr = jpath(root, "data", "messages");
    if (!cJSON_IsArray(arr)) arr = jget(root, "messages");
    if (!cJSON_IsArray(arr)) { cJSON_Delete(root); snprintf(err, errsz, "Unexpected chat answer"); return KICK_ERR_PARSE; }
    int n = cJSON_GetArraySize(arr);
    int newest_first = 0;               /* Kick lists the newest first */
    if (n >= 2) {
        const char *a = NULL, *b = NULL;
        const cJSON *x = jget(cJSON_GetArrayItem(arr, 0), "created_at");
        const cJSON *y = jget(cJSON_GetArrayItem(arr, n - 1), "created_at");
        if (cJSON_IsString(x)) a = x->valuestring;
        if (cJSON_IsString(y)) b = y->valuestring;
        newest_first = a && b ? strcmp(a, b) > 0 : 1;
    }
    for (int k = 0; k < n; k++) {
        const cJSON *m = cJSON_GetArrayItem(arr, newest_first ? n - 1 - k : k);
        char id[80] = "", user[64] = "", raw[700] = "", text[700], col[16] = "";
        const cJSON *idv = jget(m, "id");
        if (cJSON_IsString(idv)) jstr(idv, id, sizeof id);
        else snprintf(id, sizeof id, "%lld", jnum(idv, 0));
        jstr(jpath(m, "sender", "username"), user, sizeof user);
        jstr(jget(m, "content"), raw, sizeof raw);
        jstr(jpath(jget(m, "sender"), "identity", "color"), col, sizeof col);
        flatten(raw, text, sizeof text);
        if (!user[0] || !text[0]) continue;
        cb(ctx, id, user, parse_color(col), text);
    }
    cJSON_Delete(root);
    return n;
}

/* ---------- signing in / sending chat (through the bridge) ---------- */
static int bridge_get(const char *path_q, char **body, size_t *len, int *status, char *err, size_t errsz)
{
    char url[1400];
    pthread_mutex_lock(&g_lock);
    int have = g_bridge[0] != 0;
    snprintf(url, sizeof url, "http://%s%s", g_bridge, path_q);
    pthread_mutex_unlock(&g_lock);
    if (!have) { snprintf(err, errsz, "Set the bridge address first (Settings)"); return KICK_ERR_NOBRIDGE; }
    int r = fetch(url, 1, 0, body, len, status, err, errsz);
    if (r != KICK_OK) {
        char e2[160];
        snprintf(e2, sizeof e2, "Bridge not answering: %s", err);
        snprintf(err, errsz, "%s", e2);
    }
    return r;
}

int kick_auth_status(KickAuth *a)
{
    memset(a, 0, sizeof *a);
    char *body = NULL;
    size_t len = 0;
    int status = 0;
    int r = bridge_get("/auth/status", &body, &len, &status, a->err, sizeof a->err);
    if (r != KICK_OK) return r;
    if (status == 404) {
        free(body);
        snprintf(a->err, sizeof a->err, "The bridge is an old version: update kick_bridge.py to sign in");
        return KICK_ERR_NOTFOUND;
    }
    cJSON *root = cJSON_ParseWithLength(body, len);
    free(body);
    if (!root || status != 200) { cJSON_Delete(root); snprintf(a->err, sizeof a->err, "Bridge: HTTP %d", status); return KICK_ERR_NET; }
    a->bridge_ok = 1;
    a->signed_in = jbool(jget(root, "signed_in"), 0);
    a->configured = jbool(jget(root, "configured"), 0);
    jstr(jget(root, "username"), a->username, sizeof a->username);
    jstr(jget(root, "login_url"), a->login_url, sizeof a->login_url);
    jstr(jget(root, "error"), a->err, sizeof a->err);
    cJSON_Delete(root);
    return KICK_OK;
}

int kick_chat_send(const char *slug, long long uid, const char *text, const char *reply_to, char *err, size_t errsz)
{
    char es[200], et[1600], er[200], path[2200];
    kick_urlencode(slug, es, sizeof es);
    kick_urlencode(text, et, sizeof et);
    kick_urlencode(reply_to ? reply_to : "", er, sizeof er);
    snprintf(path, sizeof path, "/chat/send?slug=%s&uid=%lld&m=%s%s%s", es, uid, et, er[0] ? "&r=" : "", er);
    char *body = NULL;
    size_t len = 0;
    int status = 0;
    int r = bridge_get(path, &body, &len, &status, err, errsz);
    if (r != KICK_OK) return r;
    if (status == 404) { free(body); snprintf(err, errsz, "The bridge is an old version: update kick_bridge.py"); return KICK_ERR_NOTFOUND; }
    cJSON *root = cJSON_ParseWithLength(body, len);
    free(body);
    int ok = root && jbool(jget(root, "ok"), 0);
    if (!ok) {
        err[0] = 0;
        jstr(jget(root, "error"), err, errsz);
        if (!err[0]) snprintf(err, errsz, "Not sent (HTTP %d)", status);
    }
    cJSON_Delete(root);
    return ok ? KICK_OK : KICK_ERR_NET;
}

/* ---------- past broadcasts and clips ---------- */
static void short_date(const char *iso, char *out, size_t cap)
{
    static const char *mon[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    int y = 0, m = 0, d = 0;
    if (iso && sscanf(iso, "%d-%d-%d", &y, &m, &d) == 3 && m >= 1 && m <= 12) snprintf(out, cap, "%s %d", mon[m - 1], d);
    else if (cap) out[0] = 0;
}

int kick_videos(const char *slug_in, KickVideo *out, int max, char *err, size_t errsz)
{
    char slug[KICK_SLUG_MAX], path[160];
    kick_normalize_slug(slug_in, slug, sizeof slug);
    snprintf(path, sizeof path, "/api/v2/channels/%s/videos", slug);
    char *body;
    size_t len;
    int r = kick_get(path, &body, &len, err, errsz);
    if (r == KICK_ERR_NOTFOUND) { free(body); return 0; }
    if (r != KICK_OK) return r;
    cJSON *root = cJSON_ParseWithLength(body, len);
    free(body);
    const cJSON *arr = cJSON_IsArray(root) ? root : jget(root, "data");
    int n = 0;
    if (cJSON_IsArray(arr)) {
        const cJSON *it;
        cJSON_ArrayForEach(it, arr) {
            if (n >= max) break;
            if (jbool(jget(it, "is_live"), 0)) continue;           /* the live one is on the channel already */
            KickVideo *v = &out[n];
            memset(v, 0, sizeof *v);
            jstr(jget(it, "source"), v->source, sizeof v->source);
            if (!v->source[0]) continue;
            jstr(jpath(it, "video", "uuid"), v->id, sizeof v->id);
            if (!v->id[0]) snprintf(v->id, sizeof v->id, "%lld", jnum(jget(it, "id"), 0));
            jstr(jget(it, "session_title"), v->title, sizeof v->title);
            clean_title(v->title);
            const cJSON *th = jpath(it, "video", "thumb");
            if (cJSON_IsString(th)) jstr(th, v->thumb, sizeof v->thumb);
            if (!v->thumb[0]) jstr(jpath(it, "thumbnail", "src"), v->thumb, sizeof v->thumb);
            if (!v->thumb[0]) jstr(jpath(it, "thumbnail", "url"), v->thumb, sizeof v->thumb);
            v->duration_ms = (int)jnum(jget(it, "duration"), 0);
            v->views = (int)jnum(jget(it, "views"), jnum(jpath(it, "video", "views"), 0));
            char d[40] = "";
            jstr(jget(it, "start_time"), d, sizeof d);
            if (!d[0]) jstr(jget(it, "created_at"), d, sizeof d);
            short_date(d, v->date, sizeof v->date);
            category_of(it, v->category, sizeof v->category, NULL);
            n++;
        }
    }
    cJSON_Delete(root);
    return n;
}

int kick_clips(const char *slug_in, KickVideo *out, int max, char *err, size_t errsz)
{
    char slug[KICK_SLUG_MAX], path[160];
    kick_normalize_slug(slug_in, slug, sizeof slug);
    snprintf(path, sizeof path, "/api/v2/channels/%s/clips", slug);
    char *body;
    size_t len;
    int r = kick_get(path, &body, &len, err, errsz);
    if (r == KICK_ERR_NOTFOUND) { free(body); return 0; }
    if (r != KICK_OK) return r;
    cJSON *root = cJSON_ParseWithLength(body, len);
    free(body);
    const cJSON *arr = jget(root, "clips");
    if (!cJSON_IsArray(arr)) arr = jpath(root, "data", "clips");
    int n = 0;
    if (cJSON_IsArray(arr)) {
        const cJSON *it;
        cJSON_ArrayForEach(it, arr) {
            if (n >= max) break;
            KickVideo *v = &out[n];
            memset(v, 0, sizeof *v);
            jstr(jget(it, "video_url"), v->source, sizeof v->source);
            if (!v->source[0]) jstr(jget(it, "clip_url"), v->source, sizeof v->source);
            if (!v->source[0]) continue;
            jstr(jget(it, "id"), v->id, sizeof v->id);
            jstr(jget(it, "title"), v->title, sizeof v->title);
            clean_title(v->title);
            jstr(jget(it, "thumbnail_url"), v->thumb, sizeof v->thumb);
            v->duration_ms = (int)jnum(jget(it, "duration"), 0) * 1000;
            v->views = (int)jnum(jget(it, "view_count"), jnum(jget(it, "views"), 0));
            char d[40] = "";
            jstr(jget(it, "created_at"), d, sizeof d);
            short_date(d, v->date, sizeof v->date);
            jstr(jpath(it, "category", "name"), v->category, sizeof v->category);
            jstr(jpath(it, "creator", "username"), v->creator, sizeof v->creator);
            v->is_clip = 1;
            n++;
        }
    }
    cJSON_Delete(root);
    return n;
}
