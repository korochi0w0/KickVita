/* KickVita - a Kick account signed in on the Vita itself. See account.h. */
#include "account.h"
#include "kick.h"
#include "curlio.h"
#include "httpio.h"          /* plog */
#include "cJSON.h"
#include "mbedtls/sha256.h"
#include "mbedtls/base64.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>

#ifndef ACCOUNT_FILE
#define ACCOUNT_FILE "ux0:data/KickVita/account.json"
#endif
#ifndef KICK_ID_BASE
#define KICK_ID_BASE "https://id.kick.com"
#endif
#ifndef KICK_API_BASE
#define KICK_API_BASE "https://api.kick.com"
#endif
int getentropy(void *buf, size_t len);

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    char client_id[128], client_secret[192];
    char access[1024], refresh[1024];
    long long expires_at;
    char username[64];
    long long user_id;
} A;
static char pend_verifier[100], pend_state[48];
static struct { char slug[KICK_SLUG_MAX]; long long id; } bcache[16];

/* ---------- storage ---------- */
static void save_locked(void)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "client_id", A.client_id);
    cJSON_AddStringToObject(o, "client_secret", A.client_secret);
    cJSON_AddStringToObject(o, "access_token", A.access);
    cJSON_AddStringToObject(o, "refresh_token", A.refresh);
    cJSON_AddNumberToObject(o, "expires_at", (double)A.expires_at);
    cJSON_AddStringToObject(o, "username", A.username);
    cJSON_AddNumberToObject(o, "user_id", (double)A.user_id);
    char *s = cJSON_Print(o);
    cJSON_Delete(o);
    if (!s) return;
    FILE *f = fopen(ACCOUNT_FILE, "w");
    if (f) { fputs(s, f); fclose(f); }
    free(s);
}

static void jcopy(const cJSON *o, const char *k, char *out, size_t cap)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    if (cJSON_IsString(v) && v->valuestring) snprintf(out, cap, "%s", v->valuestring);
}

void account_load(void)
{
    FILE *f = fopen(ACCOUNT_FILE, "r");
    if (!f) return;
    char buf[4096];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    cJSON *o = cJSON_Parse(buf);
    if (!o) return;
    pthread_mutex_lock(&g_lock);
    jcopy(o, "client_id", A.client_id, sizeof A.client_id);
    jcopy(o, "client_secret", A.client_secret, sizeof A.client_secret);
    jcopy(o, "access_token", A.access, sizeof A.access);
    jcopy(o, "refresh_token", A.refresh, sizeof A.refresh);
    jcopy(o, "username", A.username, sizeof A.username);
    const cJSON *e = cJSON_GetObjectItemCaseSensitive(o, "expires_at");
    if (cJSON_IsNumber(e)) A.expires_at = (long long)e->valuedouble;
    e = cJSON_GetObjectItemCaseSensitive(o, "user_id");
    if (cJSON_IsNumber(e)) A.user_id = (long long)e->valuedouble;
    pthread_mutex_unlock(&g_lock);
    cJSON_Delete(o);
}

int account_configured(void) { return A.client_id[0] && A.client_secret[0]; }
int account_signed_in(void) { return A.access[0] != 0; }
void account_username(char *out, int cap) { pthread_mutex_lock(&g_lock); snprintf(out, cap, "%s", A.username); pthread_mutex_unlock(&g_lock); }
void account_client_id(char *out, int cap) { pthread_mutex_lock(&g_lock); snprintf(out, cap, "%s", A.client_id); pthread_mutex_unlock(&g_lock); }

static void trim_copy(char *out, size_t cap, const char *in)
{
    while (*in == ' ' || *in == '\t' || *in == '\r' || *in == '\n') in++;
    snprintf(out, cap, "%s", in);
    size_t n = strlen(out);
    while (n && (out[n - 1] == ' ' || out[n - 1] == '\t' || out[n - 1] == '\r' || out[n - 1] == '\n')) out[--n] = 0;
}

