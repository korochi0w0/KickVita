/* KickVita - a small web page on the Vita for signing in with a phone (only while the setup screen is open) */
#ifndef SETUP_SERVER_H
#define SETUP_SERVER_H

#define SETUP_PORT 8787

int  setup_start(void);              /* 0 = listening */
void setup_stop(void);
int  setup_running(void);
const char *setup_pin(void);         /* the PIN the phone must type */
/* what is happening, for the Vita's screen ("Waiting for your phone...", "Signed in as ...") */
void setup_status(char *out, int cap, int *done);
#endif
