/* KickVita - the watch screen (TV: theater layout with chat beside; handheld: full screen with overlays) */
#ifndef WATCH_H
#define WATCH_H
#include "gfx.h"

void watch_begin(const KickChannel *c, const char *playback);
/* returns 1 when the viewer left (back to the lists). The caller holds g_data. */
int  watch_input(unsigned pressed, const Touch *t);
void watch_draw(void);
void watch_end(void);
/* the channel being watched (for sending chat) */
void watch_channel(char *slug, int scap, long long *uid);
/* a past broadcast or clip */
void watch_begin_video(const KickVideo *v, const KickChannel *c);
/* the chat message being answered ("" = none) */
void watch_reply_to(char *id, int icap, char *user, int ucap);
void watch_reply_done(void);
#endif
