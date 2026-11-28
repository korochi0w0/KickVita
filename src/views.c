/* KickVita - the browsing screens.
 *
 * Every page is a list of sections, each a grid of cells (stream cards, category tiles, channel tiles, buttons).
 * The layout engine places the cells for the current layout; the D-pad moves to the nearest cell in that
 * direction, the view scrolls smoothly to keep it in sight, and a tap on the front screen opens what it hits.
 *
 *  TV layout (desktop kick.com):  top bar (logo, Home / Browse / Following, search box), a sidebar with the
 *                                 followed channels, 4 stream cards / 6 category tiles a row.
 *  Handheld layout (PS Vita):     a header with tabs, big touch-friendly cards (3 a row, 5 category tiles),
 *                                 swipe to scroll, tap to open. */
#include "views.h"
#include "app.h"
#include "images.h"
#include "ui.h"
#include <psp2/ctrl.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

enum { P_HOME, P_LIVE, P_BROWSE, P_CATEGORY, P_FOLLOWING, P_SEARCH, P_CHANNEL, NPAGES };
enum { IT_STREAM, IT_CHANNEL, IT_CATEGORY, IT_MORE, IT_LOADMORE, IT_ADD, IT_SEARCHBOX, IT_SPIN, IT_EMPTY, IT_CHANHEAD, IT_VIDEO };
enum { SRC_FAVS, SRC_TOP, SRC_CATSTREAMS, SRC_RESULTS, SRC_CATS, SRC_NONE, SRC_CHANPAGE, SRC_VIDS, SRC_CLIPS };

static const int TV_TABS[] = { P_HOME, P_BROWSE, P_FOLLOWING, P_SEARCH };
static const char *const TV_TAB_NAME[] = { "Home", "Browse", "Following", "Search" };
static const int HH_TABS[] = { P_FOLLOWING, P_LIVE, P_BROWSE, P_SEARCH };
static const char *const HH_TAB_NAME[] = { "Following", "Live", "Browse", "Search" };
#define NTABS 4

typedef struct { int type, src, idx, arg; float x, y, w, h; } Cell;
typedef struct { char title[96]; float y; } Header;

#define MAXCELLS 160
static Cell cells[MAXCELLS];
static int ncells;
static Header heads[8];
static int nheads;
static float content_h;

typedef struct { int focus; float scroll, target; } PageState;
static PageState ps[NPAGES];
static int page = P_FOLLOWING;
static int stack[6], nstack;
static int cur_cat_id;
static char cur_cat_name[64];
static int cur_cat_viewers;
static char cur_chan_slug[KICK_SLUG_MAX];

/* TV focus zones */
enum { ZN_MAIN, ZN_SIDE, ZN_TOP };
static int zone = ZN_MAIN, side_sel, side_scroll, top_sel;
static int follow_touch_scroll;     /* a drag moved the view: leave the scroll where the finger put it */
static unsigned last_auto;

/* ---------- metrics ---------- */
typedef struct {
    int vx, vy, vw, vh;         /* viewport */
    int margin;
    int cols_stream, cols_cat, cols_chan;
    int gap;
    float head_h;
    int text_h;                 /* below a stream card's picture */
    int chan_h;
} Metrics;

static Metrics M;

static void metrics(void)
{
    if (tv_mode()) {
        M = (Metrics){ 196, 52, 764, 544 - 52 - 26, 18, 4, 6, 4, 14, 34, 60, 64 };
    } else {
        M = (Metrics){ 0, 62, 960, 544 - 62 - 30, 20, 3, 5, 3, 16, 38, 58, 78 };
    }
}

static int is_tab_page(int p)
{
    const int *tabs = tv_mode() ? TV_TABS : HH_TABS;
    for (int i = 0; i < NTABS; i++) if (tabs[i] == p) return 1;
    return 0;
}

static int tab_index(void)
{
    int p = nstack ? stack[0] : page;
    const int *tabs = tv_mode() ? TV_TABS : HH_TABS;
    for (int i = 0; i < NTABS; i++) if (tabs[i] == p) return i;
    return 0;
}

/* ---------- data access ---------- */
static KickChannel *chan_of(const Cell *c)
{
    switch (c->src) {
    case SRC_FAVS: return &favs[c->idx];
    case SRC_TOP: return &top[c->idx];
    case SRC_CATSTREAMS: return &catstreams[c->idx];
    case SRC_RESULTS: return &results[c->idx];
    case SRC_CHANPAGE: case SRC_VIDS: case SRC_CLIPS: return &chanpage;
    default: return NULL;
    }
}

static int hidden(const KickChannel *c) { return settings.hide_mature && c->mature; }

/* ---------- layout ---------- */
static float cy_cur;      /* where the next section starts */

static void head(const char *title)
{
    if (nheads < 8) { snprintf(heads[nheads].title, sizeof heads[nheads].title, "%s", title); heads[nheads].y = cy_cur; nheads++; }
    cy_cur += M.head_h;
}

static int stream_w(void) { return (M.vw - 2 * M.margin - (M.cols_stream - 1) * M.gap) / M.cols_stream; }
static int stream_h(void) { return stream_w() * 9 / 16 + M.text_h; }

typedef struct { int type, src, idx, arg; } Item;

/* place items as a grid: kind 0 stream card, 1 category tile, 2 compact channel tile, 3 full-width */
static void grid(const Item *it, int n, int kind)
{
    if (n <= 0) return;
    int cols = kind == 0 ? M.cols_stream : kind == 1 ? M.cols_cat : kind == 2 ? M.cols_chan : 1;   /* 3 / 4: full width */
    int w = (M.vw - 2 * M.margin - (cols - 1) * M.gap) / cols;
    int h = kind == 0 ? stream_h() : kind == 1 ? w * 4 / 3 + 44 : kind == 2 ? M.chan_h : kind == 4 ? 84 : 52;
    for (int i = 0; i < n && ncells < MAXCELLS; i++) {
        Cell *c = &cells[ncells++];
        c->type = it[i].type; c->src = it[i].src; c->idx = it[i].idx; c->arg = it[i].arg;
        c->x = (float)(M.margin + (i % cols) * (w + M.gap));
        c->y = cy_cur + (float)((i / cols) * (h + M.gap + (kind == 0 ? 6 : 0)));
        c->w = (float)w;
        c->h = (float)h;
    }
    int rows = (n + cols - 1) / cols;
    cy_cur += rows * (h + M.gap + (kind == 0 ? 6 : 0)) + 8;
}

static Item items[MAXCELLS];

