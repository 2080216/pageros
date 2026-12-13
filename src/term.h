/* PagerOS terminal screen for the Terminal tile and Terminal=true apps (see term.c). */
#ifndef PAGEROS_TERM_H
#define PAGEROS_TERM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "lvgl.h"

#define T_MAX_COLS 64

/* Called with bytes the terminal must send back to the app (e.g. cursor reports). */
typedef void (*term_write_cb_t)(const char *buf, size_t n);

/* Grid size the terminal will use on this display (for the pty's window size). */
/* Large (8x14 cells) or small (6x11) text; applies from the next term_open. */
void term_set_large(bool large);
void term_grid_size(int *cols, int *rows);
/* True once after the app sent OSC 7700;screen ("\033]7700;screen\007"):
 * it draws on the panel itself, so PagerOS should hand the display over. */
bool term_take_screen_request(void);
void term_open(const char *title, uint32_t accent, term_write_cb_t reply_cb);
void term_feed(const char *buf, size_t n);
void term_close(void);
bool term_is_open(void);

/* Scrollback: positive = further back. Any typing should call term_scroll_reset. */
void term_scroll(int lines);
void term_scroll_reset(void);
int term_page(void);
/* The app asked for application cursor keys (arrows send ESC O x). */
bool term_app_cursor(void);
/* A key was typed: keep the cursor solid while typing. */
void term_key_activity(void);

#endif