void account_set_client(const char *id, const char *secret)
{
    pthread_mutex_lock(&g_lock);
    trim_copy(A.client_id, sizeof A.client_id, id);
    if (secret && secret[0]) trim_copy(A.client_secret, sizeof A.client_secret, secret);
    save_locked();
    pthread_mutex_unlock(&g_lock);
}

void account_logout(void)
{
    pthread_mutex_lock(&g_lock);
    A.access[0] = A.refresh[0] = A.username[0] = 0;
    A.expires_at = 0;
    A.user_id = 0;
    save_locked();
    pthread_mutex_unlock(&g_lock);
}

/* ---------- PKCE ---------- */
static void b64url(const unsigned char *in, size_t n, char *out, size_t cap)
{
    size_t olen = 0;
    if (mbedtls_base64_encode((unsigned char *)out, cap, &olen, in, n) != 0) { if (cap) out[0] = 0; return; }
    out[olen] = 0;
    for (char *p = out; *p; p++) { if (*p == '+') *p = '-'; else if (*p == '/') *p = '_'; }
    size_t L = strlen(out);
    while (L && out[L - 1] == '=') out[--L] = 0;
}

static void random_token(char *out, size_t cap, int bytes)
{
    unsigned char r[64];
    if (bytes > 64) bytes = 64;
    if (getentropy(r, (size_t)bytes) != 0) {             /* (should not happen) */
        for (int i = 0; i < bytes; i++) r[i] = (unsigned char)(rand() ^ (int)time(NULL) ^ (i * 131));
    }
    b64url(r, (size_t)bytes, out, cap);
}

void account_pkce_challenge(const char *verifier, char *out, size_t cap)
{
    unsigned char h[32];
    mbedtls_sha256((const unsigned char *)verifier, strlen(verifier), h, 0);
    b64url(h, 32, out, cap);
}

void account_login_url(char *out, size_t cap)
{
    char challenge[64], cid[256], red[128], scope[64];
    pthread_mutex_lock(&g_lock);
    random_token(pend_verifier, sizeof pend_verifier, 48);
    random_token(pend_state, sizeof pend_state, 18);
    account_pkce_challenge(pend_verifier, challenge, sizeof challenge);
    kick_urlencode(A.client_id, cid, sizeof cid);
    pthread_mutex_unlock(&g_lock);
    kick_urlencode(ACCOUNT_REDIRECT, red, sizeof red);
    kick_urlencode("user:read chat:write", scope, sizeof scope);
    snprintf(out, cap, "%s/oauth/authorize?response_type=code&client_id=%s&redirect_uri=%s&scope=%s"
             "&code_challenge=%s&code_challenge_method=S256&state=%s", KICK_ID_BASE, cid, red, scope, challenge, pend_state);
}

static void urldecode(const char *in, size_t n, char *out, size_t cap)
{
    size_t k = 0;
    for (size_t i = 0; i < n && k + 1 < cap; i++) {
        if (in[i] == '%' && i + 2 < n && isxdigit((unsigned char)in[i + 1]) && isxdigit((unsigned char)in[i + 2])) {
            char h[3] = { in[i + 1], in[i + 2], 0 };
            out[k++] = (char)strtol(h, NULL, 16);
            i += 2;
        } else out[k++] = in[i] == '+' ? ' ' : in[i];
    }
    out[k] = 0;
}

static int query_value(const char *s, const char *key, char *out, size_t cap)
{
    size_t kl = strlen(key);
    for (const char *p = s; p && *p; ) {
        if (!strncmp(p, key, kl) && p[kl] == '=') {
            const char *v = p + kl + 1, *e = v;
            while (*e && *e != '&' && *e != '#' && *e != ' ') e++;
            urldecode(v, (size_t)(e - v), out, cap);
            return 1;
        }
        const char *amp = strpbrk(p, "?&");
        p = amp ? amp + 1 : NULL;
    }
    return 0;
}

