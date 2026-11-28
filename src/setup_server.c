/* KickVita - the sign-in page served by the Vita.
 *
 * Kick's login needs a modern browser, which the Vita does not have; a phone on the same Wi-Fi opens this page
 * (the Vita shows its address as a QR code), types the PIN shown on the Vita, enters the Kick developer app once,
 * signs in on Kick's own page and pastes back the address it lands on. The Vita then holds the token itself.
 * The server runs only while the setup screen is open. */
#include "setup_server.h"
#include "account.h"
#include "httpio.h"          /* plog */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>
#include <poll.h>
#include <sys/socket.h>
#include <netinet/in.h>
int getentropy(void *buf, size_t len);

static pthread_t g_thread;
static volatile int g_run, g_quit;
static int g_fd = -1;
static char g_pin[8];
static int g_bad_pins;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_status[160];
static int g_done;

static void set_status(const char *s, int done)
{
    pthread_mutex_lock(&g_lock);
    snprintf(g_status, sizeof g_status, "%s", s);
    g_done = done;
    pthread_mutex_unlock(&g_lock);
}

void setup_status(char *out, int cap, int *done)
{
    pthread_mutex_lock(&g_lock);
    snprintf(out, cap, "%s", g_status);
    if (done) *done = g_done;
    pthread_mutex_unlock(&g_lock);
}

const char *setup_pin(void) { return g_pin; }
int setup_running(void) { return g_run; }

/* ---------- small helpers ---------- */
static void esc(const char *in, char *out, size_t cap)
{
    size_t n = 0;
    for (; *in && n + 7 < cap; in++) {
        const char *r = NULL;
        switch (*in) { case '<': r = "&lt;"; break; case '>': r = "&gt;"; break; case '&': r = "&amp;"; break;
                       case '"': r = "&quot;"; break; case '\'': r = "&#39;"; break; }
        if (r) { size_t L = strlen(r); memcpy(out + n, r, L); n += L; }
        else out[n++] = *in;
    }
    out[n] = 0;
}

static void form_value(const char *body, const char *key, char *out, size_t cap)
{
    size_t kl = strlen(key);
    out[0] = 0;
    for (const char *p = body; p && *p;) {
        if (!strncmp(p, key, kl) && p[kl] == '=') {
            const char *v = p + kl + 1;
            size_t k = 0;
            for (; *v && *v != '&' && k + 1 < cap; v++) {
                if (*v == '+') out[k++] = ' ';
                else if (*v == '%' && isxdigit((unsigned char)v[1]) && isxdigit((unsigned char)v[2])) {
                    char h[3] = { v[1], v[2], 0 };
                    out[k++] = (char)strtol(h, NULL, 16);
                    v += 2;
                } else out[k++] = *v;
            }
            out[k] = 0;
            return;
        }
        p = strchr(p, '&');
        if (p) p++;
    }
}

static void send_all(int fd, const char *s, size_t n)
{
    while (n) {
        int w = (int)send(fd, s, n, 0);
        if (w <= 0) return;
        s += w;
        n -= (size_t)w;
    }
}

static const char *CSS =
    "<meta name=viewport content='width=device-width,initial-scale=1'><meta charset=utf-8><title>KickVita sign-in</title>"
    "<style>body{font-family:system-ui,sans-serif;background:#0b0e0f;color:#eee;max-width:560px;margin:24px auto;padding:0 16px}"
    "h1{color:#7cff3c;font-size:24px}h2{font-size:18px;margin-top:26px}a{color:#7cff3c}"
    "input,textarea{width:100%;box-sizing:border-box;font-size:17px;padding:10px;margin:6px 0 12px;border-radius:8px;border:1px solid #333;background:#1a1f21;color:#fff}"
    "button,.btn{display:inline-block;background:#7cff3c;color:#000;font-weight:bold;border:0;border-radius:10px;padding:12px 18px;font-size:17px;text-decoration:none}"
    "code{background:#1a1f21;padding:2px 6px;border-radius:4px;word-break:break-all}.err{color:#ff7a7a}.dim{color:#9aa}</style>";

static void page(int fd, int code, const char *body)
{
    char head[256];
    size_t bl = strlen(CSS) + strlen(body) + 64;
    char *html = malloc(bl);
    if (!html) return;
    snprintf(html, bl, "<!doctype html><html><head>%s</head><body><h1>KickVita</h1>%s</body></html>", CSS, body);
    int n = snprintf(head, sizeof head, "HTTP/1.1 %d OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %u\r\n"
                     "Cache-Control: no-store\r\nConnection: close\r\n\r\n", code, (unsigned)strlen(html));
    send_all(fd, head, (size_t)n);
    send_all(fd, html, strlen(html));
    free(html);
}

