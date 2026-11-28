/* KickVita - the watch screen.
 *
 * TV layout (desktop kick.com "theater"): the video at the top left, the chat in a column on the right, the
 * channel's name, title, category and Follow under the video. SQUARE: full screen; R: chat on / off.
 * Handheld layout: the video fills the screen; the chat floats over the right side; a tap (or any button)
 * shows the controls, which can be tapped.
 *
 * Quality: "Auto" plays 720p60 (every picture: the most the Vita's decoder shows smoothly) and steps down when
 * the Wi-Fi cannot keep up; the menu lists the sizes the channel offers. A stream that stops (Kick's links
 * expire, a network hiccup) is opened again with a fresh link. */
#include "watch.h"
#include "app.h"
#include "chat.h"
#include "images.h"
#include "tsplayer.h"
#include "httpio.h"          /* plog */
#include "ui.h"
#include <psp2/ctrl.h>
#include <psp2/power.h>
#include <psp2/kernel/processmgr.h>
#include <stdio.h>
#include <string.h>

static KickChannel ch;
static char playback[KICK_URL_MAX];
/* recorded videos (past broadcasts, clips) */
static int vod;                   /* 1: a recorded video, not live */
static KickVideo video;
static int pos_ms, seek_to = -1;  /* where we are; a seek waiting for the buttons to rest */
static unsigned seek_at, last_tick_ms;
static int paused;
/* chat replies: the message picked with up / down or a tap */
static char sel_id[48], sel_user[40];
static unsigned sel_until;
static int quality;               /* Q_* */
static int auto_cap;              /* Auto: the height it may use now (720, then lower on a weak line) */
static int chat_on, fullscreen, show_stats;
static unsigned osd_until, slow_since, started_at;
static int menu_open, menu_sel;
static int reconnects, reconnecting;
static unsigned retry_at;
static int last_state;

extern unsigned BTN_OK, BTN_BACK;
extern int HINT_OK, HINT_BACK;

static const int AUTO_STEPS[] = { 720, 480, 360, 160 };

static int want_height(void) { return quality == Q_AUTO ? auto_cap : QUALITY_H[quality]; }

static void start_player(void)
{
    tsp_stop();
    tsp_set_options(1, want_height());
    tsp_set_hls_bw(0);
    tsp_set_hls_start(vod ? pos_ms : 0);
    paused = 0;
    plog("watch: %s at %dp (%u-character link)", ch.slug, want_height(), (unsigned)strlen(playback));
    if (tsp_start(playback) != 0) set_note(1, "The player could not start");
    started_at = now_ms();
    slow_since = 0;
    last_state = -1;
}

void watch_begin(const KickChannel *c, const char *pb)
{
    vod = 0;
    sel_id[0] = 0;
    ch = *c;
    snprintf(playback, sizeof playback, "%s", pb);
    quality = settings.quality;
    auto_cap = 720;
    chat_on = settings.chat_on;
    fullscreen = 0;
    show_stats = 0;
    menu_open = 0;
    reconnects = 0;
    reconnecting = 0;
    img_flush();                  /* the video decoder needs the memory; the avatar comes back by itself */
    start_player();
    if (ch.channel_id > 0) chat_start(ch.channel_id);
    if (settings.bridge[0]) post_job(JOB_AUTH, NULL);
    osd_until = now_ms() + 5000;
}

void watch_end(void)
{
    vod = 0;
    chat_stop();
    tsp_stop();
    img_pause(0);
}

/* the sizes the channel offers (from its playlist), as menu entries; [0] is Auto */
static int menu_items(int *heights)
{
    const TspStatus *st = tsp_status();
    int n = 0;
    heights[n++] = 0;
    if (st && st->hls_nv > 0) {
        for (int i = st->hls_nv - 1; i >= 0 && n < 8; i--) {
            int h = st->hls_vh[i];
            if (h <= 0) continue;
            int dup = 0;
            for (int k = 1; k < n; k++) if (heights[k] == h) dup = 1;
            if (!dup) heights[n++] = h;
        }
    }
    if (n == 1) { heights[n++] = 1080; heights[n++] = 720; heights[n++] = 480; heights[n++] = 360; heights[n++] = 160; }
    return n;
}

static int q_for_height(int h)
{
    for (int q = 1; q < NQUALITY; q++) if (QUALITY_H[q] == h) return q;
    return h >= 1080 ? Q_1080 : h >= 720 ? Q_720 : h >= 480 ? Q_480 : h >= 360 ? Q_360 : Q_160;
}

static void pick_quality(int h)
{
    int q = h ? q_for_height(h) : Q_AUTO;
    if (q == quality && (q != Q_AUTO || auto_cap == 720)) { menu_open = 0; return; }
    quality = q;
    auto_cap = 720;
    menu_open = 0;
    start_player();
    if (q == Q_1080) set_note(0, "1080p: the Vita shows 30 of its 60 pictures a second");
    else set_note(0, "Quality: %s", q == Q_AUTO ? "Auto (up to 720p60)" : QUALITY_NAME[q]);
}

static void follow_toggle(void)
{
    char msg[128];
    toggle_fav(&ch, msg, sizeof msg);
    set_note(0, "%s", msg);
}

