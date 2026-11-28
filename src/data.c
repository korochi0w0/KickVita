/* KickVita - settings, Following list, and the background worker that talks to Kick */
#include "app.h"
#include "httpio.h"          /* plog */
#include "account.h"
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/net/netctl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SETTINGS_FILE  DATA_DIR "/settings.txt"
#define FAV_FILE       DATA_DIR "/following.txt"

/* Auto is 720p: the Vita's decoder shows every picture of Kick's 720p60; 1080p60 only every second one */
const int QUALITY_H[NQUALITY] = { 720, 1080, 720, 480, 360, 160 };
const char *const QUALITY_NAME[NQUALITY] = { "Auto", "1080p", "720p60", "480p", "360p", "160p" };

Settings settings = { KICK_NET_AUTO, "", Q_AUTO, 1, LAYOUT_AUTO, 0 };

void save_settings(void)
{
    FILE *f = fopen(SETTINGS_FILE, "w");
    if (!f) return;
    fprintf(f, "net_mode=%d\nbridge=%s\nquality2=%d\nchat=%d\nlayout=%d\nhide_mature=%d\n", settings.net_mode, settings.bridge,
            settings.quality, settings.chat_on, settings.layout, settings.hide_mature);
    fclose(f);
}

void load_settings(void)
{
    FILE *f = fopen(SETTINGS_FILE, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        const char *v = eq + 1;
        if (!strcmp(line, "net_mode")) settings.net_mode = atoi(v);
        else if (!strcmp(line, "bridge")) snprintf(settings.bridge, sizeof settings.bridge, "%s", v);
        else if (!strcmp(line, "quality2")) settings.quality = atoi(v);   /* (v1.0's "quality" had other values) */
        else if (!strcmp(line, "chat")) settings.chat_on = atoi(v) != 0;
        else if (!strcmp(line, "layout")) settings.layout = atoi(v);
        else if (!strcmp(line, "hide_mature")) settings.hide_mature = atoi(v) != 0;
    }
    fclose(f);
    if (settings.net_mode < 0 || settings.net_mode >= KICK_NET_MODES) settings.net_mode = KICK_NET_AUTO;
    if (settings.quality < 0 || settings.quality >= NQUALITY) settings.quality = Q_AUTO;
    if (settings.layout < 0 || settings.layout >= NLAYOUT) settings.layout = LAYOUT_AUTO;
}

int tv_mode(void)
{
    if (settings.layout == LAYOUT_TV) return 1;
    if (settings.layout == LAYOUT_HANDHELD) return 0;
    static int is_tv = -1;
    if (is_tv < 0) is_tv = sceKernelIsPSVitaTV() ? 1 : 0;
    return is_tv;
}

/* ---------- data ---------- */
pthread_mutex_t g_data = PTHREAD_MUTEX_INITIALIZER;
KickChannel favs[MAX_FAV];  int nfav;  ListState favs_st;
KickChannel top[MAX_LIST];  int ntop;  ListState top_st;
KickCategory cats[MAX_CATS]; int ncats; ListState cats_st; int cats_page, cats_more = 1;
KickChannel catstreams[MAX_LIST]; int ncatstreams; ListState catstreams_st; int catstreams_for;
KickChannel results[MAX_LIST]; int nresults; ListState results_st;
char search_q[128];
KickChannel chanpage;
KickVideo vids[MAX_VIDS], clipsv[MAX_VIDS];
int nvids, nclips;
ListState chanpage_st;
char chanpage_for[KICK_SLUG_MAX];
char status_err[256];
int status_block;

int fav_index(const char *slug)
{
    for (int i = 0; i < nfav; i++) if (!strcmp(favs[i].slug, slug)) return i;
    return -1;
}

static void save_favs(void)
{
    FILE *f = fopen(FAV_FILE, "w");
    if (!f) return;
    for (int i = 0; i < nfav; i++) fprintf(f, "%s\n", favs[i].slug);
    fclose(f);
}

