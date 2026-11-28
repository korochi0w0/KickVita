/* KickVita - a Kick account signed in on the Vita itself (for sending chat).
 *
 * Kick's sign-in (OAuth 2.1 with PKCE) needs a modern browser once: the Vita shows a page for your phone
 * (setup_server.c), your phone does Kick's login, and the Vita trades the answer for a token, keeps it on the
 * memory card (ux0:data/KickVita/account.json) and renews it itself. Chat then goes from the Vita straight to
 * Kick's official API (api.kick.com), no computer needed. */
#ifndef ACCOUNT_H
#define ACCOUNT_H
#include <stddef.h>

#define ACCOUNT_REDIRECT "http://localhost:8787/callback"   /* what the Kick app must list (same as the PC bridge) */

void account_load(void);
int  account_configured(void);          /* a Kick developer app (client id + secret) is set */
int  account_signed_in(void);
void account_username(char *out, int cap);
void account_client_id(char *out, int cap);
void account_set_client(const char *client_id, const char *client_secret);
/* a fresh sign-in address (new PKCE pair and state each time) */
void account_login_url(char *out, size_t cap);
/* the address the phone landed on after Kick's login (or just the code): trades it for a token */
int  account_finish(const char *landed, char *err, size_t errsz);
void account_logout(void);
/* send a chat message as the signed-in user (0 = ok) */
int  account_send_chat(const char *slug, long long broadcaster_user_id, const char *text, const char *reply_to,
                       char *err, size_t errsz);

/* helpers (also used by the tests) */
void account_pkce_challenge(const char *verifier, char *out, size_t cap);
int  account_parse_landed(const char *landed, char *code, size_t ccap, char *state, size_t scap);
#endif
