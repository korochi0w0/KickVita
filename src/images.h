/* KickVita - pictures from Kick (stream previews, category art, avatars), loaded in the background */
#ifndef IMAGES_H
#define IMAGES_H
#include <vita2d.h>

enum { IMG_THUMB, IMG_BANNER, IMG_AVATAR, IMG_EMOTE };

void img_init(void);
/* the picture when it is ready (NULL meanwhile: it is fetched in the background). Call while drawing. */
vita2d_texture *img_get(const char *url, int kind);
/* main thread, after vita2d_wait_rendering_done(): turns finished downloads into textures, drops old ones */
void img_pump(void);
/* free every texture (before the player starts: the video decoder needs the memory); `keep_loading` = 0 pauses */
void img_flush(void);
void img_pause(int paused);
/* preview pictures change while a channel is live: forget them so they load again */
void img_forget_thumbs(void);
/* an image file from the app (app0:...), loaded at once; NULL if missing */
vita2d_texture *img_load_app_png(const char *path);
#endif