/* the stream stopped: open the channel again with a fresh link (Kick's links are signed and expire) */
static void vod_tick(const TspStatus *st, unsigned now)
{
    unsigned dt = now - last_tick_ms;
    last_tick_ms = now;
    if (st && st->state == TSP_PLAYING && !paused && !st->buffering && st->shown > 0 && dt < 1000) pos_ms += (int)dt;
    if (video.duration_ms > 0 && pos_ms > video.duration_ms) pos_ms = video.duration_ms;
    if (seek_to >= 0 && now - seek_at > 700) {      /* the buttons rested: jump */
        pos_ms = seek_to;
        seek_to = -1;
        start_player();
        osd_until = now + 3000;
    }
}

static void watch_tick(void)
{
    const TspStatus *st = tsp_status();
    unsigned now = now_ms();
    if (vod) vod_tick(st, now);
    if (reconnecting) {
        if (resolve_done && !strcmp(resolved_slug, ch.slug)) {
            resolve_done = 0;
            reconnecting = 0;
            if (resolve_rc == KICK_OK && resolved.live == 1 && resolved_playback[0]) {
                ch = resolved;
                snprintf(playback, sizeof playback, "%s", resolved_playback);
                start_player();
            } else if (resolve_rc == KICK_OK && resolved.live != 1) {
                set_note(1, "%s ended the stream", ch.name);
                retry_at = 0;
            } else {
                set_note(1, "%s", resolve_err[0] ? resolve_err : "Could not reconnect");
                retry_at = now + 8000;
            }
        }
        return;
    }
    if (!st) return;
    if ((st->state == TSP_ERROR || st->state == TSP_ENDED) && last_state != st->state) {
        plog("watch: player %s (%s), reconnect %d", st->state == TSP_ERROR ? "error" : "ended", st->msg, reconnects);
        retry_at = reconnects < 4 ? now + (reconnects ? 4000 : 1500) : 0;
    }
    last_state = st->state;
    if (vod && st->state == TSP_ENDED) { retry_at = 0; return; }        /* the end of the video */
    if (vod && st->state == TSP_ERROR && retry_at && now >= retry_at) {
        retry_at = 0;
        reconnects++;
        start_player();
        return;
    }
    if ((st->state == TSP_ERROR || st->state == TSP_ENDED) && retry_at && now >= retry_at) {
        retry_at = 0;
        reconnects++;
        reconnecting = 1;
        resolve_done = 0;
        post_job(JOB_RESOLVE, ch.slug);
        return;
    }
    if (st->state == TSP_PLAYING && st->shown > 100) reconnects = 0;
    /* Auto: a line that cannot carry this size for a while -> one size down */
    if (quality == Q_AUTO && st->state == TSP_PLAYING && now - started_at > 8000) {
        if (st->slow_network) {
            if (!slow_since) slow_since = now;
            if (now - slow_since > 5000) {
                int k = 0;
                while (k < 3 && AUTO_STEPS[k] >= auto_cap) k++;
                if (AUTO_STEPS[k] < auto_cap) {
                    auto_cap = AUTO_STEPS[k];
                    set_note(0, "Weak Wi-Fi: switched to %dp", auto_cap);
                    start_player();
                }
                slow_since = 0;
            }
        } else slow_since = 0;
    }
}

/* write a chat message (the keyboard; main.c sends what comes back) */
static void say(void)
{
    if (vod) { set_note(0, "Chat is for live streams"); return; }
    if (!chat_on) chat_on = 1;
    if (!auth.signed_in) {
        set_note(1, "Sign in first: Settings > Kick account");
        post_job(JOB_AUTH, NULL);
        return;
    }
    app_ime(IME_CHAT);
}

void watch_channel(char *slug, int scap, long long *uid)
{
    snprintf(slug, scap, "%s", ch.slug);
    *uid = ch.user_id;
}

/* the message being answered ("" = none) and its author */
void watch_reply_to(char *id, int icap, char *user, int ucap)
{
    snprintf(id, icap, "%s", sel_id[0] && now_ms() <= sel_until + 60000 ? sel_id : "");
    snprintf(user, ucap, "%s", id[0] ? sel_user : "");
}

void watch_reply_done(void) { sel_id[0] = 0; }

/* up / down through the chat: dir -1 older, +1 newer */
static void chat_select(int dir)
{
    static ChatLine lines[40];
    int n = chat_snapshot(lines, 40);
    if (!n) return;
    int cur = -1;
    for (int i = 0; i < n; i++) if (sel_id[0] && !strcmp(lines[i].id, sel_id)) cur = i;
    int k = cur < 0 ? (dir < 0 ? n - 1 : -1) : cur + dir;
    if (k >= n || (cur < 0 && dir > 0)) { sel_id[0] = 0; return; }   /* past the newest: no pick */
    if (k < 0) k = 0;
    if (!lines[k].id[0]) return;
    snprintf(sel_id, sizeof sel_id, "%s", lines[k].id);
    snprintf(sel_user, sizeof sel_user, "%s", lines[k].user);
    sel_until = now_ms() + 10000;
}

static ChatLine shown_lines[40];   /* what the chat drew last (taps pick from it) */
static int nshown;