/* a stream list as cards; loading / error / empty states as one placeholder cell */
static void stream_section(const char *title, KickChannel *list, int n, int src, const ListState *st, int limit, int more_page,
                           const char *empty)
{
    int total = 0;
    for (int i = 0; i < n && total < MAXCELLS - 1; i++)
        if (list[i].live == 1 && !hidden(&list[i])) items[total++] = (Item){ IT_STREAM, src, i, 0 };
    if (total == 0 && !empty) return;
    head(title);
    if (total == 0) {
        int busy = st && (st->loading || !st->loaded);
        items[0] = (Item){ busy ? IT_SPIN : IT_EMPTY, SRC_NONE, 0, 0 };
        grid(items, 1, 3);
        return;
    }
    int k = total;
    if (limit && total > limit) {
        k = more_page >= 0 ? limit - 1 : limit;
        if (more_page >= 0) items[k++] = (Item){ IT_MORE, SRC_NONE, 0, more_page };
    }
    grid(items, k, 0);
}

static void layout(void)
{
    metrics();
    ncells = nheads = 0;
    cy_cur = 12;
    int tv = tv_mode();
    char t[96];
    switch (page) {
    case P_HOME: {
        stream_section("Followed channels live now", favs, nfav, SRC_FAVS, &favs_st, M.cols_stream, P_FOLLOWING, NULL);
        stream_section("Recommended live channels", top, ntop, SRC_TOP, &top_st, M.cols_stream * 2, P_LIVE, "");
        int k = 0;
        for (int i = 0; i < ncats && k < M.cols_cat * 2 - 1; i++) items[k++] = (Item){ IT_CATEGORY, SRC_CATS, i, 0 };
        head("Top categories");
        if (k) { items[k++] = (Item){ IT_MORE, SRC_NONE, 0, P_BROWSE }; grid(items, k, 1); }
        else { items[0] = (Item){ cats_st.loading || !cats_st.loaded ? IT_SPIN : IT_EMPTY, SRC_NONE, 0, 0 }; grid(items, 1, 3); }
        break;
    }
    case P_LIVE:
        stream_section("Live channels", top, ntop, SRC_TOP, &top_st, 0, -1, "");
        break;
    case P_BROWSE: {
        int k = 0;
        for (int i = 0; i < ncats; i++) items[k++] = (Item){ IT_CATEGORY, SRC_CATS, i, 0 };
        head(tv ? "Browse categories" : "Categories");
        if (k) {
            if (cats_more) items[k++] = (Item){ IT_LOADMORE, SRC_NONE, 0, 0 };
            grid(items, k, 1);
        } else { items[0] = (Item){ cats_st.loading || !cats_st.loaded ? IT_SPIN : IT_EMPTY, SRC_NONE, 0, 0 }; grid(items, 1, 3); }
        break;
    }
    case P_CATEGORY: {
        char v[24];
        fmt_viewers(cur_cat_viewers, v, sizeof v);
        if (cur_cat_viewers > 0) snprintf(t, sizeof t, "%s  -  %s viewers", cur_cat_name, v);
        else snprintf(t, sizeof t, "%s", cur_cat_name);
        int ok = catstreams_for == cur_cat_id;
        static const ListState waiting = { 0, 1, 0, "" };
        stream_section(t, catstreams, ok ? ncatstreams : 0, SRC_CATSTREAMS, ok ? &catstreams_st : &waiting, 0, -1, "");
        break;
    }
    case P_FOLLOWING: {
        int live = 0;
        for (int i = 0; i < nfav; i++) if (favs[i].live == 1 && !hidden(&favs[i])) live++;
        if (live) stream_section("Live now", favs, nfav, SRC_FAVS, &favs_st, 0, -1, NULL);
        int k = 0;
        items[k++] = (Item){ IT_ADD, SRC_NONE, 0, 0 };
        for (int i = 0; i < nfav; i++) if (favs[i].live != 1 || hidden(&favs[i])) items[k++] = (Item){ IT_CHANNEL, SRC_FAVS, i, 0 };
        head(live ? "Offline" : nfav ? "Followed channels" : "Follow your favourite streamers");
        grid(items, k, 2);
        break;
    }
    case P_CHANNEL: {
        int ok = !strcmp(chanpage_for, cur_chan_slug) && chanpage_st.loaded;
        items[0] = (Item){ IT_CHANHEAD, SRC_CHANPAGE, 0, 0 };
        grid(items, 1, 4);
        if (!ok) { items[0] = (Item){ IT_SPIN, SRC_NONE, 0, 0 }; grid(items, 1, 3); break; }
        if (chanpage.live == 1) { head("Live now"); items[0] = (Item){ IT_STREAM, SRC_CHANPAGE, 0, 0 }; grid(items, 1, 0); }
        int k = 0;
        for (int i = 0; i < nvids; i++) items[k++] = (Item){ IT_VIDEO, SRC_VIDS, i, 0 };
        if (k) { head("Past broadcasts"); grid(items, k, 0); }
        k = 0;
        for (int i = 0; i < nclips; i++) items[k++] = (Item){ IT_VIDEO, SRC_CLIPS, i, 0 };
        if (k) { head("Clips"); grid(items, k, 0); }
        if (!nvids && !nclips && chanpage.live != 1) { items[0] = (Item){ IT_EMPTY, SRC_NONE, 0, 3 }; grid(items, 1, 3); }
        break;
    }
    case P_SEARCH: {
        items[0] = (Item){ IT_SEARCHBOX, SRC_NONE, 0, 0 };
        grid(items, 1, 3);
        if (!search_q[0]) break;
        if (results_st.loading) { items[0] = (Item){ IT_SPIN, SRC_NONE, 0, 0 }; grid(items, 1, 3); break; }
        int live = 0;
        for (int i = 0; i < nresults; i++) if (results[i].live == 1) live++;
        if (live) stream_section("Live", results, nresults, SRC_RESULTS, &results_st, 0, -1, NULL);
        int k = 0;
        for (int i = 0; i < nresults; i++) if (results[i].live != 1) items[k++] = (Item){ IT_CHANNEL, SRC_RESULTS, i, 0 };
        if (k) { head("Channels"); grid(items, k, 2); }
        if (!nresults && results_st.loaded) { items[0] = (Item){ IT_EMPTY, SRC_NONE, 0, 2 }; grid(items, 1, 3); }
        break;
    }
    }
    content_h = cy_cur + 10;
    PageState *s = &ps[page];
    if (s->focus >= ncells) s->focus = ncells ? ncells - 1 : 0;
    /* the spinner / empty placeholders cannot hold the focus when something else can */
    if (ncells && (cells[s->focus].type == IT_SPIN || cells[s->focus].type == IT_EMPTY))
        for (int i = 0; i < ncells; i++) if (cells[i].type != IT_SPIN && cells[i].type != IT_EMPTY) { s->focus = i; break; }
}

