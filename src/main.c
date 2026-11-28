/* KickVita - an unofficial Kick.com client for the PlayStation Vita / PS TV.
 * main.c: start-up, the frame loop, the keyboard, Settings, and opening a channel. */
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/ctrl.h>
#include <psp2/sysmodule.h>
#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <psp2/net/http.h>
#include <psp2/io/stat.h>
#include <psp2/apputil.h>
#include <psp2/system_param.h>
#include <psp2/ime_dialog.h>
#include <psp2/common_dialog.h>
#include <psp2/power.h>
#include <vita2d.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "gfx.h"
#include "views.h"
#include "watch.h"
#include "images.h"
#include "chat.h"
#include "tsplayer.h"
#include "curlio.h"
#include "httpio.h"
#include "player.h"
#include "ui.h"
#include "lang.h"
#include "account.h"
#include "setup_server.h"
#include "qrcodegen.h"

#define NET_POOL_SIZE  (4 * 1024 * 1024)
int _newlib_heap_size_user = 96 * 1024 * 1024;     /* like Vita IPTV: leaves room for the decoders and the GPU */
extern int sceSslInit(unsigned int poolSize);

/* the confirm / back buttons (O confirms on Japanese consoles) */
unsigned BTN_OK = SCE_CTRL_CROSS, BTN_BACK = SCE_CTRL_CIRCLE;
int HINT_OK = UI_BTN_CROSS, HINT_BACK = UI_BTN_CIRCLE;

enum { ST_BROWSE, ST_SETTINGS, ST_RESOLVING, ST_WATCH, ST_ACCOUNT };
static int state = ST_BROWSE;
static char opening_name[KICK_SLUG_MAX], opening_slug[KICK_SLUG_MAX];

/* ------------------------------------------------------------------ input */
static unsigned prev_buttons;
static int hold_frames;

static unsigned read_pressed(void)
{
    SceCtrlData pad;
    memset(&pad, 0, sizeof pad);
    sceCtrlPeekBufferPositive(0, &pad, 1);
    unsigned b = pad.buttons;
    if (pad.ly < 40) b |= SCE_CTRL_UP;              /* the left stick as the d-pad */
    if (pad.ly > 215) b |= SCE_CTRL_DOWN;
    if (pad.lx < 40) b |= SCE_CTRL_LEFT;
    if (pad.lx > 215) b |= SCE_CTRL_RIGHT;
    unsigned pressed = b & ~prev_buttons;
    unsigned dirs = b & (SCE_CTRL_UP | SCE_CTRL_DOWN | SCE_CTRL_LEFT | SCE_CTRL_RIGHT);
    if (dirs && (prev_buttons & dirs)) { hold_frames++; if (hold_frames > 20 && hold_frames % 5 == 0) pressed |= dirs; }
    else hold_frames = 0;
    prev_buttons = b;
    return pressed;
}

/* ------------------------------------------------------------------ keyboard (IME) */
static uint16_t ime_title[80], ime_init[256], ime_buf[256];
static int ime_active, ime_purpose;
static char ime_result[256];
static int ime_has_result;

static void utf8_to_utf16(const char *s, uint16_t *out, int cap)
{
    int n = 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p && n + 1 < cap) {
        unsigned c = *p++;
        if (c >= 0xE0 && p[0] && p[1]) { c = ((c & 15) << 12) | ((p[0] & 63) << 6) | (p[1] & 63); p += 2; }
        else if (c >= 0xC0 && p[0]) { c = ((c & 31) << 6) | (p[0] & 63); p += 1; }
        out[n++] = (uint16_t)c;
    }
    out[n] = 0;
}

static void utf16_to_utf8(const uint16_t *s, char *out, int cap)
{
    int n = 0;
    for (; *s && n + 4 < cap; s++) {
        unsigned c = *s;
        if (c < 0x80) out[n++] = (char)c;
        else if (c < 0x800) { out[n++] = (char)(0xC0 | (c >> 6)); out[n++] = (char)(0x80 | (c & 63)); }
        else { out[n++] = (char)(0xE0 | (c >> 12)); out[n++] = (char)(0x80 | ((c >> 6) & 63)); out[n++] = (char)(0x80 | (c & 63)); }
    }
    out[n] = 0;
}