/* (the caller holds g_data) */
void toggle_fav(const KickChannel *c, char *msg, int cap)
{
    int k = fav_index(c->slug);
    if (k >= 0) {
        memmove(&favs[k], &favs[k + 1], sizeof(KickChannel) * (nfav - k - 1));
        nfav--;
        snprintf(msg, cap, "Unfollowed %s", c->name);
    } else if (nfav < MAX_FAV) {
        favs[nfav++] = *c;
        snprintf(msg, cap, "Following %s", c->name);
    } else snprintf(msg, cap, "Your Following list is full (%d)", MAX_FAV);
    save_favs();
}

/* (the caller holds g_data) */
void add_fav_slug(const char *slug)
{
    if (!slug[0] || fav_index(slug) >= 0 || nfav >= MAX_FAV) return;
    KickChannel *c = &favs[nfav++];
    memset(c, 0, sizeof *c);
    snprintf(c->slug, sizeof c->slug, "%s", slug);
    snprintf(c->name, sizeof c->name, "%s", slug);
    c->live = -1;
    save_favs();
}

void load_favs(void)
{
    FILE *f = fopen(FAV_FILE, "r");
    if (!f) return;
    char line[160];
    while (nfav < MAX_FAV && fgets(line, sizeof line, f)) {
        char slug[KICK_SLUG_MAX];
        kick_normalize_slug(line, slug, sizeof slug);
        if (slug[0] && fav_index(slug) < 0) {
            KickChannel *c = &favs[nfav++];
            memset(c, 0, sizeof *c);
            snprintf(c->slug, sizeof c->slug, "%s", slug);
            snprintf(c->name, sizeof c->name, "%s", slug);
            c->live = -1;
        }
    }
    fclose(f);
}

/* ---------- helpers ---------- */
unsigned now_ms(void) { return (unsigned)(sceKernelGetProcessTimeWide() / 1000); }

int wifi_up(void)
{
    int st = 0;
    if (sceNetCtlInetGetState(&st) < 0) return 0;
    return st == SCE_NETCTL_STATE_CONNECTED;
}

void fmt_viewers(int v, char *out, int cap)
{
    if (v >= 1000000) snprintf(out, cap, "%d.%dM", v / 1000000, (v / 100000) % 10);
    else if (v >= 10000) snprintf(out, cap, "%dK", v / 1000);
    else if (v >= 1000) snprintf(out, cap, "%d.%dK", v / 1000, (v / 100) % 10);
    else snprintf(out, cap, "%d", v);
}

char note[256];
int note_err;
unsigned note_until;

void set_note(int err, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(note, sizeof note, fmt, ap);
    va_end(ap);
    note_err = err;
    note_until = now_ms() + 4500;
}

/* ---------- worker ---------- */
static pthread_mutex_t g_job = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_job_cv = PTHREAD_COND_INITIALIZER;
static int pending[NJOBS];
static char job_args[NJOBS][128];
static int running = -1;

KickChannel resolved;
char resolved_playback[KICK_URL_MAX];
char resolved_slug[KICK_SLUG_MAX];
int resolve_rc;
char resolve_err[256];
volatile int resolve_done;
char test_result[400];
volatile int test_done;
KickAuth auth;
volatile int auth_checked;
char chat_send_text[600], chat_send_slug[KICK_SLUG_MAX], chat_send_reply[64];
long long chat_send_uid;
volatile int chat_send_done;
int chat_send_ok;
char chat_send_err[200];

void post_job(int type, const char *arg)
{
    pthread_mutex_lock(&g_job);
    pending[type] = 1;
    snprintf(job_args[type], sizeof job_args[type], "%s", arg ? arg : "");
    pthread_cond_signal(&g_job_cv);
    pthread_mutex_unlock(&g_job);
}

int job_busy(int type)
{
    pthread_mutex_lock(&g_job);
    int b = pending[type] || running == type;
    pthread_mutex_unlock(&g_job);
    return b;
}

static int urgent_waiting(void)
{
    pthread_mutex_lock(&g_job);
    int w = pending[JOB_RESOLVE] || pending[JOB_SEARCH] || pending[JOB_CATSTREAMS] || pending[JOB_CHANNEL] || pending[JOB_CHATSEND];
    pthread_mutex_unlock(&g_job);
    return w;
}