static void chat_pick_index(int i)
{
    if (i < 0 || i >= nshown || !shown_lines[i].id[0]) return;
    if (!strcmp(sel_id, shown_lines[i].id)) { say(); return; }     /* a second tap: answer it */
    snprintf(sel_id, sizeof sel_id, "%s", shown_lines[i].id);
    snprintf(sel_user, sizeof sel_user, "%s", shown_lines[i].user);
    sel_until = now_ms() + 10000;
}

int watch_input(unsigned p, const Touch *t)
{
    if (chat_send_done) {
        chat_send_done = 0;
        if (chat_send_ok) { set_note(0, "Message sent"); chat_poke(); }
        else set_note(1, "%s", chat_send_err[0] ? chat_send_err : "The message was not sent");
    }
    int tv = tv_mode();
    watch_tick();
    if (p) osd_until = now_ms() + 4000;

    if (menu_open) {
        int hs[8];
        int n = menu_items(hs);
        if (p & SCE_CTRL_DOWN) menu_sel = (menu_sel + 1) % n;
        if (p & SCE_CTRL_UP) menu_sel = (menu_sel + n - 1) % n;
        if (p & BTN_OK) pick_quality(hs[menu_sel]);
        if (p & (BTN_BACK | SCE_CTRL_TRIANGLE)) menu_open = 0;
        if (t && t->tapped) {
            int arg = 0, z = zone_hit(t->tap_x, t->tap_y, &arg);
            if (z == Z_P_QITEM && arg < n) pick_quality(hs[arg]);
            else menu_open = 0;
        }
        return 0;
    }
    if (sel_id[0] && now_ms() > sel_until) sel_id[0] = 0;
    if ((p & BTN_BACK) && sel_id[0]) { sel_id[0] = 0; p &= ~BTN_BACK; }
    if (p & BTN_BACK) return 1;
    if (vod) {
        int step = 0;
        if (p & SCE_CTRL_RIGHT) step = 30000;
        if (p & SCE_CTRL_LEFT) step = -30000;
        if (p & SCE_CTRL_UP) step = 300000;
        if (p & SCE_CTRL_DOWN) step = -300000;
        if (step) {
            int base = seek_to >= 0 ? seek_to : pos_ms;
            base += step;
            if (base < 0) base = 0;
            if (video.duration_ms > 0 && base > video.duration_ms - 5000) base = video.duration_ms > 5000 ? video.duration_ms - 5000 : 0;
            seek_to = base;
            seek_at = now_ms();
            osd_until = now_ms() + 4000;
        }
        if (p & BTN_OK) { paused = !paused; tsp_pause(paused); osd_until = now_ms() + 4000; }
    } else if (chat_on && (p & (SCE_CTRL_UP | SCE_CTRL_DOWN))) {
        chat_select(p & SCE_CTRL_UP ? -1 : 1);
    }
    if (p & SCE_CTRL_TRIANGLE) { menu_open = 1; menu_sel = 0; }
    if (p & SCE_CTRL_START) follow_toggle();
    if (p & SCE_CTRL_SELECT) show_stats = !show_stats;
    if (p & SCE_CTRL_LTRIGGER) say();
    if (tv) {
        if (p & SCE_CTRL_SQUARE) fullscreen = !fullscreen;
        if (p & SCE_CTRL_RTRIGGER) chat_on = !chat_on;
    } else {
        if (p & SCE_CTRL_SQUARE) chat_on = !chat_on;
    }
    if (t && t->tapped) {
        int arg = 0, z = zone_hit(t->tap_x, t->tap_y, &arg);
        int osd = now_ms() < osd_until;
        switch (z) {
        case Z_P_BACK: if (osd || tv) return 1; break;
        case Z_P_CHAT: if (osd || tv) chat_on = !chat_on; break;
        case Z_P_QUALITY: if (osd || tv) { menu_open = 1; menu_sel = 0; } break;
        case Z_P_FOLLOW: if (osd || tv) follow_toggle(); break;
        case Z_P_FULL: fullscreen = !fullscreen; break;
        case Z_P_SAY: say(); break;
        case Z_P_MSG: chat_pick_index(arg); break;
        case Z_P_PAUSE: if (vod) { paused = !paused; tsp_pause(paused); } break;
        case Z_P_SEEK:
            if (video.duration_ms > 0) {
                seek_to = (int)((long long)video.duration_ms * arg / 1000);
                seek_at = now_ms();
            }
            break;
        default: break;
        }
        osd_until = osd && z == Z_P_VIDEO ? 0 : now_ms() + 4000;
    }
    static unsigned last_tick;
    if (now_ms() - last_tick > 5000) { sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DISABLE_AUTO_SUSPEND); last_tick = now_ms(); }
    return 0;
}