/* ---------- the pages ---------- */
static void pin_page(int fd, const char *msg)
{
    char b[1024];
    snprintf(b, sizeof b, "%s<p>Type the PIN shown on your Vita.</p><form method=post action=/start>"
             "<input name=pin inputmode=numeric autocomplete=off placeholder='PIN' autofocus><button>Continue</button></form>",
             msg ? msg : "");
    page(fd, 200, b);
}

static void app_page(int fd, const char *pin, const char *msg)
{
    char cid[160], ecid[400], b[4096];
    account_client_id(cid, sizeof cid);
    esc(cid, ecid, sizeof ecid);
    snprintf(b, sizeof b,
             "%s<h2>1. Your Kick developer app</h2>"
             "<p class=dim>Kick only lets registered apps sign in. Make a free one once: on kick.com open "
             "<b>Settings &rarr; Developer &rarr; Create app</b> (any name), with</p>"
             "<p>Redirect URL: <code>" ACCOUNT_REDIRECT "</code><br>Scopes: <b>Read user information</b> and <b>Write to Chat</b></p>"
             "<p class=dim>Then copy its Client ID and Client Secret here.%s</p>"
             "<form method=post action=/save><input type=hidden name=pin value='%s'>"
             "Client ID<input name=id value='%s' autocomplete=off>"
             "Client Secret<input name=secret type=password autocomplete=off placeholder='%s'>"
             "<button>Save and continue</button></form>",
             msg ? msg : "", account_configured() ? " (Already saved: leave the secret empty to keep it.)" : "", pin, ecid,
             account_configured() ? "(unchanged)" : "");
    page(fd, 200, b);
}

static void login_page(int fd, const char *pin, const char *msg)
{
    static char url[1600];
    char eurl[3200], b[6000];
    account_login_url(url, sizeof url);
    esc(url, eurl, sizeof eurl);
    snprintf(b, sizeof b,
             "%s<h2>2. Sign in with Kick</h2>"
             "<p><a class=btn href='%s' target=_blank rel=noopener>Sign in on kick.com</a></p>"
             "<p class=dim>Sign in and approve. Afterwards your phone opens an address starting with "
             "<code>http://localhost:8787/callback</code> and shows an error page &mdash; that is expected.</p>"
             "<h2>3. Paste that address here</h2>"
             "<form method=post action=/finish><input type=hidden name=pin value='%s'>"
             "<textarea name=landed rows=4 placeholder='http://localhost:8787/callback?code=...'></textarea>"
             "<button>Finish</button></form>"
             "<p class=dim><a href='#' onclick=\"document.getElementById('a').submit();return false\">Change the Kick app</a></p>"
             "<form id=a method=post action=/app><input type=hidden name=pin value='%s'></form>",
             msg ? msg : "", eurl, pin, pin);
    page(fd, 200, b);
}

static int pin_ok(const char *pin)
{
    if (g_bad_pins >= 5) return 0;
    if (pin[0] && !strcmp(pin, g_pin)) return 1;
    g_bad_pins++;
    return 0;
}