static void list_result(ListState *st, int rc, const char *err)
{
    st->loaded = 1;
    st->loading = 0;
    st->rc = rc;
    snprintf(st->err, sizeof st->err, "%s", rc < 0 ? err : "");
    if (rc < 0) {
        snprintf(status_err, sizeof status_err, "%s", err);
        status_block = rc == KICK_ERR_BLOCK || rc == KICK_ERR_NOBRIDGE;
    } else {
        status_err[0] = 0;
        status_block = 0;
    }
}

static void do_favs(void)
{
    static char slugs[MAX_FAV][KICK_SLUG_MAX];
    pthread_mutex_lock(&g_data);
    int n = nfav;
    for (int i = 0; i < n; i++) snprintf(slugs[i], sizeof slugs[i], "%s", favs[i].slug);
    favs_st.loading = 1;
    pthread_mutex_unlock(&g_data);
    int okc = 0, lastrc = 0;
    char err[256] = "";
    for (int i = 0; i < n; i++) {
        if (urgent_waiting()) break;               /* the user wants something now; the next refresh does the rest */
        KickChannel c;
        int rc = kick_channel(slugs[i], &c, NULL, 0, err, sizeof err);
        pthread_mutex_lock(&g_data);
        int k = fav_index(slugs[i]);               /* (the list may have changed meanwhile) */
        if (k >= 0) {
            if (rc == KICK_OK && favs[k].live == 0 && c.live == 1) {     /* it went live since the last look */
                set_note(0, "%s is live now%s%s", c.name, c.title[0] ? ": " : "", c.title);
                note_until = now_ms() + 8000;
                plog("alert: %s went live", c.slug);
            }
            if (rc == KICK_OK) { favs[k] = c; snprintf(favs[k].slug, sizeof favs[k].slug, "%s", slugs[i]); }
            else if (rc == KICK_ERR_NOTFOUND) { favs[k].live = 0; snprintf(favs[k].title, sizeof favs[k].title, "Channel not found"); }
        }
        pthread_mutex_unlock(&g_data);
        if (rc == KICK_OK || rc == KICK_ERR_NOTFOUND) okc++;
        else {
            lastrc = rc;
            if (rc == KICK_ERR_BLOCK || rc == KICK_ERR_NOBRIDGE) break;
        }
    }
    pthread_mutex_lock(&g_data);
    /* live first, most viewers first; offline ones keep their order */
    for (int i = 1; i < nfav; i++) {
        KickChannel t = favs[i];
        int j = i - 1;
        int tk = t.live == 1 ? t.viewers + 1 : 0;
        while (j >= 0 && (favs[j].live == 1 ? favs[j].viewers + 1 : 0) < tk) { favs[j + 1] = favs[j]; j--; }
        favs[j + 1] = t;
    }
    list_result(&favs_st, okc || !n ? 0 : lastrc, err);
    pthread_mutex_unlock(&g_data);
}