static void clamp_scroll(PageState *s)
{
    float maxs = content_h - M.vh;
    if (maxs < 0) maxs = 0;
    if (s->target > maxs) s->target = maxs;
    if (s->target < 0) s->target = 0;
    if (s->scroll > maxs) s->scroll = maxs;
    if (s->scroll < 0) s->scroll = 0;
}

static void keep_visible(PageState *s)
{
    if (!ncells || follow_touch_scroll) return;
    const Cell *c = &cells[s->focus];
    float top_m = M.head_h + 14, bot_m = 16;
    if (c->y - s->target < top_m) s->target = c->y - top_m;
    if (c->y + c->h - s->target > M.vh - bot_m) s->target = c->y + c->h - M.vh + bot_m;
    if (c->y < 120) s->target = 0;
    clamp_scroll(s);
}

/* the nearest cell in a direction: dx/dy -1, 0, 1 */
static int nav(int from, int dx, int dy)
{
    if (!ncells) return -1;
    const Cell *f = &cells[from];
    float fx = f->x + f->w / 2, fy = f->y + f->h / 2;
    int best = -1;
    float bs = 1e9f;
    for (int i = 0; i < ncells; i++) {
        if (i == from || cells[i].type == IT_SPIN || cells[i].type == IT_EMPTY) continue;
        const Cell *c = &cells[i];
        float cx = c->x + c->w / 2, cy = c->y + c->h / 2;
        float along, across;
        if (dx) {
            along = (cx - fx) * dx;
            across = cy - fy;
            if (along <= 1 || (across > f->h / 2 || across < -f->h / 2)) continue;   /* same row only */
        } else {
            along = (cy - fy) * dy;
            across = cx - fx;
            if (along <= 1) continue;
        }
        float sc = along + (across < 0 ? -across : across) * 2.2f;
        if (sc < bs) { bs = sc; best = i; }
    }
    return best;
}

/* ---------- pages ---------- */
static void load_page(int p, int force)
{
    if (p == P_HOME) {
        if (force || (!top_st.loaded && !job_busy(JOB_TOP))) post_job(JOB_TOP, NULL);
        if (force || (!cats_st.loaded && !job_busy(JOB_CATS))) post_job(JOB_CATS, NULL);
        if (force && nfav) post_job(JOB_FAVS, NULL);
    } else if (p == P_LIVE) {
        if (force || (!top_st.loaded && !job_busy(JOB_TOP))) post_job(JOB_TOP, NULL);
    } else if (p == P_BROWSE) {
        if (force || (!cats_st.loaded && !job_busy(JOB_CATS))) post_job(JOB_CATS, NULL);
    } else if (p == P_CATEGORY) {
        char a[16];
        snprintf(a, sizeof a, "%d", cur_cat_id);
        if (force || catstreams_for != cur_cat_id || !catstreams_st.loaded) post_job(JOB_CATSTREAMS, a);
    } else if (p == P_CHANNEL) {
        if (force || strcmp(chanpage_for, cur_chan_slug) || !chanpage_st.loaded) post_job(JOB_CHANNEL, cur_chan_slug);
    } else if (p == P_FOLLOWING) {
        if (force && nfav) post_job(JOB_FAVS, NULL);
    } else if (p == P_SEARCH) {
        if (force && search_q[0]) post_job(JOB_SEARCH, search_q);
    }
    if (force) img_forget_thumbs();
}

static void go_tab(int i)
{
    const int *tabs = tv_mode() ? TV_TABS : HH_TABS;
    nstack = 0;
    page = tabs[(i + NTABS) % NTABS];
    follow_touch_scroll = 0;
    load_page(page, 0);
}

static void push_page(int p)
{
    if (nstack < 6) stack[nstack++] = page;
    page = p;
    ps[p].focus = 0;
    ps[p].scroll = ps[p].target = 0;
    follow_touch_scroll = 0;
    load_page(p, 0);
}

static int pop_page(void)
{
    if (!nstack) return 0;
    page = stack[--nstack];
    follow_touch_scroll = 0;
    return 1;
}

void views_show_search(void)
{
    if (page != P_SEARCH) { nstack = 0; page = P_SEARCH; }
    ps[P_SEARCH].focus = 0;
    ps[P_SEARCH].scroll = ps[P_SEARCH].target = 0;
    zone = ZN_MAIN;
}

void views_show_following(void)
{
    nstack = 0;
    page = P_FOLLOWING;
    zone = ZN_MAIN;
}

void views_layout_changed(void)
{
    nstack = 0;
    zone = ZN_MAIN;
    if (!is_tab_page(page)) page = tv_mode() ? P_HOME : P_FOLLOWING;
    memset(ps, 0, sizeof ps);
    load_page(page, 0);
}

void views_init(void)
{
    page = tv_mode() ? P_HOME : (nfav ? P_FOLLOWING : P_LIVE);
    memset(ps, 0, sizeof ps);
    load_page(page, 0);
    if (nfav) post_job(JOB_FAVS, NULL);
    last_auto = now_ms();
}

/* ---------- actions ---------- */
void app_channel(const KickChannel *k)
{
    if (!k || !k->slug[0]) return;
    snprintf(cur_chan_slug, sizeof cur_chan_slug, "%s", k->slug);
    if (strcmp(chanpage_for, k->slug)) {          /* show what we know at once */
        chanpage = *k;
        snprintf(chanpage_for, sizeof chanpage_for, "%s", k->slug);
        nvids = nclips = 0;
        chanpage_st.loaded = 0;
        chanpage_st.loading = 1;
        post_job(JOB_CHANNEL, k->slug);
    }
    if (page == P_CHANNEL) { ps[P_CHANNEL].focus = 0; ps[P_CHANNEL].scroll = ps[P_CHANNEL].target = 0; load_page(P_CHANNEL, 0); }
    else push_page(P_CHANNEL);
    zone = ZN_MAIN;
}