void app_ime(int purpose)
{
    if (ime_active) return;
    static char chat_title[120];
    if (purpose == IME_CHAT) {
        char slug[KICK_SLUG_MAX], rid[64], ruser[40];
        long long uid;
        watch_channel(slug, sizeof slug, &uid);
        watch_reply_to(rid, sizeof rid, ruser, sizeof ruser);
        if (rid[0]) snprintf(chat_title, sizeof chat_title, "Reply to %s as %s", ruser, auth.username);
        else snprintf(chat_title, sizeof chat_title, "Message %s's chat as %s", slug, auth.username);
    }
    const char *title = purpose == IME_ADD ? "Follow a channel (its name from kick.com/...)"
                      : purpose == IME_SEARCH ? "Search Kick channels"
                      : purpose == IME_CHAT ? chat_title : "Bridge address (e.g. 192.168.1.20:8787)";
    const char *init = purpose == IME_SEARCH ? search_q : purpose == IME_BRIDGE ? settings.bridge : "";
    SceImeDialogParam p;
    sceImeDialogParamInit(&p);
    utf8_to_utf16(title, ime_title, 80);
    utf8_to_utf16(init, ime_init, 256);
    memset(ime_buf, 0, sizeof ime_buf);
    p.supportedLanguages = SCE_IME_LANGUAGE_ENGLISH;
    p.languagesForced = SCE_FALSE;
    p.type = purpose == IME_BRIDGE ? SCE_IME_TYPE_URL : purpose == IME_CHAT ? SCE_IME_TYPE_DEFAULT : SCE_IME_TYPE_BASIC_LATIN;
    p.option = 0;
    p.textBoxMode = SCE_IME_DIALOG_TEXTBOX_MODE_WITH_CLEAR;
    p.title = ime_title;
    p.maxTextLength = purpose == IME_CHAT ? 200 : purpose == IME_BRIDGE ? 90 : 60;
    p.initialText = ime_init;
    p.inputTextBuffer = ime_buf;
    ime_purpose = purpose;
    if (sceImeDialogInit(&p) >= 0) ime_active = 1;
}

static void ime_poll(void)
{
    if (!ime_active || sceImeDialogGetStatus() != SCE_COMMON_DIALOG_STATUS_FINISHED) return;
    SceImeDialogResult res;
    memset(&res, 0, sizeof res);
    sceImeDialogGetResult(&res);
    sceImeDialogTerm();
    ime_active = 0;
    if (res.button == SCE_IME_DIALOG_BUTTON_ENTER) {
        utf16_to_utf8(ime_buf, ime_result, sizeof ime_result);
        ime_has_result = 1;
    }
}

/* (holds g_data) */
static void ime_result_use(void)
{
    ime_has_result = 0;
    if (ime_purpose == IME_ADD) {
        char slug[KICK_SLUG_MAX];
        kick_normalize_slug(ime_result, slug, sizeof slug);
        if (!slug[0]) return;
        if (fav_index(slug) >= 0) { set_note(0, "You already follow %s", slug); return; }
        add_fav_slug(slug);
        set_note(0, "Following %s", slug);
        views_show_following();
        post_job(JOB_FAVS, NULL);
    } else if (ime_purpose == IME_SEARCH) {
        char q[128];
        snprintf(q, sizeof q, "%s", ime_result);
        char *s = q;
        while (*s == ' ') s++;
        if (!*s) return;
        snprintf(search_q, sizeof search_q, "%s", s);
        nresults = 0;
        results_st.loaded = 0;
        results_st.loading = 1;
        views_show_search();
        post_job(JOB_SEARCH, search_q);
    } else if (ime_purpose == IME_BRIDGE) {
        snprintf(settings.bridge, sizeof settings.bridge, "%s", ime_result);
        kick_set_net(settings.net_mode, settings.bridge);
        save_settings();
        post_job(JOB_AUTH, NULL);
    } else if (ime_purpose == IME_CHAT) {
        const char *m = ime_result;
        while (*m == ' ') m++;
        if (!*m || state != ST_WATCH) return;
        watch_channel(chat_send_slug, sizeof chat_send_slug, &chat_send_uid);
        char ruser[40];
        watch_reply_to(chat_send_reply, sizeof chat_send_reply, ruser, sizeof ruser);
        watch_reply_done();
        snprintf(chat_send_text, sizeof chat_send_text, "%s", m);
        chat_send_done = 0;
        post_job(JOB_CHATSEND, NULL);
        set_note(0, "Sending...");
    }
}

