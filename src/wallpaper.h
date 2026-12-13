/* PagerOS wallpapers: built-in gradients, PNG/JPG images, animated GIFs. */
#ifndef PAGEROS_WALLPAPER_H
#define PAGEROS_WALLPAPER_H

#include "lvgl.h"

/* Create the wallpaper layer (full screen, bottom-most child of parent). */
void wallpaper_init(lv_obj_t *parent);
/* Apply a spec: "builtin:<name>" or a file path (.png .jpg .jpeg .gif). */
void wallpaper_set(const char *spec);
/* Pause/resume animation (while an app owns the screen). */
void wallpaper_pause(bool paused);

/* Choices for the settings page: built-ins first, then files found in
 * ~/.local/share/pageros/wallpapers and /usr/share/pageros/wallpapers. */
int wallpaper_list(char specs[][300], int max);
/* Short display name for a spec. */
const char *wallpaper_label(const char *spec);

#endif
