/* PagerOS: a launcher shell for the M5Stack CardputerZero.
 *
 *   pageros                      run on the device (fbdev + keyboard)
 *   pageros --sdl [--zoom N]     preview window on a PC
 *   pageros ... --script "wait:500,key:enter,shot:/tmp/a.ppm,quit"
 *       scripted keys and screenshots for testing. Keys: up down left right
 *       enter esc tab, a-z, 0-9, ; . , /, ctrl+X, alt+X.
 */
#define _GNU_SOURCE
#include <linux/input.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "apps.h"
#include "config.h"
#include "lvgl.h"
#include "platform.h"
#include "sys.h"
#include "ui.h"

/* ---- screenshots: screen + top + sys layers composited, written as PPM */
static void screenshot(const char *path)
{
    lv_refr_now(NULL);
    lv_draw_buf_t *a = lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_ARGB8888);
    lv_draw_buf_t *ov[2] = { lv_snapshot_take(lv_layer_top(), LV_COLOR_FORMAT_ARGB8888),
                             lv_snapshot_take(lv_layer_sys(), LV_COLOR_FORMAT_ARGB8888) };
    if (!a) { fprintf(stderr, "screenshot failed\n"); return; }
    FILE *f = fopen(path, "wb");
    int w = a->header.w, h = a->header.h;
    if (f) {
        fprintf(f, "P6\n%d %d\n255\n", w, h);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                const uint8_t *pa = a->data + y * a->header.stride + x * 4;  /* B G R A */
                int B = pa[0], G = pa[1], R = pa[2];
                for (int k = 0; k < 2; k++) {
                    lv_draw_buf_t *b = ov[k];
                    if (!b || x >= (int)b->header.w || y >= (int)b->header.h) continue;
                    const uint8_t *pb = b->data + y * b->header.stride + x * 4;
                    int al = pb[3];
                    B = (pb[0] * al + B * (255 - al)) / 255;
                    G = (pb[1] * al + G * (255 - al)) / 255;
                    R = (pb[2] * al + R * (255 - al)) / 255;
                }
                uint8_t px[3] = { (uint8_t)R, (uint8_t)G, (uint8_t)B };
                fwrite(px, 1, 3, f);
            }
        fclose(f);
        printf("screenshot: %s\n", path);
    }
    lv_draw_buf_destroy(a);
    for (int k = 0; k < 2; k++) if (ov[k]) lv_draw_buf_destroy(ov[k]);
}

/* ---- test script ------------------------------------------------------ */

static char *script, *script_pos;
static uint32_t script_wait_until;

static int key_code(const char *k)
{
    static const struct { const char *n; int c; } t[] = {
        {"up",KEY_UP},{"down",KEY_DOWN},{"left",KEY_LEFT},{"right",KEY_RIGHT},{"enter",KEY_ENTER},
        {"esc",KEY_ESC},{"tab",KEY_TAB},{";",KEY_SEMICOLON},{".",KEY_DOT},{",",KEY_COMMA},{"/",KEY_SLASH},
        {"space",KEY_SPACE},{"home",KEY_HOME},{"end",KEY_END},{"backspace",KEY_BACKSPACE},
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) if (!strcmp(k, t[i].n)) return t[i].c;
    if (k[0] >= 'a' && k[0] <= 'z' && !k[1]) {
        static const int az[] = {KEY_A,KEY_B,KEY_C,KEY_D,KEY_E,KEY_F,KEY_G,KEY_H,KEY_I,KEY_J,
            KEY_K,KEY_L,KEY_M,KEY_N,KEY_O,KEY_P,KEY_Q,KEY_R,KEY_S,KEY_T,KEY_U,KEY_V,KEY_W,KEY_X,KEY_Y,KEY_Z};
        return az[k[0] - 'a'];
    }
    if (k[0] >= '1' && k[0] <= '9' && !k[1]) return KEY_1 + (k[0] - '1');
    if (!strcmp(k, "0")) return KEY_0;
    return 0;
}

static bool script_step(void)
{
    if (!script_pos) return true;
    if (lv_tick_get() < script_wait_until) return true;
    while (*script_pos) {
        char tok[300];
        size_t n = strcspn(script_pos, ",");
        snprintf(tok, sizeof tok, "%.*s", (int)n, script_pos);
        script_pos += n + (script_pos[n] == ',');
        if (!strncmp(tok, "wait:", 5)) { script_wait_until = lv_tick_get() + (uint32_t)atoi(tok + 5); return true; }
        if (!strncmp(tok, "shot:", 5)) { screenshot(tok + 5); continue; }
        if (!strcmp(tok, "quit")) return false;
        if (!strncmp(tok, "key:", 4)) {
            const char *k = tok + 4;
            int mod = 0;
            if (!strncmp(k, "ctrl+", 5)) { mod = KEY_LEFTCTRL; k += 5; }
            else if (!strncmp(k, "alt+", 4)) { mod = KEY_LEFTALT; k += 4; }
            else if (!strncmp(k, "shift+", 6)) { mod = KEY_LEFTSHIFT; k += 6; }
            int c = key_code(k);
            if (!c) { fprintf(stderr, "script: unknown key '%s'\n", k); continue; }
            if (mod) platform_inject_key(mod, 1);
            platform_inject_key(c, 1);
            platform_inject_key(c, 0);
            if (mod) platform_inject_key(mod, 0);
            script_wait_until = lv_tick_get() + 120;
            return true;
        }
        fprintf(stderr, "script: unknown step '%s'\n", tok);
    }
    script_pos = NULL;
    return true;
}

int main(int argc, char **argv)
{
    backend_t be = BACKEND_DEVICE;
    int zoom = 3;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--sdl")) be = BACKEND_SDL;
        else if (!strcmp(argv[i], "--zoom") && i + 1 < argc) zoom = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--script") && i + 1 < argc) script = script_pos = strdup(argv[++i]);
        else { fprintf(stderr, "usage: %s [--sdl [--zoom N]] [--script STEPS]\n", argv[0]); return 2; }
    }
    signal(SIGPIPE, SIG_IGN);
    setenv("SDL_NO_SIGNAL_HANDLERS", "1", 0);   /* let SIGTERM/SIGINT stop the preview */

    lv_init();
    config_load();
    sys_init(be == BACKEND_SDL);
    if (!platform_init(be, zoom)) { fprintf(stderr, "pageros: display init failed\n"); return 1; }
    platform_set_hotkey_cb(ui_hotkey);
    platform_set_raw_key_cb(apps_forward_key);
    ui_init();

    for (;;) {
        platform_poll_input();
        uint32_t ms = lv_timer_handler();
        if (!script_step()) break;
        if (ms > 10) ms = 10;
        usleep(ms * 1000);
    }
    return 0;
}
