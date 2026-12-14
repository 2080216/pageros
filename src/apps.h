/* PagerOS: app tiles from .desktop files, and launching them. */
#ifndef PAGEROS_APPS_H
#define PAGEROS_APPS_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    char id[96];        /* file name without .desktop */
    char name[64];
    char exec[512];
    char icon[512];     /* resolved path, empty if none */
    char icon_name[48]; /* named icon ("gh0st:globe", "pageros:wifi") when there's no file */
    bool terminal;
} app_t;

/* Scan the app folders (PAGEROS_APP_DIRS, colon-separated, else the defaults). */
int apps_scan(void);
int apps_count(void);
const app_t *apps_get(int i);
const app_t *apps_find(const char *id);

/* Launch: PagerOS hands the screen to the app and takes it back when it exits.
 * on_exit runs on the LVGL thread. Returns false if it couldn't start. */
typedef void (*app_exit_cb_t)(const app_t *app, int status);
bool apps_launch(const app_t *app, app_exit_cb_t on_exit);
bool apps_running(void);

/* Key forwarding for terminal apps while they run (Linux key code, value, mods). */
/* Accent colour for the terminal screen. */
void apps_set_accent(uint32_t rgb);
/* CardputerZero symbol key code -> character, 0 if not one. */
char apps_m5_symbol(int code);
/* Ask the running app to quit (SIGTERM, then SIGKILL after 3 s). */
void apps_stop(void);
/* Freeze / resume the running app (SIGSTOP / SIGCONT). Returns true if now paused. */
bool apps_pause_toggle(void);
bool apps_paused(void);
void apps_forward_key(int code, int value, int mods);

#endif