static void activate(const Cell *c)
{
    switch (c->type) {
    case IT_STREAM: {
        KickChannel *k = chan_of(c);
        if (k) app_watch(k);
        break;
    }
    case IT_CHANNEL: {                       /* offline (or unknown): its page, with past broadcasts and clips */
        KickChannel *k = chan_of(c);
        if (k && k->live == 1) app_watch(k);
        else if (k) app_channel(k);
        break;
    }
    case IT_CHANHEAD:
        if (chanpage.live == 1) app_watch(&chanpage);
        else set_note(0, "%s is offline - watch a past broadcast or a clip", chanpage.name);
        break;
    case IT_VIDEO: {
        const KickVideo *v = c->src == SRC_VIDS ? &vids[c->idx] : &clipsv[c->idx];
        app_watch_video(v, &chanpage);
        break;
    }
    case IT_CATEGORY: {
        const KickCategory *k = &cats[c->idx];
        cur_cat_id = k->id;
        cur_cat_viewers = k->viewers;
        snprintf(cur_cat_name, sizeof cur_cat_name, "%s", k->name);
        push_page(P_CATEGORY);
        break;
    }
    case IT_MORE: push_page(c->arg); break;
    case IT_LOADMORE: if (!job_busy(JOB_CATS_MORE)) post_job(JOB_CATS_MORE, NULL); break;
    case IT_ADD: app_ime(IME_ADD); break;
    case IT_SEARCHBOX: app_ime(IME_SEARCH); break;
    case IT_EMPTY: load_page(page, 1); break;
    }
}

static void follow_cell(const Cell *c)
{
    KickChannel *k = chan_of(c);
    if (c->type == IT_ADD || c->type == IT_SEARCHBOX) return;
    if (!k) return;
    char msg[128];
    KickChannel copy = *k;            /* (toggle_fav may move the list it points into) */
    toggle_fav(&copy, msg, sizeof msg);
    set_note(0, "%s", msg);
}

/* sidebar rows: every followed channel, live first (favs are kept in that order) */
static void side_activate(int i)
{
    if (i < 0 || i >= nfav) return;
    if (favs[i].live == 0) { KickChannel copy = favs[i]; app_channel(&copy); }
    else app_watch(&favs[i]);
}

void views_input(unsigned p, const Touch *t)
{
    int tv = tv_mode();
    layout();
    PageState *s = &ps[page];

    /* the open live lists refresh with Following (main.c refreshes that every 2 minutes) */
    if (now_ms() - last_auto > 120000) {
        last_auto = now_ms();
        if (page == P_HOME || page == P_LIVE) post_job(JOB_TOP, NULL);
        img_forget_thumbs();
    }

    if (p & SCE_CTRL_START) { app_settings(); return; }
    if (p & SCE_CTRL_SELECT) {                /* the focused channel's page (past broadcasts, clips) */
        if (tv && zone == ZN_SIDE && side_sel < nfav) { app_channel(&favs[side_sel]); return; }
        if (ncells && zone == ZN_MAIN) {
            const Cell *c = &cells[s->focus];
            KickChannel *k = chan_of(c);
            if (k && c->type != IT_CHANHEAD) { KickChannel copy = *k; app_channel(&copy); return; }
        }
        if (page == P_FOLLOWING || page == P_HOME) app_ime(IME_ADD);
        return;
    }
    if (p & SCE_CTRL_RTRIGGER) { go_tab(tab_index() + 1); zone = ZN_MAIN; return; }
    if (p & SCE_CTRL_LTRIGGER) { go_tab(tab_index() - 1); zone = ZN_MAIN; return; }
    if (p & SCE_CTRL_SQUARE) { load_page(page, 1); set_note(0, "Refreshing..."); }
    if (p & (SCE_CTRL_UP | SCE_CTRL_DOWN | SCE_CTRL_LEFT | SCE_CTRL_RIGHT)) follow_touch_scroll = 0;

    extern unsigned BTN_OK, BTN_BACK;
    if (tv && zone == ZN_SIDE) {
        if (p & SCE_CTRL_DOWN && nfav) side_sel = (side_sel + 1) % nfav;
        if (p & SCE_CTRL_UP && nfav) side_sel = (side_sel + nfav - 1) % nfav;
        if (p & (SCE_CTRL_RIGHT | BTN_BACK)) zone = ZN_MAIN;
        if (p & BTN_OK) side_activate(side_sel);
        if ((p & SCE_CTRL_TRIANGLE) && side_sel < nfav) {
            char msg[128];
            KickChannel copy = favs[side_sel];
            toggle_fav(&copy, msg, sizeof msg);
            set_note(0, "%s", msg);
            if (side_sel >= nfav && nfav) side_sel = nfav - 1;
        }
        if (!nfav) zone = ZN_MAIN;
        return;
    }
    if (tv && zone == ZN_TOP) {
        if (p & SCE_CTRL_RIGHT) top_sel = (top_sel + 1) % NTABS;
        if (p & SCE_CTRL_LEFT) top_sel = (top_sel + NTABS - 1) % NTABS;
        if (p & (SCE_CTRL_DOWN | BTN_BACK)) zone = ZN_MAIN;
        if (p & BTN_OK) {
            go_tab(top_sel);
            zone = ZN_MAIN;
            if (TV_TABS[top_sel] == P_SEARCH) app_ime(IME_SEARCH);
        }
        return;
    }

    if (p & BTN_BACK) {
        if (!pop_page() && tv && page != P_HOME) go_tab(0);
        return;
    }
    int moved = -2;
    if (p & SCE_CTRL_DOWN) moved = nav(s->focus, 0, 1);
    else if (p & SCE_CTRL_UP) {
        moved = nav(s->focus, 0, -1);
        if (moved < 0 && tv) { zone = ZN_TOP; top_sel = tab_index(); return; }
    } else if (p & SCE_CTRL_RIGHT) moved = nav(s->focus, 1, 0);
    else if (p & SCE_CTRL_LEFT) {
        moved = nav(s->focus, -1, 0);
        if (moved < 0 && tv && nfav) { zone = ZN_SIDE; if (side_sel >= nfav) side_sel = 0; return; }
    }
    if (moved >= 0) s->focus = moved;
    if (ncells && (p & BTN_OK)) activate(&cells[s->focus]);
    if (ncells && (p & SCE_CTRL_TRIANGLE)) follow_cell(&cells[s->focus]);

    /* touch */
    if (t && t->dragging) {
        s->scroll -= (float)t->drag_dy;
        s->target = s->scroll;
        follow_touch_scroll = 1;
        clamp_scroll(s);
    }
    if (t && t->tapped) {
        int arg = 0;
        int z = zone_hit(t->tap_x, t->tap_y, &arg);
        if (z == Z_CELL && arg >= 0 && arg < ncells) { s->focus = arg; zone = ZN_MAIN; activate(&cells[arg]); }
        else if (z == Z_TAB) { go_tab(arg); zone = ZN_MAIN; if ((tv ? TV_TABS : HH_TABS)[arg] == P_SEARCH && !search_q[0]) app_ime(IME_SEARCH); }
        else if (z == Z_SIDE) { side_sel = arg; side_activate(arg); }
        else if (z == Z_BACK) { if (!pop_page()) go_tab(0); }
        else if (z == Z_SEARCH) { go_tab(3); app_ime(IME_SEARCH); }
        else if (z == Z_SETTINGS) app_settings();
    }
    keep_visible(s);
}

