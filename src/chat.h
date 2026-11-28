/* KickVita - read-only chat (polls Kick's chat history in the background) */
#ifndef CHAT_H
#define CHAT_H

#define CHAT_KEEP 80

typedef struct {
    char id[48];            /* Kick's message id (replies) */
    char user[40];
    char text[520];         /* keeps Kick's emote tokens "[emote:ID:NAME]" */
    unsigned color;     /* 0xRRGGBB, 0 = default */
} ChatLine;

void chat_start(long long channel_id);
void chat_stop(void);
/* copies up to max of the newest lines (oldest first) into out; returns the count */
int  chat_snapshot(ChatLine *out, int max);
/* "" when fine, else why chat is not showing */
void chat_status(char *out, int cap);
/* look again now (after sending a message) */
void chat_poke(void);
#endif