/* ------------------------------------------------------------------ opening a channel */
void app_watch(const KickChannel *c)
{
    if (!wifi_up()) { set_note(1, "Not connected to Wi-Fi"); return; }
    if (c->live == 0) { set_note(1, "%s is offline right now", c->name); return; }
    snprintf(opening_name, sizeof opening_name, "%s", c->name);
    snprintf(opening_slug, sizeof opening_slug, "%s", c->slug);
    resolve_done = 0;
    post_job(JOB_RESOLVE, c->slug);
    state = ST_RESOLVING;
}

void app_watch_video(const KickVideo *v, const KickChannel *c)
{
    if (!wifi_up()) { set_note(1, "Not connected to Wi-Fi"); return; }
    if (!v->source[0]) { set_note(1, "This video has no address"); return; }
    watch_begin_video(v, c);
    state = ST_WATCH;
}

static void resolving_tick(unsigned p, const Touch *t)
{
    if ((p & BTN_BACK) || (t && t->tapped)) { state = ST_BROWSE; return; }
    if (!resolve_done || strcmp(resolved_slug, opening_slug)) return;   /* (an older, cancelled answer) */
    resolve_done = 0;
    state = ST_BROWSE;
    if (resolve_rc != KICK_OK) { set_note(1, "%s", resolve_err[0] ? resolve_err : "Could not open the channel"); return; }
    if (resolved.live != 1) { set_note(1, "%s is offline right now", resolved.name); return; }
    if (!resolved_playback[0]) { set_note(1, "Kick gave no stream address for %s", resolved.name); return; }
    watch_begin(&resolved, resolved_playback);
    state = ST_WATCH;
}

static void draw_resolving(void)
{
    views_draw();
    vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(0, 0, 0, 150));
    ui_round_rect(300, 200, 360, 140, 16, C_PANEL);
    draw_spinner(480, 245, 18);
    char line[160];
    snprintf(line, sizeof line, "Opening %s...", opening_name);
    ui_text_center(480, 298, C_TEXT, 1.0f, line);
    ui_text_center(480, 322, C_FAINT, 0.75f, "O / tap to cancel");
}

/* ------------------------------------------------------------------ settings */
enum { SET_LAYOUT, SET_ACCOUNT, SET_NET, SET_BRIDGE, SET_TEST, SET_QUALITY, SET_CHAT, SET_MATURE, SET_ABOUT, NSET };
static int settings_sel, test_running;
static const char *const LAYOUT_NAME[NLAYOUT] = { "Auto", "TV (desktop style)", "Handheld (PS Vita)" };

void app_settings(void) { state = ST_SETTINGS; settings_sel = 0; if (settings.bridge[0]) post_job(JOB_AUTH, NULL); }

