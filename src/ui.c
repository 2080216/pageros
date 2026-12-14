/* PagerOS UI.
 *
 * Screen, bottom to top: wallpaper, the icon view (grid or list, main screen
 * or an open folder), the settings page, the ticker strip.
 * Top layer: status bar (auto-hides), popups (options, folder picker, rename),
 * brightness/volume OSD, launch splash.
 *
 * Keys on the icon view: arrows (or ; . , /) move, Enter opens, Esc leaves a
 * folder, Tab opens the options menu for the focused icon, a letter jumps to
 * the next icon starting with it.
 */
#define _GNU_SOURCE
#include "ui.h"
#include "term.h"
#include "store.h"
#include <sys/wait.h>
#include <unistd.h>
#include <stdlib.h>

#include <linux/input.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "apps.h"
#include "config.h"
#include "layout.h"
#include "lvgl.h"
#include "platform.h"
#include "sys.h"
#include "notify.h"
#include "wallpaper.h"

#define BAR_H 18
#define TICKER_H 18
#define VIEW_Y BAR_H
#define VIEW_H (PAGEROS_H - BAR_H - TICKER_H)

#define COLS 5
#define CELL_W 60
#define CELL_H 64
#define CELL_GAP 2
#define GRID_ICON 48
#define ROW_H 28
#define ROW_ICON 20

LV_FONT_DECLARE(lv_font_montserrat_10)
LV_FONT_DECLARE(lv_font_montserrat_12)
LV_FONT_DECLARE(lv_font_montserrat_16)
LV_FONT_DECLARE(lv_font_montserrat_20)

/* ---- styles ---------------------------------------------------------- */
static lv_style_t st_glass, st_focus, st_accent_text, st_page, st_moving;

static void styles_init(void)
{
    lv_style_init(&st_glass);
    lv_style_set_bg_color(&st_glass, lv_color_hex(0x05070C));
    lv_style_set_bg_opa(&st_glass, 150);
    lv_style_set_border_color(&st_glass, lv_color_hex(0xFFFFFF));
    lv_style_set_border_opa(&st_glass, 28);
    lv_style_set_border_width(&st_glass, 1);
    lv_style_set_radius(&st_glass, 10);
    lv_style_set_text_color(&st_glass, lv_color_hex(0xF2F5F7));

    lv_style_init(&st_focus);
    lv_style_set_outline_width(&st_focus, 2);
    lv_style_set_outline_pad(&st_focus, 1);
    lv_style_set_outline_color(&st_focus, lv_color_hex(cfg.accent));

    lv_style_init(&st_moving);
    lv_style_set_bg_color(&st_moving, lv_color_hex(cfg.accent));
    lv_style_set_bg_opa(&st_moving, 150);
    lv_style_set_transform_scale(&st_moving, 280);

    lv_style_init(&st_accent_text);
    lv_style_set_text_color(&st_accent_text, lv_color_hex(cfg.accent));

    lv_style_init(&st_page);
    lv_style_set_bg_opa(&st_page, LV_OPA_TRANSP);
    lv_style_set_border_width(&st_page, 0);
    lv_style_set_pad_all(&st_page, 0);
    lv_style_set_radius(&st_page, 0);
    lv_style_set_text_color(&st_page, lv_color_hex(0xF2F5F7));
}

static void accent_apply(void)
{
    lv_style_set_outline_color(&st_focus, lv_color_hex(cfg.accent));
    lv_style_set_bg_color(&st_moving, lv_color_hex(cfg.accent));
    lv_style_set_text_color(&st_accent_text, lv_color_hex(cfg.accent));
    lv_obj_report_style_change(NULL);
}

static lv_obj_t *label(lv_obj_t *par, const lv_font_t *font, const char *txt)
{
    lv_obj_t *l = lv_label_create(par);
    lv_obj_set_style_text_font(l, font, 0);
    lv_label_set_text(l, txt);
    return l;
}

static lv_obj_t *plain(lv_obj_t *par)
{
    lv_obj_t *o = lv_obj_create(par);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return o;
}

/* ---- status bar (auto-hide) ------------------------------------------ */
static lv_obj_t *bar, *bar_title, *bar_right, *bar_time;
static bool bar_shown = true;

static void anim_y(void *o, int32_t v) { lv_obj_set_y(o, v); }

static void bar_show(bool show)
{
    if (show == bar_shown) return;
    bar_shown = show;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, bar);
    lv_anim_set_exec_cb(&a, anim_y);
    lv_anim_set_values(&a, lv_obj_get_y(bar), show ? 0 : -BAR_H - 2);
    lv_anim_set_duration(&a, show ? 160 : 320);
    lv_anim_set_path_cb(&a, show ? lv_anim_path_ease_out : lv_anim_path_ease_in);
    lv_anim_start(&a);
}

static void ticker_fade(bool show);

static bool g_blanked;

/* The first key after the screen sleeps only wakes it (see ui_hotkey). */
static bool sleep_wake(void)
{
    if (!g_blanked) return false;
    g_blanked = false;
    sys_display_blank(false);
    return true;
}

static void autohide_tick(lv_timer_t *t)
{
    (void)t;
    uint32_t idle = lv_tick_elaps(platform_last_input_tick());

    /* Screen sleep: blank the backlight after the chosen idle time (not while an
     * app owns the panel). A keypress wakes it via sleep_wake(). */
    if (cfg.sleep_secs > 0 && !apps_running()) {
        if (!g_blanked && idle > (uint32_t)cfg.sleep_secs * 1000) { g_blanked = true; sys_display_blank(true); }
    } else if (g_blanked) sleep_wake();

    if (cfg.bar_autohide <= 0) { bar_show(true); return; }
    if (idle < 250) bar_show(true);
    else if (idle > (uint32_t)cfg.bar_autohide * 1000) bar_show(false);
}