static void handle(int fd, const char *method, const char *path, const char *body)
{
    if (!strcmp(method, "GET") && (!strcmp(path, "/") || !strncmp(path, "/?", 2))) { pin_page(fd, NULL); set_status("Phone connected: type the PIN on it", 0); return; }
    if (!strcmp(path, "/favicon.ico")) { page(fd, 404, ""); return; }
    if (strcmp(method, "POST")) { pin_page(fd, NULL); return; }
    char pin[16];
    form_value(body, "pin", pin, sizeof pin);
    if (!pin_ok(pin)) {
        pin_page(fd, g_bad_pins >= 5 ? "<p class=err>Too many wrong PINs. Close and reopen the setup screen on the Vita.</p>"
                                     : "<p class=err>Wrong PIN.</p>");
        return;
    }
    if (!strcmp(path, "/start")) {
        set_status("Phone connected", 0);
        if (account_configured()) login_page(fd, pin, NULL);
        else app_page(fd, pin, NULL);
    } else if (!strcmp(path, "/app")) {
        app_page(fd, pin, NULL);
    } else if (!strcmp(path, "/save")) {
        char id[160], secret[200];
        form_value(body, "id", id, sizeof id);
        form_value(body, "secret", secret, sizeof secret);
        if (!id[0] || (!secret[0] && !account_configured())) { app_page(fd, pin, "<p class=err>Enter both the Client ID and the Client Secret.</p>"); return; }
        account_set_client(id, secret);
        set_status("Kick app saved: sign in on the phone", 0);
        login_page(fd, pin, NULL);
    } else if (!strcmp(path, "/finish")) {
        char landed[2100], err[240], eerr[600];
        form_value(body, "landed", landed, sizeof landed);
        set_status("Signing in...", 0);
        if (account_finish(landed, err, sizeof err) == 0) {
            char name[64], ename[200], b[600];
            account_username(name, sizeof name);
            esc(name[0] ? name : "your account", ename, sizeof ename);
            snprintf(b, sizeof b, "<h2>Signed in as %s</h2><p>All done. You can close this page &mdash; chat from the Vita "
                                  "with L while watching. The Vita keeps the sign-in and renews it itself.</p>", ename);
            page(fd, 200, b);
            char st[120];
            snprintf(st, sizeof st, "Signed in as %s", name[0] ? name : "your account");
            set_status(st, 1);
        } else {
            char m[700];
            esc(err, eerr, sizeof eerr);
            snprintf(m, sizeof m, "<p class=err>%s</p>", eerr);
            set_status(err, 0);
            login_page(fd, pin, m);
        }
    } else pin_page(fd, NULL);
}

static void serve(int fd)
{
    char *req = malloc(20001);
    if (!req) return;
    size_t n = 0;
    char *eoh = NULL;
    unsigned waited = 0;
    while (n < 20000 && waited < 5000) {
        struct pollfd p = { fd, POLLIN, 0 };
        if (poll(&p, 1, 250) <= 0) { waited += 250; if (eoh) break; continue; }
        int r = (int)recv(fd, req + n, 20000 - n, 0);
        if (r <= 0) break;
        n += (size_t)r;
        req[n] = 0;
        if (!eoh) eoh = strstr(req, "\r\n\r\n");
        if (eoh) {
            const char *cl = strstr(req, "Content-Length:");
            if (!cl) cl = strstr(req, "content-length:");
            size_t want = cl && cl < eoh ? (size_t)atoi(cl + 15) : 0;
            if (n >= (size_t)(eoh + 4 - req) + want) break;
        }
    }
    req[n] = 0;
    char method[8] = "", path[256] = "";
    sscanf(req, "%7s %255s", method, path);
    const char *body = eoh ? eoh + 4 : "";
    if (method[0]) handle(fd, method, path, body);
    free(req);
}

static void *server(void *arg)
{
    (void)arg;
    while (!g_quit) {
        struct pollfd p = { g_fd, POLLIN, 0 };
        if (poll(&p, 1, 200) <= 0) continue;
        struct sockaddr_in a;
        socklen_t al = sizeof a;
        int c = accept(g_fd, (struct sockaddr *)&a, &al);
        if (c < 0) continue;
        serve(c);
        close(c);
    }
    return NULL;
}

int setup_start(void)
{
    if (g_run) return 0;
    unsigned char r[4];
    if (getentropy(r, 4) != 0) memset(r, 7, 4);
    snprintf(g_pin, sizeof g_pin, "%04u", (unsigned)((r[0] << 8 | r[1]) % 10000));
    g_bad_pins = 0;
    set_status("Waiting for your phone...", 0);
    g_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (g_fd < 0) { set_status("Could not open the setup page (no network?)", 0); return -1; }
    int one = 1;
    setsockopt(g_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(SETUP_PORT);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(g_fd, (struct sockaddr *)&a, sizeof a) < 0 || listen(g_fd, 4) < 0) {
        close(g_fd);
        g_fd = -1;
        set_status("Could not open the setup page (port in use?)", 0);
        return -1;
    }
    g_quit = 0;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 192 * 1024);
    if (pthread_create(&g_thread, &at, server, NULL) != 0) { close(g_fd); g_fd = -1; pthread_attr_destroy(&at); return -1; }
    pthread_attr_destroy(&at);
    g_run = 1;
    plog("setup: page open on port %d", SETUP_PORT);
    return 0;
}

void setup_stop(void)
{
    if (!g_run) return;
    g_quit = 1;
    pthread_join(g_thread, NULL);
    close(g_fd);
    g_fd = -1;
    g_run = 0;
    plog("setup: page closed");
}
