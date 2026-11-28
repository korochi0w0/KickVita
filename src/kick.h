/* KickVita - Kick.com API access (direct or through the LAN bridge) */
#ifndef KICK_H
#define KICK_H
#include <stddef.h>
#include <stdint.h>

#define KICK_SLUG_MAX   64
#define KICK_TITLE_MAX  192
#define KICK_URL_MAX    3072     /* Kick's playback links carry a signed token: 800+ characters */
#define KICK_IMG_MAX    320

typedef struct {
    char slug[KICK_SLUG_MAX];       /* channel id in URLs (kick.com/<slug>) */
    char name[KICK_SLUG_MAX];       /* display name */
    char title[KICK_TITLE_MAX];     /* stream title */
    char category[64];
    char language[24];
    int  live;                      /* 1 live, 0 offline, -1 unknown (not fetched yet) */
    int  viewers;
    int  mature;
    int  category_id;
    long long channel_id;           /* thumbnails, chat history */
    long long user_id;              /* the broadcaster's user id (sending chat) */
    long long chatroom_id;
    char thumb[KICK_IMG_MAX];       /* live preview picture (JPEG), "" if none */
    char avatar[KICK_IMG_MAX];      /* profile picture, "" if none */
} KickChannel;

typedef struct {
    int  id;
    char name[64];
    char slug[64];
    int  viewers;
    char banner[KICK_IMG_MAX];      /* WebP */
} KickCategory;

/* a past broadcast (VOD) or a clip */
typedef struct {
    char id[64];
    char title[KICK_TITLE_MAX];
    char source[768];               /* HLS playlist */
    char thumb[KICK_IMG_MAX];
    int  duration_ms;
    int  views;
    char date[24];                  /* "Nov 25" */
    char category[64];
    char creator[64];               /* clips: who made it */
    int  is_clip;
} KickVideo;

/* Connection modes */
enum { KICK_NET_AUTO = 0, KICK_NET_DIRECT, KICK_NET_BRIDGE, KICK_NET_MODES };

void kick_set_net(int mode, const char *bridge_addr);   /* bridge_addr "192.168.1.20:8787" (or "") */
const char *kick_net_name(int mode);
const char *kick_last_route(void);                      /* "direct" / "bridge" / "" */

/* Errors */
#define KICK_OK            0
#define KICK_ERR_NET      -1   /* no answer / TLS failed */
#define KICK_ERR_BLOCK    -2   /* Kick (Cloudflare) refused the console: needs the bridge */
#define KICK_ERR_NOTFOUND -3
#define KICK_ERR_PARSE    -4
#define KICK_ERR_NOBRIDGE -5   /* bridge mode with no address */

/* GET of a Kick address (https://kick.com/..., https://web.kick.com/..., https://files.kick.com/...).
 * Body is malloc'd and NUL terminated (also on KICK_ERR_NOTFOUND); the caller frees *out.
 * Auto: direct first, then the bridge when Kick refuses (and the bridge first from then on). */
int kick_get_url(const char *url, char **out, size_t *len, char *err, size_t errsz);
/* same, for a kick.com path ("/api/v2/channels/xqc") */
int kick_get(const char *path, char **out, size_t *len, char *err, size_t errsz);

/* One channel by slug: live state, title, chat ids; playback (may be NULL) gets the HLS link when live */
int kick_channel(const char *slug, KickChannel *ch, char *playback, size_t pcap, char *err, size_t errsz);
/* Live channels by viewers, all categories (category_id 0) or one. Returns the count or a negative error. */
int kick_livestreams(int category_id, KickChannel *out, int max, char *err, size_t errsz);
/* Categories by viewers, page 1.. */
int kick_categories(KickCategory *out, int max, int page, char *err, size_t errsz);
/* a channel's past broadcasts / clips (newest first) */
int kick_videos(const char *slug, KickVideo *out, int max, char *err, size_t errsz);
int kick_clips(const char *slug, KickVideo *out, int max, char *err, size_t errsz);
/* Channel search */
int kick_search(const char *query, KickChannel *out, int max, char *err, size_t errsz);

/* Chat history (latest messages), oldest first. text keeps Kick's emote tokens "[emote:ID:NAME]". */
typedef void (*KickChatCb)(void *ctx, const char *id, const char *user, unsigned color, const char *text);
/* (replies: reply_to is the message id answered, "" for a plain message) */
int kick_chat_poll(long long channel_id, KickChatCb cb, void *ctx, char *err, size_t errsz);

int kick_bridge_ping(char *err, size_t errsz);

/* Signing in happens on the computer running the bridge (Kick's own login page, in a browser there);
 * the console asks the bridge whether it is signed in, and sends chat through it. */
typedef struct {
    int bridge_ok;                  /* the bridge answered */
    int signed_in;
    int configured;                 /* the bridge has a Kick app (client id) set up */
    char username[64];
    char login_url[160];            /* where to sign in (on the bridge's computer) */
    char err[200];
} KickAuth;
int kick_auth_status(KickAuth *a);
/* send a chat message as the signed-in user; broadcaster_user_id 0 = the bridge looks it up from the slug */
int kick_chat_send(const char *slug, long long broadcaster_user_id, const char *text, const char *reply_to, char *err, size_t errsz);
/* "[emote:37226:KEKW]" at s: 1 and the id / name / length of the token */
int kick_emote_at(const char *s, char *id, int idcap, char *name, int namecap, int *len);

void kick_urlencode(const char *in, char *out, size_t cap);
void kick_normalize_slug(const char *in, char *out, size_t cap);
/* the live preview picture of a channel */
void kick_thumb_url(long long channel_id, char *out, size_t cap);
#endif
