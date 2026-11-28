/* KickVita - read-only chat.
 * Kick's chat history endpoint returns the latest messages of a channel; polling it every couple of seconds and
 * skipping the ids already seen gives a live chat without a websocket. */
#include "chat.h"
#include "kick.h"
#include "httpio.h"          /* plog */
#include <pthread.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <psp2/kernel/threadmgr.h>

#define SEEN_MAX 256
#define POLL_US  2500000

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t g_thread;
static volatile int g_running, g_quit, g_poke;
static long long g_channel;
static ChatLine g_lines[CHAT_KEEP];
static int g_head, g_count;             /* ring buffer */
static char g_seen[SEEN_MAX][48];
static int g_seen_head;
static char g_status[128];
static int g_first_batch;

static int seen(const char *id)
{
    for (int i = 0; i < SEEN_MAX; i++) if (g_seen[i][0] && !strcmp(g_seen[i], id)) return 1;
    return 0;
}

static void mark(const char *id)
{
    snprintf(g_seen[g_seen_head], sizeof g_seen[0], "%s", id);
    g_seen_head = (g_seen_head + 1) % SEEN_MAX;
}

static void on_msg(void *ctx, const char *id, const char *user, unsigned color, const char *text)
{
    (void)ctx;
    pthread_mutex_lock(&g_lock);
    if (id[0] && seen(id)) { pthread_mutex_unlock(&g_lock); return; }
    if (id[0]) mark(id);
    ChatLine *l = &g_lines[(g_head + g_count) % CHAT_KEEP];
    if (g_count == CHAT_KEEP) g_head = (g_head + 1) % CHAT_KEEP;
    else g_count++;
    snprintf(l->id, sizeof l->id, "%s", id);
    snprintf(l->user, sizeof l->user, "%s", user);
    snprintf(l->text, sizeof l->text, "%s", text);
    l->color = color;
    pthread_mutex_unlock(&g_lock);
}

static void *worker(void *arg)
{
    (void)arg;
    int fails = 0;
    while (!g_quit) {
        char err[200] = "";
        int r = kick_chat_poll(g_channel, on_msg, NULL, err, sizeof err);
        pthread_mutex_lock(&g_lock);
        if (r >= 0) {
            fails = 0;
            g_status[0] = 0;
            if (g_first_batch && g_count == 0) snprintf(g_status, sizeof g_status, "Chat is quiet...");
            g_first_batch = 0;
        } else {
            fails++;
            snprintf(g_status, sizeof g_status, "Chat: %s", err);
        }
        pthread_mutex_unlock(&g_lock);
        /* wait (in small steps, so stopping is quick); back off when it keeps failing */
        int steps = (fails ? (fails > 4 ? 40 : 4 * fails) : 1) * (POLL_US / 100000);
        for (int i = 0; i < steps && !g_quit && !g_poke; i++) usleep(100000);
        if (g_poke) { usleep(700000); g_poke = 0; }       /* (give Kick a moment to list the new message) */
    }
    return NULL;
}

void chat_start(long long channel_id)
{
    chat_stop();
    pthread_mutex_lock(&g_lock);
    g_channel = channel_id;
    g_head = g_count = 0;
    memset(g_seen, 0, sizeof g_seen);
    g_seen_head = 0;
    g_first_batch = 1;
    snprintf(g_status, sizeof g_status, channel_id > 0 ? "Loading chat..." : "No chat for this channel");
    pthread_mutex_unlock(&g_lock);
    if (channel_id <= 0) return;
    g_quit = 0;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 128 * 1024);
    if (pthread_create(&g_thread, &at, worker, NULL) == 0) g_running = 1;
    else plog("chat: thread failed");
    pthread_attr_destroy(&at);
}

void chat_stop(void)
{
    if (!g_running) return;
    g_quit = 1;
    pthread_join(g_thread, NULL);
    g_running = 0;
}

int chat_snapshot(ChatLine *out, int max)
{
    pthread_mutex_lock(&g_lock);
    int n = g_count < max ? g_count : max;
    int start = g_count - n;
    for (int i = 0; i < n; i++) out[i] = g_lines[(g_head + start + i) % CHAT_KEEP];
    pthread_mutex_unlock(&g_lock);
    return n;
}

void chat_status(char *out, int cap)
{
    pthread_mutex_lock(&g_lock);
    snprintf(out, cap, "%s", g_status);
    pthread_mutex_unlock(&g_lock);
}

void chat_poke(void) { g_poke = 1; }