/* ---------- drawing ---------- */
static void draw_video(int ax, int ay, int aw, int ah)
{
    const TspStatus *st = tsp_status();
    int w = 0, h = 0;
    vita2d_texture *tx = tsp_frame(&w, &h);
    vita2d_draw_rectangle(ax, ay, aw, ah, RGBA8(0, 0, 0, 255));
    if (tx && w > 0 && h > 0) {
        int fields = st ? st->fields : 0;
        float sh = fields == 1 ? h / 2.0f : (float)h;
        float sx = (float)aw / w, sy = ah / sh, s = sx < sy ? sx : sy;
        float x0 = ax + (aw - w * s) / 2, y0 = ay + (ah - sh * s) / 2;
        if (fields == 1) vita2d_draw_texture_part_scale(tx, x0, y0, 0, 0, w, h / 2.0f, s, s * 2);
        else vita2d_draw_texture_part_scale(tx, x0, y0, 0, 0, w, h, s, s);
    }
    const char *msg = NULL;
    int err = 0;
    if (reconnecting || retry_at) msg = "Reconnecting...";
    else if (!st || st->state == TSP_IDLE) msg = "Starting...";
    else if (st->state == TSP_CONNECTING) msg = "Connecting...";
    else if (st->state == TSP_WAIT_KEY) msg = "Waiting for the picture...";
    else if (st->state == TSP_ERROR) { msg = st->msg[0] ? st->msg : "Playback error"; err = 1; }
    else if (st->state == TSP_ENDED) msg = "The stream ended";
    else if (st->buffering) msg = "Buffering...";
    if (msg) {
        int cx = ax + aw / 2, cy = ay + ah / 2;
        if (!err) draw_spinner(cx, cy - 18, 20);
        ui_text_center(cx, cy + 30, err ? C_ERR : C_TEXT, 1.0f, msg);
        if (err && !retry_at) ui_text_center(cx, cy + 56, C_DIM, 0.82f, "TRIANGLE: another quality   O: back");
    }
    zone_add(ax, ay, aw, ah, Z_P_VIDEO, 0);
}

/* ---------- chat with emotes ---------- */
typedef struct { short line, x, w; char kind; char s[100]; char id[24]; } Piece;   /* kind 0 name, 1 word, 2 emote */
#define MAXP 72

/* places a message's name, words and emotes in lines maxw wide; returns the number of lines (<= maxl) */
static int layout_msg(const ChatLine *l, float sc, int maxw, int eh, Piece *p, int *np, int maxl)
{
    int n = 0, line = 0, x = 0;
    int sp = ui_text_w(sc, " ") + 1;
    char nm[64];
    snprintf(nm, sizeof nm, "%s:", l->user);
    p[n].kind = 0; snprintf(p[n].s, sizeof p[n].s, "%s", nm); p[n].w = (short)ui_text_w(sc, nm); p[n].line = 0; p[n].x = 0; p[n].id[0] = 0;
    x = p[n].w + sp;
    n++;
    const char *t = l->text;
    while (*t && n < MAXP) {
        while (*t == ' ') t++;
        if (!*t) break;
        Piece *q = &p[n];
        q->id[0] = 0;
        int tl = 0;
        char name[64];
        if (kick_emote_at(t, q->id, sizeof q->id, name, sizeof name, &tl)) {
            q->kind = 2;
            snprintf(q->s, sizeof q->s, "%s", name);
            q->w = (short)(eh + 2);
            t += tl;
        } else {
            const char *e = t;
            while (*e && *e != ' ' && strncmp(e, "[emote:", 7)) e++;
            if (e == t) e++;                              /* a "[" that is not an emote */
            int len = (int)(e - t);
            if (len > 98) len = 98;
            q->kind = 1;
            snprintf(q->s, sizeof q->s, "%.*s", len, t);
            q->w = (short)ui_text_w(sc, q->s);
            if (q->w > maxw) { char cut[100]; ui_fit_copy(cut, sizeof cut, sc, q->s, maxw); snprintf(q->s, sizeof q->s, "%s", cut); q->w = (short)ui_text_w(sc, q->s); }
            t = e;
        }
        if (x > 0 && x + q->w > maxw) {
            if (line + 1 >= maxl) {                       /* out of lines: an ellipsis, and stop */
                if (n > 0 && p[n - 1].kind == 1 && p[n - 1].w + ui_text_w(sc, "...") < maxw - p[n - 1].x) strcat(p[n - 1].s, "...");
                break;
            }
            line++;
            x = 0;
        }
        q->line = (short)line;
        q->x = (short)x;
        x += q->w + (q->kind == 2 ? 2 : sp);
        n++;
    }
    *np = n;
    return line + 1;
}

static void emote_url(const char *id, char *out, int cap) { snprintf(out, cap, "https://files.kick.com/emotes/%s/fullsize", id); }

static void draw_piece(const Piece *q, int x, int ly, int lh, int eh, float sc, unsigned name_col, int shadow)
{
    int base = ly + (int)(lh * 0.74f);
    if (q->kind == 2) {
        char url[96];
        emote_url(q->id, url, sizeof url);
        vita2d_texture *t = img_get(url, IMG_EMOTE);
        int ey = ly + (lh - eh) / 2;
        if (t) {
            float tw = (float)vita2d_texture_get_width(t), th = (float)vita2d_texture_get_height(t);
            float k = eh / th;
            float w = tw * k;
            if (w > eh * 2) { k = eh * 2 / tw; w = eh * 2; }
            vita2d_draw_texture_scale(t, x + (eh - (w > eh ? eh : w)) / 2, ey + (eh - th * k) / 2, k, k);
        } else {
            ui_round_rect(x, ey, eh, eh, 4, RGBA8(255, 255, 255, 28));
        }
        return;
    }
    if (shadow) ui_text(x + 1, base + 1, RGBA8(0, 0, 0, 210), sc, q->s);
    ui_text(x, base, q->kind == 0 ? name_col : C_TEXT, sc, q->s);
}