static void bar_create(void)
{
    bar = plain(lv_layer_top());
    lv_obj_set_size(bar, PAGEROS_W, BAR_H);
    lv_obj_set_style_bg_color(bar, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(bar, 150, 0);
    lv_obj_set_style_text_color(bar, lv_color_hex(0xF2F5F7), 0);

    bar_title = label(bar, &lv_font_montserrat_12, "Home");
    lv_obj_set_width(bar_title, 150);
    lv_label_set_long_mode(bar_title, LV_LABEL_LONG_DOT);
    lv_obj_align(bar_title, LV_ALIGN_LEFT_MID, 6, 0);
    lv_obj_add_style(bar_title, &st_accent_text, 0);

    bar_time = label(bar, &lv_font_montserrat_12, "--:--");
    lv_obj_align(bar_time, LV_ALIGN_RIGHT_MID, -6, 0);
    bar_right = label(bar, &lv_font_montserrat_12, "");
    lv_obj_align_to(bar_right, bar_time, LV_ALIGN_OUT_LEFT_MID, -8, 0);

    lv_timer_create(autohide_tick, 150, NULL);
}

/* ---- ticker ---------------------------------------------------------- */
/* The bottom strip stays hidden; it only appears on demand, for a few seconds:
 * a short status message (ui_ticker_set), or the key hints when you hold Esc on
 * the home screen (ui_ticker_hints). */
static lv_obj_t *ticker_l, *ticker_strip;
static bool ticker_vis;

static void ticker_fade(bool show)
{
    if (!ticker_strip || show == ticker_vis) return;
    ticker_vis = show;
    if (show) lv_obj_fade_in(ticker_strip, 160, 0);
    else      lv_obj_fade_out(ticker_strip, 480, 0);
}

static void ticker_create(lv_obj_t *scr)
{
    lv_obj_t *strip = plain(scr);
    ticker_strip = strip;
    lv_obj_add_style(strip, &st_glass, 0);
    lv_obj_set_style_radius(strip, 0, 0);
    lv_obj_set_style_border_side(strip, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_size(strip, PAGEROS_W, TICKER_H);
    lv_obj_align(strip, LV_ALIGN_BOTTOM_MID, 0, 0);
    ticker_l = label(strip, &lv_font_montserrat_12, "");
    lv_obj_set_width(ticker_l, PAGEROS_W - 12);
    lv_label_set_long_mode(ticker_l, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_anim_duration(ticker_l, lv_anim_speed_clamped(32, 300, 10000), 0);
    lv_obj_align(ticker_l, LV_ALIGN_LEFT_MID, 6, 0);
    lv_obj_set_style_opa(strip, LV_OPA_TRANSP, 0);   /* start hidden */
}

static const char *TICKER_HINTS =
    "Enter: open   " LV_SYMBOL_BULLET "   Tab: move / folders   " LV_SYMBOL_BULLET "   Esc: back   "
    LV_SYMBOL_BULLET "   hold Tab: alerts   " LV_SYMBOL_BULLET "   hold Esc: home / hints   " LV_SYMBOL_BULLET
    "   in an app hold Q: quit, S: pause   " LV_SYMBOL_BULLET
    "   Ctrl+" LV_SYMBOL_UP LV_SYMBOL_DOWN ": volume   " LV_SYMBOL_BULLET
    "   Alt+" LV_SYMBOL_UP LV_SYMBOL_DOWN ": brightness";
static lv_timer_t *ticker_timer;

static void ticker_hide_cb(lv_timer_t *t)
{
    (void)t;
    ticker_timer = NULL;
    ticker_fade(false);
}

/* Show the strip with some text, then fade it out after ms. */
static void ticker_flash(const char *text, uint32_t ms)
{
    if (!ticker_l) return;
    lv_label_set_text(ticker_l, text);
    ticker_fade(true);
    if (ticker_timer) { lv_timer_set_period(ticker_timer, ms); lv_timer_reset(ticker_timer); }
    else { ticker_timer = lv_timer_create(ticker_hide_cb, ms, NULL); lv_timer_set_repeat_count(ticker_timer, 1); }
}

void ui_ticker_set(const char *text) { ticker_flash(text, 5000); }

/* Key hints on demand: hold Esc on the home screen. */
static void ui_ticker_hints(void) { ticker_flash(TICKER_HINTS, 6000); }

/* ---- OSD (brightness / volume) --------------------------------------- */
static lv_obj_t *osd, *osd_icon, *osd_bar, *osd_val;
static lv_timer_t *osd_timer;

static void osd_hide_cb(lv_timer_t *t)
{
    (void)t;
    osd_timer = NULL;
    lv_obj_fade_out(osd, 250, 0);
}

static void osd_show(const char *icon, int value)
{
    if (platform_suspended()) return;   /* an app owns the screen */
    lv_label_set_text(osd_icon, icon);
    lv_bar_set_value(osd_bar, value < 0 ? 0 : value, LV_ANIM_ON);
    if (value < 0) lv_label_set_text(osd_val, "n/a");
    else lv_label_set_text_fmt(osd_val, "%d", value);
    lv_anim_delete(osd, NULL);
    lv_obj_remove_flag(osd, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_opa(osd, LV_OPA_COVER, 0);
    if (osd_timer) lv_timer_reset(osd_timer);
    else { osd_timer = lv_timer_create(osd_hide_cb, 1300, NULL); lv_timer_set_repeat_count(osd_timer, 1); }
}

static void osd_create(void)
{
    osd = plain(lv_layer_top());
    lv_obj_add_style(osd, &st_glass, 0);
    lv_obj_set_style_radius(osd, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_size(osd, 176, 30);
    lv_obj_align(osd, LV_ALIGN_TOP_MID, 0, 26);
    osd_icon = label(osd, &lv_font_montserrat_16, LV_SYMBOL_VOLUME_MAX);
    lv_obj_align(osd_icon, LV_ALIGN_LEFT_MID, 12, 0);
    lv_obj_add_style(osd_icon, &st_accent_text, 0);
    osd_bar = lv_bar_create(osd);
    lv_obj_set_size(osd_bar, 100, 6);
    lv_obj_align(osd_bar, LV_ALIGN_LEFT_MID, 38, 0);
    lv_obj_set_style_bg_color(osd_bar, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(osd_bar, 50, LV_PART_MAIN);
    lv_obj_set_style_bg_color(osd_bar, lv_color_hex(cfg.accent), LV_PART_INDICATOR);
    lv_obj_set_style_anim_duration(osd_bar, 120, 0);
    osd_val = label(osd, &lv_font_montserrat_12, "");
    lv_obj_align(osd_val, LV_ALIGN_RIGHT_MID, -12, 0);
    lv_obj_add_flag(osd, LV_OBJ_FLAG_HIDDEN);
}

static void ui_go_home(void);
static void ui_esc_long(void);
static void notif_open(void);
static bool sleep_wake(void);   /* true if the key only woke the screen */

bool ui_hotkey(int code, int mods)
{
    /* A blanked screen: the first key just wakes it, nothing else. */
    if (sleep_wake()) return true;

    /* Long-press gestures (the platform layer sets MOD_LONG when a bare key is
     * held): Esc -> home, Tab -> notifications, Q -> quit app, S -> pause app. */
    if (mods & MOD_LONG) {
        if (code == KEY_ESC) { ui_esc_long(); return true; }
        if (code == KEY_TAB) { notif_open(); return true; }
        if (code == KEY_Q && apps_running()) { apps_stop(); return true; }
        if (code == KEY_S && apps_running()) {
            bool p = apps_pause_toggle();
            osd_show(p ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY, p ? 0 : 100);
            return true;
        }
        return false;
    }

    bool up = code == KEY_UP || code == KEY_F;      /* CardputerZero: arrow up = F */
    bool down = code == KEY_DOWN || code == KEY_X;  /* arrow down = X */
    /* In the terminal, Ctrl+letters belong to the app: the Ctrl hotkeys need Fn there. */
    bool ctrl = (mods & MOD_CTRL) && (!term_is_open() || (mods & MOD_FN)), alt = mods & MOD_ALT;

    /* Fn+Esc: force-quit the running app (in case it hangs or has no exit key). */
    if (code == KEY_ESC && (mods & MOD_FN) && apps_running()) { apps_stop(); return true; }

    if (code == KEY_VOLUMEUP || (ctrl && up))   { int v = sys_volume_step(5);  osd_show(LV_SYMBOL_VOLUME_MAX, v); return true; }
    if (code == KEY_VOLUMEDOWN || (ctrl && down)) { int v = sys_volume_step(-5); osd_show(v == 0 ? LV_SYMBOL_MUTE : LV_SYMBOL_VOLUME_MID, v); return true; }
    if (code == KEY_MUTE || (ctrl && code == KEY_M)) {
        bool m = sys_mute_toggle();
        osd_show(m ? LV_SYMBOL_MUTE : LV_SYMBOL_VOLUME_MAX, m ? 0 : sys_volume_get());
        return true;
    }
    if (code == KEY_BRIGHTNESSUP || (alt && up))   { osd_show(LV_SYMBOL_EYE_OPEN, sys_brightness_step(10));  return true; }
    if (code == KEY_BRIGHTNESSDOWN || (alt && down)) { osd_show(LV_SYMBOL_EYE_CLOSE, sys_brightness_step(-10)); return true; }
    return false;
}

/* ---- launch splash --------------------------------------------------- */
static lv_obj_t *splash, *splash_name;

static void splash_create(void)
{
    splash = plain(lv_layer_top());
    lv_obj_set_size(splash, PAGEROS_W, PAGEROS_H);
    lv_obj_set_style_bg_color(splash, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(splash, LV_OPA_COVER, 0);
    splash_name = label(splash, &lv_font_montserrat_20, "");
    lv_obj_set_style_text_color(splash_name, lv_color_hex(0xF2F5F7), 0);
    lv_obj_center(splash_name);
    lv_obj_t *sp = lv_spinner_create(splash);
    lv_obj_set_size(sp, 26, 26);
    lv_obj_align(sp, LV_ALIGN_CENTER, 0, 32);
    lv_obj_set_style_arc_width(sp, 3, LV_PART_MAIN);
    lv_obj_set_style_arc_width(sp, 3, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(sp, lv_color_hex(cfg.accent), LV_PART_INDICATOR);
    lv_obj_add_flag(splash, LV_OBJ_FLAG_HIDDEN);
}

static uint32_t launch_tick;

static void (*run_done)(int status);

static void on_app_exit(const app_t *app, int status)
{
    if (run_done) {   /* a command from ui_run_terminal (store install etc.) */
        void (*cb)(int) = run_done;
        run_done = NULL;
        lv_obj_add_flag(splash, LV_OBJ_FLAG_HIDDEN);
        wallpaper_pause(false);
        cb(status);
        return;
    }
    lv_obj_add_flag(splash, LV_OBJ_FLAG_HIDDEN);
    wallpaper_pause(false);
    /* Something may have been installed or removed meanwhile (e.g. from the
     * Terminal): pick up new tiles. Cheap, and new apps land on the home screen. */
    {
        int before = apps_count();
        apps_scan();
        if (apps_count() != before) ui_apps_changed();
    }
    /* An app that dies at once with an error usually couldn't start: say so. */
    bool failed = status < 0 || (WIFEXITED(status) && WEXITSTATUS(status) != 0);
    if (failed) {
        int ec = status < 0 ? -1 : WEXITSTATUS(status);
        bool at_start = lv_tick_elaps(launch_tick) < 4000;
        char body[96];
        lv_snprintf(body, sizeof body, "%s (error %d)",
                    at_start ? "Couldn't start" : "Stopped unexpectedly", ec);
        notify_add(app->name, body, app->id);
        if (at_start) {
            char msg[128];
            lv_snprintf(msg, sizeof msg, "%s couldn't start (error %d)", app->name, ec);
            ui_ticker_set(msg);
        }
    }
}

static void launch(const app_t *a)
{
    lv_label_set_text(splash_name, a->name);
    lv_obj_remove_flag(splash, LV_OBJ_FLAG_HIDDEN);
    lv_refr_now(NULL);  /* paint it before the app takes the screen */
    wallpaper_pause(true);
    launch_tick = lv_tick_get();
    term_set_large(cfg.term_large);
    apps_set_accent(cfg.accent);
    if (!apps_launch(a, on_app_exit)) {
        lv_obj_add_flag(splash, LV_OBJ_FLAG_HIDDEN);
        wallpaper_pause(false);
        ui_ticker_set("Couldn't start that app");
    }
}

/* ---- pages ----------------------------------------------------------- */
typedef enum { PAGE_VIEW, PAGE_SETTINGS, PAGE_N } page_id_t;
static lv_obj_t *pages[PAGE_N];
static lv_group_t *groups[PAGE_N];
static page_id_t cur_page = PAGE_VIEW;

static void anim_tx(void *o, int32_t v) { lv_obj_set_style_translate_x(o, v, 0); }
static void anim_opa(void *o, int32_t v) { lv_obj_set_style_opa(o, (lv_opa_t)v, 0); }
static void hide_cb(lv_anim_t *a) { lv_obj_add_flag(a->var, LV_OBJ_FLAG_HIDDEN); }

static void slide(lv_obj_t *o, int from, int to, lv_opa_t o_from, lv_opa_t o_to, bool hide_after)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, o);
    lv_anim_set_duration(&a, 220);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_exec_cb(&a, anim_tx);
    if (hide_after) lv_anim_set_completed_cb(&a, hide_cb);
    lv_anim_start(&a);
    lv_anim_set_completed_cb(&a, NULL);
    lv_anim_set_values(&a, o_from, o_to);
    lv_anim_set_exec_cb(&a, anim_opa);
    lv_anim_start(&a);
}

static void view_set_title(void);

static void show_page(page_id_t p)
{
    if (p == cur_page) return;
    int dir = p > cur_page ? 1 : -1;
    lv_obj_t *old = pages[cur_page], *nw = pages[p];
    lv_obj_remove_flag(nw, LV_OBJ_FLAG_HIDDEN);
    slide(old, 0, -dir * 50, LV_OPA_COVER, LV_OPA_TRANSP, true);
    slide(nw, dir * 50, 0, LV_OPA_TRANSP, LV_OPA_COVER, false);
    cur_page = p;
    lv_indev_set_group(platform_keypad(), groups[p]);
    /* LVGL can't focus objects on a hidden page, so focus on first show. */
    if (!lv_group_get_focused(groups[p])) lv_group_focus_next(groups[p]);
    if (p == PAGE_VIEW) view_set_title();
    else lv_label_set_text(bar_title, "Settings");
}

/* ---- popups: option menu and text entry ------------------------------- */
typedef void (*menu_cb_t)(int choice);       /* -1 = cancelled */
typedef void (*text_cb_t)(const char *text); /* NULL = cancelled */

static lv_obj_t *popup;
static lv_group_t *popup_group, *popup_prev_group;
static menu_cb_t popup_menu_cb;
static text_cb_t popup_text_cb;
static lv_obj_t *popup_ta;

static void popup_close(void)
{
    if (!popup) return;
    lv_obj_delete(popup);
    popup = NULL;
    popup_ta = NULL;
    lv_group_delete(popup_group);
    popup_group = NULL;
    platform_set_text_mode(false);
    lv_indev_set_group(platform_keypad(), popup_prev_group);
}

static lv_obj_t *popup_frame(const char *title, int h)
{
    popup_close();
    popup_prev_group = lv_indev_get_group(platform_keypad());
    popup_group = lv_group_create();
    lv_group_set_wrap(popup_group, true);

    popup = plain(lv_layer_top());   /* dim the screen behind */
    lv_obj_set_size(popup, PAGEROS_W, PAGEROS_H);
    lv_obj_set_style_bg_color(popup, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(popup, 120, 0);
    lv_obj_move_to_index(popup, 1);  /* above the status bar, below OSD/splash */

    lv_obj_t *box = plain(popup);
    lv_obj_add_style(box, &st_glass, 0);
    lv_obj_set_style_bg_opa(box, 230, 0);
    lv_obj_set_size(box, 200, h);
    lv_obj_center(box);
    lv_obj_t *t = label(box, &lv_font_montserrat_12, title);
    lv_obj_add_style(t, &st_accent_text, 0);
    lv_obj_set_width(t, 186);
    lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
    lv_obj_align(t, LV_ALIGN_TOP_LEFT, 8, 5);
    return box;
}

/* A popup can't delete itself inside its own event, so its result is
 * delivered on the next LVGL cycle. */
static int pending_choice;
static char pending_text[40];
static bool pending_text_ok;

static void deliver_menu(void *ud)
{
    (void)ud;
    menu_cb_t cb = popup_menu_cb;
    popup_close();
    if (cb) cb(pending_choice);
}

static void deliver_text(void *ud)
{
    (void)ud;
    text_cb_t cb = popup_text_cb;
    popup_close();
    if (cb) cb(pending_text_ok ? pending_text : NULL);
}

static void menu_item_click(lv_event_t *e)
{
    pending_choice = (int)(intptr_t)lv_event_get_user_data(e);
    lv_async_call(deliver_menu, NULL);
}

static void menu_item_key(lv_event_t *e)
{
    uint32_t k = lv_event_get_key(e);
    if (k == LV_KEY_DOWN) lv_group_focus_next(popup_group);
    else if (k == LV_KEY_UP) lv_group_focus_prev(popup_group);
    else if (k == LV_KEY_ESC || k == LV_KEY_LEFT || k == PAGEROS_KEY_MENU) {
        pending_choice = -1;
        lv_async_call(deliver_menu, NULL);
    }
}

static void menu_item_focused(lv_event_t *e) { lv_obj_scroll_to_view(lv_event_get_target(e), LV_ANIM_ON); }

static void popup_menu(const char *title, const char *const *items, int n, menu_cb_t cb)
{
    int rows = n > 4 ? 4 : n;
    lv_obj_t *box = popup_frame(title, 26 + rows * 24 + 6);
    popup_menu_cb = cb;
    lv_obj_t *list = lv_obj_create(box);
    lv_obj_add_style(list, &st_page, 0);
    lv_obj_set_size(list, 192, rows * 24 + 4);
    lv_obj_align(list, LV_ALIGN_TOP_MID, 0, 22);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(list, 3, 0);
    lv_obj_set_style_pad_row(list, 2, 0);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_OFF);
    for (int i = 0; i < n; i++) {
        lv_obj_t *b = plain(list);
        lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(b, LV_PCT(100), 22);
        lv_obj_set_style_radius(b, 6, 0);
        lv_obj_set_style_bg_color(b, lv_color_hex(0xFFFFFF), LV_STATE_FOCUSED);
        lv_obj_set_style_bg_opa(b, 30, LV_STATE_FOCUSED);
        lv_obj_add_style(b, &st_focus, LV_STATE_FOCUSED);
        lv_obj_t *l = label(b, &lv_font_montserrat_12, items[i]);
        lv_obj_align(l, LV_ALIGN_LEFT_MID, 8, 0);
        lv_obj_add_event_cb(b, menu_item_click, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_add_event_cb(b, menu_item_key, LV_EVENT_KEY, NULL);
        lv_obj_add_event_cb(b, menu_item_focused, LV_EVENT_FOCUSED, NULL);
        lv_group_add_obj(popup_group, b);
    }
    lv_indev_set_group(platform_keypad(), popup_group);
    lv_group_focus_obj(lv_obj_get_child(list, 0));
}

static void text_key(lv_event_t *e)
{
    uint32_t k = lv_event_get_key(e);
    if (k == LV_KEY_ENTER || k == LV_KEY_ESC) {
        pending_text_ok = k == LV_KEY_ENTER;
        snprintf(pending_text, sizeof pending_text, "%s", lv_textarea_get_text(popup_ta));
        lv_async_call(deliver_text, NULL);
    }
}

static void popup_text(const char *title, const char *initial, text_cb_t cb)
{
    lv_obj_t *box = popup_frame(title, 74);
    popup_text_cb = cb;
    popup_ta = lv_textarea_create(box);
    lv_textarea_set_one_line(popup_ta, true);
    lv_textarea_set_max_length(popup_ta, 24);
    lv_textarea_set_text(popup_ta, initial);
    lv_obj_set_size(popup_ta, 184, 28);
    lv_obj_align(popup_ta, LV_ALIGN_TOP_MID, 0, 22);
    lv_obj_set_style_text_font(popup_ta, &lv_font_montserrat_12, 0);
    lv_obj_set_style_bg_color(popup_ta, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(popup_ta, 160, 0);
    lv_obj_set_style_text_color(popup_ta, lv_color_hex(0xF2F5F7), 0);
    lv_obj_set_style_border_color(popup_ta, lv_color_hex(cfg.accent), 0);
    lv_obj_set_style_pad_ver(popup_ta, 6, 0);
    lv_obj_t *hint = label(box, &lv_font_montserrat_10, "Enter: save   Esc: cancel");
    lv_obj_set_style_text_opa(hint, 160, 0);
    lv_obj_align(hint, LV_ALIGN_BOTTOM_RIGHT, -8, -4);
    lv_obj_add_event_cb(popup_ta, text_key, LV_EVENT_KEY, NULL);
    lv_group_add_obj(popup_group, popup_ta);
    lv_indev_set_group(platform_keypad(), popup_group);
    lv_group_focus_obj(popup_ta);
    lv_obj_add_state(popup_ta, LV_STATE_FOCUSED);
    platform_set_text_mode(true);
}

/* ---- the icon view (main screen or a folder) -------------------------- */
static lv_obj_t *view;            /* scrollable container */
static char view_folder[32];      /* "" = main screen */
static bool moving;               /* move mode: arrows move the focused icon */
static int view_focus_idx;

static folder_t *cur_folder(void) { return view_folder[0] ? layout_folder(view_folder) : NULL; }

static void view_set_title(void)
{
    if (moving) lv_label_set_text(bar_title, "Moving: arrows, Enter to drop");
    else if (view_folder[0]) lv_label_set_text_fmt(bar_title, LV_SYMBOL_DIRECTORY " %s", view_folder);
    else lv_label_set_text(bar_title, "Home");
}

/* Named icons (Gh0st-style "gh0st:globe", or "pageros:<name>") -> LVGL symbols. */
static const char *named_icon(const char *n)
{
    static const struct { const char *name, *sym; } map[] = {
        {"globe", LV_SYMBOL_GPS}, {"map", LV_SYMBOL_GPS}, {"gps", LV_SYMBOL_GPS},
        {"radio-tower", LV_SYMBOL_WIFI}, {"wifi", LV_SYMBOL_WIFI}, {"radio", LV_SYMBOL_WIFI},
        {"bluetooth", LV_SYMBOL_BLUETOOTH}, {"terminal", LV_SYMBOL_KEYBOARD},
        {"square-terminal", LV_SYMBOL_KEYBOARD}, {"settings", LV_SYMBOL_SETTINGS},
        {"music", LV_SYMBOL_AUDIO}, {"audio", LV_SYMBOL_AUDIO}, {"video", LV_SYMBOL_VIDEO},
        {"play", LV_SYMBOL_PLAY}, {"image", LV_SYMBOL_IMAGE}, {"folder", LV_SYMBOL_DIRECTORY},
        {"files", LV_SYMBOL_DIRECTORY}, {"usb", LV_SYMBOL_USB}, {"battery", LV_SYMBOL_BATTERY_FULL},
        {"power", LV_SYMBOL_POWER}, {"bell", LV_SYMBOL_BELL}, {"home", LV_SYMBOL_HOME},
        {"download", LV_SYMBOL_DOWNLOAD}, {"upload", LV_SYMBOL_UPLOAD}, {"eye", LV_SYMBOL_EYE_OPEN},
        {"edit", LV_SYMBOL_EDIT}, {"list", LV_SYMBOL_LIST}, {"refresh", LV_SYMBOL_REFRESH},
        {"hard-drive", LV_SYMBOL_USB}, {"drive", LV_SYMBOL_USB}, {"eject", LV_SYMBOL_UP},
        {"file-code", LV_SYMBOL_LIST}, {"file", LV_SYMBOL_LIST}, {"keyboard", LV_SYMBOL_KEYBOARD},
        {"key", LV_SYMBOL_SETTINGS}, {"keyring", LV_SYMBOL_SETTINGS}, {"lock", LV_SYMBOL_SETTINGS},
        {"update", LV_SYMBOL_REFRESH}, {"updates", LV_SYMBOL_REFRESH},
    };
    for (size_t i = 0; i < sizeof map / sizeof map[0]; i++)
        if (!strcmp(n, map[i].name)) return map[i].sym;
    return NULL;
}

static const char *item_name(const item_t *it)
{
    if (it->kind == ITEM_SETTINGS) return "Settings";
    if (it->kind == ITEM_STORE) return "Store";
    if (it->kind == ITEM_FOLDER) return it->id;
    const app_t *a = apps_find(it->id);
    return a ? a->name : it->id;
}

/* Icon box contents: app image, named symbol, folder symbol, or a letter. */
static void fill_icon(lv_obj_t *box, const item_t *it, int size)
{
    const char *sym = NULL;
    const app_t *a = it->kind == ITEM_APP ? apps_find(it->id) : NULL;
    if (a && a->icon[0]) {
        char src[540];
        snprintf(src, sizeof src, "A:%s", a->icon);
        lv_image_header_t h;
        if (lv_image_decoder_get_info(src, &h) == LV_RESULT_OK && h.w && h.h) {
            lv_obj_t *img = lv_image_create(box);
            lv_image_set_src(img, src);
            uint32_t m = h.w > h.h ? h.w : h.h;
            lv_image_set_scale(img, (uint32_t)size * 256 / m);
            lv_obj_set_size(img, size, size);
            lv_image_set_inner_align(img, LV_IMAGE_ALIGN_CENTER);
            lv_obj_center(img);
            return;
        }
    }
    if (it->kind == ITEM_SETTINGS) sym = LV_SYMBOL_SETTINGS;
    else if (it->kind == ITEM_STORE) sym = LV_SYMBOL_DOWNLOAD;
    else if (it->kind == ITEM_FOLDER) sym = LV_SYMBOL_DIRECTORY;
    else if (a && !strcmp(a->icon_name, "pageros:terminal")) {
        /* the built-in terminal: an accent ">_" prompt */
        LV_FONT_DECLARE(font_term)
        const lv_font_t *tf = size >= 44 ? &lv_font_montserrat_28
                            : size > 30  ? &lv_font_montserrat_20 : &font_term;
        lv_obj_t *l = label(box, tf, ">_");
        lv_obj_add_style(l, &st_accent_text, 0);
        lv_obj_center(l);
        return;
    }
    else if (a && a->icon_name[0]) sym = named_icon(a->icon_name);
    char letter[8];
    if (!sym) {
        const char *n = item_name(it);
        snprintf(letter, sizeof letter, "%c", (n[0] >= 'a' && n[0] <= 'z') ? n[0] - 32 : n[0]);
        sym = letter;
    }
    const lv_font_t *sf = size >= 44 ? &lv_font_montserrat_28
                        : size > 30  ? &lv_font_montserrat_20 : &lv_font_montserrat_12;
    lv_obj_t *l = label(box, sf, sym);
    lv_obj_add_style(l, &st_accent_text, 0);
    lv_obj_center(l);
}

static void view_build(int focus_idx);
static void view_build_now(int focus_idx);
static void open_settings(void);
static void item_options(int idx);

static void item_click(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (moving) { moving = false; layout_save(); view_build(idx); return; }
    int *n;
    item_t *items = layout_items(cur_folder(), &n);
    if (idx >= *n) return;
    item_t it = items[idx];
    if (it.kind == ITEM_SETTINGS) open_settings();
    else if (it.kind == ITEM_STORE) store_open();
    else if (it.kind == ITEM_FOLDER) {
        snprintf(view_folder, sizeof view_folder, "%s", it.id);
        view_build(0);
        slide(view, 40, 0, LV_OPA_TRANSP, LV_OPA_COVER, false);
    } else {
        const app_t *a = apps_find(it.id);
        if (a) launch(a);
    }
}

static void leave_folder(void)
{
    if (!view_folder[0]) return;
    /* Focus the folder's icon on the main screen again. */
    int back = 0;
    for (int i = 0; i < layout.n; i++)
        if (layout.items[i].kind == ITEM_FOLDER && !strcmp(layout.items[i].id, view_folder)) back = i;
    view_folder[0] = 0;
    view_build(back);
    slide(view, -40, 0, LV_OPA_TRANSP, LV_OPA_COVER, false);
}

/* Long-press Esc: jump straight to the home screen from anywhere in the UI. */
static void ui_go_home(void)
{
    popup_close();
    if (cur_page != PAGE_VIEW) show_page(PAGE_VIEW);
    if (view_folder[0]) leave_folder();
    else { view_build(0); lv_group_focus_obj(lv_obj_get_child(view, 0)); }
}

/* Hold Esc: on the home screen (nothing to go back from) reveal the key hints;
 * anywhere else, jump home. */
static void ui_esc_long(void)
{
    if (cur_page == PAGE_VIEW && !view_folder[0] && !popup) ui_ticker_hints();
    else ui_go_home();
}

/* ---- notifications panel --------------------------------------------- */
static void notif_cb(int choice)
{
    if (choice < 0) return;                 /* cancelled */
    int n = notify_count();
    if (choice >= n) { notify_clear(); return; }   /* "Clear all" row */
    const notif_t *e = notify_get(choice);
    char id[96] = "";
    if (e) snprintf(id, sizeof id, "%s", e->app_id);
    notify_remove(choice);                  /* selecting dismisses it */
    if (id[0]) {
        const app_t *a = apps_find(id);
        if (a) launch(a);
    }
}

static void notif_open(void)
{
    int n = notify_count();
    notify_mark_all_read();                 /* viewing clears the badge */
    static char rows[33][90];
    static const char *items[33];
    if (n == 0) {
        snprintf(rows[0], sizeof rows[0], "No notifications");
        items[0] = rows[0];
        popup_menu("Notifications", items, 1, notif_cb);
        return;
    }
    for (int i = 0; i < n; i++) {
        const notif_t *e = notify_get(i);
        snprintf(rows[i], sizeof rows[i], "%s%s%s", e->title,
                 e->body[0] ? " - " : "", e->body);
        items[i] = rows[i];
    }
    snprintf(rows[n], sizeof rows[n], LV_SYMBOL_TRASH "  Clear all");
    items[n] = rows[n];
    char title[32];
    snprintf(title, sizeof title, "Notifications (%d)", n);
    popup_menu(title, items, n + 1, notif_cb);
}

static void item_key(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    uint32_t k = lv_event_get_key(e);
    int *n;
    layout_items(cur_folder(), &n);
    int step = 0;
    if (k == LV_KEY_RIGHT) step = 1;
    else if (k == LV_KEY_LEFT) step = -1;
    else if (k == LV_KEY_DOWN) step = cfg.list_view ? 1 : COLS;
    else if (k == LV_KEY_UP) step = cfg.list_view ? -1 : -COLS;

    if (step) {
        if (*n == 0) return;
        int to = idx + step;
        if (to < 0 || to >= *n) {
            if (k == LV_KEY_DOWN && !cfg.list_view && idx / COLS < (*n - 1) / COLS) to = *n - 1; /* short last row */
            else return;
        }
        if (moving) { layout_swap(cur_folder(), idx, to); view_build(to); }
        else lv_group_focus_obj(lv_obj_get_child(view, to));
        return;
    }
    if (k == LV_KEY_ESC) {
        if (moving) { moving = false; layout_save(); view_build(idx); }
        else leave_folder();
    } else if (k == PAGEROS_KEY_MENU && !moving) {   /* Tab */
        item_options(*n ? idx : -1);
    } else if (k >= 'a' && k <= 'z' && !moving && *n) {
        /* Next icon starting with that letter; repeat to cycle through matches. */
        item_t *items = layout_items(cur_folder(), &n);
        for (int s = 1; s <= *n; s++) {
            int i = (idx + s) % *n;
            const char *nm = item_name(&items[i]);
            char c = (nm[0] >= 'A' && nm[0] <= 'Z') ? nm[0] + 32 : nm[0];
            if (c == (char)k) { lv_group_focus_obj(lv_obj_get_child(view, i)); break; }
        }
    }
}

static void item_focused(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_target(e);
    view_focus_idx = (int)lv_obj_get_index(o);
    lv_obj_scroll_to_view(o, LV_ANIM_ON);
    /* Grid: a long name scrolls on the focused icon, the others end in "..." */
    if (!cfg.list_view && lv_obj_get_child_count(o) > 1)
        lv_label_set_long_mode(lv_obj_get_child(o, 1), LV_LABEL_LONG_SCROLL_CIRCULAR);
}

static void item_defocused(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_target(e);
    if (!cfg.list_view && lv_obj_get_child_count(o) > 1)
        lv_label_set_long_mode(lv_obj_get_child(o, 1), LV_LABEL_LONG_DOT);
}

static void item_create(const item_t *it, int idx)
{
    lv_obj_t *o = plain(view);
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_radius(o, 10, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(0xFFFFFF), LV_STATE_FOCUSED);
    lv_obj_set_style_bg_opa(o, 26, LV_STATE_FOCUSED);
    lv_obj_add_style(o, &st_focus, LV_STATE_FOCUSED);
    if (moving && idx == view_focus_idx) lv_obj_add_style(o, &st_moving, 0);

    lv_obj_t *box = plain(o);
    if (cfg.list_view) {
        lv_obj_add_style(box, &st_glass, 0);
        lv_obj_set_size(o, LV_PCT(100), ROW_H);
        lv_obj_set_size(box, ROW_ICON + 4, ROW_ICON + 4);
        lv_obj_set_style_radius(box, 6, 0);
        lv_obj_align(box, LV_ALIGN_LEFT_MID, 4, 0);
        fill_icon(box, it, ROW_ICON);
        lv_obj_t *nl = label(o, &lv_font_montserrat_12, item_name(it));
        lv_obj_align(nl, LV_ALIGN_LEFT_MID, ROW_ICON + 14, 0);
        if (it->kind == ITEM_FOLDER) {
            folder_t *f = layout_folder(it->id);
            lv_obj_t *c = label(o, &lv_font_montserrat_12, "");
            lv_label_set_text_fmt(c, "%d  " LV_SYMBOL_RIGHT, f ? f->n : 0);
            lv_obj_add_style(c, &st_accent_text, 0);
            lv_obj_align(c, LV_ALIGN_RIGHT_MID, -8, 0);
        }
    } else {
        lv_obj_set_size(o, CELL_W, CELL_H);
        lv_obj_set_size(box, GRID_ICON, GRID_ICON);
        lv_obj_align(box, LV_ALIGN_TOP_MID, 0, 2);
        fill_icon(box, it, GRID_ICON);
        lv_obj_t *nl = label(o, &lv_font_montserrat_10, item_name(it));
        lv_obj_set_size(nl, CELL_W - 4, lv_font_get_line_height(&lv_font_montserrat_10));
        lv_label_set_long_mode(nl, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(nl, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_anim_duration(nl, lv_anim_speed_clamped(26, 300, 10000), 0);
        lv_obj_align(nl, LV_ALIGN_BOTTOM_MID, 0, -3);
        if (it->kind == ITEM_FOLDER) {   /* small count badge */
            folder_t *f = layout_folder(it->id);
            lv_obj_t *b = label(box, &lv_font_montserrat_10, "");
            lv_label_set_text_fmt(b, "%d", f ? f->n : 0);
            lv_obj_add_style(b, &st_accent_text, 0);
            lv_obj_align(b, LV_ALIGN_BOTTOM_RIGHT, -3, -1);
        }
    }
    lv_obj_add_event_cb(o, item_click, LV_EVENT_CLICKED, (void *)(intptr_t)idx);
    lv_obj_add_event_cb(o, item_key, LV_EVENT_KEY, (void *)(intptr_t)idx);
    lv_obj_add_event_cb(o, item_focused, LV_EVENT_FOCUSED, NULL);
    lv_obj_add_event_cb(o, item_defocused, LV_EVENT_DEFOCUSED, NULL);
    lv_group_add_obj(groups[PAGE_VIEW], o);
}

/* Rebuilding deletes the icons, and it's usually asked for from inside an
 * icon's own event handler, so it runs on the next LVGL cycle instead. */
static int rebuild_focus = -1;

static void rebuild_cb(void *ud)
{
    (void)ud;
    int f = rebuild_focus;
    rebuild_focus = -1;
    view_build_now(f);
}

static void view_build(int focus_idx)
{
    if (rebuild_focus < 0) lv_async_call(rebuild_cb, NULL);
    rebuild_focus = focus_idx < 0 ? 0 : focus_idx;
}

static void view_build_now(int focus_idx)
{
    lv_group_remove_all_objs(groups[PAGE_VIEW]);
    lv_obj_clean(view);
    if (cfg.list_view) {
        lv_obj_set_flex_flow(view, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_hor(view, 6, 0);
        lv_obj_set_style_pad_row(view, 3, 0);
    } else {
        lv_obj_set_flex_flow(view, LV_FLEX_FLOW_ROW_WRAP);
        lv_obj_set_style_pad_hor(view, (PAGEROS_W - COLS * CELL_W - (COLS - 1) * CELL_GAP) / 2, 0);
        lv_obj_set_style_pad_column(view, CELL_GAP, 0);
        lv_obj_set_style_pad_row(view, CELL_GAP, 0);
    }
    int *n;
    item_t *items = layout_items(cur_folder(), &n);
    if (focus_idx >= *n) focus_idx = *n - 1;
    if (focus_idx < 0) focus_idx = 0;
    view_focus_idx = focus_idx;
    for (int i = 0; i < *n; i++) item_create(&items[i], i);
    lv_obj_update_layout(view);
    if (*n) {
        lv_obj_t *f = lv_obj_get_child(view, focus_idx);
        lv_group_focus_obj(f);
        lv_obj_scroll_to_view(f, LV_ANIM_OFF);
    } else {
        /* Empty folder: a hint, plus an invisible catcher so Esc/Tab still work. */
        lv_obj_t *c = plain(view);
        lv_obj_add_flag(c, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(c, LV_PCT(100), 40);
        lv_obj_t *l = label(c, &lv_font_montserrat_12, "Empty. Tab on an app > Add to folder.");
        lv_obj_set_style_text_opa(l, 170, 0);
        lv_obj_center(l);
        lv_obj_add_event_cb(c, item_key, LV_EVENT_KEY, (void *)(intptr_t)0);
        lv_group_add_obj(groups[PAGE_VIEW], c);
        lv_group_focus_obj(c);
    }
    if (cur_page == PAGE_VIEW) view_set_title();
}

static void view_create(void)
{
    lv_obj_t *p = pages[PAGE_VIEW];
    view = lv_obj_create(p);
    lv_obj_add_style(view, &st_page, 0);
    lv_obj_set_size(view, PAGEROS_W, VIEW_H);
    lv_obj_set_pos(view, 0, VIEW_Y);
    lv_obj_set_style_pad_ver(view, 4, 0);
    lv_obj_set_scroll_dir(view, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(view, LV_SCROLLBAR_MODE_OFF);
    view_build_now(0);
}

/* ---- options menu (Tab) ----------------------------------------------- */
static int opt_idx;
static int opt_actions[8];
enum { A_MOVE, A_ADD_TO_FOLDER, A_TO_MAIN, A_NEW_FOLDER, A_RENAME, A_REMOVE_FOLDER, A_HIDE };
static char pick_names[LAYOUT_MAX_FOLDERS + 1][48];

static void new_folder_named(const char *name)
{
    if (!name) return;
    /* Create next to the focused icon; if that's an app, put it inside. */
    char app_id[96] = "";
    if (opt_idx >= 0 && opt_idx < layout.n && layout.items[opt_idx].kind == ITEM_APP)
        snprintf(app_id, sizeof app_id, "%s", layout.items[opt_idx].id);
    folder_t *f = layout_new_folder(name, opt_idx);
    if (!f) { ui_ticker_set("Too many folders"); return; }
    char fname[32];
    snprintf(fname, sizeof fname, "%s", f->name);
    if (app_id[0])
        for (int i = 0; i < layout.n; i++)
            if (layout.items[i].kind == ITEM_APP && !strcmp(layout.items[i].id, app_id)) {
                layout_move_to(NULL, i, layout_folder(fname));
                break;
            }
    layout_save();
    int focus = 0;
    for (int i = 0; i < layout.n; i++)
        if (layout.items[i].kind == ITEM_FOLDER && !strcmp(layout.items[i].id, fname)) focus = i;
    view_build(focus);
}

static void pick_folder_done(int choice)
{
    if (choice < 0) return;
    if (choice == layout.nfolders) { popup_text("New folder name", "", new_folder_named); return; }
    char fname[32];
    snprintf(fname, sizeof fname, "%s", layout.folders[choice].name);
    if (layout_move_to(NULL, opt_idx, layout_folder(fname))) {
        layout_save();
        view_build(opt_idx);
        char msg[80];
        snprintf(msg, sizeof msg, "Moved into %s", fname);
        ui_ticker_set(msg);
    }
}

static void rename_done(const char *name)
{
    if (!name || opt_idx < 0 || opt_idx >= layout.n) return;
    folder_t *f = layout_folder(layout.items[opt_idx].id);
    if (f && layout_rename_folder(f, name)) { layout_save(); view_build(opt_idx); }
}

static void options_done(int choice)
{
    if (choice < 0) return;
    folder_t *cf = cur_folder();
    int *n;
    item_t *items = layout_items(cf, &n);
    switch (opt_actions[choice]) {
    case A_MOVE:
        moving = true;
        view_build(opt_idx);
        break;
    case A_ADD_TO_FOLDER: {
        const char *names[LAYOUT_MAX_FOLDERS + 1];
        int k = 0;
        for (; k < layout.nfolders; k++) {
            snprintf(pick_names[k], sizeof pick_names[k], LV_SYMBOL_DIRECTORY "  %s", layout.folders[k].name);
            names[k] = pick_names[k];
        }
        snprintf(pick_names[k], sizeof pick_names[k], LV_SYMBOL_PLUS "  New folder...");
        names[k] = pick_names[k];
        popup_menu("Add to folder", names, k + 1, pick_folder_done);
        break;
    }
    case A_TO_MAIN:
        if (layout_move_to(cf, opt_idx, NULL)) { layout_save(); view_build(opt_idx); ui_ticker_set("Moved to the main screen"); }
        break;
    case A_NEW_FOLDER:
        popup_text("New folder name", "", new_folder_named);
        break;
    case A_RENAME:
        popup_text("Rename folder", items[opt_idx].id, rename_done);
        break;
    case A_HIDE: {
        char id[96];
        snprintf(id, sizeof id, "%s", items[opt_idx].id);
        layout_set_hidden(id, true);
        view_build(opt_idx > 0 ? opt_idx - 1 : 0);
        ui_ticker_set("Hidden. Store > Installed shows it again");
        break;
    }
    case A_REMOVE_FOLDER: {
        folder_t *f = layout_folder(items[opt_idx].id);
        if (f) {
            layout_remove_folder(f);
            layout_save();
            view_build(opt_idx);
            ui_ticker_set("Folder removed; its apps are back on the main screen");
        }
        break;
    }
    }
}

static void item_options(int idx)
{
    int *n;
    item_t *items = layout_items(cur_folder(), &n);
    if (idx < 0 || idx >= *n) return;
    opt_idx = idx;
    const char *labels[8];
    int k = 0;
#define OPT(a, t) do { opt_actions[k] = (a); labels[k++] = (t); } while (0)
    OPT(A_MOVE, LV_SYMBOL_SHUFFLE "  Move");
    if (cur_folder()) {
        OPT(A_TO_MAIN, LV_SYMBOL_HOME "  Move to main screen");
    } else if (items[idx].kind == ITEM_FOLDER) {
        OPT(A_RENAME, LV_SYMBOL_EDIT "  Rename folder");
        OPT(A_REMOVE_FOLDER, LV_SYMBOL_TRASH "  Remove folder");
    } else {
        if (items[idx].kind == ITEM_APP) OPT(A_ADD_TO_FOLDER, LV_SYMBOL_DIRECTORY "  Add to folder...");
        OPT(A_NEW_FOLDER, LV_SYMBOL_PLUS "  New folder...");
    }
    if (items[idx].kind == ITEM_APP && strcmp(items[idx].id, "pageros-terminal"))
        OPT(A_HIDE, LV_SYMBOL_EYE_CLOSE "  Hide from home");
#undef OPT
    popup_menu(item_name(&items[idx]), labels, k, options_done);
}

/* ---- settings -------------------------------------------------------- */
enum { S_VIEW, S_WALLPAPER, S_BAR, S_ACCENT, S_TERM, S_SLEEP,
       S_NETWORK, S_BLUETOOTH, S_DATETIME, S_RESCAN, S_STOCK, S_BACK, S_N };
static lv_obj_t *set_val[S_N];

static const int BAR_CHOICES[] = { 0, 2, 4, 8, 15 };
static const int SLEEP_CHOICES[] = { 0, 30, 60, 120, 300, 600 };
static const unsigned ACCENTS[] = { 0x2EE6C5, 0xFF7A3D, 0x7B5CFF, 0xFFC857, 0x5BE37D, 0xFF5C8A, 0x3DA5FF };
#define NA(a) (int)(sizeof a / sizeof a[0])

static void settings_refresh(void)
{
    lv_label_set_text(set_val[S_VIEW], cfg.list_view ? "List" : "Grid");
    lv_label_set_text(set_val[S_WALLPAPER], wallpaper_label(cfg.wallpaper));
    if (cfg.bar_autohide <= 0) lv_label_set_text(set_val[S_BAR], "Always shown");
    else lv_label_set_text_fmt(set_val[S_BAR], "Hide after %ds", cfg.bar_autohide);
    lv_label_set_text(set_val[S_ACCENT], LV_SYMBOL_STOP);
    lv_obj_set_style_text_color(set_val[S_ACCENT], lv_color_hex(cfg.accent), 0);
    lv_label_set_text(set_val[S_TERM], cfg.term_large ? "Large" : "Small");
    if (cfg.sleep_secs <= 0) lv_label_set_text(set_val[S_SLEEP], "Never");
    else if (cfg.sleep_secs < 60) lv_label_set_text_fmt(set_val[S_SLEEP], "%ds", cfg.sleep_secs);
    else lv_label_set_text_fmt(set_val[S_SLEEP], "%dm", cfg.sleep_secs / 60);
    lv_label_set_text(set_val[S_NETWORK], LV_SYMBOL_WIFI "  " LV_SYMBOL_RIGHT);
    lv_label_set_text(set_val[S_BLUETOOTH], LV_SYMBOL_BLUETOOTH "  " LV_SYMBOL_RIGHT);
    lv_label_set_text(set_val[S_DATETIME], LV_SYMBOL_RIGHT);
    lv_label_set_text_fmt(set_val[S_RESCAN], "%d apps", apps_count());
    lv_label_set_text(set_val[S_STOCK], "Switch");
}

/* Run a bundled terminal helper (network / Bluetooth / clock config). */
static void run_tool(const char *title, const char *cmd)
{
    app_t a;
    memset(&a, 0, sizeof a);
    snprintf(a.id, sizeof a.id, "pageros-tool");
    snprintf(a.name, sizeof a.name, "%s", title);
    snprintf(a.exec, sizeof a.exec, "%s", cmd);
    a.terminal = true;
    launch(&a);
}

/* Hand over to the stock M5 launcher (pageros-switch stops PagerOS itself).
 * Run it detached so it outlives this process. */
static void stock_switch_done(int choice)
{
    if (choice != 0) return;
    ui_ticker_set("Switching to the stock M5 launcher...");
    pid_t p = fork();
    if (p == 0) {
        setsid();
        if (fork() == 0) {
            execl("/bin/sh", "sh", "-c", "sleep 0.3; pageros-switch stock || /usr/local/bin/pageros-switch stock", (char *)NULL);
            _exit(127);
        }
        _exit(0);
    }
    if (p > 0) waitpid(p, NULL, 0);
}

static void settings_change(int row, int dir)
{
    if (row == S_VIEW) {
        cfg.list_view = !cfg.list_view;
        view_build(view_focus_idx);
    } else if (row == S_WALLPAPER) {
        static char specs[64][300];
        int n = wallpaper_list(specs, 64), cur = 0;
        for (int i = 0; i < n; i++) if (!strcmp(specs[i], cfg.wallpaper)) cur = i;
        snprintf(cfg.wallpaper, sizeof cfg.wallpaper, "%s", specs[(cur + dir + n) % n]);
        wallpaper_set(cfg.wallpaper);
    } else if (row == S_BAR) {
        int cur = 0;
        for (int i = 0; i < NA(BAR_CHOICES); i++) if (BAR_CHOICES[i] == cfg.bar_autohide) cur = i;
        cfg.bar_autohide = BAR_CHOICES[(cur + dir + NA(BAR_CHOICES)) % NA(BAR_CHOICES)];
    } else if (row == S_ACCENT) {
        int cur = 0;
        for (int i = 0; i < NA(ACCENTS); i++) if (ACCENTS[i] == cfg.accent) cur = i;
        cfg.accent = ACCENTS[(cur + dir + NA(ACCENTS)) % NA(ACCENTS)];
        accent_apply();
    } else if (row == S_TERM) {
        cfg.term_large = !cfg.term_large;
        term_set_large(cfg.term_large);
    } else if (row == S_SLEEP) {
        int cur = 0;
        for (int i = 0; i < NA(SLEEP_CHOICES); i++) if (SLEEP_CHOICES[i] == cfg.sleep_secs) cur = i;
        cfg.sleep_secs = SLEEP_CHOICES[(cur + dir + NA(SLEEP_CHOICES)) % NA(SLEEP_CHOICES)];
    } else if (row == S_NETWORK) {
        run_tool("Network", "pager-netctl || { echo 'pager-netctl not installed'; sleep 3; }");
        return;
    } else if (row == S_BLUETOOTH) {
        run_tool("Bluetooth", "pager-btctl || { echo 'pager-btctl not installed'; sleep 3; }");
        return;
    } else if (row == S_DATETIME) {
        run_tool("Date & Time", "pager-timectl || { echo 'pager-timectl not installed'; sleep 3; }");
        return;
    } else if (row == S_RESCAN) {
        apps_scan();
        layout_load();
        view_folder[0] = 0;
        view_build(0);
    } else if (row == S_STOCK) {
        static const char *items[] = { LV_SYMBOL_REFRESH "  Switch to stock launcher", LV_SYMBOL_CLOSE "  Cancel" };
        popup_menu("Use the stock M5 launcher?", items, 2, stock_switch_done);
        return;
    } else if (row == S_BACK) {
        show_page(PAGE_VIEW);
        return;
    }
    config_save();
    settings_refresh();
}

static void set_key(lv_event_t *e)
{
    int row = (int)(intptr_t)lv_event_get_user_data(e);
    uint32_t k = lv_event_get_key(e);
    lv_group_t *g = groups[PAGE_SETTINGS];
    if (k == LV_KEY_DOWN) lv_group_focus_next(g);
    else if (k == LV_KEY_UP) lv_group_focus_prev(g);
    else if (k == LV_KEY_RIGHT) settings_change(row, 1);
    else if (k == LV_KEY_LEFT) settings_change(row, -1);
    else if (k == LV_KEY_ESC) show_page(PAGE_VIEW);
}

static void set_click(lv_event_t *e) { settings_change((int)(intptr_t)lv_event_get_user_data(e), 1); }
static void set_focused(lv_event_t *e) { lv_obj_scroll_to_view(lv_event_get_target(e), LV_ANIM_ON); }

static void settings_create(void)
{
    lv_obj_t *p = pages[PAGE_SETTINGS];
    lv_obj_t *list = lv_obj_create(p);
    lv_obj_add_style(list, &st_page, 0);
    lv_obj_set_size(list, PAGEROS_W, VIEW_H);
    lv_obj_set_pos(list, 0, VIEW_Y);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(list, 4, 0);
    lv_obj_set_style_pad_ver(list, 5, 0);
    lv_obj_set_style_pad_hor(list, 8, 0);   /* room for the focus outline */
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_OFF);
    static const char *names[S_N] = { "Layout", "Wallpaper", "Status bar", "Accent colour", "Terminal text",
        "Screen sleep", "Network", "Bluetooth", "Date & time", "Rescan apps", "Stock M5 launcher", "Back" };
    for (int i = 0; i < S_N; i++) {
        lv_obj_t *row = plain(list);
        lv_obj_add_style(row, &st_glass, 0);
        lv_obj_add_style(row, &st_focus, LV_STATE_FOCUSED);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(row, LV_PCT(100), 26);
        lv_obj_t *n = label(row, &lv_font_montserrat_12, names[i]);
        lv_obj_align(n, LV_ALIGN_LEFT_MID, 10, 0);
        set_val[i] = label(row, &lv_font_montserrat_12, "");
        lv_obj_align(set_val[i], LV_ALIGN_RIGHT_MID, -10, 0);
        lv_obj_add_style(set_val[i], &st_accent_text, 0);
        lv_obj_add_event_cb(row, set_key, LV_EVENT_KEY, (void *)(intptr_t)i);
        lv_obj_add_event_cb(row, set_click, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_add_event_cb(row, set_focused, LV_EVENT_FOCUSED, NULL);
        lv_group_add_obj(groups[PAGE_SETTINGS], row);
    }
    settings_refresh();
}

static void open_settings(void)
{
    settings_refresh();
    show_page(PAGE_SETTINGS);
}

/* ---- clock / status refresh ------------------------------------------ */
static void status_tick(lv_timer_t *t)
{
    (void)t;
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char buf[64];
    strftime(buf, sizeof buf, "%a %H:%M", &tm);
    lv_label_set_text(bar_time, buf);

    sys_status_t s;
    sys_poll(&s);
    const char *bsym = s.charging ? LV_SYMBOL_CHARGE
        : s.battery >= 80 ? LV_SYMBOL_BATTERY_FULL : s.battery >= 55 ? LV_SYMBOL_BATTERY_3
        : s.battery >= 30 ? LV_SYMBOL_BATTERY_2 : s.battery >= 10 ? LV_SYMBOL_BATTERY_1 : LV_SYMBOL_BATTERY_EMPTY;
    char bat[24] = "";
    if (s.battery >= 0) snprintf(bat, sizeof bat, "%s %d%%", bsym, s.battery);
    char bell[24] = "";
    int un = notify_unread();
    if (un > 0) snprintf(bell, sizeof bell, LV_SYMBOL_BELL " %d  ", un);
    lv_label_set_text_fmt(bar_right, "%s%s  %s", bell, s.wifi >= 0 ? LV_SYMBOL_WIFI : "", bat);
    lv_obj_align_to(bar_right, bar_time, LV_ALIGN_OUT_LEFT_MID, -8, 0);

    /* Low battery: one notification per discharge below 15%. */
    static bool warned_low;
    if (s.battery >= 0 && !s.charging && s.battery <= 15) {
        if (!warned_low) { notify_add("Battery low", "Charge soon", NULL); warned_low = true; }
    } else if (s.battery > 20 || s.charging) warned_low = false;
}

static void notify_poll_cb(lv_timer_t *t)
{
    (void)t;
    if (!notify_poll()) return;
    char m[64];
    lv_snprintf(m, sizeof m, LV_SYMBOL_BELL " %d new  \xE2\x80\xA2  hold Tab to open", notify_unread());
    ui_ticker_set(m);
}

/* ---- init ------------------------------------------------------------ */
/* ---- startup: "PagerOS by Gadgets" ------------------------------------ */
static void lv_obj_set_style_opa_cb(void *o, int32_t v) { lv_obj_set_style_opa((lv_obj_t *)o, (lv_opa_t)v, 0); }
static void brand_done(lv_anim_t *a) { lv_obj_delete((lv_obj_t *)a->var); }

static void brand_splash(void)
{
    if (getenv("PAGEROS_NO_SPLASH")) return;
    lv_obj_t *b = plain(lv_layer_top());
    lv_obj_set_size(b, PAGEROS_W, PAGEROS_H);
    lv_obj_set_style_bg_color(b, lv_color_hex(0x07090D), 0);
    lv_obj_set_style_bg_grad_color(b, lv_color_hex(0x161226), 0);
    lv_obj_set_style_bg_grad_dir(b, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);

    lv_obj_t *name = label(b, &lv_font_montserrat_40, "PagerOS");
    lv_obj_set_style_text_color(name, lv_color_hex(cfg.accent), 0);
    lv_obj_align(name, LV_ALIGN_CENTER, 0, -12);
    lv_obj_t *by = label(b, &lv_font_montserrat_12, "by Gadgets");
    lv_obj_set_style_text_color(by, lv_color_hex(0xC9D1D9), 0);
    lv_obj_set_style_text_letter_space(by, 2, 0);
    lv_obj_align_to(by, name, LV_ALIGN_OUT_BOTTOM_MID, 0, 2);
    lv_obj_t *line = plain(b);
    lv_obj_set_size(line, 0, 2);
    lv_obj_set_style_bg_color(line, lv_color_hex(cfg.accent), 0);
    lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
    lv_obj_align_to(line, by, LV_ALIGN_OUT_BOTTOM_MID, 0, 8);

    /* accent line grows under the name, then the whole screen fades out */
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, line);
    lv_anim_set_values(&a, 0, 120);
    lv_anim_set_duration(&a, 700);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&a, (lv_anim_exec_xcb_t)lv_obj_set_width);
    lv_anim_start(&a);
    lv_obj_move_foreground(b);

    lv_anim_init(&a);
    lv_anim_set_var(&a, b);
    lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_TRANSP);
    lv_anim_set_delay(&a, 1300);
    lv_anim_set_duration(&a, 350);
    lv_anim_set_exec_cb(&a, lv_obj_set_style_opa_cb);
    lv_anim_set_completed_cb(&a, brand_done);
    lv_anim_start(&a);
}

void ui_init(void)
{
    styles_init();
    lv_obj_t *scr = lv_screen_active();
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    wallpaper_init(scr);

    for (int i = 0; i < PAGE_N; i++) {
        groups[i] = lv_group_create();
        lv_group_set_wrap(groups[i], false);
        pages[i] = lv_obj_create(scr);
        lv_obj_add_style(pages[i], &st_page, 0);
        lv_obj_set_size(pages[i], PAGEROS_W, PAGEROS_H);
        lv_obj_remove_flag(pages[i], LV_OBJ_FLAG_SCROLLABLE);
        if (i != PAGE_VIEW) lv_obj_add_flag(pages[i], LV_OBJ_FLAG_HIDDEN);
    }
    wallpaper_set(cfg.wallpaper);

    ticker_create(scr);
    bar_create();
    osd_create();
    splash_create();

    apps_scan();
    layout_load();
    lv_indev_set_group(platform_keypad(), groups[PAGE_VIEW]);
    view_create();
    settings_create();

    notify_init();
    setenv("PAGER_NOTIFY_DIR", notify_spool_dir(), 1);  /* apps inherit it on fork */

    lv_label_set_text(ticker_l, TICKER_HINTS);
    status_tick(NULL);
    lv_timer_create(status_tick, 1000, NULL);
    lv_timer_create(notify_poll_cb, 1000, NULL);
    brand_splash();
}

/* ---- for the Store page -------------------------------------------------- */
uint32_t ui_accent(void) { return cfg.accent; }
void ui_set_title(const char *t) { lv_label_set_text(bar_title, t); }
void ui_popup_menu(const char *title, const char *const *items, int n, void (*cb)(int)) { popup_menu(title, items, n, cb); }
void ui_launch(const app_t *a) { launch(a); }

void ui_run_terminal(const char *title, const char *cmd, void (*done)(int status))
{
    app_t a;
    memset(&a, 0, sizeof a);
    snprintf(a.id, sizeof a.id, "pageros-run");
    snprintf(a.name, sizeof a.name, "%s", title);
    snprintf(a.exec, sizeof a.exec, "%s", cmd);
    a.terminal = true;
    run_done = done;
    launch(&a);
    if (!apps_running()) run_done = NULL;   /* launch failed */
}

void ui_apps_changed(void)
{
    apps_scan();
    layout_load();
    view_build(0);
    if (store_is_open()) ui_set_title("Store");
}

void ui_store_closed(void)
{
    /* The Store sits on top of the home page (it isn't a page itself), so
     * show_page() would see no change: hand the keyboard back directly. */
    if (cur_page != PAGE_VIEW) show_page(PAGE_VIEW);
    lv_indev_set_group(platform_keypad(), groups[PAGE_VIEW]);
    if (!lv_group_get_focused(groups[PAGE_VIEW])) lv_group_focus_next(groups[PAGE_VIEW]);
    view_set_title();
}