static void do_list(int type, const char *arg)
{
    static KickChannel tmp[MAX_LIST];
    static KickCategory ctmp[32];
    char err[256] = "";
    if (type == JOB_TOP) {
        pthread_mutex_lock(&g_data); top_st.loading = 1; pthread_mutex_unlock(&g_data);
        int n = kick_livestreams(0, tmp, MAX_LIST, err, sizeof err);
        pthread_mutex_lock(&g_data);
        if (n >= 0) { memcpy(top, tmp, sizeof(KickChannel) * n); ntop = n; }
        list_result(&top_st, n, err);
        pthread_mutex_unlock(&g_data);
    } else if (type == JOB_CATSTREAMS) {
        int id = atoi(arg);
        pthread_mutex_lock(&g_data);
        catstreams_st.loading = 1;
        if (catstreams_for != id) { ncatstreams = 0; catstreams_st.loaded = 0; }
        catstreams_for = id;
        pthread_mutex_unlock(&g_data);
        int n = kick_livestreams(id, tmp, MAX_LIST, err, sizeof err);
        pthread_mutex_lock(&g_data);
        if (catstreams_for == id) {
            if (n >= 0) { memcpy(catstreams, tmp, sizeof(KickChannel) * n); ncatstreams = n; }
            list_result(&catstreams_st, n, err);
        }
        pthread_mutex_unlock(&g_data);
    } else if (type == JOB_CATS || type == JOB_CATS_MORE) {
        int page;
        pthread_mutex_lock(&g_data);
        cats_st.loading = 1;
        page = type == JOB_CATS ? 1 : cats_page + 1;
        pthread_mutex_unlock(&g_data);
        int n = kick_categories(ctmp, 32, page, err, sizeof err);
        pthread_mutex_lock(&g_data);
        if (n >= 0) {
            if (page == 1) ncats = 0;
            for (int i = 0; i < n && ncats < MAX_CATS; i++) {
                int dup = 0;
                for (int k = 0; k < ncats; k++) if (cats[k].id == ctmp[i].id) dup = 1;
                if (!dup) cats[ncats++] = ctmp[i];
            }
            cats_page = page;
            cats_more = n >= 32 && ncats < MAX_CATS;
        }
        list_result(&cats_st, n, err);
        pthread_mutex_unlock(&g_data);
    } else if (type == JOB_CHANNEL) {
        static KickChannel c;
        static KickVideo v[MAX_VIDS], cl[MAX_VIDS];
        pthread_mutex_lock(&g_data);
        int fresh = strcmp(chanpage_for, arg) != 0;
        snprintf(chanpage_for, sizeof chanpage_for, "%s", arg);
        if (fresh) { nvids = nclips = 0; memset(&chanpage, 0, sizeof chanpage); chanpage_st.loaded = 0; }
        chanpage_st.loading = 1;
        pthread_mutex_unlock(&g_data);
        int rc = kick_channel(arg, &c, NULL, 0, err, sizeof err);
        char e2[256] = "", e3[256] = "";
        int nv = rc == KICK_OK ? kick_videos(arg, v, MAX_VIDS, e2, sizeof e2) : 0;
        int nc = rc == KICK_OK ? kick_clips(arg, cl, MAX_VIDS, e3, sizeof e3) : 0;
        pthread_mutex_lock(&g_data);
        if (!strcmp(chanpage_for, arg)) {
            if (rc == KICK_OK) chanpage = c;
            nvids = nv > 0 ? nv : 0;
            nclips = nc > 0 ? nc : 0;
            if (nv > 0) memcpy(vids, v, sizeof(KickVideo) * nv);
            if (nc > 0) memcpy(clipsv, cl, sizeof(KickVideo) * nc);
            list_result(&chanpage_st, rc, err);
        }
        pthread_mutex_unlock(&g_data);
    } else if (type == JOB_SEARCH) {
        pthread_mutex_lock(&g_data); results_st.loading = 1; pthread_mutex_unlock(&g_data);
        int n = kick_search(arg, tmp, MAX_LIST, err, sizeof err);
        pthread_mutex_lock(&g_data);
        if (!strcmp(arg, search_q)) {
            if (n >= 0) { memcpy(results, tmp, sizeof(KickChannel) * n); nresults = n; }
            else nresults = 0;
            list_result(&results_st, n, err);
        }
        pthread_mutex_unlock(&g_data);
    }
}

static void do_resolve(const char *slug)
{
    static KickChannel c;
    static char pb[KICK_URL_MAX];
    char err[256] = "";
    memset(&c, 0, sizeof c);
    pb[0] = 0;
    int rc = kick_channel(slug, &c, pb, sizeof pb, err, sizeof err);
    pthread_mutex_lock(&g_data);
    resolved = c;
    snprintf(resolved_playback, sizeof resolved_playback, "%s", pb);
    snprintf(resolved_slug, sizeof resolved_slug, "%s", slug);
    resolve_rc = rc;
    snprintf(resolve_err, sizeof resolve_err, "%s", err);
    int k = fav_index(slug);
    if (k >= 0 && rc == KICK_OK) { favs[k] = c; snprintf(favs[k].slug, sizeof favs[k].slug, "%s", slug); }
    resolve_done = 1;
    pthread_mutex_unlock(&g_data);
}