/* ---------- drawing ---------- */
static void card_stream(const Cell *c, float x, float y, int focused)
{
    KickChannel *k = chan_of(c);
    if (!k) return;
    int tv = tv_mode();
    int w = (int)c->w, th = (int)(c->w * 9 / 16);
    if (!tv) ui_round_rect((int)x, (int)y, w, (int)c->h, 10, focused ? C_PANEL_SEL : C_PANEL);
    draw_picture((int)x, (int)y, w, th, k->thumb, IMG_THUMB, 0);
    int bx = (int)x + 8, by = (int)y + 8;
    draw_live_badge(bx, by, tv ? 0.9f : 1.0f);
    if (k->mature) draw_pill((int)x + w - 44, by, "18+", 0.7f, C_WHITE, RGBA8(0, 0, 0, 170));
    char v[24], vv[40];
    fmt_viewers(k->viewers, v, sizeof v);
    snprintf(vv, sizeof vv, tv ? "%s viewers" : "%s", v);
    int vw = ui_text_w(0.72f, vv) + (tv ? 14 : 26);
    ui_round_rect(bx, (int)y + th - 28, vw, 20, 5, RGBA8(0, 0, 0, 175));
    if (!tv) ui_circle(bx + 10, (int)y + th - 18, 4, LIVE_RED);
    ui_text(bx + (tv ? 7 : 19), (int)y + th - 13, C_WHITE, 0.72f, vv);
    if (focused) draw_focus((int)x, (int)y, w, tv ? th : (int)c->h, 0);

    float ty = y + th;
    if (tv) {
        draw_avatar(x + 15, ty + 22, 14, k->avatar, k->name, k->slug, MASK_BG);
        ui_text_fit((int)x + 36, (int)ty + 19, focused ? KICK_GREEN : C_WHITE, 0.8f, k->title[0] ? k->title : k->name, w - 36);
        ui_text_fit((int)x + 36, (int)ty + 36, C_DIM, 0.74f, k->name, w - 36);
        if (k->category[0]) {
            char cat[40];
            ui_fit_copy(cat, sizeof cat, 0.64f, k->category, w - 52);
            draw_pill((int)x + 36, (int)ty + 42, cat, 0.64f, C_DIM, RGBA8(36, 41, 44, 255));
        }
    } else {
        draw_avatar(x + 24, ty + 29, 17, k->avatar, k->name, k->slug, focused ? MASK_PANEL_SEL : MASK_PANEL);
        ui_text_fit((int)x + 50, (int)ty + 24, C_WHITE, 0.92f, k->title[0] ? k->title : k->name, w - 60);
        char sub[140];
        if (k->category[0]) snprintf(sub, sizeof sub, "%s  -  %s", k->name, k->category);
        else snprintf(sub, sizeof sub, "%s", k->name);
        ui_text_fit((int)x + 50, (int)ty + 46, KICK_GREEN, 0.8f, sub, w - 60);
    }
}

static void card_category(const Cell *c, float x, float y, int focused)
{
    const KickCategory *k = &cats[c->idx];
    int w = (int)c->w, bh = w * 4 / 3;
    draw_picture((int)x, (int)y, w, bh, k->banner, IMG_BANNER, 0);
    if (!img_get(k->banner, IMG_BANNER))
        ui_text_wrap((int)x + 8, (int)y + bh / 2 - 10, C_DIM, 0.8f, k->name, w - 16, 20, 3, 1);
    if (focused) draw_focus((int)x, (int)y, w, bh, 0);
    float sc = tv_mode() ? 0.78f : 0.88f;
    ui_text_fit((int)x, (int)y + bh + 19, focused ? KICK_GREEN : C_WHITE, sc, k->name, w);
    char v[24], vv[40];
    fmt_viewers(k->viewers, v, sizeof v);
    snprintf(vv, sizeof vv, "%s viewers", v);
    ui_text_fit((int)x, (int)y + bh + 38, C_DIM, sc - 0.08f, vv, w);
}

static void card_channel(const Cell *c, float x, float y, int focused)
{
    int w = (int)c->w, h = (int)c->h;
    int tv = tv_mode();
    ui_round_rect((int)x, (int)y, w, h, 10, focused ? C_PANEL_SEL : C_PANEL);
    if (focused) draw_focus((int)x, (int)y, w, h, 0);
    float r = tv ? 19 : 24;
    if (c->type == IT_ADD) {
        ui_circle(x + 12 + r, y + h / 2.0f, r, RGBA8(46, 54, 56, 255));
        vita2d_draw_rectangle(x + 12 + r - 9, y + h / 2.0f - 1.5f, 18, 3, KICK_GREEN);
        vita2d_draw_rectangle(x + 12 + r - 1.5f, y + h / 2.0f - 9, 3, 18, KICK_GREEN);
        int tx = (int)(x + 22 + 2 * r), tw = w - (tx - (int)x) - 8;
        ui_text_fit(tx, (int)(y + h / 2.0f + 2), C_WHITE, tv ? 0.82f : 0.95f, "Add a channel", tw);
        ui_text_fit(tx, (int)(y + h / 2.0f + (tv ? 19 : 23)), C_DIM, tv ? 0.66f : 0.75f, tv ? "by its name" : "by its kick.com name", tw);
        return;
    }
    KickChannel *k = chan_of(c);
    if (!k) return;
    draw_avatar(x + 12 + r, y + h / 2.0f, r, k->avatar, k->name, k->slug, focused ? MASK_PANEL_SEL : MASK_PANEL);
    int tx = (int)(x + 22 + 2 * r), tw = w - (tx - (int)x) - 8;
    ui_text_fit(tx, (int)(y + h / 2.0f - 2), C_WHITE, tv ? 0.82f : 0.95f, k->name, tw);
    const char *sub = k->live == 0 ? "Offline" : k->live < 0 ? "..." : "Live";
    if (k->live == 0 && k->title[0] && !strcmp(k->title, "Channel not found")) sub = k->title;
    ui_text_fit(tx, (int)(y + h / 2.0f + (tv ? 17 : 21)), k->live == 1 ? LIVE_RED : C_DIM, tv ? 0.68f : 0.78f, sub, tw);
    if (fav_index(k->slug) >= 0 && c->src != SRC_FAVS) ui_star(x + w - 14, y + 14, 6, KICK_GREEN);
}