static void settings_change(int i, int d)
{
    int old_tv = tv_mode();
    if (i == SET_LAYOUT) settings.layout = (settings.layout + NLAYOUT + d) % NLAYOUT;
    if (i == SET_NET) settings.net_mode = (settings.net_mode + KICK_NET_MODES + d) % KICK_NET_MODES;
    if (i == SET_QUALITY) settings.quality = (settings.quality + NQUALITY + d) % NQUALITY;
    if (i == SET_CHAT) settings.chat_on = !settings.chat_on;
    if (i == SET_MATURE) settings.hide_mature = !settings.hide_mature;
    save_settings();
    kick_set_net(settings.net_mode, settings.bridge);
    if (old_tv != tv_mode()) views_layout_changed();
}

static int account_sel;
static void settings_activate(int i)
{
    if (i == SET_ACCOUNT) { state = ST_ACCOUNT; account_sel = 0; post_job(JOB_AUTH, NULL); return; }
    if (i == SET_BRIDGE) app_ime(IME_BRIDGE);
    else if (i == SET_TEST && !test_running) {
        if (!wifi_up()) { set_note(1, "Not connected to Wi-Fi"); return; }
        test_running = 1;
        test_done = 0;
        snprintf(test_result, sizeof test_result, "Testing...");
        post_job(JOB_TEST, NULL);
    } else if (i != SET_ABOUT) settings_change(i, 1);
}

static void settings_input(unsigned p, const Touch *t)
{
    if (p & (BTN_BACK | SCE_CTRL_START)) { state = ST_BROWSE; return; }
    if (p & SCE_CTRL_DOWN) settings_sel = (settings_sel + 1) % NSET;
    if (p & SCE_CTRL_UP) settings_sel = (settings_sel + NSET - 1) % NSET;
    if (p & SCE_CTRL_RIGHT) settings_change(settings_sel, 1);
    if (p & SCE_CTRL_LEFT) settings_change(settings_sel, -1);
    if (p & BTN_OK) settings_activate(settings_sel);
    if (t && t->tapped) {
        int arg = 0, z = zone_hit(t->tap_x, t->tap_y, &arg);
        if (z == Z_MENU_ITEM) { settings_sel = arg; settings_activate(arg); }
        else if (z == Z_BACK) state = ST_BROWSE;
    }
}

