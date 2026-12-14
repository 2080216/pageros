/* PagerOS: display + keyboard backends (SDL preview on a PC, fbdev + evdev on the device). */
#ifndef PAGEROS_PLATFORM_H
#define PAGEROS_PLATFORM_H

#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"

#define PAGEROS_W 320
#define PAGEROS_H 170

/* Tab opens the options menu. LVGL treats its own Tab key (LV_KEY_NEXT) as
 * "focus next" and never delivers it, so Tab gets a code of its own. */
#define PAGEROS_KEY_MENU 0x1001

/* Modifier bits for hotkeys. */
#define MOD_CTRL  0x01
#define MOD_ALT   0x02
#define MOD_SHIFT 0x04
#define MOD_FN    0x08
#define MOD_LONG  0x10   /* synthetic: set when a key was held long enough to be a long-press */

typedef enum { BACKEND_DEVICE, BACKEND_SDL } backend_t;

/* Create the display and the keypad input device. zoom only applies to SDL. */
bool platform_init(backend_t backend, int zoom);
backend_t platform_backend(void);

/* The keypad indev; screens add their focus group to it. */
lv_indev_t *platform_keypad(void);

/* While an app owns the screen, PagerOS stops drawing and stops feeding keys to
 * LVGL, but still watches the keyboard for global hotkeys. */
void platform_set_suspended(bool suspended);
bool platform_suspended(void);
/* The CardputerZero keyboard is in use (its symbol keys send their own codes). */
bool platform_m5_keys(void);
/* Send keys to the raw key callback while PagerOS keeps drawing (terminal apps). */
void platform_set_key_capture(bool on);

/* Global hotkey handler: return true to swallow the key. Called for key-down
 * and repeats, with the Linux key code (KEY_*) and current modifier bits. */
typedef bool (*hotkey_cb_t)(int linux_code, int mods);
void platform_set_hotkey_cb(hotkey_cb_t cb);

/* While suspended, keys that aren't hotkeys go here (e.g. to a terminal app). */
typedef void (*raw_key_cb_t)(int linux_code, int value, int mods);
void platform_set_raw_key_cb(raw_key_cb_t cb);

/* Poll the keyboard while suspended (called from the main loop). */
void platform_poll_input(void);

/* Text mode: keys become characters (Shift for capitals, space, backspace) and
 * ; . , / are typed instead of acting as arrows. On while a text field is open. */
void platform_set_text_mode(bool on);

/* Feed a key as if typed: Linux key code, value 0 up / 1 down (test scripts). */
void platform_inject_key(int linux_code, int value);

/* Any key activity, for idle timers (ms tick of the last key-down). */
uint32_t platform_last_input_tick(void);

#endif