static void fmt_dur(int ms, char *out, int cap)
{
    int t = ms / 1000, h = t / 3600, m = t / 60 % 60, sec = t % 60;
    if (h) snprintf(out, cap, "%d:%02d:%02d", h, m, sec);
    else snprintf(out, cap, "%d:%02d", m, sec);
}

static void card_video(const Cell *c, float x, float y, int focused)
{
    const KickVideo *v = c->src == SRC_VIDS ? &vids[c->idx] : &clipsv[c->idx];
    int tv = tv_mode();
    int w = (int)c->w, th = (int)(c->w * 9 / 16);
    if (!tv) ui_round_rect((int)x, (int)y, w, (int)c->h, 10, focused ? C_PANEL_SEL : C_PANEL);
    draw_picture((int)x, (int)y, w, th, v->thumb, IMG_THUMB, 0);
    char d[24];
    fmt_dur(v->duration_ms, d, sizeof d);
    int dw = ui_text_w(0.72f, d) + 14;
    ui_round_rect((int)x + w - dw - 8, (int)y + th - 28, dw, 20, 5, RGBA8(0, 0, 0, 185));
    ui_text((int)x + w - dw - 1, (int)y + th - 13, C_WHITE, 0.72f, d);
    if (v->is_clip) draw_pill((int)x + 8, (int)y + 8, "CLIP", 0.7f, C_BG, KICK_GREEN);
    if (focused) draw_focus((int)x, (int)y, w, tv ? th : (int)c->h, 0);
    char views[24], sub[140];
    fmt_viewers(v->views, views, sizeof views);
    if (v->is_clip && v->creator[0]) snprintf(sub, sizeof sub, "by %s  -  %s views", v->creator, views);
    else snprintf(sub, sizeof sub, "%s  -  %s views", v->date, views);
    float ty = y + th;
    int pad = tv ? 0 : 12;
    ui_text_fit((int)x + pad, (int)ty + (tv ? 19 : 24), focused && tv ? KICK_GREEN : C_WHITE, tv ? 0.8f : 0.92f, v->title[0] ? v->title : "Untitled", w - 2 * pad);
    ui_text_fit((int)x + pad, (int)ty + (tv ? 37 : 46), C_DIM, tv ? 0.72f : 0.8f, sub, w - 2 * pad);
    if (v->category[0] && tv) draw_pill((int)x, (int)ty + 42, v->category, 0.64f, C_DIM, RGBA8(36, 41, 44, 255));
}

static void card_chanhead(const Cell *c, float x, float y, int focused)
{
    const KickChannel *k = &chanpage;
    int w = (int)c->w, h = (int)c->h;
    ui_round_rect((int)x, (int)y, w, h, 12, focused ? C_PANEL_SEL : C_PANEL);
    if (focused) draw_focus((int)x, (int)y, w, h, 0);
    draw_avatar(x + 46, y + h / 2.0f, 30, k->avatar, k->name, k->slug, focused ? MASK_PANEL_SEL : MASK_PANEL);
    ui_text((int)x + 90, (int)y + 36, C_WHITE, 1.25f, k->name);
    int nx = (int)x + 90 + ui_text_w(1.25f, k->name) + 12;
    if (k->live == 1) {
        nx += draw_live_badge(nx, (int)y + 18, 0.9f) + 8;
        char v[24], vv[40];
        fmt_viewers(k->viewers, v, sizeof v);
        snprintf(vv, sizeof vv, "%s watching", v);
        ui_text(nx, (int)y + 33, C_TEXT, 0.8f, vv);
    } else ui_text(nx, (int)y + 33, C_DIM, 0.85f, k->live == 0 ? "Offline" : "");
    const char *sub = k->live == 1 ? (k->title[0] ? k->title : "") : "Past broadcasts and clips below";
    ui_text_fit((int)x + 90, (int)y + 62, C_DIM, 0.82f, sub, w - 300);
    int following = fav_index(k->slug) >= 0;
    int bw = 150, bx = (int)x + w - bw - 16;
    ui_round_rect(bx, (int)y + h / 2 - 17, bw, 34, 8, following ? RGBA8(40, 46, 48, 255) : KICK_GREEN);
    ui_button(bx + 12, (int)y + h / 2, UI_BTN_TRIANGLE);
    ui_text(bx + 36, (int)y + h / 2 + 6, following ? C_WHITE : C_BG, 0.86f, following ? "Following" : "Follow");
}

static void card_other(const Cell *c, float x, float y, int focused)
{
    int w = (int)c->w, h = (int)c->h;
    if (c->type == IT_SPIN) {
        draw_spinner((int)(x + w / 2), (int)(y + h / 2 + 30), 16);
        ui_text_center((int)(x + w / 2), (int)(y + h / 2 + 80), C_DIM, 0.85f, "Loading...");
        return;
    }
    if (c->type == IT_EMPTY) {
        const char *msg = c->arg == 2 ? "No channels found" : c->arg == 3 ? "No past broadcasts or clips yet" : "Nothing here right now";
        ui_text_center((int)(x + w / 2), (int)(y + 30), C_TEXT, 0.95f, msg);
        const char *why = status_err[0] ? status_err : "Press SQUARE to try again";
        ui_text_wrap((int)x + 40, (int)y + 56, status_err[0] ? C_ERR : C_DIM, 0.8f, why, w - 80, 20, 3, 1);
        return;
    }
    if (c->type == IT_SEARCHBOX) {
        ui_round_rect((int)x, (int)y, w, h, h / 2, focused ? C_PANEL_SEL : C_PANEL);
        if (focused) draw_focus((int)x, (int)y, w, h, 0);
        ui_circle(x + 30, y + h / 2.0f - 2, 9, C_DIM);
        ui_circle(x + 30, y + h / 2.0f - 2, 6, focused ? C_PANEL_SEL : C_PANEL);
        vita2d_draw_line(x + 36, y + h / 2.0f + 4, x + 42, y + h / 2.0f + 10, C_DIM);
        ui_text((int)x + 54, (int)(y + h / 2.0f + 7), search_q[0] ? C_WHITE : C_DIM, 1.0f, search_q[0] ? search_q : "Search channels");
        return;
    }
    /* IT_MORE / IT_LOADMORE: a tile the shape of its neighbours' picture */
    int ph = c->h > c->w * 9 / 16 + M.text_h + 1 ? w * 4 / 3 : w * 9 / 16;
    ui_round_rect((int)x, (int)y, w, ph, 8, focused ? C_PANEL_SEL : C_PANEL);
    if (focused) draw_focus((int)x, (int)y, w, ph, 0);
    ui_text_center((int)(x + w / 2), (int)(y + ph / 2 + 2), focused ? KICK_GREEN : C_WHITE, 0.95f,
                   c->type == IT_LOADMORE ? (job_busy(JOB_CATS_MORE) ? "Loading..." : "Load more") : "Show all");
    if (c->type == IT_MORE) ui_text_center((int)(x + w / 2), (int)(y + ph / 2 + 24), C_DIM, 0.72f,
                                           c->arg == P_BROWSE ? "categories" : c->arg == P_FOLLOWING ? "followed channels" : "live channels");
}

