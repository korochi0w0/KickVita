/* Host (PC) test of src/kick.c: a fake network layer serves fixture files, so the request routing (direct,
 * blocked, bridge) and the JSON parsing can be checked without a Vita.
 *   cc -I../src -I../third_party/vitaiptv -I../third_party/cjson host_test.c ../src/kick.c ../third_party/cjson/cJSON.c -lpthread */
#include "kick.h"
#include "curlio.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>

static int direct_blocked;          /* simulate Cloudflare refusing the console */
static int bridge_up = 1;
static int calls_direct, calls_bridge;
static char last_url[8192], last_target[4096];

void plog(const char *fmt, ...) { (void)fmt; }

static char *slurp(const char *name, size_t *len)
{
    char p[256];
    snprintf(p, sizeof p, "fixtures/%s", name);
    FILE *f = fopen(p, "rb");
    if (!f) { fprintf(stderr, "missing fixture %s\n", p); exit(2); }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc(n + 1);
    if (fread(b, 1, n, f) != (size_t)n) exit(2);
    b[n] = 0;
    fclose(f);
    *len = n;
    return b;
}

static void urldecode(const char *in, char *out, size_t cap)
{
    size_t n = 0;
    for (; *in && n + 1 < cap; in++) {
        if (*in == '%' && isxdigit((unsigned char)in[1]) && isxdigit((unsigned char)in[2])) {
            char h[3] = { in[1], in[2], 0 };
            out[n++] = (char)strtol(h, NULL, 16);
            in += 2;
        } else out[n++] = *in;
    }
    out[n] = 0;
}

int cio_get(const CioRequest *rq, int *status, char *err, size_t errsz)
{
    snprintf(last_url, sizeof last_url, "%s", rq->url);
    char target[4096];
    int bridge = 0;
    if (!strncmp(rq->url, "https://", 8)) { snprintf(target, sizeof target, "%s", rq->url); calls_direct++; }
    else if (!strncmp(rq->url, "http://", 7) && strstr(rq->url, "/fetch?u=")) {
        urldecode(strstr(rq->url, "/fetch?u=") + 9, target, sizeof target);
        bridge = 1;
        calls_bridge++;
    } else if (!strncmp(rq->url, "http://", 7) && (strstr(rq->url, "/auth/status") || strstr(rq->url, "/chat/send?"))) {
        calls_bridge++;
        if (!bridge_up) { snprintf(err, errsz, "connect failed"); *status = 0; return -1; }
        if (!rq->extra_headers || !strstr(rq->extra_headers, "X-KickVita: 1")) { fprintf(stderr, "bridge call without X-KickVita\n"); exit(4); }
        const char *t;
        static char buf[2048];
        if (strstr(rq->url, "/auth/status")) t = "{\"signed_in\": true, \"configured\": true, \"username\": \"VitaFan\", \"login_url\": \"http://localhost:8787/login\", \"error\": \"\"}";
        else {
            char dec[2048];
            urldecode(strstr(rq->url, "/chat/send?") + 11, dec, sizeof dec);
            snprintf(last_target, sizeof last_target, "%s", dec);
            t = strstr(dec, "m=fail") ? "{\"ok\": false, \"error\": \"Not sent: banned\"}" : "{\"ok\": true}";
        }
        snprintf(buf, sizeof buf, "%s", t);
        *status = 200;
        rq->data(rq->ctx, (const uint8_t *)buf, strlen(buf));
        return 0;
    } else if (!strncmp(rq->url, "http://", 7) && strstr(rq->url, "/ping")) {
        calls_bridge++;
        if (!bridge_up) { snprintf(err, errsz, "connect failed"); *status = 0; return -1; }
        *status = 200;
        const char *t = "kickvita-bridge 1.1 fetch\n";
        rq->data(rq->ctx, (const uint8_t *)t, strlen(t));
        return 0;
    } else { *status = 0; snprintf(err, errsz, "bad url"); return -1; }
    snprintf(last_target, sizeof last_target, "%s", target);

    if (bridge && !bridge_up) { snprintf(err, errsz, "connect failed"); *status = 0; return -1; }
    if (!bridge && (!rq->ua || !strstr(rq->ua, "Chrome/") || !rq->extra_headers)) { fprintf(stderr, "direct request without browser headers\n"); exit(3); }

    const char *fx = NULL;
    int code = 200;
    const char *path = strstr(target, ".com") ? strstr(target, ".com") + 4 : target;
    int web = !strncmp(target, "https://web.kick.com", 20);
    if (!bridge && direct_blocked) { fx = "cloudflare.html"; code = 403; }
    else if (!strcmp(path, "/api/v2/channels/xqc")) fx = "channel_xqc.json";
    else if (!strcmp(path, "/api/v2/channels/sleepy")) fx = "channel_off.json";
    else if (!strcmp(path, "/api/v2/channels/nourl")) fx = "channel_nourl.json";
    else if (!strcmp(path, "/api/v2/channels/nourl/livestream")) fx = "livestream_nourl.json";
    else if (web && !strncmp(path, "/api/v1/livestreams?", 20)) fx = "web_livestreams.json";
    else if (!strncmp(path, "/api/v1/subcategories?", 22)) fx = "subcategories.json";
    else if (!strncmp(path, "/stream/featured-livestreams/en", 31)) fx = "featured.json";
    else if (!strncmp(path, "/api/search?searched_word=", 26)) fx = "search.json";
    else if (!strcmp(path, "/api/v2/channels/668/messages")) fx = "messages.json";
    else if (!strcmp(path, "/api/v2/channels/xqc/videos")) fx = "videos.json";
    else if (!strcmp(path, "/api/v2/channels/xqc/clips")) fx = "clips.json";
    else { fx = "notfound.json"; code = 404; }
    size_t n;
    char *b = slurp(fx, &n);
    *status = code;
    rq->data(rq->ctx, (const uint8_t *)b, n / 2);          /* in two pieces, like the network */
    rq->data(rq->ctx, (const uint8_t *)b + n / 2, n - n / 2);
    free(b);
    return 0;
}

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static char chat_log[2048];
static void on_chat(void *ctx, const char *id, const char *user, unsigned color, const char *text)
{
    (void)ctx;
    char line[400];
    snprintf(line, sizeof line, "%s|%s|%06X|%s\n", id, user, color, text);
    strcat(chat_log, line);
}