/* the message box under the chat */
static void draw_say_box(int x, int y, int w, int h)
{
    int signed_in = auth.signed_in;
    ui_round_rect(x, y, w, h, 8, signed_in ? RGBA8(36, 42, 45, 255) : RGBA8(30, 34, 36, 230));
    int bx = x + 10;
    bx += ui_button(bx, y + h / 2, UI_BTN_L) + 8;
    char t[96];
    if (signed_in && sel_id[0]) snprintf(t, sizeof t, "Reply to %s", sel_user);
    else if (signed_in) snprintf(t, sizeof t, "Send a message as %s", auth.username);
    else snprintf(t, sizeof t, "Sign in to chat (Settings > Kick account)");
    ui_text_fit(bx, y + h / 2 + 6, signed_in ? C_DIM : C_FAINT, 0.74f, t, w - (bx - x) - 8);
    zone_add(x, y, w, h, Z_P_SAY, 0);
}

static void draw_chat(int x, int y, int w, int h, float sc, int panel)
{
    if (panel) vita2d_draw_rectangle(x, y, w, h, C_SIDE);
    else vita2d_draw_rectangle(x, y, w, h, RGBA8(0, 0, 0, 120));
    int eh = (int)(28 * sc), lh = eh + 2;
    if (panel) {
        ui_text(x + 12, y + 24, C_FAINT, 0.72f, "STREAM CHAT");
        vita2d_draw_rectangle(x, y + 34, w, 1, RGBA8(40, 46, 48, 255));
    }
    const int say_h = 32;
    draw_say_box(x + 8, y + h - say_h - 8, w - 16, say_h);
    ChatLine *lines = shown_lines;
    static Piece pieces[MAXP];
    int n = chat_snapshot(lines, 40);
    nshown = n;
    int top_y = y + (panel ? 40 : 6), by = y + h - say_h - 14, maxw = w - 20;
    vita2d_set_clip_rectangle(x, top_y, x + w, by + 2);
    vita2d_enable_clipping();
    for (int i = n - 1; i >= 0 && by > top_y; i--) {
        int np = 0;
        int nl = layout_msg(&lines[i], sc, maxw, eh, pieces, &np, 4);
        int ly0 = by - nl * lh;
        if (sel_id[0] && !strcmp(lines[i].id, sel_id)) {
            ui_round_rect(x + 4, ly0 - 2, w - 8, nl * lh + 4, 6, RGBA8(83, 252, 24, 50));
            vita2d_draw_rectangle(x + 4, ly0, 3, nl * lh, KICK_GREEN);
        }
        zone_add(x, ly0 < top_y ? top_y : ly0, w, ly0 + nl * lh - (ly0 < top_y ? top_y : ly0), Z_P_MSG, i);
        unsigned c = lines[i].color;
        unsigned col = c ? RGBA8((c >> 16) & 255, (c >> 8) & 255, c & 255, 255) : KICK_GREEN;
        for (int k = 0; k < np; k++) draw_piece(&pieces[k], x + 10 + pieces[k].x, ly0 + pieces[k].line * lh, lh, eh, sc, col, !panel);
        by = ly0 - 3;
    }
    vita2d_disable_clipping();
    if (n == 0) {
        char st[128];
        chat_status(st, sizeof st);
        ui_text_wrap(x + 12, top_y + 24, C_DIM, 0.8f, st[0] ? st : "Loading chat...", maxw, 20, 4, 0);
    }
}

static void quality_text(char *out, int cap)
{
    const TspStatus *st = tsp_status();
    int cur = st && st->hls_h > 0 ? st->hls_h : 0;
    int fps = st ? (st->fps10 + 5) / 10 : 0;
    if (quality == Q_AUTO) snprintf(out, cap, cur ? "Auto (%dp%s)" : "Auto", cur, fps >= 48 ? "60" : "");
    else if (cur) snprintf(out, cap, "%dp%s", cur, fps >= 48 ? "60" : "");
    else snprintf(out, cap, "%s", QUALITY_NAME[quality]);
}

