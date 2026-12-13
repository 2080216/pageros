/* Lumen UI: home, app carousel, settings, status bar, brightness/volume OSD. */
#ifndef LUMEN_UI_H
#define LUMEN_UI_H

#include <stdbool.h>

void ui_init(void);
/* Global hotkey hook (registered with the platform layer). */
bool ui_hotkey(int linux_code, int mods);
/* Show a line in the home ticker (stage 2 feeds notifications here). */
void ui_ticker_set(const char *text);

#endif