static void draw_cells(void)
{
    PageState *s = &ps[page];
    s->scroll += (s->target - s->scroll) * 0.28f;
    if (s->scroll - s->target < 0.5f && s->target - s->scroll < 0.5f) s->scroll = s->target;
    vita2d_set_clip_rectangle(M.vx, M.vy, M.vx + M.vw, M.vy + M.vh);
    vita2d_enable_clipping();
    float ox = (float)M.vx, oy = (float)M.vy - s->scroll;
    for (int i = 0; i < nheads; i++) {
        float y = oy + heads[i].y + M.head_h - 10;
        if (y < M.vy - 30 || y > M.vy + M.vh + 30) continue;
        ui_text((int)ox + M.margin, (int)y, C_WHITE, tv_mode() ? 1.0f : 1.1f, heads[i].title);
        if (i == 0 && nstack && !tv_mode()) { /* handheld: a back link beside the first title */
            int tw = ui_text_w(1.1f, heads[i].title);
            ui_text((int)ox + M.margin + tw + 16, (int)y, C_DIM, 0.8f, "< back");
            zone_add((int)ox + M.margin + tw + 8, (int)y - 26, 90, 36, Z_BACK, 0);
        }
    }
    int focus_main = !tv_mode() || zone == ZN_MAIN;
    for (int i = 0; i < ncells; i++) {
        const Cell *c = &cells[i];
        float x = ox + c->x, y = oy + c->y;
        if (y + c->h < M.vy - 4 || y > M.vy + M.vh + 4) continue;
        int f = focus_main && i == s->focus;
        if (c->type == IT_STREAM) card_stream(c, x, y, f);
        else if (c->type == IT_CATEGORY) card_category(c, x, y, f);
        else if (c->type == IT_CHANNEL || c->type == IT_ADD) card_channel(c, x, y, f);
        else if (c->type == IT_VIDEO) card_video(c, x, y, f);
        else if (c->type == IT_CHANHEAD) card_chanhead(c, x, y, f);
        else card_other(c, x, y, f);
        float zy0 = y < M.vy ? M.vy : y, zy1 = y + c->h > M.vy + M.vh ? M.vy + M.vh : y + c->h;
        if (zy1 > zy0 && c->type != IT_SPIN) zone_add((int)x, (int)zy0, (int)c->w, (int)(zy1 - zy0), Z_CELL, i);
    }
    vita2d_disable_clipping();
    /* scroll bar */
    if (content_h > M.vh + 4) {
        int bh = (int)(M.vh * M.vh / content_h);
        if (bh < 24) bh = 24;
        int by = M.vy + (int)((M.vh - bh) * (s->scroll / (content_h - M.vh)));
        vita2d_draw_rectangle(M.vx + M.vw - 5, by, 3, bh, RGBA8(83, 252, 24, 140));
    }
}

static const char *status_line(int *err)
{
    static char buf[300];
    *err = 0;
    if (note[0] && now_ms() < note_until) { *err = note_err; return note; }
    if (!wifi_up()) { *err = 1; return "Not connected to Wi-Fi"; }
    if (status_err[0]) { *err = 1; return status_err; }
    const char *r = kick_last_route();
    if (r[0]) { snprintf(buf, sizeof buf, "Connected (%s)", r); return buf; }
    return "";
}

static void hint_bar(int y, int h)
{
    extern int HINT_OK, HINT_BACK;
    vita2d_draw_rectangle(0, y, 960, h, C_SIDE);
    int x = 12, cy = y + h / 2;
    struct { int b; const char *t; } hh[] = { { HINT_OK, "Open" }, { UI_BTN_TRIANGLE, "Follow" }, { UI_BTN_SQUARE, "Refresh" },
                                              { UI_BTN_SELECT, "Channel" }, { UI_BTN_START, "Settings" }, { HINT_BACK, "Back" } };
    int n = (nstack || (tv_mode() && page != P_HOME)) ? 6 : 5;
    for (int i = 0; i < n; i++) {
        x += ui_button(x, cy, hh[i].b) + 5;
        ui_text(x, cy + 6, C_DIM, 0.74f, hh[i].t);
        x += ui_text_w(0.74f, hh[i].t) + 14;
    }
    int err;
    const char *st = status_line(&err);
    if (st[0]) {
        int maxw = 960 - x - 14;
        if (maxw > 60) {
            char b[200];
            ui_fit_copy(b, sizeof b, 0.72f, st, maxw);
            ui_text(948 - ui_text_w(0.72f, b), cy + 6, err ? C_ERR : C_FAINT, 0.72f, b);
        }
    }
}