static void draw_menu(void)
{
    int hs[8];
    int n = menu_items(hs);
    if (menu_sel >= n) menu_sel = 0;
    const TspStatus *st = tsp_status();
    int cur = st ? st->hls_h : 0;
    int w = 420, ih = 40, h = 56 + n * ih + 12;
    int x = (960 - w) / 2, y = (544 - h) / 2;
    vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(0, 0, 0, 120));
    ui_round_rect(x, y, w, h, 14, C_PANEL);
    ui_text(x + 20, y + 36, C_WHITE, 1.05f, "Video quality");
    for (int i = 0; i < n; i++) {
        int iy = y + 52 + i * ih;
        int sel = i == menu_sel;
        if (sel) ui_round_rect(x + 10, iy, w - 20, ih - 4, 8, C_PANEL_SEL);
        char t[64];
        if (hs[i] == 0) snprintf(t, sizeof t, "Auto  -  best for the Vita (up to 720p60)");
        else if (hs[i] >= 1080) snprintf(t, sizeof t, "%dp  -  shown at 30 fps", hs[i]);
        else if (hs[i] == 720) snprintf(t, sizeof t, "720p60");
        else snprintf(t, sizeof t, "%dp", hs[i]);
        int chosen = hs[i] == 0 ? quality == Q_AUTO : (quality != Q_AUTO && QUALITY_H[quality] == hs[i]);
        ui_text(x + 26, iy + 25, sel ? KICK_GREEN : C_TEXT, 0.9f, t);
        if (chosen) ui_check(x + w - 34, iy + 18, 7, KICK_GREEN);
        else if (hs[i] && hs[i] == cur) ui_circle(x + w - 34, iy + 18, 4, C_DIM);
        zone_add(x + 10, iy, w - 20, ih - 4, Z_P_QITEM, i);
    }
}

static void draw_stats(int x, int y)
{
    const TspStatus *st = tsp_status();
    if (!st) return;
    char s[4][160];
    snprintf(s[0], sizeof s[0], "%dx%d  %d.%d fps   shown %u  dropped %u  skipped %u", st->width, st->height, st->fps10 / 10, st->fps10 % 10,
             (unsigned)st->shown, (unsigned)st->dropped, (unsigned)st->skipped);
    snprintf(s[1], sizeof s[1], "network %u kB/s   stream needs %u kB/s%s", st->net_kbs, st->need_kbs, st->slow_network ? "   (line too slow)" : "");
    snprintf(s[2], sizeof s[2], "audio %d Hz %dch   reconnects %u%s", st->audio_rate, st->audio_ch, (unsigned)st->reconnects,
             st->decoder_slow ? "   decoder at its limit" : "");
    snprintf(s[3], sizeof s[3], "lists via %s   auto cap %dp", kick_last_route()[0] ? kick_last_route() : "-", auto_cap);
    vita2d_draw_rectangle(x, y, 560, 104, RGBA8(0, 0, 0, 190));
    for (int i = 0; i < 4; i++) ui_text(x + 10, y + 22 + i * 24, KICK_GREEN, 0.78f, s[i]);
}

static void draw_note(int cx, int y)
{
    if (!note[0] || now_ms() >= note_until) return;
    int nw = ui_text_w(0.9f, note) + 30;
    ui_round_rect(cx - nw / 2, y, nw, 34, 17, RGBA8(0, 0, 0, 210));
    ui_text_center(cx, y + 23, note_err ? C_ERR : C_WHITE, 0.9f, note);
}

static int hint(int x, int cy, int btn, const char *t, unsigned col, float sc)
{
    x += ui_button(x, cy, btn) + 5;
    ui_text(x, cy + 6, col, sc, t);
    return x + ui_text_w(sc, t) + 16;
}


/* ---------- recorded videos: time and the seek bar ---------- */
static void fmt_time(int ms, char *out, int cap)
{
    int t = ms / 1000, h = t / 3600, m = t / 60 % 60, sec = t % 60;
    if (h) snprintf(out, cap, "%d:%02d:%02d", h, m, sec);
    else snprintf(out, cap, "%d:%02d", m, sec);
}

static void draw_seekbar(int x, int y, int w)
{
    int dur = video.duration_ms > 0 ? video.duration_ms : 1;
    int shown = seek_to >= 0 ? seek_to : pos_ms;
    char a[16], b[16], t[48];
    fmt_time(shown, a, sizeof a);
    fmt_time(video.duration_ms, b, sizeof b);
    snprintf(t, sizeof t, "%s / %s", a, b);
    int tw = ui_text_w(0.78f, t);
    int bx = x, bw = w - tw - 20;
    ui_round_rect(bx, y - 3, bw, 6, 3, RGBA8(255, 255, 255, 60));
    int fill = (int)((long long)bw * (pos_ms > dur ? dur : pos_ms) / dur);
    ui_round_rect(bx, y - 3, fill > 6 ? fill : 6, 6, 3, KICK_GREEN);
    int kx = bx + (int)((long long)bw * (shown > dur ? dur : shown) / dur);
    ui_circle(kx, y, seek_to >= 0 ? 9 : 7, seek_to >= 0 ? C_WHITE : KICK_GREEN);
    ui_text(x + w - tw, y + 6, seek_to >= 0 ? C_WHITE : C_TEXT, 0.78f, t);
    for (int k = 0; k < 40; k++)       /* tap anywhere on the bar */
        zone_add(bx + bw * k / 40, y - 16, bw / 40 + 1, 32, Z_P_SEEK, (k * 1000 + 500) / 40);
    if (paused) {
        ui_circle(480, 250, 36, RGBA8(0, 0, 0, 160));
        vita2d_draw_rectangle(466, 232, 9, 36, C_WHITE);
        vita2d_draw_rectangle(485, 232, 9, 36, C_WHITE);
    }
}

static int vod_badge(int x, int y)
{
    return draw_pill(x, y, video.is_clip ? "CLIP" : "VOD", 0.72f, C_BG, KICK_GREEN);
}