int account_parse_landed(const char *landed, char *code, size_t ccap, char *state, size_t scap)
{
    char t[2048];
    trim_copy(t, sizeof t, landed);
    code[0] = state[0] = 0;
    if (strchr(t, '=')) {
        query_value(t, "code", code, ccap);
        query_value(t, "state", state, scap);
    } else snprintf(code, ccap, "%s", t);       /* just the code */
    return code[0] != 0;
}

/* ---------- HTTPS to Kick's sign-in server and API ---------- */
typedef struct { char *buf; size_t len, cap; } Body;
static int body_cb(void *ctx, const uint8_t *d, size_t n)
{
    Body *b = ctx;
    if (b->len + n + 1 > 256 * 1024) return 1;
    if (b->len + n + 1 > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 4096;
        while (nc < b->len + n + 1) nc *= 2;
        char *nb = realloc(b->buf, nc);
        if (!nb) return 1;
        b->buf = nb; b->cap = nc;
    }
    memcpy(b->buf + b->len, d, n);
    b->len += n;
    b->buf[b->len] = 0;
    return 0;
}
static int no_stop(void *c) { (void)c; return 0; }

/* returns the HTTP status (0 = no answer); *json parsed answer (or NULL) */
static int http(const char *method, const char *url, const char *auth, const char *ctype, const char *body,
                cJSON **json, char *err, size_t errsz)
{
    Body b = { 0 };
    CioRequest rq;
    memset(&rq, 0, sizeof rq);
    char hdr[1200] = "";
    if (auth && auth[0]) snprintf(hdr, sizeof hdr, "Authorization: Bearer %s\r\n", auth);
    rq.url = url;
    rq.connect_timeout_s = 10;
    rq.idle_timeout_s = 15;
    rq.data = body_cb;
    rq.stop = no_stop;
    rq.ctx = &b;
    rq.ua = "KickVita/1.4 (PS Vita)";
    rq.accept = "application/json";
    rq.extra_headers = hdr;
    if (method && !strcmp(method, "POST")) {
        rq.method = "POST";
        rq.body = body ? body : "";
        rq.body_len = body ? strlen(body) : 0;
        rq.content_type = ctype;
    }
    int status = 0;
    err[0] = 0;
    int r = cio_get(&rq, &status, err, errsz);
    if (r < 0 && status == 0) { free(b.buf); if (!err[0]) snprintf(err, errsz, "No answer"); if (json) *json = NULL; return 0; }
    if (json) *json = b.buf ? cJSON_ParseWithLength(b.buf, b.len) : NULL;
    if (status >= 400 && b.buf) plog("account: %s %s -> HTTP %d %.160s", method ? method : "GET", url, status, b.buf);
    free(b.buf);
    return status;
}

static void store_tokens_locked(const cJSON *t)
{
    jcopy(t, "access_token", A.access, sizeof A.access);
    jcopy(t, "refresh_token", A.refresh, sizeof A.refresh);
    const cJSON *e = cJSON_GetObjectItemCaseSensitive(t, "expires_in");
    long long exp = 3600;
    if (cJSON_IsNumber(e)) exp = (long long)e->valuedouble;
    else if (cJSON_IsString(e) && e->valuestring) exp = atoll(e->valuestring);
    if (exp <= 0) exp = 3600;
    A.expires_at = (long long)time(NULL) + exp;
}

static void form_add(char *f, size_t cap, const char *k, const char *v)
{
    char enc[1600];
    kick_urlencode(v, enc, sizeof enc);
    size_t n = strlen(f);
    snprintf(f + n, cap - n, "%s%s=%s", n ? "&" : "", k, enc);
}