static void draw_settings(void)
{
    zones_clear();
    vita2d_draw_rectangle(0, 0, 960, 544, C_BG);
    vita2d_draw_rectangle(0, 0, 960, 56, C_SIDE);
    draw_logo(16, 12, 32);
    ui_text(60, 37, C_WHITE, 1.2f, "Settings");
    ui_text(900 - ui_text_w(0.8f, "< Back"), 34, C_DIM, 0.8f, "< Back");
    zone_add(820, 0, 140, 56, Z_BACK, 0);
    static const char *names[NSET] = { "Layout", "Kick account (chat)", "Connection", "Bridge address", "Test connection",
                                       "Default quality", "Chat while watching", "Hide 18+ streams", "About" };
    char v[200];
    for (int i = 0; i < NSET; i++) {
        int y = 64 + i * 40;
        int s = i == settings_sel;
        ui_round_rect(24, y, 912, 36, 10, s ? C_PANEL_SEL : C_PANEL);
        if (s) vita2d_draw_rectangle(24, y + 7, 4, 22, KICK_GREEN);
        ui_text(44, y + 25, C_WHITE, 0.96f, names[i]);
        v[0] = 0;
        switch (i) {
        case SET_LAYOUT:
            if (settings.layout == LAYOUT_AUTO) snprintf(v, sizeof v, "< Auto: %s >", tv_mode() ? "TV (PS TV)" : "Handheld");
            else snprintf(v, sizeof v, "< %s >", LAYOUT_NAME[settings.layout]);
            break;
        case SET_ACCOUNT:
            if (account_signed_in()) { char nm[64]; account_username(nm, sizeof nm); snprintf(v, sizeof v, "Signed in as %s", nm); }
            else if (!auth_checked || job_busy(JOB_AUTH)) snprintf(v, sizeof v, "Checking...");
            else if (auth.signed_in) snprintf(v, sizeof v, "Signed in as %s (bridge)", auth.username);
            else snprintf(v, sizeof v, "Not signed in  >");
            break;
        case SET_NET: snprintf(v, sizeof v, "< %s >", kick_net_name(settings.net_mode)); break;
        case SET_BRIDGE: snprintf(v, sizeof v, "%s", settings.bridge[0] ? settings.bridge : "(not set)"); break;
        case SET_TEST: snprintf(v, sizeof v, test_running && !test_done ? "Testing..." : "Press X"); break;
        case SET_QUALITY:
            snprintf(v, sizeof v, "< %s >", settings.quality == Q_AUTO ? "Auto (up to 720p60)" : QUALITY_NAME[settings.quality]);
            break;
        case SET_CHAT: snprintf(v, sizeof v, "< %s >", settings.chat_on ? "On" : "Off"); break;
        case SET_MATURE: snprintf(v, sizeof v, "< %s >", settings.hide_mature ? "Hidden" : "Shown"); break;
        case SET_ABOUT: snprintf(v, sizeof v, "KickVita %s (unofficial)", APP_VERSION); break;
        }
        unsigned vc = (i == SET_BRIDGE && !settings.bridge[0]) || (i == SET_ACCOUNT && !auth.signed_in && !account_signed_in()) ? C_DIM : KICK_GREEN;
        ui_text(916 - ui_text_w(0.92f, v), y + 25, vc, 0.92f, v);
        zone_add(24, y, 912, 36, Z_MENU_ITEM, i);
    }
    int y = 64 + NSET * 40 + 4;
    if (test_running && test_done) test_running = 0;
    const char *help = NULL;
    switch (settings_sel) {
    case SET_ACCOUNT:
        help = "Sign in to send chat. Press X: your phone does Kick's login once (scan the code on the Vita), then the Vita keeps the sign-in itself - no computer needed.";
        break;
    case SET_LAYOUT: help = "TV looks like kick.com on a computer (sidebar, top bar, small cards) - made for a PS TV on a big screen. "
                            "Handheld has big cards you can tap and swipe. Auto picks TV on a PS TV."; break;
    case SET_NET: case SET_BRIDGE:
        help = "Kick often blocks consoles. The bridge is a small script on a PC/phone on your Wi-Fi (see README). "
               "Video always comes straight from Kick; only lists, pictures, stream links and chat go through the bridge."; break;
    case SET_QUALITY: help = "Auto plays 720p60 - the best the Vita's decoder shows smoothly - and steps down on weak Wi-Fi. "
                             "1080p works but the Vita shows only 30 of its 60 pictures a second."; break;
    case SET_ABOUT: help = "Not affiliated with Kick. Player, HLS and TLS from Vita IPTV by emrhky (MIT). mbed TLS, cJSON, libwebp, libjpeg-turbo."; break;
    }
    if (settings_sel == SET_TEST || ((settings_sel == SET_NET || settings_sel == SET_BRIDGE) && test_result[0] && strcmp(test_result, "Testing..."))) {
        char a[200], b[200];
        const char *nl = strchr(test_result, '\n');
        if (nl) { snprintf(a, sizeof a, "%.*s", (int)(nl - test_result), test_result); snprintf(b, sizeof b, "%s", nl + 1); }
        else { snprintf(a, sizeof a, "%s", test_result[0] ? test_result : "Checks Kick directly and through the bridge."); b[0] = 0; }
        ui_text_fit(30, y + 18, strstr(a, ": OK") ? KICK_GREEN : C_DIM, 0.85f, a, 900);
        ui_text_fit(30, y + 40, strstr(b, ": OK") ? KICK_GREEN : C_DIM, 0.85f, b, 900);
    } else if (help) ui_text_wrap(30, y + 18, C_DIM, 0.82f, help, 900, 20, 3, 0);
    vita2d_draw_rectangle(0, 514, 960, 30, C_SIDE);
    int x = 14;
    x += ui_button(x, 529, HINT_OK) + 5; ui_text(x, 535, C_DIM, 0.74f, "Change"); x += 70;
    x += ui_button(x, 529, UI_BTN_LEFTRIGHT) + 5; ui_text(x, 535, C_DIM, 0.74f, "Change"); x += 70;
    x += ui_button(x, 529, HINT_BACK) + 5; ui_text(x, 535, C_DIM, 0.74f, "Back");
    if (note[0] && now_ms() < note_until) ui_text(948 - ui_text_w(0.74f, note), 535, note_err ? C_ERR : C_DIM, 0.74f, note);
}