static void draw_tv(void)
{
    int following = fav_index(ch.slug) >= 0;
    char v[24], q[48];
    fmt_viewers(ch.viewers, v, sizeof v);
    quality_text(q, sizeof q);
    if (fullscreen) {
        draw_video(0, 0, 960, 544);
        int osd = now_ms() < osd_until;
        if (chat_on) draw_chat(660, osd ? 56 : 0, 300, osd ? 544 - 56 - 30 : 544, 0.8f, 0);   /* clear of the bars */
        if (osd) {
            vita2d_draw_rectangle(0, 0, 960, 56, RGBA8(0, 0, 0, 160));
            draw_avatar(30, 28, 18, ch.avatar, ch.name, ch.slug, MASK_BLACK);
            ui_text(58, 25, C_WHITE, 0.95f, ch.name);
            if (vod) vod_badge(66 + ui_text_w(0.95f, ch.name), 9);
            ui_text_fit(58, 46, C_DIM, 0.78f, vod ? video.title : ch.title, 700);
            ui_text(940 - ui_text_w(0.8f, q), 28, KICK_GREEN, 0.8f, q);
            vita2d_draw_rectangle(0, 514, 960, 30, RGBA8(0, 0, 0, 160));
            if (vod) { vita2d_draw_rectangle(0, 470, 960, 44, RGBA8(0, 0, 0, 160)); draw_seekbar(20, 492, 920); }
            int x = 12;
            x = hint(x, 529, HINT_BACK, "Back", C_TEXT, 0.74f);
            x = hint(x, 529, UI_BTN_SQUARE, "Theater mode", C_TEXT, 0.74f);
            if (vod) { x = hint(x, 529, HINT_OK, paused ? "Play" : "Pause", C_TEXT, 0.74f); x = hint(x, 529, UI_BTN_LEFTRIGHT, "-/+30 s", C_TEXT, 0.74f); }
            else x = hint(x, 529, UI_BTN_R, chat_on ? "Hide chat" : "Chat", C_TEXT, 0.74f);
            x = hint(x, 529, UI_BTN_TRIANGLE, "Quality", C_TEXT, 0.74f);
            hint(x, 529, UI_BTN_START, following ? "Unfollow" : "Follow", C_TEXT, 0.74f);
        }
        draw_note(480, 460);
        if (show_stats) draw_stats(16, 70);
        if (menu_open) draw_menu();
        return;
    }
    /* theater */
    const int VW = chat_on ? 704 : 960, VH = chat_on ? 396 : 420;
    vita2d_draw_rectangle(0, 0, 960, 544, C_BG);
    draw_video(chat_on ? 0 : (960 - 747) / 2, 0, chat_on ? VW : 747, VH);
    if (chat_on) draw_chat(704, 0, 256, 544, 0.76f, 1);
    int iy = VH;
    int iw = chat_on ? 704 : 960;
    draw_avatar(42, iy + 44, 26, ch.avatar, ch.name, ch.slug, MASK_BG);
    vita2d_draw_rectangle(16, iy + 74, 52, 2, vod ? KICK_GREEN : LIVE_RED);
    ui_text(80, iy + 34, C_WHITE, 1.15f, ch.name);
    int nx = 80 + ui_text_w(1.15f, ch.name) + 10;
    char vv[60];
    if (vod) {
        nx += vod_badge(nx, iy + 18) + 10;
        char vw[24];
        fmt_viewers(video.views, vw, sizeof vw);
        snprintf(vv, sizeof vv, "%s  -  %s views", video.is_clip && video.creator[0] ? video.creator : video.date, vw);
        ui_text(nx, iy + 33, C_DIM, 0.8f, vv);
    } else {
        nx += draw_live_badge(nx, iy + 18, 0.9f) + 10;
        ui_circle(nx + 4, iy + 28, 4, LIVE_RED);
        snprintf(vv, sizeof vv, "%s watching", v);
        ui_text(nx + 14, iy + 33, C_TEXT, 0.8f, vv);
    }
    ui_text_fit(80, iy + 58, C_TEXT, 0.88f, vod ? video.title : ch.title, iw - 300);
    const char *cat = vod ? video.category : ch.category;
    if (cat[0]) draw_pill(80, iy + 68, cat, 0.72f, KICK_GREEN, RGBA8(30, 42, 30, 255));
    if (vod) draw_seekbar(16, VH - 14, (chat_on ? 704 : 960) - 32);
    /* Follow and quality buttons on the right */
    int bx = iw - 200;
    ui_round_rect(bx, iy + 14, 184, 34, 8, following ? C_PANEL : KICK_GREEN);
    ui_button(bx + 14, iy + 31, UI_BTN_START);
    ui_text(bx + 38, iy + 37, following ? C_WHITE : C_BG, 0.9f, following ? "Following" : "Follow");
    zone_add(bx, iy + 14, 184, 34, Z_P_FOLLOW, 0);
    ui_round_rect(bx, iy + 56, 184, 34, 8, C_PANEL);
    ui_button(bx + 14, iy + 73, UI_BTN_TRIANGLE);
    ui_text_fit(bx + 38, iy + 79, C_WHITE, 0.82f, q, 140);
    zone_add(bx, iy + 56, 184, 34, Z_P_QUALITY, 0);
    int x = 14, hy = 544 - 15;
    x = hint(x, hy, HINT_BACK, "Back", C_DIM, 0.72f);
    x = hint(x, hy, UI_BTN_SQUARE, "Full screen", C_DIM, 0.72f);
    if (vod) {
        x = hint(x, hy, HINT_OK, paused ? "Play" : "Pause", C_DIM, 0.72f);
        x = hint(x, hy, UI_BTN_LEFTRIGHT, "-/+30 s", C_DIM, 0.72f);
        x = hint(x, hy, UI_BTN_UPDOWN, "-/+5 min", C_DIM, 0.72f);
    } else {
        x = hint(x, hy, UI_BTN_R, chat_on ? "Hide chat" : "Show chat", C_DIM, 0.72f);
        x = hint(x, hy, UI_BTN_L, sel_id[0] ? "Reply" : "Chat", C_DIM, 0.72f);
        x = hint(x, hy, UI_BTN_UPDOWN, "Pick message", C_DIM, 0.72f);
    }
    hint(x, hy, UI_BTN_SELECT, "Stats", C_DIM, 0.72f);
    draw_note(iw / 2, VH - 50);
    if (show_stats) draw_stats(10, 10);
    if (menu_open) draw_menu();
}

