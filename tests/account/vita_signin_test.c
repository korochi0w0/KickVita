#include "account.h"
#include "setup_server.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>
int main(void)
{
    if (setup_start() != 0) { puts("FAIL server"); return 1; }
    FILE *f = fopen("pin.txt", "w"); fprintf(f, "%s", setup_pin()); fclose(f);
    for (int i = 0; i < 600 && access("go.txt", 0) != 0; i++) usleep(50000);   /* the "phone" does its part */
    char st[160]; int done = 0;
    setup_status(st, sizeof st, &done);
    printf("%s Vita screen status: %s\n", done ? "PASS" : "FAIL", st);
    setup_stop();
    char name[64]; account_username(name, sizeof name);
    printf("%s signed in on the Vita as %s\n", account_signed_in() && !strcmp(name, "VitaFan") ? "PASS" : "FAIL", name);
    char err[256];
    int r = account_send_chat("xqc", 0, "hello from the Vita itself [emote:1:KEKW]", "", err, sizeof err);
    printf("%s chat sent straight from the Vita (token renewed on the way) %s\n", r == 0 ? "PASS" : "FAIL", err);
    r = account_send_chat("xqc", 676, "a reply", "bcad89bf-35b7", err, sizeof err);
    printf("%s reply sent %s\n", r == 0 ? "PASS" : "FAIL", err);
    r = account_send_chat("xqc", 676, "", "", err, sizeof err);
    printf("%s empty message refused\n", r != 0 ? "PASS" : "FAIL");
    /* a fresh start reads the stored sign-in */
    FILE *g = fopen("account.json", "r"); char buf[4096] = ""; fread(buf, 1, sizeof buf - 1, g); fclose(g);
    printf("%s token and app stored (%s)\n", strstr(buf, "\"refresh_token\":\t\"RT2\"") && strstr(buf, "\"client_id\":\t\"CID\"") ? "PASS" : "FAIL", "account.json");
    account_logout();
    printf("%s sign-out\n", !account_signed_in() ? "PASS" : "FAIL");
    return 0;
}
