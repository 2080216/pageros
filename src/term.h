/* Lumen terminal screen for Terminal=true apps (see term.c). */
#ifndef LUMEN_TERM_H
#define LUMEN_TERM_H

#include <stdbool.h>
#include <stddef.h>
#include "lvgl.h"

#define T_MAX_COLS 64

/* Called with bytes the terminal must send back to the app (e.g. cursor reports). */
typedef void (*term_write_cb_t)(const char *buf, size_t n);

void term_open(int cols, int rows, term_write_cb_t reply_cb);
void term_feed(const char *buf, size_t n);
void term_close(void);
bool term_is_open(void);
int term_cols_for(int px);
int term_rows_for(int px);

#endif