int main(void)
{
    char err[256];
    static KickChannel c, list[32];
    static KickCategory cl[32];
    static char pb[KICK_URL_MAX];

    /* --- direct, not blocked --- */
    kick_set_net(KICK_NET_AUTO, "");
    CHECK(kick_channel("https://kick.com/XQC", &c, pb, sizeof pb, err, sizeof err) == KICK_OK);
    CHECK(!strcmp(c.slug, "xqc"));
    CHECK(!strcmp(c.name, "xQc"));
    CHECK(c.live == 1 && c.viewers == 42345);
    CHECK(!strcmp(c.title, "REACT STREAM"));
    CHECK(!strcmp(c.category, "Just Chatting") && c.category_id == 15);
    CHECK(c.channel_id == 668 && c.chatroom_id == 668);
    CHECK(c.user_id == 676);
    CHECK(strstr(c.avatar, "profile_image") != NULL);
    CHECK(!strcmp(c.thumb, "https://web.kick.com/api/v1/channels/668/thumbnail.jpeg?height=720"));
    /* the v1.0 bug: Kick's signed links are ~1000 characters and must arrive whole */
    {
        size_t n;
        char *want = slurp("expected_playback.txt", &n);
        CHECK(strlen(pb) == n && n > 900);
        CHECK(!strcmp(pb, want));
        free(want);
    }
    CHECK(!strcmp(kick_last_route(), "direct"));

    CHECK(kick_channel("@sleepy", &c, pb, sizeof pb, err, sizeof err) == KICK_OK);
    CHECK(c.live == 0 && !strcmp(c.name, "Sleepy") && c.thumb[0] == 0);
    CHECK(kick_channel("nourl", &c, pb, sizeof pb, err, sizeof err) == KICK_OK);
    CHECK(c.live == 1 && !strcmp(pb, "https://example.live-video.net/nourl.m3u8"));
    CHECK(kick_channel("xqc", &c, NULL, 0, err, sizeof err) == KICK_OK);     /* no playback buffer: fine */
    CHECK(kick_channel("nobody", &c, pb, sizeof pb, err, sizeof err) == KICK_ERR_NOTFOUND);
    CHECK(strstr(err, "not found") != NULL);

    /* web.kick.com lists */
    int n = kick_livestreams(0, list, 30, err, sizeof err);
    CHECK(n == 2);
    CHECK(strstr(last_target, "web.kick.com/api/v1/livestreams?limit=30&sort=viewer_count_desc") != NULL);
    if (n == 2) {
        CHECK(!strcmp(list[0].slug, "absi") && list[0].viewers == 50807 && list[0].mature == 1);
        CHECK(!strcmp(list[1].slug, "smallguy") && !strcmp(list[1].name, "SmallGuy"));
        CHECK(!strcmp(list[1].category, "Just Chatting") && list[1].category_id == 15);
        CHECK(!strcmp(list[1].avatar, "https://files.kick.com/a.webp") && list[0].avatar[0] == 0);
        CHECK(strstr(list[0].thumb, "/channels/26869410/thumbnail.jpeg") != NULL);
        CHECK(!strcmp(list[0].title, "big one"));
    }
    n = kick_livestreams(15, list, 24, err, sizeof err);
    CHECK(n == 2 && strstr(last_target, "&category_id=15") != NULL);

    n = kick_categories(cl, 32, 1, err, sizeof err);
    CHECK(n == 2);
    if (n == 2) {
        CHECK(cl[0].id == 8 && cl[0].viewers == 316962 && !strcmp(cl[0].name, "Grand Theft Auto V (GTA)"));
        CHECK(!strcmp(cl[0].banner, "https://files.kick.com/b8-300.webp"));      /* smallest >= 200 px */
        CHECK(!strcmp(cl[1].banner, "https://files.kick.com/b15.webp"));
    }

    n = kick_search("x q c", list, 16, err, sizeof err);
    CHECK(n == 2);
    CHECK(strstr(last_url, "searched_word=x%20q%20c") != NULL);
    if (n == 2) { CHECK(list[0].live == 1 && list[0].thumb[0]); CHECK(list[1].live == 0 && !strcmp(list[1].name, "XqcFan")); }

    chat_log[0] = 0;
    n = kick_chat_poll(668, on_chat, NULL, err, sizeof err);
    CHECK(n == 3);
    CHECK(!strcmp(chat_log, "m1|alice|000000|oldest line\nm2|bob|00FF00|middle\nm3|carol|FF0000|newest [emote:37226:KEKW] lol\n"));
    if (strcmp(chat_log, "m1|alice|000000|oldest line\nm2|bob|00FF00|middle\nm3|carol|FF0000|newest [emote:37226:KEKW] lol\n")) printf("%s", chat_log);
    /* emote tokens */
    {
        char id[24], nm[64];
        int L = 0;
        CHECK(kick_emote_at("[emote:37226:KEKW] lol", id, sizeof id, nm, sizeof nm, &L) && !strcmp(id, "37226") && !strcmp(nm, "KEKW") && L == 18);
        CHECK(!kick_emote_at("[emote:abc:KEKW]", id, sizeof id, nm, sizeof nm, &L));     /* id must be a number */
        CHECK(!kick_emote_at("[emote:12:]", id, sizeof id, nm, sizeof nm, &L));
        CHECK(!kick_emote_at("[emote:12:KEKW", id, sizeof id, nm, sizeof nm, &L));       /* not closed */
        CHECK(!kick_emote_at("[b]", id, sizeof id, nm, sizeof nm, &L));
    }

    /* past broadcasts and clips */
    {
        static KickVideo v[8];
        int nv = kick_videos("xqc", v, 8, err, sizeof err);
        CHECK(nv == 1);      /* the live one and the one without an address are left out */
        if (nv == 1) {
            CHECK(!strcmp(v[0].title, "MEGA DAY") && v[0].duration_ms == 41017000 && v[0].views == 34004);
            CHECK(strstr(v[0].source, "stream.kick.com") && strstr(v[0].source, "master.m3u8"));
            CHECK(!strcmp(v[0].date, "Nov 25") && !strcmp(v[0].category, "Just Chatting") && !v[0].is_clip);
            CHECK(!strcmp(v[0].id, "6060da49-216a-4828-ac41-62d307ce8825") && strstr(v[0].thumb, "thumbnail.jpeg"));
        }
        int nc = kick_clips("xqc", v, 8, err, sizeof err);
        CHECK(nc == 1);
        if (nc == 1) {
            CHECK(v[0].is_clip && v[0].duration_ms == 12000 && v[0].views == 29 && !strcmp(v[0].creator, "eromanga"));
            CHECK(strstr(v[0].source, "clips.kick.com") && strstr(v[0].thumb, "thumbnail.webp") && !strcmp(v[0].date, "Nov 26"));
            CHECK(!strcmp(v[0].category, "Grand Theft Auto VI (GTA)"));
        }
        CHECK(kick_videos("nobody", v, 8, err, sizeof err) == 0);
    }

    /* pictures are fetched raw */
    char *body;
    size_t len;
    CHECK(kick_get_url("https://files.kick.com/nothing.webp", &body, &len, err, sizeof err) == KICK_ERR_NOTFOUND);
    free(body);

    /* --- blocked, no bridge: a clear message --- */
    direct_blocked = 1;
    kick_set_net(KICK_NET_AUTO, "");
    CHECK(kick_channel("xqc", &c, pb, sizeof pb, err, sizeof err) == KICK_ERR_BLOCK);
    CHECK(strstr(err, "bridge") != NULL);
    CHECK(kick_livestreams(0, list, 30, err, sizeof err) == KICK_ERR_BLOCK);

    /* --- blocked, bridge set: Auto falls back through /fetch, and then sticks to the bridge --- */
    kick_set_net(KICK_NET_AUTO, " 192.168.1.20 ");           /* the port is added */
    calls_direct = calls_bridge = 0;
    CHECK(kick_channel("xqc", &c, pb, sizeof pb, err, sizeof err) == KICK_OK);
    CHECK(!strcmp(kick_last_route(), "bridge"));
    CHECK(!strncmp(last_url, "http://192.168.1.20:8787/fetch?u=https%3A%2F%2Fkick.com%2Fapi%2Fv2%2Fchannels%2Fxqc", 80));
    CHECK(calls_direct == 1 && calls_bridge == 1);
    CHECK(strlen(pb) > 900);                                  /* the long link survives the bridge too */
    calls_direct = calls_bridge = 0;
    CHECK(kick_livestreams(0, list, 30, err, sizeof err) == 2);
    CHECK(calls_direct == 0 && calls_bridge == 1);            /* sticky: no second direct try */
    CHECK(!strcmp(last_target, "https://web.kick.com/api/v1/livestreams?limit=30&sort=viewer_count_desc"));
    CHECK(kick_categories(cl, 32, 2, err, sizeof err) == 2 && strstr(last_target, "page=2"));

    /* --- bridge only, bridge down --- */
    bridge_up = 0;
    kick_set_net(KICK_NET_BRIDGE, "http://10.0.0.5:9000/");
    CHECK(kick_channel("xqc", &c, pb, sizeof pb, err, sizeof err) == KICK_ERR_NET);
    CHECK(strstr(err, "Bridge not answering") != NULL);
    CHECK(kick_bridge_ping(err, sizeof err) != 0);
    bridge_up = 1;
    CHECK(kick_bridge_ping(err, sizeof err) == 0);
    CHECK(!strcmp(last_url, "http://10.0.0.5:9000/ping"));

    /* signing in / sending chat through the bridge */
    {
        KickAuth a;
        CHECK(kick_auth_status(&a) == KICK_OK && a.bridge_ok && a.signed_in && a.configured && !strcmp(a.username, "VitaFan"));
        CHECK(!strcmp(a.login_url, "http://localhost:8787/login"));
        CHECK(kick_chat_send("xqc", 676, "hi & bye [emote:1:KEKW]", "", err, sizeof err) == KICK_OK);
        CHECK(!strcmp(last_target, "slug=xqc&uid=676&m=hi & bye [emote:1:KEKW]"));
        CHECK(kick_chat_send("xqc", 676, "agreed", "bcad89bf-35b7-4f14", err, sizeof err) == KICK_OK);
        CHECK(!strcmp(last_target, "slug=xqc&uid=676&m=agreed&r=bcad89bf-35b7-4f14"));
        CHECK(kick_chat_send("xqc", 0, "fail", NULL, err, sizeof err) != KICK_OK && strstr(err, "banned"));
        bridge_up = 0;
        CHECK(kick_auth_status(&a) != KICK_OK && !a.bridge_ok && strstr(a.err, "Bridge not answering"));
        bridge_up = 1;
    }

    kick_set_net(KICK_NET_BRIDGE, "");
    CHECK(kick_channel("xqc", &c, pb, sizeof pb, err, sizeof err) == KICK_ERR_NOBRIDGE);
    {
        KickAuth a;
        CHECK(kick_auth_status(&a) == KICK_ERR_NOBRIDGE);
    }

    kick_set_net(KICK_NET_DIRECT, "192.168.1.20");
    calls_bridge = 0;
    CHECK(kick_channel("xqc", &c, pb, sizeof pb, err, sizeof err) == KICK_ERR_BLOCK);
    CHECK(calls_bridge == 0);

    char s[64];
    kick_normalize_slug("  https://kick.com/Some_Streamer?x=1 ", s, sizeof s);
    CHECK(!strcmp(s, "some_streamer"));

    printf(fails ? "%d FAILED\n" : "all host tests passed\n", fails);
    return fails != 0;
}
