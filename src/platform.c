/* PagerOS platform layer: one key queue fed either by SDL (PC preview) or by
 * evdev (device keyboard), a global hotkey hook, and the LVGL display. */
#define _GNU_SOURCE
#include "platform.h"
#include "drm_disp.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

/* PAGEROS_<name>, or the old LUMEN_<name> from before the rename. */
static const char *env_compat(const char *name)
{
    char k[64];
    snprintf(k, sizeof k, "PAGEROS_%s", name);
    const char *v = getenv(k);
    if (v) return v;
    snprintf(k, sizeof k, "LUMEN_%s", name);
    return getenv(k);
}

#if LV_USE_SDL
#include <SDL2/SDL.h>
#include "src/drivers/sdl/lv_sdl_window.h"
#endif

/* ---- key queue ------------------------------------------------------- */
typedef struct { uint32_t key; bool pressed; } kev_t;
#define KQ_N 64
static kev_t kq[KQ_N];
static int kq_head, kq_tail;

static void kq_push(uint32_t key, bool pressed)
{
    int next = (kq_head + 1) % KQ_N;
    if (next == kq_tail) return; /* full: drop */
    kq[kq_head] = (kev_t){ key, pressed };
    kq_head = next;
}

static bool kq_pop(kev_t *e)
{
    if (kq_tail == kq_head) return false;
    *e = kq[kq_tail];
    kq_tail = (kq_tail + 1) % KQ_N;
    return true;
}

/* ---- state ----------------------------------------------------------- */
static backend_t g_backend;
static lv_display_t *g_disp;
static lv_indev_t *g_keypad;
static bool g_suspended;
static bool g_drm;
static bool g_m5_keys;   /* CardputerZero keyboard: symbols have their own codes */   /* device display is DRM (else fbdev) */

static uint32_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}
static hotkey_cb_t g_hotkey;
static raw_key_cb_t g_raw;
static int g_mods;
static uint32_t g_last_input;
static bool g_text;

void platform_set_text_mode(bool on) { g_text = on; }

backend_t platform_backend(void) { return g_backend; }
lv_indev_t *platform_keypad(void) { return g_keypad; }
bool platform_suspended(void) { return g_suspended; }
bool platform_m5_keys(void) { return g_m5_keys; }
static bool g_capture;
void platform_set_key_capture(bool on) { g_capture = on; kq_head = kq_tail = 0; }
void platform_set_hotkey_cb(hotkey_cb_t cb) { g_hotkey = cb; }
void platform_set_raw_key_cb(raw_key_cb_t cb) { g_raw = cb; }
uint32_t platform_last_input_tick(void) { return g_last_input; }

void platform_set_suspended(bool s)
{
    if (s == g_suspended) return;
    g_suspended = s;
    lv_display_enable_invalidation(g_disp, !s);
    if (g_drm) {
        if (s) drm_disp_release();   /* hand the panel to the app */
        else if (!drm_disp_reacquire()) LV_LOG_WARN("drm: couldn't take the display back");
    }
    if (!s) {
        kq_head = kq_tail = 0; /* drop keys typed into the app */
        lv_obj_invalidate(lv_screen_active());
    }
}

/* Translate a Linux key code to an LVGL key. The CardputerZero has no arrow
 * key codes: its arrow keys send F (up), X (down), Z (left), C (right), so
 * outside text fields those letters navigate. */
static uint32_t text_char(int code, int mods)
{
    bool sh = mods & MOD_SHIFT;
    static const int az[] = {KEY_A,KEY_B,KEY_C,KEY_D,KEY_E,KEY_F,KEY_G,KEY_H,KEY_I,KEY_J,KEY_K,KEY_L,KEY_M,
        KEY_N,KEY_O,KEY_P,KEY_Q,KEY_R,KEY_S,KEY_T,KEY_U,KEY_V,KEY_W,KEY_X,KEY_Y,KEY_Z};
    for (int i = 0; i < 26; i++) if (az[i] == code) return (uint32_t)((sh ? 'A' : 'a') + i);
    static const struct { int c; char n, s; } sym[] = {
        {KEY_1,'1','!'},{KEY_2,'2','@'},{KEY_3,'3','#'},{KEY_4,'4','$'},{KEY_5,'5','%'},
        {KEY_6,'6','^'},{KEY_7,'7','&'},{KEY_8,'8','*'},{KEY_9,'9','('},{KEY_0,'0',')'},
        {KEY_MINUS,'-','_'},{KEY_EQUAL,'=','+'},{KEY_SEMICOLON,';',':'},{KEY_APOSTROPHE,'\'','"'},
        {KEY_COMMA,',','<'},{KEY_DOT,'.','>'},{KEY_SLASH,'/','?'},{KEY_SPACE,' ',' '},
    };
    for (size_t i = 0; i < sizeof sym / sizeof sym[0]; i++) if (sym[i].c == code) return (uint32_t)(sh ? sym[i].s : sym[i].n);
    switch (code) {
    case KEY_BACKSPACE: return LV_KEY_BACKSPACE;
    case KEY_DELETE: return LV_KEY_DEL;
    case KEY_ENTER: case KEY_KPENTER: return LV_KEY_ENTER;
    case KEY_ESC: return LV_KEY_ESC;
    case KEY_LEFT: return LV_KEY_LEFT;
    case KEY_RIGHT: return LV_KEY_RIGHT;
    case KEY_HOME: return LV_KEY_HOME;
    case KEY_END: return LV_KEY_END;
    default: return 0;
    }
}

