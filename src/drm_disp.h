/* PagerOS DRM display backend: draws into a DRM dumb buffer and flushes changed
 * rectangles with DIRTYFB, bypassing the fbdev 50 ms deferred-I/O delay. */
#ifndef PAGEROS_DRM_DISP_H
#define PAGEROS_DRM_DISP_H

#include <stdbool.h>
#include "lvgl.h"

/* Open the DRM device and create an LVGL display on it. NULL on failure. */
lv_display_t *drm_disp_create(const char *path);
/* Give the panel up (an app is starting) / take it back (it exited). */
void drm_disp_release(void);
bool drm_disp_reacquire(void);

#endif