int account_finish(const char *landed, char *err, size_t errsz)
{
    char code[600], state[100];
    if (!account_parse_landed(landed, code, sizeof code, state, sizeof state)) {
        snprintf(err, errsz, "No sign-in code in that address");
        return -1;
    }
    char form[3000] = "", verifier[100];
    pthread_mutex_lock(&g_lock);
    if (!pend_verifier[0]) { pthread_mutex_unlock(&g_lock); snprintf(err, errsz, "Start the sign-in from this page first"); return -1; }
    if (state[0] && strcmp(state, pend_state)) { pthread_mutex_unlock(&g_lock); snprintf(err, errsz, "That sign-in was started somewhere else: start again here"); return -1; }
    snprintf(verifier, sizeof verifier, "%s", pend_verifier);
    form_add(form, sizeof form, "grant_type", "authorization_code");
    form_add(form, sizeof form, "client_id", A.client_id);
    form_add(form, sizeof form, "client_secret", A.client_secret);
    form_add(form, sizeof form, "redirect_uri", ACCOUNT_REDIRECT);
    form_add(form, sizeof form, "code_verifier", verifier);
    form_add(form, sizeof form, "code", code);
    pthread_mutex_unlock(&g_lock);

    cJSON *j = NULL;
    int st = http("POST", KICK_ID_BASE "/oauth/token", NULL, "application/x-www-form-urlencoded", form, &j, err, errsz);
    if (st != 200 || !cJSON_GetObjectItemCaseSensitive(j, "access_token")) {
        if (st) snprintf(err, errsz, "Kick refused the sign-in (HTTP %d). Check the client secret and the redirect URL.", st);
        cJSON_Delete(j);
        return -1;
    }
    pthread_mutex_lock(&g_lock);
    store_tokens_locked(j);
    pend_verifier[0] = pend_state[0] = 0;
    save_locked();
    char access[1024];
    snprintf(access, sizeof access, "%s", A.access);
    pthread_mutex_unlock(&g_lock);
    cJSON_Delete(j);

    /* who signed in */
    st = http("GET", KICK_API_BASE "/public/v1/users", access, NULL, NULL, &j, err, errsz);
    if (st == 200) {
        const cJSON *d = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(j, "data"), 0);
        pthread_mutex_lock(&g_lock);
        jcopy(d, "name", A.username, sizeof A.username);
        const cJSON *u = cJSON_GetObjectItemCaseSensitive(d, "user_id");
        if (cJSON_IsNumber(u)) A.user_id = (long long)u->valuedouble;
        save_locked();
        pthread_mutex_unlock(&g_lock);
    }
    cJSON_Delete(j);
    plog("account: signed in as %s", A.username);
    return 0;
}

static int refresh(char *err, size_t errsz)
{
    char form[3000] = "";
    pthread_mutex_lock(&g_lock);
    if (!A.refresh[0]) { pthread_mutex_unlock(&g_lock); snprintf(err, errsz, "Signed out: sign in again (Settings)"); return -1; }
    form_add(form, sizeof form, "grant_type", "refresh_token");
    form_add(form, sizeof form, "client_id", A.client_id);
    form_add(form, sizeof form, "client_secret", A.client_secret);
    form_add(form, sizeof form, "refresh_token", A.refresh);
    pthread_mutex_unlock(&g_lock);
    cJSON *j = NULL;
    int st = http("POST", KICK_ID_BASE "/oauth/token", NULL, "application/x-www-form-urlencoded", form, &j, err, errsz);
    if (st != 200 || !cJSON_GetObjectItemCaseSensitive(j, "access_token")) {
        cJSON_Delete(j);
        if (st == 400 || st == 401) { account_logout(); snprintf(err, errsz, "Your Kick sign-in ended: sign in again (Settings)"); }
        else if (st) snprintf(err, errsz, "Could not renew the sign-in (HTTP %d)", st);
        return -1;
    }
    pthread_mutex_lock(&g_lock);
    store_tokens_locked(j);
    save_locked();
    pthread_mutex_unlock(&g_lock);
    cJSON_Delete(j);
    plog("account: token renewed");
    return 0;
}