static uint32_t to_lv_key(int code, int mods)
{
    if (g_text) return text_char(code, mods);
    switch (code) {
    case KEY_UP: case KEY_F: return LV_KEY_UP;
    case KEY_DOWN: case KEY_X: return LV_KEY_DOWN;
    case KEY_LEFT: case KEY_Z: return LV_KEY_LEFT;
    case KEY_RIGHT: case KEY_C: return LV_KEY_RIGHT;
    case KEY_ENTER: case KEY_KPENTER: case KEY_SPACE: return LV_KEY_ENTER;
    case KEY_ESC: case KEY_BACKSPACE: return LV_KEY_ESC;
    case KEY_TAB: return PAGEROS_KEY_MENU;
    case KEY_HOME: return LV_KEY_HOME;
    case KEY_END: return LV_KEY_END;
    default: break;
    }
    static const struct { int code; char c; } letters[] = {
        {KEY_A,'a'},{KEY_B,'b'},{KEY_C,'c'},{KEY_D,'d'},{KEY_E,'e'},{KEY_F,'f'},{KEY_G,'g'},
        {KEY_H,'h'},{KEY_I,'i'},{KEY_J,'j'},{KEY_K,'k'},{KEY_L,'l'},{KEY_M,'m'},{KEY_N,'n'},
        {KEY_O,'o'},{KEY_P,'p'},{KEY_Q,'q'},{KEY_R,'r'},{KEY_S,'s'},{KEY_T,'t'},{KEY_U,'u'},
        {KEY_V,'v'},{KEY_W,'w'},{KEY_X,'x'},{KEY_Y,'y'},{KEY_Z,'z'},
        {KEY_1,'1'},{KEY_2,'2'},{KEY_3,'3'},{KEY_4,'4'},{KEY_5,'5'},
        {KEY_6,'6'},{KEY_7,'7'},{KEY_8,'8'},{KEY_9,'9'},{KEY_0,'0'},
    };
    for (size_t i = 0; i < sizeof letters / sizeof letters[0]; i++)
        if (letters[i].code == code) return (uint32_t)letters[i].c;
    return 0;
}

static int mod_bit(int code)
{
    switch (code) {
    case KEY_LEFTCTRL: case KEY_RIGHTCTRL: return MOD_CTRL;
    case KEY_LEFTALT: case KEY_RIGHTALT: return MOD_ALT;
    case KEY_LEFTSHIFT: case KEY_RIGHTSHIFT: return MOD_SHIFT;
    case KEY_FN: case KEY_DVD: return MOD_FN;   /* the CardputerZero's Fn key sends KEY_DVD */
    default: return 0;
    }
}

/* Deliver a key the normal way (to a terminal app while suspended, else LVGL). */
static void deliver_key(int code, int value)
{
    if (g_suspended || g_capture) {
        if (g_raw) g_raw(code, value, g_mods);
        return;
    }
    uint32_t k = to_lv_key(code, g_mods);
    if (!k) return;
    if (value == 2) { kq_push(k, false); kq_push(k, true); } /* repeat = new press */
    else kq_push(k, value != 0);
}

/* Long-press gestures. A few bare keys (no modifiers) are held back briefly:
 * released quickly they act normally, held past LONGPRESS_MS they fire a
 * long-press hotkey instead. Esc/Tab are gestures on the launcher (go home /
 * notifications); Q/S are gestures while an app runs (quit / pause), so neither
 * set steals keys from the other context. */
#define LONGPRESS_MS 450
static int pend_code;            /* 0 = nothing pending */
static uint32_t pend_tick;
static int pend_state;           /* 1 waiting, 2 fired (swallow), 3 promoted (acting as held key) */

