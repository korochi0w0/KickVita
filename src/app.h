/* KickVita - shared state */
#ifndef APP_H
#define APP_H
#include <pthread.h>
#include <vita2d.h>
#include "kick.h"

#ifndef APP_VERSION
#define APP_VERSION "v1.4.0"
#endif
#define DATA_DIR       "ux0:data/KickVita"

#define MAX_FAV    64
#define MAX_LIST   30
#define MAX_CATS   96
#define MAX_VIDS   20

/* ---------- settings ---------- */
enum { LAYOUT_AUTO, LAYOUT_TV, LAYOUT_HANDHELD, NLAYOUT };
enum { Q_AUTO, Q_1080, Q_720, Q_480, Q_360, Q_160, NQUALITY };
extern const int QUALITY_H[NQUALITY];
extern const char *const QUALITY_NAME[NQUALITY];

typedef struct {
    int net_mode;
    char bridge[96];
    int quality;
    int chat_on;
    int layout;
    int hide_mature;
} Settings;
extern Settings settings;
void save_settings(void);
void load_settings(void);
int  tv_mode(void);                 /* the layout in use: 1 TV (desktop-like), 0 handheld */

/* ---------- data (guarded by g_data; the UI holds it while it reads and draws) ---------- */
typedef struct {
    int loaded, loading;
    int rc;                          /* last result: >= 0 ok, else KICK_ERR_* */
    char err[200];
} ListState;

extern pthread_mutex_t g_data;
extern KickChannel favs[MAX_FAV];  extern int nfav;          extern ListState favs_st;
extern KickChannel top[MAX_LIST];  extern int ntop;          extern ListState top_st;
extern KickCategory cats[MAX_CATS]; extern int ncats;        extern ListState cats_st;  extern int cats_page, cats_more;
extern KickChannel catstreams[MAX_LIST]; extern int ncatstreams; extern ListState catstreams_st; extern int catstreams_for;
extern KickChannel results[MAX_LIST]; extern int nresults;   extern ListState results_st;
extern char search_q[128];
/* the channel page: a channel with its past broadcasts and clips (JOB_CHANNEL, arg = slug) */
extern KickChannel chanpage;
extern KickVideo vids[MAX_VIDS], clipsv[MAX_VIDS];
extern int nvids, nclips;
extern ListState chanpage_st;
extern char chanpage_for[KICK_SLUG_MAX];
extern char status_err[256];         /* the latest list error worth showing */
extern int status_block;             /* ... and it is "Kick refused the console" */

int  fav_index(const char *slug);
void toggle_fav(const KickChannel *c, char *msg, int cap);
void add_fav_slug(const char *slug);
void load_favs(void);

/* ---------- background jobs ---------- */
enum { JOB_RESOLVE, JOB_CHATSEND, JOB_SEARCH, JOB_CHANNEL, JOB_CATSTREAMS, JOB_TOP, JOB_CATS, JOB_CATS_MORE, JOB_AUTH, JOB_FAVS, JOB_TEST, NJOBS };
void jobs_start(void);
void post_job(int type, const char *arg);
int  job_busy(int type);

/* JOB_RESOLVE: the channel to watch */
extern KickChannel resolved;
extern char resolved_playback[KICK_URL_MAX];
extern char resolved_slug[KICK_SLUG_MAX];
extern int resolve_rc;
extern char resolve_err[256];
extern volatile int resolve_done;
/* JOB_AUTH: signed in on the bridge? (auth_checked: an answer has come) */
extern KickAuth auth;
extern volatile int auth_checked;
/* JOB_CHATSEND: fill these, then post the job */
extern char chat_send_text[600], chat_send_slug[KICK_SLUG_MAX], chat_send_reply[64];
extern long long chat_send_uid;
extern volatile int chat_send_done;
extern int chat_send_ok;
extern char chat_send_err[200];
/* JOB_TEST */
extern char test_result[400];
extern volatile int test_done;

/* ---------- small helpers ---------- */
unsigned now_ms(void);
int wifi_up(void);
void fmt_viewers(int v, char *out, int cap);
void set_note(int err, const char *fmt, ...);
extern char note[256];
extern int note_err;
extern unsigned note_until;

/* ---------- calls into main.c ---------- */
enum { IME_ADD, IME_SEARCH, IME_BRIDGE, IME_CHAT };
void app_watch(const KickChannel *c);
void app_watch_video(const KickVideo *v, const KickChannel *c);
void app_channel(const KickChannel *c);     /* open the channel page */
void app_ime(int purpose);
void app_settings(void);
#endif
