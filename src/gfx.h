/* KickVita - drawing pieces shared by both layouts and the player */
#ifndef GFX_H
#define GFX_H
#include <vita2d.h>
#include "kick.h"

#define KICK_GREEN   RGBA8(83, 252, 24, 255)
#define KICK_GREEN_D RGBA8(40, 120, 12, 255)
#define LIVE_RED     RGBA8(235, 4, 0, 255)
#define C_BG         RGBA8(11, 14, 15, 255)      /* page */
#define C_SIDE       RGBA8(20, 24, 26, 255)      /* TV sidebar / top bar */
#define C_PANEL      RGBA8(26, 31, 33, 255)      /* handheld cards, menus */
#define C_PANEL_SEL  RGBA8(38, 50, 38, 255)
#define C_THUMB      RGBA8(33, 38, 41, 255)      /* a picture still loading */
#define C_TEXT       RGBA8(240, 240, 240, 255)
#define C_DIM        RGBA8(150, 158, 160, 255)
#define C_FAINT      RGBA8(96, 104, 108, 255)
#define C_WHITE      RGBA8(255, 255, 255, 255)
#define C_ERR        RGBA8(255, 110, 110, 255)

/* the backgrounds a round avatar can sit on (its corners are painted in that colour) */
enum { MASK_BG, MASK_SIDE, MASK_PANEL, MASK_PANEL_SEL, MASK_BLACK, NMASKS };

void gfx_init(void);
void draw_logo(int x, int y, int size);
void draw_avatar(float cx, float cy, float r, const char *url, const char *name, const char *seed, int mask);
/* a 16:9 preview picture, or a placeholder; dims it when `dim` */
void draw_picture(int x, int y, int w, int h, const char *url, int kind, int dim);
int  draw_live_badge(int x, int y, float scale);            /* returns its width */
int  draw_pill(int x, int y, const char *txt, float scale, unsigned fg, unsigned bg);   /* y = top; returns width */
void draw_spinner(int cx, int cy, int r);
void draw_focus(int x, int y, int w, int h, int radius);  /* the green focus ring */
unsigned name_color(const char *s);

/* ---------- touch zones (front panel): registered while drawing, hit-tested on a tap ---------- */
enum {
    Z_NONE, Z_CELL, Z_TAB, Z_SIDE, Z_BACK, Z_SEARCH, Z_SETTINGS,
    Z_P_BACK, Z_P_CHAT, Z_P_QUALITY, Z_P_FOLLOW, Z_P_VIDEO, Z_P_QITEM, Z_P_FULL, Z_MENU_ITEM, Z_P_SAY, Z_P_MSG, Z_P_SEEK, Z_P_PAUSE
};
void zones_clear(void);
void zone_add(int x, int y, int w, int h, int id, int arg);
int  zone_hit(int x, int y, int *arg);

typedef struct {
    int down;              /* a finger is on the screen */
    int x, y;              /* where (screen pixels) */
    int tapped, tap_x, tap_y;
    int drag_dy;           /* vertical movement this frame while dragging */
    int dragging;
} Touch;
void touch_read(Touch *t);
#endif