static bool is_deferred_key(int code)
{
    bool app = g_suspended || g_capture;
    if (code == KEY_ESC || code == KEY_TAB) return !app;
    if (code == KEY_Q || code == KEY_S) return app;
    return false;
}

static void longpress_check(void)
{
    if (pend_state != 1) return;
    if ((uint32_t)(lv_tick_get() - pend_tick) < LONGPRESS_MS) return;
    if (g_hotkey && g_hotkey(pend_code, g_mods | MOD_LONG)) pend_state = 2;
    else { deliver_key(pend_code, 1); pend_state = 3; }   /* no handler: behave as a held key */
}

/* One raw key event from either backend. value: 0 up, 1 down, 2 repeat. */
static void handle_key(int code, int value)
{
    int mb = mod_bit(code);
    if (mb) {
        if (value) g_mods |= mb; else g_mods &= ~mb;
        return;
    }
    if (value) g_last_input = lv_tick_get();

    /* A pending long-press key's own follow-up events. */
    if (pend_state && code == pend_code) {
        if (value == 2) { longpress_check(); return; }
        if (value == 0) {
            if (pend_state == 1) {               /* quick tap: act normally now */
                if (!(g_hotkey && g_hotkey(pend_code, g_mods))) {
                    deliver_key(pend_code, 1);
                    deliver_key(pend_code, 0);
                }
            } else if (pend_state == 3) {
                deliver_key(pend_code, 0);         /* release the promoted key */
            }                                      /* state 2 fired: swallow */
            pend_state = 0; pend_code = 0;
        }
        return;
    }

    /* A different key arrived while one was pending: flush it as a quick tap. */
    if (pend_state == 1) {
        deliver_key(pend_code, 1);
        deliver_key(pend_code, 0);
        pend_state = 0; pend_code = 0;
    }

    /* Start holding a bare gesture key back. */
    if (value == 1 && g_mods == 0 && pend_state == 0 && is_deferred_key(code)) {
        pend_code = code; pend_tick = lv_tick_get(); pend_state = 1;
        return;
    }

    if (value) {
        if (g_hotkey && g_hotkey(code, g_mods)) return;
    }
    deliver_key(code, value);
}

/* Feed a key as if typed (test scripts). */
void platform_inject_key(int code, int value) { handle_key(code, value); }

static void keypad_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    static uint32_t last_key;
    kev_t e;
    if (kq_pop(&e)) {
        last_key = e.key;
        data->key = e.key;
        data->state = e.pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
        data->continue_reading = kq_tail != kq_head;
    } else {
        data->key = last_key;
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

/* ---- evdev (device) -------------------------------------------------- */
#define MAX_KBD 4
static int kbd_fd[MAX_KBD];
static int kbd_n;

static bool has_key(int fd, int key)
{
    unsigned long bits[KEY_MAX / (8 * sizeof(long)) + 1] = {0};
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof bits), bits) < 0) return false;
    return (bits[key / (8 * sizeof(long))] >> (key % (8 * sizeof(long)))) & 1;
}

static void evdev_open_all(void)
{
    DIR *d = opendir("/dev/input");
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) && kbd_n < MAX_KBD) {
        if (strncmp(de->d_name, "event", 5)) continue;
        char path[300];
        snprintf(path, sizeof path, "/dev/input/%s", de->d_name);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        if (has_key(fd, KEY_ENTER) && has_key(fd, KEY_A)) {
            char name[128] = "?";
            ioctl(fd, EVIOCGNAME(sizeof name), name);
            LV_LOG_USER("keyboard: %s (%s)", path, name);
            if (strstr(name, "tca8418")) g_m5_keys = true;
            kbd_fd[kbd_n++] = fd;
        } else {
            close(fd);
        }
    }
    closedir(d);
}

void platform_poll_input(void)
{
    longpress_check();   /* fire held gestures even if autorepeat is off */
    if (g_backend != BACKEND_DEVICE) return;
    struct input_event ev[32];
    for (int i = 0; i < kbd_n; i++) {
        ssize_t n;
        while ((n = read(kbd_fd[i], ev, sizeof ev)) > 0) {
            for (size_t j = 0; j < (size_t)n / sizeof ev[0]; j++)
                if (ev[j].type == EV_KEY) handle_key(ev[j].code, ev[j].value);
        }
    }
}