/* ---------- TV chrome ---------- */
static void tv_topbar(void)
{
    vita2d_draw_rectangle(0, 0, 960, 52, C_SIDE);
    vita2d_draw_rectangle(0, 52, 960, 1, RGBA8(40, 46, 48, 255));
    draw_logo(14, 11, 30);
    ui_text(52, 34, C_WHITE, 1.1f, "Kick");
    ui_text(52 + ui_text_w(1.1f, "Kick") + 1, 34, KICK_GREEN, 1.1f, "Vita");
    int ti = tab_index();
    int x = 210;
    for (int i = 0; i < 3; i++) {
        int w = ui_text_w(0.92f, TV_TAB_NAME[i]);
        int sel = zone == ZN_TOP && top_sel == i;
        if (sel) ui_round_rect(x - 10, 12, w + 20, 30, 6, C_PANEL_SEL);
        ui_text(x, 33, i == ti ? C_WHITE : C_DIM, 0.92f, TV_TAB_NAME[i]);
        if (i == ti) vita2d_draw_rectangle(x, 46, w, 3, KICK_GREEN);
        zone_add(x - 10, 0, w + 20, 52, Z_TAB, i);
        x += w + 32;
    }
    /* search box */
    int sx = 520, sw = 260;
    int ssel = zone == ZN_TOP && top_sel == 3;
    ui_round_rect(sx, 11, sw, 30, 8, ssel ? C_PANEL_SEL : RGBA8(32, 37, 40, 255));
    if (ssel) draw_focus(sx, 11, sw, 30, 0);
    else if (page == P_SEARCH) vita2d_draw_rectangle(sx + 8, 39, sw - 16, 2, KICK_GREEN);
    ui_circle(sx + 18, 25, 6, C_DIM);
    ui_circle(sx + 18, 25, 4, ssel ? C_PANEL_SEL : RGBA8(32, 37, 40, 255));
    vita2d_draw_line(sx + 22, 29, sx + 26, 33, C_DIM);
    char q[80];
    ui_fit_copy(q, sizeof q, 0.82f, search_q[0] ? search_q : "Search", sw - 44);
    ui_text(sx + 34, 32, search_q[0] ? C_WHITE : C_FAINT, 0.82f, q);
    zone_add(sx, 0, sw, 52, Z_SEARCH, 0);
    ui_button(872, 26, UI_BTN_START);
    ui_text(897, 32, C_DIM, 0.74f, "Settings");
    zone_add(870, 0, 90, 52, Z_SETTINGS, 0);
}

static void tv_sidebar(void)
{
    int x0 = 0, y0 = 53, w = 196, h = 544 - 53 - 26;
    vita2d_draw_rectangle(x0, y0, w, h, C_SIDE);
    ui_text(14, y0 + 24, C_FAINT, 0.7f, "FOLLOWED CHANNELS");
    if (favs_st.loading) draw_spinner(180, y0 + 18, 6);
    const int RH = 46, top_y = y0 + 34;
    int rows = (h - 40) / RH;
    if (side_sel < side_scroll) side_scroll = side_sel;
    if (side_sel >= side_scroll + rows) side_scroll = side_sel - rows + 1;
    if (side_scroll > nfav - rows) side_scroll = nfav - rows > 0 ? nfav - rows : 0;
    if (!nfav) {
        ui_text_wrap(14, top_y + 24, C_DIM, 0.72f, "Channels you follow show up here. Press TRIANGLE on any channel, or SELECT on Home to add one by name.", w - 24, 18, 6, 0);
        return;
    }
    for (int r = 0; r < rows && side_scroll + r < nfav; r++) {
        int i = side_scroll + r;
        const KickChannel *k = &favs[i];
        int y = top_y + r * RH;
        int sel = zone == ZN_SIDE && side_sel == i;
        if (sel) { ui_round_rect(6, y, w - 12, RH - 4, 6, C_PANEL_SEL); vita2d_draw_rectangle(6, y + 8, 3, RH - 20, KICK_GREEN); }
        draw_avatar(28, y + RH / 2 - 2, 14, k->avatar, k->name, k->slug, sel ? MASK_PANEL_SEL : MASK_SIDE);
        int live = k->live == 1;
        int maxw = live ? 88 : 140;
        ui_text_fit(50, y + 18, live ? C_WHITE : C_DIM, 0.78f, k->name, maxw);
        ui_text_fit(50, y + 35, C_FAINT, 0.66f, live ? (k->category[0] ? k->category : "Live") : (k->live == 0 ? "Offline" : "..."), 140);
        if (live) {
            char v[16];
            fmt_viewers(k->viewers, v, sizeof v);
            int vw = ui_text_w(0.68f, v);
            ui_circle(w - 22 - vw, y + 13, 4, LIVE_RED);
            ui_text(w - 14 - vw, y + 18, C_TEXT, 0.68f, v);
        }
        zone_add(0, y, w, RH, Z_SIDE, i);
    }
}

/* ---------- handheld chrome ---------- */
static void hh_header(void)
{
    vita2d_draw_rectangle(0, 0, 960, 60, C_SIDE);
    vita2d_draw_rectangle(0, 60, 960, 2, KICK_GREEN_D);
    draw_logo(16, 13, 34);
    ui_text(60, 39, C_WHITE, 1.2f, "Kick");
    ui_text(60 + ui_text_w(1.2f, "Kick") + 1, 39, KICK_GREEN, 1.2f, "Vita");
    int ti = tab_index();
    int total = 0;
    for (int i = 0; i < NTABS; i++) total += ui_text_w(1.0f, HH_TAB_NAME[i]) + 34 + 6;
    int x = 590 - total / 2;
    ui_button(x - 34, 31, UI_BTN_L);
    for (int i = 0; i < NTABS; i++) {
        int w = ui_text_w(1.0f, HH_TAB_NAME[i]) + 34;
        if (i == ti) ui_round_rect(x, 13, w, 36, 18, KICK_GREEN);
        ui_text(x + 17, 37, i == ti ? C_BG : C_DIM, 1.0f, HH_TAB_NAME[i]);
        zone_add(x, 0, w, 62, Z_TAB, i);
        x += w + 6;
    }
    ui_button(x + 4, 31, UI_BTN_R);
    /* settings: a gear-ish dot ring, tappable */
    int gx = 930, gy = 31;
    for (int k = 0; k < 8; k++) {
        float a = k * 0.785398f;
        ui_circle(gx + 11 * __builtin_cosf(a), gy + 11 * __builtin_sinf(a), 3.2f, C_DIM);
    }
    ui_circle(gx, gy, 9, C_DIM);
    ui_circle(gx, gy, 4.5f, C_SIDE);
    zone_add(900, 0, 60, 62, Z_SETTINGS, 0);
}

void views_draw(void)
{
    zones_clear();
    layout();
    vita2d_draw_rectangle(0, 0, 960, 544, C_BG);
    draw_cells();
    if (tv_mode()) {
        tv_topbar();
        tv_sidebar();
        hint_bar(544 - 26, 26);
        if (nstack && page != P_CHANNEL) {   /* a breadcrumb back link */
            ui_text(M.vx + M.vw - 90, M.vy + 22, C_DIM, 0.74f, "< Back (O)");
            zone_add(M.vx + M.vw - 100, M.vy, 100, 34, Z_BACK, 0);
        }
    } else {
        hh_header();
        hint_bar(544 - 30, 30);
    }
}
