/* Host preview driver: fills KickVita's lists with sample channels and renders each screen to a PPM file. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "app.h"
#include "views.h"
#include "watch.h"
#include "tsplayer.h"

extern uint32_t fb[960 * 544];
extern unsigned fake_now;
extern int fake_player_state;

static void save(const char *name)
{
    char p[128];
    snprintf(p, sizeof p, "out/%s.ppm", name);
    FILE *f = fopen(p, "wb");
    fprintf(f, "P6 960 544 255\n");
    for (int i = 0; i < 960 * 544; i++) { uint32_t c = fb[i]; unsigned char rgb[3] = { c & 255, (c >> 8) & 255, (c >> 16) & 255 }; fwrite(rgb, 3, 1, f); }
    fclose(f);
}

static void frames(int n, unsigned pressed)
{
    for (int i = 0; i < n; i++) {
        views_input(i == 0 ? pressed : 0, NULL);
        memset(fb, 0, sizeof fb);
        views_draw();
        fake_now += 16;
    }
}

static void ch(KickChannel *c, const char *slug, const char *name, const char *title, const char *cat, int viewers, int live, long long id)
{
    memset(c, 0, sizeof *c);
    snprintf(c->slug, sizeof c->slug, "%s", slug);
    snprintf(c->name, sizeof c->name, "%s", name);
    snprintf(c->title, sizeof c->title, "%s", title);
    snprintf(c->category, sizeof c->category, "%s", cat);
    c->viewers = viewers; c->live = live; c->channel_id = id;
    if (live == 1) snprintf(c->thumb, sizeof c->thumb, "https://web.kick.com/api/v1/channels/%lld/thumbnail.jpeg", id);
    if (id % 3) snprintf(c->avatar, sizeof c->avatar, "https://files.kick.com/avatar/%s.webp", slug);
}

int main(void)
{
    const char *names[] = { "Absi", "LACOBRAAA", "justketh", "Rolex", "Ice Poseidon", "xQc", "Adin Ross", "Amouranth",
                            "Trainwreckstv", "ac7ionman", "Westcol", "Roshtein" };
    const char *titles[] = { "LATE NIGHT JUST CHATTING - !socials", "412 con LA COBRA - PROGRAMA DE FUTBOL Y DEBATE",
                             "IRL PATTAYA Fireworks Festival Day 1 !xmascard", "Ranked grind to Champion, no breaks",
                             "Bangkok night market IRL with chat", "REACT STREAM - drama, videos, everything",
                             "BRAND RISK SUNDAY w/ special guests", "cozy morning stream", "High stakes slots", "Fortnite with viewers",
                             "Partido en vivo - comentando todo", "Big bonus hunt tonight" };
    const char *catn[] = { "Just Chatting", "Just Chatting", "IRL", "Counter-Strike 2", "IRL", "Just Chatting", "Just Chatting",
                           "Pools, Hot Tubs & Bikinis", "Slots & Casino", "Fortnite", "Just Chatting", "Slots & Casino" };
    int views_[] = { 50807, 44993, 1229, 18400, 9120, 61000, 33100, 7400, 12900, 3100, 27600, 15200 };
    for (int i = 0; i < 12; i++) ch(&top[i], names[i], names[i], titles[i], catn[i], views_[i], 1, 1000 + i);
    for (int i = 0; i < 12; i++) for (char *p = top[i].slug; *p; p++) if (*p == ' ') *p = '_';
    ntop = 12; top_st.loaded = 1;
    top[7].mature = 1;
    ch(&favs[0], "xqc", "xQc", "REACT STREAM - drama, videos, everything", "Just Chatting", 61000, 1, 668);
    ch(&favs[1], "adinross", "Adin Ross", "BRAND RISK SUNDAY w/ special guests", "Just Chatting", 33100, 1, 669);
    ch(&favs[2], "westcol", "Westcol", "Partido en vivo - comentando todo", "Just Chatting", 27600, 1, 670);
    ch(&favs[3], "sleepy", "SleepyStreamer", "", "", 0, 0, 671);
    ch(&favs[4], "nightcrawler", "NightCrawler", "", "", 0, 0, 672);
    ch(&favs[5], "speedrunjoe", "SpeedrunJoe", "", "", 0, 0, 673);
    ch(&favs[6], "newchannel", "newchannel", "", "", 0, -1, 0);
    nfav = 7; favs_st.loaded = 1;
    const char *cn[] = { "Grand Theft Auto V (GTA)", "Just Chatting", "Grand Theft Auto VI (GTA)", "Slots & Casino", "IRL",
                         "Counter-Strike 2", "Fortnite", "Call of Duty: Warzone", "League of Legends", "Minecraft", "Valorant",
                         "Pools, Hot Tubs & Bikinis", "Music", "Chess", "Rust", "Apex Legends", "Dota 2", "EA Sports FC 26" };
    int cv[] = { 316962, 281635, 259457, 120400, 96500, 61000, 52300, 40100, 33300, 30200, 28800, 22100, 15200, 9800, 9100, 8700, 8100, 7600 };
    for (int i = 0; i < 18; i++) {
        cats[i].id = i + 1; snprintf(cats[i].name, sizeof cats[i].name, "%s", cn[i]); cats[i].viewers = cv[i];
        snprintf(cats[i].banner, sizeof cats[i].banner, "https://files.kick.com/images/subcategories/%d/banner.webp", i);
    }
    ncats = 18; cats_st.loaded = 1;
    for (int i = 0; i < 9; i++) catstreams[i] = top[(i * 5) % 12];
    ncatstreams = 9; catstreams_for = 3; catstreams_st.loaded = 1;
    snprintf(search_q, sizeof search_q, "xqc");
    ch(&results[0], "xqc", "xQc", "REACT STREAM - drama, videos, everything", "Just Chatting", 61000, 1, 668);
    ch(&results[1], "xqcfan", "XqcFan", "", "", 0, 0, 900);
    ch(&results[2], "xqc_clips", "xqc_clips", "", "", 0, 0, 901);
    nresults = 3; results_st.loaded = 1;

    const unsigned UP = 0x10, RIGHT = 0x20, DOWN = 0x40, LEFT = 0x80, R1 = 0x200, L1 = 0x100, OK = 0x4000;
    (void)UP; (void)LEFT; (void)L1;

    /* ---------------- TV ---------------- */
    settings.layout = LAYOUT_TV;
    extern void gfx_init(void);
    gfx_init();
    views_init();
    frames(30, 0);                       save("tv_home");
    frames(1, DOWN); frames(1, RIGHT); frames(30, 0); save("tv_home_focus");
    frames(1, DOWN); frames(1, DOWN); frames(40, 0); save("tv_home_categories");
    frames(1, LEFT); frames(1, LEFT); frames(1, LEFT); frames(1, DOWN); frames(20, 0); save("tv_sidebar");
    frames(1, RIGHT); frames(1, R1); frames(30, 0); save("tv_browse");
    frames(1, RIGHT); frames(1, RIGHT); frames(1, OK); frames(30, 0); save("tv_category");
    frames(1, R1); frames(30, 0); save("tv_following");
    frames(1, R1); frames(30, 0);       save("tv_search");

    KickChannel w = favs[0];
    watch_begin(&w, "https://x/y.m3u8");
    memset(fb, 0, sizeof fb); fake_now += 100; watch_draw(); save("tv_watch_theater");
    watch_input(0x8000 /* square */, NULL); fake_now += 10; memset(fb, 0, sizeof fb); watch_draw(); save("tv_watch_fullscreen");
    watch_input(0x8000, NULL);
    watch_input(0x1000 /* triangle */, NULL); memset(fb, 0, sizeof fb); watch_draw(); save("tv_watch_quality");
    watch_input(0x2000 /* back */, NULL);
    fake_player_state = TSP_CONNECTING; fake_now += 9000; memset(fb, 0, sizeof fb); watch_draw(); save("tv_watch_connecting");
    fake_player_state = TSP_PLAYING;
    watch_end();

    /* ---------------- handheld ---------------- */
    settings.layout = LAYOUT_HANDHELD;
    views_layout_changed();
    views_init();
    frames(30, 0);                       save("hh_following");
    frames(1, R1); frames(30, 0);        save("hh_live");
    frames(1, DOWN); frames(1, RIGHT); frames(30, 0); save("hh_live_focus");
    frames(1, R1); frames(30, 0);        save("hh_browse");
    frames(1, DOWN); frames(1, OK); frames(30, 0); save("hh_category");
    frames(1, R1); frames(30, 0);        save("hh_search");
    watch_begin(&w, "https://x/y.m3u8");
    fake_now += 100; memset(fb, 0, sizeof fb); watch_draw(); save("hh_watch_osd");
    fake_now += 6000; memset(fb, 0, sizeof fb); watch_draw(); save("hh_watch_clean");
    watch_input(0x1000, NULL); memset(fb, 0, sizeof fb); watch_draw(); save("hh_watch_quality");
    watch_end();
    /* chat close-ups */
    settings.layout = LAYOUT_TV;
    watch_begin(&w, "https://x/y.m3u8");
    fake_now += 100; memset(fb, 0, sizeof fb); watch_draw(); save("tv_watch_emotes");
    watch_end();
    /* channel page + recorded videos + reply pick */
    {
        extern void app_channel(const KickChannel *c);
        KickChannel off = favs[3];
        const char *vt[] = { "MEGA DAY - drama, news, videos", "Sunday stream with chat", "IRL Bangkok part 2", "Ranked grind (no breaks)", "Late night talk", "Reacting to your clips" };
        const char *dt[] = { "Nov 25", "Nov 23", "Nov 21", "Nov 19", "Nov 18", "Nov 16" };
        int du[] = { 41017000, 14400000, 9700000, 22000000, 5400000, 7300000 };
        for (int i = 0; i < 6; i++) {
            memset(&vids[i], 0, sizeof vids[i]);
            snprintf(vids[i].title, sizeof vids[i].title, "%s", vt[i]); snprintf(vids[i].date, sizeof vids[i].date, "%s", dt[i]);
            vids[i].duration_ms = du[i]; vids[i].views = 34004 / (i + 1); snprintf(vids[i].category, 64, "Just Chatting");
            snprintf(vids[i].thumb, sizeof vids[i].thumb, "https://vod/%d.jpg", i); snprintf(vids[i].source, 64, "https://x/v.m3u8");
        }
        nvids = 6;
        const char *ct[] = { "no way he hit that", "chat lost it", "the clutch", "funniest moment" };
        for (int i = 0; i < 4; i++) {
            memset(&clipsv[i], 0, sizeof clipsv[i]);
            snprintf(clipsv[i].title, sizeof clipsv[i].title, "%s", ct[i]); clipsv[i].duration_ms = (12 + i * 9) * 1000; clipsv[i].views = 2900 / (i + 1);
            clipsv[i].is_clip = 1; snprintf(clipsv[i].creator, 64, "clipper%d", i); snprintf(clipsv[i].thumb, sizeof clipsv[i].thumb, "https://clip/%d.webp", i);
            snprintf(clipsv[i].source, 64, "https://x/c.m3u8");
        }
        nclips = 4;
        settings.layout = LAYOUT_TV; views_layout_changed();
        app_channel(&off); chanpage = off; chanpage_st.loaded = 1; chanpage_st.loading = 0; nvids = 6; nclips = 4;
        frames(30, 0); save("tv_channel");
        settings.layout = LAYOUT_HANDHELD; views_layout_changed();
        app_channel(&off); chanpage_st.loaded = 1; chanpage_st.loading = 0; nvids = 6; nclips = 4;
        frames(1, DOWN); frames(30, 0); save("hh_channel");
        settings.layout = LAYOUT_TV;
        watch_begin_video(&vids[0], &off);
        fake_now += 100; memset(fb, 0, sizeof fb); watch_draw(); save("tv_vod");
        watch_input(0x20 /* right */, NULL); watch_input(0x20, NULL); memset(fb, 0, sizeof fb); watch_draw(); save("tv_vod_seek");
        watch_end();
        settings.layout = LAYOUT_HANDHELD;
        watch_begin_video(&clipsv[0], &off);
        fake_now += 100; memset(fb, 0, sizeof fb); watch_draw(); save("hh_clip");
        watch_end();
        settings.layout = LAYOUT_TV;
        watch_begin(&w, "https://x/y.m3u8");
        watch_input(0x10 /* up */, NULL); watch_input(0x10, NULL); watch_input(0x10, NULL);
        fake_now += 50; memset(fb, 0, sizeof fb); watch_draw(); save("tv_reply_pick");
        watch_end();
    }
    puts("rendered");
    return 0;
}