static void draw_handheld(void)
{
    int following = fav_index(ch.slug) >= 0;
    draw_video(0, 0, 960, 544);
    int osd = now_ms() < osd_until;
    if (chat_on) draw_chat(640, osd ? 70 : 0, 320, osd ? 544 - 70 - 70 : 544, 0.82f, 0);
    if (osd) {
        vita2d_draw_rectangle(0, 0, 960, 70, RGBA8(0, 0, 0, 170));
        /* back arrow */
        ui_circle(34, 35, 22, RGBA8(255, 255, 255, 30));
        ui_fill_triangle(26, 35, 40, 24, 40, 46, C_WHITE);
        zone_add(0, 0, 70, 70, Z_P_BACK, 0);
        draw_avatar(96, 35, 20, ch.avatar, ch.name, ch.slug, MASK_BLACK);
        ui_text(126, 30, C_WHITE, 1.0f, ch.name);
        int nx = 126 + ui_text_w(1.0f, ch.name) + 10;
        char v[24];
        if (vod) { nx += vod_badge(nx, 13) + 8; fmt_viewers(video.views, v, sizeof v); strcat(v, " views"); }
        else { nx += draw_live_badge(nx, 14, 0.85f) + 8; fmt_viewers(ch.viewers, v, sizeof v); }
        ui_text(nx, 29, C_TEXT, 0.8f, v);
        ui_text_fit(126, 54, C_DIM, 0.8f, vod ? video.title : ch.title, 800);
        /* bottom buttons, tappable */
        vita2d_draw_rectangle(0, 474, 960, 70, RGBA8(0, 0, 0, 170));
        if (vod) { vita2d_draw_rectangle(0, 424, 960, 50, RGBA8(0, 0, 0, 150)); draw_seekbar(24, 450, 912); }
        char q[48];
        quality_text(q, sizeof q);
        struct { int z, btn; const char *t; } b[] = {
            { vod ? Z_P_PAUSE : Z_P_CHAT, vod ? HINT_OK : UI_BTN_SQUARE, vod ? (paused ? "Play" : "Pause") : chat_on ? "Hide chat" : "Chat" },
            { Z_P_QUALITY, UI_BTN_TRIANGLE, q },
            { Z_P_FOLLOW, UI_BTN_START, following ? "Following" : "Follow" },
            { Z_P_BACK, HINT_BACK, "Back" } };
        int x = 20;
        for (int i = 0; i < 4; i++) {
            int w = ui_text_w(0.9f, b[i].t) + 62;
            ui_round_rect(x, 488, w, 42, 21, i == 2 && !following ? KICK_GREEN : RGBA8(255, 255, 255, 34));
            ui_button(x + 16, 509, b[i].btn);
            ui_text(x + 42, 515, i == 2 && !following ? C_BG : C_WHITE, 0.9f, b[i].t);
            zone_add(x, 482, w, 54, b[i].z, 0);
            x += w + 14;
        }
    }
    draw_note(chat_on ? 320 : 480, 420);
    if (show_stats) draw_stats(16, 80);
    if (menu_open) draw_menu();
}

void watch_draw(void)
{
    zones_clear();
    if (tv_mode()) draw_tv();
    else draw_handheld();
}

void watch_begin_video(const KickVideo *v, const KickChannel *c)
{
    vod = 1;
    video = *v;
    ch = *c;
    snprintf(playback, sizeof playback, "%s", v->source);
    pos_ms = 0;
    seek_to = -1;
    quality = settings.quality;
    auto_cap = 720;
    chat_on = 0;                  /* (no chat replay for recordings) */
    fullscreen = 0;
    show_stats = 0;
    menu_open = 0;
    reconnects = 0;
    reconnecting = 0;
    sel_id[0] = 0;
    img_flush();
    start_player();
    last_tick_ms = now_ms();
    osd_until = now_ms() + 5000;
}