/* ------------------------------------------------------------------ Kick account (sign in on the Vita) */
static void vita_ip(char *out, int cap)
{
    SceNetCtlInfo info;
    memset(&info, 0, sizeof info);
    if (sceNetCtlInetGetInfo(SCE_NETCTL_INFO_GET_IP_ADDRESS, &info) >= 0) snprintf(out, cap, "%s", info.ip_address);
    else snprintf(out, cap, "?");
}

static void account_input(unsigned p, const Touch *t)
{
    int signed_in = account_signed_in();
    int n = signed_in ? 2 : 1;
    if (setup_running()) {
        int done = 0;
        char st[160];
        setup_status(st, sizeof st, &done);
        if (p & BTN_BACK) { setup_stop(); post_job(JOB_AUTH, NULL); }
        if (done && (p & BTN_OK)) { setup_stop(); post_job(JOB_AUTH, NULL); state = ST_SETTINGS; }
        return;
    }
    if (p & BTN_BACK) { state = ST_SETTINGS; return; }
    if (p & SCE_CTRL_DOWN) account_sel = (account_sel + 1) % n;
    if (p & SCE_CTRL_UP) account_sel = (account_sel + n - 1) % n;
    int act = -1;
    if (p & BTN_OK) act = account_sel;
    if (t && t->tapped) { int arg = 0; if (zone_hit(t->tap_x, t->tap_y, &arg) == Z_MENU_ITEM) act = arg; }
    if (act == 0) {
        if (!wifi_up()) { set_note(1, "Not connected to Wi-Fi"); return; }
        if (setup_start() != 0) set_note(1, "Could not open the sign-in page");
    } else if (act == 1 && signed_in) {
        account_logout();
        post_job(JOB_AUTH, NULL);
        set_note(0, "Signed out on this Vita");
    }
}

static void draw_qr(const char *text, int x, int y, int size)
{
    static uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(10)], tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(10)];
    if (!qrcodegen_encodeText(text, tmp, qr, qrcodegen_Ecc_MEDIUM, 1, 10, qrcodegen_Mask_AUTO, true)) return;
    int n = qrcodegen_getSize(qr);
    int m = size / (n + 8);
    if (m < 1) m = 1;
    int full = m * (n + 8);
    ui_round_rect(x, y, full, full, 8, C_WHITE);
    for (int r = 0; r < n; r++)
        for (int c = 0; c < n; c++)
            if (qrcodegen_getModule(qr, c, r)) vita2d_draw_rectangle(x + (c + 4) * m, y + (r + 4) * m, m, m, RGBA8(0, 0, 0, 255));
}