/* an API call with the token (renewed first when it is about to run out, and once more on a 401) */
static int api(const char *method, const char *path, const char *json_body, cJSON **out, char *err, size_t errsz)
{
    char url[512], access[1024];
    snprintf(url, sizeof url, "%s%s", KICK_API_BASE, path);
    if (!account_signed_in()) { snprintf(err, errsz, "Not signed in"); return -1; }
    if ((long long)time(NULL) > A.expires_at - 60 && refresh(err, errsz) < 0) return -1;
    for (int attempt = 0; attempt < 2; attempt++) {
        pthread_mutex_lock(&g_lock);
        snprintf(access, sizeof access, "%s", A.access);
        pthread_mutex_unlock(&g_lock);
        int st = http(method, url, access, "application/json", json_body, out, err, errsz);
        if (st == 401 && attempt == 0) {
            cJSON_Delete(*out);
            *out = NULL;
            if (refresh(err, errsz) < 0) return -1;
            continue;
        }
        return st;
    }
    return -1;
}

static long long broadcaster_id(const char *slug, char *err, size_t errsz)
{
    for (int i = 0; i < 16; i++) if (bcache[i].id && !strcmp(bcache[i].slug, slug)) return bcache[i].id;
    char path[160], es[100];
    kick_urlencode(slug, es, sizeof es);
    snprintf(path, sizeof path, "/public/v1/channels?slug=%s", es);
    cJSON *j = NULL;
    int st = api("GET", path, NULL, &j, err, errsz);
    long long id = 0;
    if (st == 200) {
        const cJSON *d = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(j, "data"), 0);
        const cJSON *b = cJSON_GetObjectItemCaseSensitive(d, "broadcaster_user_id");
        if (cJSON_IsNumber(b)) id = (long long)b->valuedouble;
    }
    cJSON_Delete(j);
    if (id) {
        static int next;
        snprintf(bcache[next].slug, sizeof bcache[next].slug, "%s", slug);
        bcache[next].id = id;
        next = (next + 1) % 16;
    } else if (!err[0]) snprintf(err, errsz, "Could not find channel %s", slug);
    return id;
}

int account_send_chat(const char *slug, long long uid, const char *text, const char *reply_to, char *err, size_t errsz)
{
    err[0] = 0;
    if (!text || !text[0]) { snprintf(err, errsz, "Empty message"); return -1; }
    if (uid <= 0) uid = broadcaster_id(slug, err, errsz);
    if (uid <= 0) return -1;
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "broadcaster_user_id", (double)uid);
    char t[1200];
    snprintf(t, sizeof t, "%.500s", text);
    cJSON_AddStringToObject(o, "content", t);
    cJSON_AddStringToObject(o, "type", "user");
    if (reply_to && reply_to[0]) cJSON_AddStringToObject(o, "reply_to_message_id", reply_to);
    char *body = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    cJSON *j = NULL;
    int st = api("POST", "/public/v1/chat", body, &j, err, errsz);
    free(body);
    int ok = st == 200;
    if (ok) {
        const cJSON *d = cJSON_GetObjectItemCaseSensitive(j, "data");
        const cJSON *sent = cJSON_GetObjectItemCaseSensitive(d, "is_sent");
        if (cJSON_IsBool(sent) && !cJSON_IsTrue(sent)) ok = 0;
    }
    if (!ok && st > 0) {
        char msg[160] = "";
        jcopy(j, "message", msg, sizeof msg);
        if (st == 403) snprintf(err, errsz, "Kick did not allow it (%s): followers-only, banned, or missing the chat scope?", msg[0] ? msg : "403");
        else snprintf(err, errsz, "Not sent: %s", msg[0] ? msg : "error");
        if (st == 0 && !msg[0]) snprintf(err, errsz, "Not sent");
    }
    cJSON_Delete(j);
    return ok ? 0 : -1;
}