/* ---- SDL (PC preview) ------------------------------------------------ */
#if LV_USE_SDL
static int sdl_to_linux(SDL_Keycode k)
{
    if (k >= SDLK_a && k <= SDLK_z) {
        static const int az[] = {KEY_A,KEY_B,KEY_C,KEY_D,KEY_E,KEY_F,KEY_G,KEY_H,KEY_I,KEY_J,
            KEY_K,KEY_L,KEY_M,KEY_N,KEY_O,KEY_P,KEY_Q,KEY_R,KEY_S,KEY_T,KEY_U,KEY_V,KEY_W,KEY_X,KEY_Y,KEY_Z};
        return az[k - SDLK_a];
    }
    if (k >= SDLK_1 && k <= SDLK_9) return KEY_1 + (k - SDLK_1);
    switch (k) {
    case SDLK_0: return KEY_0;
    case SDLK_UP: return KEY_UP;       case SDLK_DOWN: return KEY_DOWN;
    case SDLK_LEFT: return KEY_LEFT;   case SDLK_RIGHT: return KEY_RIGHT;
    case SDLK_RETURN: return KEY_ENTER; case SDLK_SPACE: return KEY_SPACE;
    case SDLK_ESCAPE: return KEY_ESC;  case SDLK_BACKSPACE: return KEY_BACKSPACE;
    case SDLK_TAB: return KEY_TAB;
    case SDLK_SEMICOLON: return KEY_SEMICOLON; case SDLK_PERIOD: return KEY_DOT;
    case SDLK_COMMA: return KEY_COMMA; case SDLK_SLASH: return KEY_SLASH;
    case SDLK_LCTRL: return KEY_LEFTCTRL; case SDLK_RCTRL: return KEY_RIGHTCTRL;
    case SDLK_LALT: return KEY_LEFTALT;   case SDLK_RALT: return KEY_RIGHTALT;
    case SDLK_LSHIFT: return KEY_LEFTSHIFT; case SDLK_RSHIFT: return KEY_RIGHTSHIFT;
    case SDLK_LGUI: return KEY_FN;     /* Super key stands in for Fn */
    default: return 0;
    }
}

static int sdl_watch(void *ud, SDL_Event *e)
{
    (void)ud;
    if (e->type == SDL_KEYDOWN || e->type == SDL_KEYUP) {
        int code = sdl_to_linux(e->key.keysym.sym);
        if (code) handle_key(code, e->type == SDL_KEYUP ? 0 : (e->key.repeat ? 2 : 1));
    }
    return 0;
}
#endif

/* ---- init ------------------------------------------------------------ */
bool platform_init(backend_t backend, int zoom)
{
    g_backend = backend;
    if (backend == BACKEND_SDL) {
#if LV_USE_SDL
        g_disp = lv_sdl_window_create(PAGEROS_W, PAGEROS_H);
        if (!g_disp) return false;
        lv_sdl_window_set_zoom(g_disp, zoom > 0 ? zoom : 3);
        lv_sdl_window_set_title(g_disp, "PagerOS preview (320x170)");
        SDL_AddEventWatch(sdl_watch, NULL);
#else
        (void)zoom;
        LV_LOG_ERROR("this build has no SDL preview");
        return false;
#endif
    } else {
        lv_tick_set_cb(mono_ms);   /* the fbdev driver used to set this for us */
        /* DRM first: it skips the fbdev driver's 50 ms delay (see drm_disp.c). */
        if (!env_compat("FBDEV")) {
            g_disp = drm_disp_create("/dev/dri/cardputer-zero-internal");
            if (!g_disp) g_disp = drm_disp_create("/dev/dri/card1");
            if (!g_disp) {
                /* At boot M5's logo program (fb_load) still holds the LCD. Ask
                 * pageros-release-splash.path to stop it, and retry for 5 s. */
                const char *rt = getenv("XDG_RUNTIME_DIR");
                char flag[256];
                snprintf(flag, sizeof flag, "%s/pageros-want-display", rt && *rt ? rt : "/tmp");
                FILE *f = fopen(flag, "w");
                if (f) fclose(f);
                for (int i = 0; i < 25 && !g_disp; i++) {
                    usleep(200000);
                    g_disp = drm_disp_create("/dev/dri/cardputer-zero-internal");
                }
                remove(flag);
            }
            g_drm = g_disp != NULL;
        }
        if (!g_disp) {
            LV_LOG_USER("display: using /dev/fb0");
            g_disp = lv_linux_fbdev_create();
            if (!g_disp) return false;
            lv_linux_fbdev_set_file(g_disp, "/dev/fb0");
        }
        evdev_open_all();
        if (!kbd_n) LV_LOG_WARN("no keyboard found in /dev/input");
    }
    g_keypad = lv_indev_create();
    lv_indev_set_type(g_keypad, LV_INDEV_TYPE_KEYPAD);
    lv_indev_set_read_cb(g_keypad, keypad_read);
    g_last_input = lv_tick_get();
    return true;
}