static void draw_account(void)
{
    zones_clear();
    vita2d_draw_rectangle(0, 0, 960, 544, C_BG);
    vita2d_draw_rectangle(0, 0, 960, 56, C_SIDE);
    draw_logo(16, 12, 32);
    ui_text(60, 37, C_WHITE, 1.2f, "Kick account");
    if (setup_running()) {
        char ip[32], url[96], st[160];
        int done = 0;
        vita_ip(ip, sizeof ip);
        snprintf(url, sizeof url, "http://%s:%d", ip, SETUP_PORT);
        setup_status(st, sizeof st, &done);
        draw_qr(url, 40, 76, 340);
        int x = 410;
        ui_text(x, 100, C_WHITE, 1.05f, "Sign in with your phone");
        ui_text_wrap(x, 134, C_DIM, 0.84f, "1. Connect your phone to the same Wi-Fi as the Vita.", 520, 21, 2, 0);
        ui_text_wrap(x, 178, C_DIM, 0.84f, "2. Scan the code (or type this address in the phone's browser):", 520, 21, 2, 0);
        ui_text(x, 230, KICK_GREEN, 1.05f, url);
        ui_text(x, 272, C_DIM, 0.84f, "3. Type this PIN on the phone:");
        ui_text(x, 324, C_WHITE, 2.0f, setup_pin());
        ui_text_wrap(x, 362, C_DIM, 0.78f, "The page walks you through Kick's sign-in. Your password is only typed on Kick's own page.", 520, 20, 3, 0);
        ui_round_rect(40, 440, 880, 50, 12, done ? C_PANEL_SEL : C_PANEL);
        if (!done) draw_spinner(70, 465, 10);
        else ui_check(70, 465, 9, KICK_GREEN);
        ui_text(96, 471, done ? KICK_GREEN : C_TEXT, 0.95f, st);
        vita2d_draw_rectangle(0, 514, 960, 30, C_SIDE);
        int hx = 14;
        if (done) { hx += ui_button(hx, 529, HINT_OK) + 5; ui_text(hx, 535, C_DIM, 0.74f, "Done"); hx += 60; }
        hx += ui_button(hx, 529, HINT_BACK) + 5;
        ui_text(hx, 535, C_DIM, 0.74f, done ? "Close" : "Cancel");
        return;
    }
    char nm[64];
    account_username(nm, sizeof nm);
    int signed_in = account_signed_in();
    char line[160];
    if (signed_in) snprintf(line, sizeof line, "Signed in on this Vita as %s", nm[0] ? nm : "your account");
    else if (auth.signed_in) snprintf(line, sizeof line, "Signed in through the PC bridge as %s", auth.username);
    else snprintf(line, sizeof line, "Not signed in");
    ui_text(40, 104, signed_in || auth.signed_in ? KICK_GREEN : C_TEXT, 1.05f, line);
    ui_text_wrap(40, 140, C_DIM, 0.85f, "Reading chat needs no account. To send messages, sign in once: your phone does Kick's login "
                 "(it needs a modern browser), then the Vita keeps the sign-in on its memory card and renews it itself.", 880, 22, 3, 0);
    const char *items[2] = { signed_in ? "Sign in again (with your phone)" : "Sign in on this Vita (with your phone)", "Sign out on this Vita" };
    int n = signed_in ? 2 : 1;
    if (account_sel >= n) account_sel = 0;
    for (int i = 0; i < n; i++) {
        int y = 220 + i * 52;
        int sel = i == account_sel;
        ui_round_rect(40, y, 880, 44, 10, sel ? C_PANEL_SEL : C_PANEL);
        if (sel) vita2d_draw_rectangle(40, y + 9, 4, 26, KICK_GREEN);
        ui_text(60, y + 29, C_WHITE, 0.98f, items[i]);
        zone_add(40, y, 880, 44, Z_MENU_ITEM, i);
    }
    ui_text_wrap(40, 350, C_FAINT, 0.78f, "You need a free Kick developer app (kick.com > Settings > Developer); the phone page explains it. "
                 "The sign-in and the app's secret are kept in ux0:data/KickVita/account.json: anyone with your memory card could use them, "
                 "so sign out before lending it.", 880, 20, 4, 0);
    vita2d_draw_rectangle(0, 514, 960, 30, C_SIDE);
    int hx = 14;
    hx += ui_button(hx, 529, HINT_OK) + 5; ui_text(hx, 535, C_DIM, 0.74f, "Choose"); hx += 70;
    hx += ui_button(hx, 529, HINT_BACK) + 5; ui_text(hx, 535, C_DIM, 0.74f, "Back");
    if (note[0] && now_ms() < note_until) ui_text(948 - ui_text_w(0.74f, note), 535, note_err ? C_ERR : C_DIM, 0.74f, note);
}

