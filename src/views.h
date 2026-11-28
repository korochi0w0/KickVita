/* KickVita - the browsing screens, in the TV (desktop-like) and handheld layouts */
#ifndef VIEWS_H
#define VIEWS_H
#include "gfx.h"

void views_init(void);
/* (the caller holds g_data) */
void views_input(unsigned pressed, const Touch *t);
void views_draw(void);
void views_layout_changed(void);
/* the search page after a new query */
void views_show_search(void);
void views_show_following(void);
#endif