static void do_test(void)
{
    char r1[200], r2[200], err[256];
    KickChannel tmp[4];
    Settings s = settings;
    kick_set_net(KICK_NET_DIRECT, s.bridge);
    int n = kick_livestreams(0, tmp, 4, err, sizeof err);
    if (n >= 0) snprintf(r1, sizeof r1, "Direct to Kick: OK (%d live channels listed)", n);
    else snprintf(r1, sizeof r1, "Direct to Kick: failed - %s", err);
    if (s.bridge[0]) {
        kick_set_net(KICK_NET_BRIDGE, s.bridge);
        if (kick_bridge_ping(err, sizeof err) == 0) {
            int m = kick_livestreams(0, tmp, 4, err, sizeof err);
            if (m >= 0) snprintf(r2, sizeof r2, "Bridge %s: OK, Kick answers through it", s.bridge);
            else snprintf(r2, sizeof r2, "Bridge %s answers, but Kick failed: %s", s.bridge, err);
        } else snprintf(r2, sizeof r2, "Bridge %s: %s", s.bridge, err);
    } else snprintf(r2, sizeof r2, "Bridge: no address set");
    kick_set_net(s.net_mode, s.bridge);
    snprintf(test_result, sizeof test_result, "%s\n%s", r1, r2);
    test_done = 1;
}

static void *worker(void *arg)
{
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_job);
        int type = -1;
        while (type < 0) {
            for (int i = 0; i < NJOBS; i++) if (pending[i]) { type = i; break; }   /* lower number = more urgent */
            if (type < 0) pthread_cond_wait(&g_job_cv, &g_job);
        }
        char a[128];
        snprintf(a, sizeof a, "%s", job_args[type]);
        pending[type] = 0;
        running = type;
        pthread_mutex_unlock(&g_job);

        if (type == JOB_FAVS) do_favs();
        else if (type == JOB_RESOLVE) do_resolve(a);
        else if (type == JOB_TEST) do_test();
        else if (type == JOB_AUTH) {
            static KickAuth au;
            if (account_signed_in()) {                     /* signed in on the Vita itself: no bridge needed */
                memset(&au, 0, sizeof au);
                au.bridge_ok = au.signed_in = au.configured = 1;
                account_username(au.username, sizeof au.username);
                if (!au.username[0]) snprintf(au.username, sizeof au.username, "you");
            } else if (settings.bridge[0]) kick_auth_status(&au);
            else { memset(&au, 0, sizeof au); au.configured = account_configured(); }
            pthread_mutex_lock(&g_data);
            auth = au;
            auth_checked = 1;
            pthread_mutex_unlock(&g_data);
        } else if (type == JOB_CHATSEND) {
            static char text[600], slug[KICK_SLUG_MAX];
            char err[200] = "";
            pthread_mutex_lock(&g_data);
            snprintf(text, sizeof text, "%s", chat_send_text);
            snprintf(slug, sizeof slug, "%s", chat_send_slug);
            long long uid = chat_send_uid;
            pthread_mutex_unlock(&g_data);
            static char reply[64];
            pthread_mutex_lock(&g_data);
            snprintf(reply, sizeof reply, "%s", chat_send_reply);
            pthread_mutex_unlock(&g_data);
            int rc = account_signed_in() ? (account_send_chat(slug, uid, text, reply, err, sizeof err) == 0 ? KICK_OK : KICK_ERR_NET)
                                         : kick_chat_send(slug, uid, text, reply, err, sizeof err);
            pthread_mutex_lock(&g_data);
            chat_send_ok = rc == KICK_OK;
            snprintf(chat_send_err, sizeof chat_send_err, "%s", err);
            chat_send_done = 1;
            pthread_mutex_unlock(&g_data);
            plog("chat: send to %s -> %s", slug, rc == KICK_OK ? "ok" : err);
        }
        else do_list(type, a);

        pthread_mutex_lock(&g_job);
        running = -1;
        pthread_mutex_unlock(&g_job);
    }
    return NULL;
}

void jobs_start(void)
{
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 256 * 1024);
    pthread_create(&t, &at, worker, NULL);
    pthread_attr_destroy(&at);
}