/* ------------------------------------------------------------------ main */
int main(void)
{
    sceIoMkdir(DATA_DIR, 0777);
    player_log_reset();
    plog("KickVita %s", APP_VERSION);

    SceAppUtilInitParam aup;
    SceAppUtilBootParam abp;
    memset(&aup, 0, sizeof aup);
    memset(&abp, 0, sizeof abp);
    sceAppUtilInit(&aup, &abp);
    int enter = SCE_SYSTEM_PARAM_ENTER_BUTTON_CROSS;
    sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_ENTER_BUTTON, &enter);
    if (enter == SCE_SYSTEM_PARAM_ENTER_BUTTON_CIRCLE) {
        BTN_OK = SCE_CTRL_CIRCLE; BTN_BACK = SCE_CTRL_CROSS;
        HINT_OK = UI_BTN_CIRCLE; HINT_BACK = UI_BTN_CROSS;
    }
    lang_set(LANG_EN);
    load_settings();
    load_favs();
    account_load();

    vita2d_init();
    vita2d_set_clear_color(C_BG);
    vita2d_pgf *pgf = vita2d_load_default_pgf();
    ui_set_theme(UI_THEME_GREEN);
    ui_set_bg(UI_BG_GRAPHITE);
    ui_init(pgf, 1);
    gfx_init();

    scePowerSetArmClockFrequency(444);
    scePowerSetBusClockFrequency(222);
    scePowerSetGpuClockFrequency(222);
    scePowerSetGpuXbarClockFrequency(166);

    sceSysmoduleLoadModule(SCE_SYSMODULE_NET);
    sceSysmoduleLoadModule(SCE_SYSMODULE_HTTPS);
    SceNetInitParam np = { malloc(NET_POOL_SIZE), NET_POOL_SIZE, 0 };
    sceNetInit(&np);
    sceNetCtlInit();
    sceSslInit(300 * 1024);
    sceHttpInit(1024 * 1024);
    cio_init();
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
    kick_set_net(settings.net_mode, settings.bridge);
    plog("layout: %s", tv_mode() ? "TV" : "handheld");

    jobs_start();
    img_init();
    pthread_mutex_lock(&g_data);
    views_init();
    pthread_mutex_unlock(&g_data);
    post_job(JOB_AUTH, NULL);

    Touch touch;
    memset(&touch, 0, sizeof touch);
    unsigned last_favs = now_ms();
    for (;;) {
        /* Following every 2 minutes, also while watching: that is how the "is live now" alerts come */
        if (now_ms() - last_favs > 120000) { last_favs = now_ms(); if (nfav && wifi_up()) post_job(JOB_FAVS, NULL); }
        vita2d_wait_rendering_done();     /* the last frame is done: textures may be made and freed now */
        img_pump();
        unsigned p = read_pressed();
        touch_read(&touch);
        const Touch *t = &touch;
        if (ime_active) { p = 0; t = NULL; }

        pthread_mutex_lock(&g_data);
        if (ime_has_result) ime_result_use();
        if (state == ST_BROWSE) views_input(p, t);
        else if (state == ST_SETTINGS) settings_input(p, t);
        else if (state == ST_RESOLVING) resolving_tick(p, t);
        else if (state == ST_ACCOUNT) account_input(p, t);
        else if (state == ST_WATCH && watch_input(p, t)) { watch_end(); state = ST_BROWSE; }

        ui_frame_start();
        vita2d_start_drawing();
        vita2d_clear_screen();
        if (state == ST_BROWSE) views_draw();
        else if (state == ST_SETTINGS) draw_settings();
        else if (state == ST_RESOLVING) draw_resolving();
        else if (state == ST_ACCOUNT) draw_account();
        else watch_draw();
        vita2d_end_drawing();
        pthread_mutex_unlock(&g_data);

        if (ime_active) vita2d_common_dialog_update();
        vita2d_swap_buffers();
        ime_poll();
    }
    return 0;
}
