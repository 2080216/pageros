/* PagerOS UI: home, app carousel, settings, status bar, brightness/volume OSD. */
#ifndef PAGEROS_UI_H
#define PAGEROS_UI_H

#include <stdbool.h>

void ui_init(void);
/* Global hotkey hook (registered with the platform layer). */
bool ui_hotkey(int linux_code, int mods);
/* Show a line in the home ticker (stage 2 feeds notifications here). */
void ui_ticker_set(const char *text);

/* For the Store page (store.c). */
#include <stdint.h>
#include "apps.h"
uint32_t ui_accent(void);
void ui_set_title(const char *title);
void ui_popup_menu(const char *title, const char *const *items, int n, void (*cb)(int choice));
void ui_launch(const app_t *app);
/* Run a shell command in the terminal view; done() gets its wait status. */
void ui_run_terminal(const char *title, const char *cmd, void (*done)(int status));
/* Apps were installed/removed/hidden: rescan and rebuild the home screen. */
void ui_apps_changed(void);
void ui_store_closed(void);

#endif
