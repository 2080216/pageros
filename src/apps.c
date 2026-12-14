/* PagerOS app tiles. Reads .desktop entries (the same ones APPLaunch and Gh0st
 * use), resolves icons, and runs apps: GUI apps directly, Terminal=true apps
 * on a pty that PagerOS feeds keystrokes into. */
#define _GNU_SOURCE
#include "apps.h"
#include "term.h"
#include <signal.h>
#include "platform.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <pty.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "lvgl.h"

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

#define MAX_APPS 96
static app_t g_apps[MAX_APPS];
static int g_n;

static const char *DEFAULT_DIRS =
    "/usr/share/APPLaunch/applications:/usr/share/pageros/applications:~/.local/share/pageros/applications"
    ":/usr/share/lumen/applications:~/.local/share/lumen/applications";

int apps_count(void) { return g_n; }
const app_t *apps_get(int i) { return (i >= 0 && i < g_n) ? &g_apps[i] : NULL; }

const app_t *apps_find(const char *id)
{
    for (int i = 0; i < g_n; i++) if (!strcmp(g_apps[i].id, id)) return &g_apps[i];
    return NULL;
}

static void expand_home(const char *in, char *out, size_t n)
{
    if (in[0] == '~') {
        const char *h = getenv("HOME");
        snprintf(out, n, "%s%s", h ? h : "", in + 1);
    } else {
        snprintf(out, n, "%s", in);
    }
}

static bool file_exists(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

/* Remove desktop-entry field codes (%f %U ...) from Exec. */
static void strip_field_codes(char *s)
{
    char *w = s;
    for (char *r = s; *r; r++) {
        if (r[0] == '%' && r[1]) {
            if (r[1] == '%') { *w++ = '%'; r++; }
            else r++;
            continue;
        }
        *w++ = *r;
    }
    *w = 0;
    /* trim trailing spaces */
    while (w > s && (w[-1] == ' ' || w[-1] == '\t')) *--w = 0;
}

static bool parse_desktop(const char *path, const char *appdir, app_t *a)
{
    FILE *f = fopen(path, "r");
    if (!f) return false;
    memset(a, 0, sizeof *a);
    char line[1024], icon[300] = "";
    bool in_entry = false, hidden = false, is_app = true;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] == '[') { in_entry = !strcmp(line, "[Desktop Entry]"); continue; }
        if (!in_entry) continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        const char *k = line, *v = eq + 1;
        if (!strcmp(k, "Name")) snprintf(a->name, sizeof a->name, "%s", v);
        else if (!strcmp(k, "Exec")) snprintf(a->exec, sizeof a->exec, "%s", v);
        else if (!strcmp(k, "Icon")) snprintf(icon, sizeof icon, "%s", v);
        else if (!strcmp(k, "Terminal")) a->terminal = !strcasecmp(v, "true");
        else if (!strcmp(k, "NoDisplay") || !strcmp(k, "Hidden")) hidden |= !strcasecmp(v, "true");
        else if (!strcmp(k, "Type")) is_app = !strcmp(v, "Application");
    }
    fclose(f);
    if (hidden || !is_app || !a->name[0] || !a->exec[0]) return false;
    strip_field_codes(a->exec);

    /* APPLaunch allows a relative Exec (e.g. "bin/run-zerosdr"), resolved against
     * the folder above applications/. PagerOS runs apps from $HOME, so make such
     * a command absolute. Only touch the command word, and only if it has a path
     * (a bare name like "kismet-kt" stays on PATH). */
    if (a->exec[0] != '/') {
        size_t tl = strcspn(a->exec, " \t");
        if (memchr(a->exec, '/', tl)) {
            char base[300];
            snprintf(base, sizeof base, "%s", appdir);
            char *slash = strrchr(base, '/');
            if (slash) *slash = 0;                 /* .../applications -> ... */
            char full[800];
            snprintf(full, sizeof full, "%s/%s", base, a->exec);
            snprintf(a->exec, sizeof a->exec, "%s", full);
        }
    }

    /* Icon: absolute path, or relative to the folder above applications/
     * (APPLaunch style: Icon=share/images/x.png). Named theme icons such as
     * "gh0st:terminal" have no file, so the tile draws a letter instead. */
    if (strchr(icon, ':') && icon[0] != '/')
        snprintf(a->icon_name, sizeof a->icon_name, "%s", strchr(icon, ':') + 1);
    if (icon[0] == '/') {
        if (file_exists(icon)) snprintf(a->icon, sizeof a->icon, "%s", icon);
    } else if (icon[0] && !strchr(icon, ':')) {
        char base[300], cand[700];
        snprintf(base, sizeof base, "%s", appdir);
        char *slash = strrchr(base, '/');
        if (slash) *slash = 0;
        snprintf(cand, sizeof cand, "%s/%s", base, icon);
        if (file_exists(cand)) snprintf(a->icon, sizeof a->icon, "%s", cand);
    }

    const char *fn = strrchr(path, '/');
    fn = fn ? fn + 1 : path;
    snprintf(a->id, sizeof a->id, "%.*s", (int)(strlen(fn) - strlen(".desktop")), fn);
    return true;
}

static int cmp_app(const void *x, const void *y)
{
    return strcasecmp(((const app_t *)x)->name, ((const app_t *)y)->name);
}

int apps_scan(void)
{
    g_n = 0;
    const char *env = env_compat("APP_DIRS");
    char dirs[2048];
    snprintf(dirs, sizeof dirs, "%s", env && *env ? env : DEFAULT_DIRS);
    char *save = NULL;
    for (char *d = strtok_r(dirs, ":", &save); d; d = strtok_r(NULL, ":", &save)) {
        char dir[512];
        expand_home(d, dir, sizeof dir);
        DIR *dp = opendir(dir);
        if (!dp) continue;
        struct dirent *de;
        while ((de = readdir(dp)) && g_n < MAX_APPS) {
            size_t L = strlen(de->d_name);
            if (L < 9 || strcmp(de->d_name + L - 8, ".desktop")) continue;
            char path[800];
            snprintf(path, sizeof path, "%s/%s", dir, de->d_name);
            app_t a;
            if (!parse_desktop(path, dir, &a)) continue;
            /* A later folder overrides an earlier entry with the same id. */
            int j;
            for (j = 0; j < g_n; j++) if (!strcmp(g_apps[j].id, a.id)) break;
            g_apps[j] = a;
            if (j == g_n) g_n++;
        }
        closedir(dp);
    }
    /* Built-in Terminal tile (unless a .desktop file with the same id overrides it). */
    if (!apps_find("pageros-terminal") && g_n < MAX_APPS) {
        app_t t = {0};
        snprintf(t.id, sizeof t.id, "pageros-terminal");
        snprintf(t.name, sizeof t.name, "Terminal");
        snprintf(t.exec, sizeof t.exec, "cd && exec \"${SHELL:-/bin/bash}\" -l");
        snprintf(t.icon_name, sizeof t.icon_name, "pageros:terminal");
        t.terminal = true;
        g_apps[g_n++] = t;
    }
    qsort(g_apps, g_n, sizeof g_apps[0], cmp_app);
    return g_n;
}

/* ---- running an app --------------------------------------------------- */
static pid_t g_pid;
static bool g_paused;
static int g_pty = -1;
static app_t g_cur;
static app_exit_cb_t g_on_exit;
static lv_timer_t *g_watch;

bool apps_running(void) { return g_pid > 0; }

/* Environment for launched apps. PagerOS hides its status bar while an app
 * runs, so apps that leave room for a launcher bar (KWDriving: KV_TOP) can
 * use the whole screen. */
static void child_env(void)
{
    setenv("KV_TOP", "0", 1);
    setenv("PAGEROS", "1", 1);
}

static uint32_t g_kill_at;
static uint32_t g_accent = 0x2EE6C5;
void apps_set_accent(uint32_t rgb) { g_accent = rgb; }   /* tick when to SIGKILL after a stop request, 0 = none */

static void pty_reply(const char *buf, size_t n)
{
    if (g_pty >= 0) { ssize_t w = write(g_pty, buf, n); (void)w; }
}

/* Does any process in the app's session (forkpty makes it a session leader)
 * have the screen open directly? Apps like KWDriving's kismet-view draw on
 * /dev/fb0 while running in a terminal: then PagerOS must hand the panel over. */
static bool session_uses_screen(pid_t sid)
{
    DIR *pd = opendir("/proc");
    if (!pd) return false;
    bool found = false;
    struct dirent *e;
    while (!found && (e = readdir(pd))) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
        char path[300], buf[512];
        snprintf(path, sizeof path, "/proc/%s/stat", e->d_name);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        size_t n = fread(buf, 1, sizeof buf - 1, f);
        fclose(f);
        buf[n] = 0;
        char *rp = strrchr(buf, ')');   /* comm may contain spaces */
        int ppid, pgrp, session;
        char st;
        if (!rp || sscanf(rp + 2, "%c %d %d %d", &st, &ppid, &pgrp, &session) != 4 || session != sid) continue;
        snprintf(path, sizeof path, "/proc/%s/fd", e->d_name);
        DIR *fd = opendir(path);
        if (!fd) continue;
        struct dirent *fe;
        while ((fe = readdir(fd))) {
            char lp[600], tgt[64];
            snprintf(lp, sizeof lp, "%s/%s", path, fe->d_name);
            ssize_t l = readlink(lp, tgt, sizeof tgt - 1);
            if (l <= 0) continue;
            tgt[l] = 0;
            if (!strcmp(tgt, "/dev/fb0") || !strncmp(tgt, "/dev/dri/card", 13)) { found = true; break; }
        }
        closedir(fd);
    }
    closedir(pd);
    return found;
}

static bool g_handed_over;   /* terminal app took the screen itself */
static uint32_t g_scan_tick;

static void watch_cb(lv_timer_t *t)
{
    if (g_pty >= 0) { /* show the app's output (and never let it block on a full pty) */
        char buf[4096];
        ssize_t n;
        while ((n = read(g_pty, buf, sizeof buf)) > 0) term_feed(buf, (size_t)n);
    }
    /* The app draws on the panel itself: it says so (OSC 7700;screen), or we
     * see it holding /dev/fb0 or a DRM card. The /proc check can't see
     * processes with file capabilities (non-dumpable), hence the escape. */
    bool asked = term_is_open() && term_take_screen_request();
    if (term_is_open() && !g_handed_over && platform_backend() != BACKEND_SDL
        && (asked || lv_tick_elaps(g_scan_tick) >= 250)) {
        g_scan_tick = lv_tick_get();
        if (asked || session_uses_screen(g_pid)) {
            LV_LOG_USER("terminal app %d draws on the screen: handing it over", (int)g_pid);
            g_handed_over = true;
            platform_set_suspended(true);   /* release DRM; keys still go to the app */
        }
    }
    int status;
    pid_t r = waitpid(g_pid, &status, WNOHANG);
    if (r == 0) {
        if (g_kill_at && (int32_t)(lv_tick_get() - g_kill_at) >= 0) { kill(-g_pid, SIGKILL); g_kill_at = 0; }
        return;
    }
    if (g_pty >= 0) { close(g_pty); g_pty = -1; }
    g_pid = 0;
    g_paused = false;
    g_kill_at = 0;
    lv_timer_delete(t);
    g_watch = NULL;
    if (term_is_open()) {
        term_close();
        platform_set_key_capture(false);
        if (g_handed_over) { g_handed_over = false; platform_set_suspended(false); }
    } else platform_set_suspended(false);
    if (g_on_exit) g_on_exit(&g_cur, r < 0 ? -1 : status);
}

/* Ask the running app to quit (Fn+Esc): SIGTERM to its process group, SIGKILL 3 s later. */
void apps_stop(void)
{
    if (g_pid <= 0) return;
    if (g_paused) { kill(-g_pid, SIGCONT); g_paused = false; }  /* can't die while stopped */
    kill(-g_pid, SIGTERM);
    kill(-g_pid, SIGHUP);
    g_kill_at = lv_tick_get() + 3000;
}

/* Freeze / resume the running app (long-press S). Returns true if now paused. */
bool apps_pause_toggle(void)
{
    if (g_pid <= 0) return false;
    g_paused = !g_paused;
    kill(-g_pid, g_paused ? SIGSTOP : SIGCONT);
    return g_paused;
}

bool apps_paused(void) { return g_paused; }

bool apps_launch(const app_t *app, app_exit_cb_t on_exit)
{
    if (g_pid > 0) return false;
    g_cur = *app;
    g_on_exit = on_exit;

    bool use_term = app->terminal && (platform_backend() != BACKEND_SDL || env_compat("PREVIEW_TERM"));
    if (use_term) {
        /* Terminal app: PagerOS keeps the screen and shows the app in its terminal view. */
        int cols, rows;
        term_grid_size(&cols, &rows);
        struct winsize ws = { .ws_row = (unsigned short)rows, .ws_col = (unsigned short)cols };
        g_pid = forkpty(&g_pty, NULL, NULL, &ws);
        if (g_pid == 0) {
            setenv("TERM", "xterm-256color", 1);
            setenv("COLORTERM", "256color", 1);
            const char *lang = getenv("LANG");
            if (!lang || !strstr(lang, "UTF-8")) setenv("LANG", "C.UTF-8", 1);
            child_env();
            execl("/bin/sh", "sh", "-c", g_cur.exec, (char *)NULL);
            _exit(127);
        }
        if (g_pid > 0) {
            fcntl(g_pty, F_SETFL, fcntl(g_pty, F_GETFL) | O_NONBLOCK);
            term_open(g_cur.name, g_accent, pty_reply);
            g_handed_over = false;
            g_scan_tick = lv_tick_get();
            platform_set_key_capture(true);
            g_watch = lv_timer_create(watch_cb, 20, NULL);
            return true;
        }
        g_pid = 0;
        if (g_pty >= 0) { close(g_pty); g_pty = -1; }
        return false;
    }

    platform_set_suspended(true);   /* release the display before the app opens it */
    if (platform_backend() == BACKEND_SDL) {
        /* Preview: don't run device apps on the PC. Pretend it ran for 1.5 s. */
        LV_LOG_USER("preview: would run '%s'%s", app->exec, app->terminal ? " (terminal)" : "");
        g_pid = fork();
        if (g_pid == 0) { usleep(1500000); _exit(0); }
    } else {
        g_pid = fork();
        if (g_pid == 0) {
            setsid();
            int nul = open("/dev/null", O_RDWR);
            if (nul >= 0) { dup2(nul, 0); if (nul > 2) close(nul); }
            child_env();
            execl("/bin/sh", "sh", "-c", g_cur.exec, (char *)NULL);
            _exit(127);
        }
    }
    if (g_pid < 0) {
        g_pid = 0;
        if (g_pty >= 0) { close(g_pty); g_pty = -1; }
        platform_set_suspended(false);
        return false;
    }
    g_watch = lv_timer_create(watch_cb, 50, NULL);
    return true;
}

/* Keystrokes for a terminal app: Linux key code -> bytes on the pty.
 *
 * The CardputerZero has no arrow, F or Delete keys, so in a terminal:
 *   Fn+F / Fn+X / Fn+Z / Fn+C   arrows up / down / left / right
 *   Fn+Shift+Z / Fn+Shift+C     Home / End
 *   Fn+Shift+F / Fn+Shift+X     scroll back / forward through history
 *   Fn+1 .. Fn+0                F1 .. F10
 *   Fn+Backspace                Delete
 * Its symbol keys send their own key codes (M5's keymap), handled below. */
static const struct { int code; char ch; } M5_SYMS[] = {
    {26,'!'},{27,'@'},{39,'#'},{40,'$'},{41,'%'},{43,'^'},{51,'&'},{52,'*'},{53,'('},{94,')'},
    {55,'~'},{69,'`'},{70,'_'},{71,'-'},{72,'+'},{73,'='},{74,'['},{75,']'},{76,'{'},{77,'}'},
    {79,';'},{80,':'},{81,'\''},{82,'"'},{83,'<'},{85,'>'},{86,'\\'},{89,'|'},
    {90,','},{91,'.'},{92,'/'},{93,'?'},
};

char apps_m5_symbol(int code)
{
    for (size_t i = 0; i < sizeof M5_SYMS / sizeof M5_SYMS[0]; i++)
        if (M5_SYMS[i].code == code) return M5_SYMS[i].ch;
    return 0;
}

static void pty_put(const char *s) { if (g_pty >= 0) { ssize_t w = write(g_pty, s, strlen(s)); (void)w; } }

void apps_forward_key(int code, int value, int mods)
{
    if (g_pty < 0 || value == 0) return;
    bool fn = mods & MOD_FN, shift = mods & MOD_SHIFT, ctrl = mods & MOD_CTRL, alt = mods & MOD_ALT;

    if (fn && shift && (code == KEY_F || code == KEY_UP)) { term_scroll(term_page()); return; }
    if (fn && shift && (code == KEY_X || code == KEY_DOWN)) { term_scroll(-term_page()); return; }
    if (code == KEY_PAGEUP && shift) { term_scroll(term_page()); return; }
    if (code == KEY_PAGEDOWN && shift) { term_scroll(-term_page()); return; }
    term_scroll_reset();
    term_key_activity();

    char buf[16] = {0};
    const char *seq = NULL;
    char ss3 = term_app_cursor() ? 'O' : '[';

    int arrow = 0;
    if (fn && shift && code == KEY_Z) seq = "\x1b[H";
    else if (fn && shift && code == KEY_C) seq = "\x1b[F";
    else if (code == KEY_UP || (fn && code == KEY_F)) arrow = 'A';
    else if (code == KEY_DOWN || (fn && code == KEY_X)) arrow = 'B';
    else if (code == KEY_RIGHT || (fn && code == KEY_C)) arrow = 'C';
    else if (code == KEY_LEFT || (fn && code == KEY_Z)) arrow = 'D';
    if (arrow) {
        if (ctrl) snprintf(buf, sizeof buf, "\x1b[1;5%c", arrow);   /* word jump */
        else snprintf(buf, sizeof buf, "\x1b%c%c", ss3, arrow);
        seq = buf;
    }

    static const int fkeys[10] = {KEY_1,KEY_2,KEY_3,KEY_4,KEY_5,KEY_6,KEY_7,KEY_8,KEY_9,KEY_0};
    static const char *fseq[10] = {"\x1bOP","\x1bOQ","\x1bOR","\x1bOS","\x1b[15~","\x1b[17~",
                                   "\x1b[18~","\x1b[19~","\x1b[20~","\x1b[21~"};
    if (!seq && fn) for (int i = 0; i < 10; i++) if (code == fkeys[i]) seq = fseq[i];
    if (!seq && code >= KEY_F1 && code <= KEY_F10) seq = fseq[code - KEY_F1];

    if (!seq) switch (code) {
    case KEY_ENTER: case KEY_KPENTER: seq = "\r"; break;
    case KEY_ESC: seq = "\x1b"; break;
    case KEY_BACKSPACE: seq = fn ? "\x1b[3~" : "\x7f"; break;
    case KEY_DELETE: seq = "\x1b[3~"; break;
    case KEY_HOME: seq = "\x1b[H"; break;
    case KEY_END: seq = "\x1b[F"; break;
    case KEY_PAGEUP: seq = "\x1b[5~"; break;
    case KEY_PAGEDOWN: seq = "\x1b[6~"; break;
    case KEY_INSERT: seq = "\x1b[2~"; break;
    case KEY_TAB: seq = shift ? "\x1b[Z" : "\t"; break;
    case KEY_SPACE: seq = " "; break;
    default: break;
    }

    if (!seq) {
        char ch = 0;
        static const int az[] = {KEY_A,KEY_B,KEY_C,KEY_D,KEY_E,KEY_F,KEY_G,KEY_H,KEY_I,KEY_J,
            KEY_K,KEY_L,KEY_M,KEY_N,KEY_O,KEY_P,KEY_Q,KEY_R,KEY_S,KEY_T,KEY_U,KEY_V,KEY_W,KEY_X,KEY_Y,KEY_Z};
        for (int i = 0; i < 26; i++) if (az[i] == code)
            ch = ctrl ? (char)(i + 1) : shift ? (char)('A' + i) : (char)('a' + i);
        if (!ch && platform_m5_keys()) ch = apps_m5_symbol(code);
        if (!ch) {
            static const struct { int c; char n, s; } sym[] = {
                {KEY_1,'1','!'},{KEY_2,'2','@'},{KEY_3,'3','#'},{KEY_4,'4','$'},{KEY_5,'5','%'},
                {KEY_6,'6','^'},{KEY_7,'7','&'},{KEY_8,'8','*'},{KEY_9,'9','('},{KEY_0,'0',')'},
                {KEY_MINUS,'-','_'},{KEY_EQUAL,'=','+'},{KEY_SEMICOLON,';',':'},{KEY_APOSTROPHE,'\'','"'},
                {KEY_COMMA,',','<'},{KEY_DOT,'.','>'},{KEY_SLASH,'/','?'},{KEY_LEFTBRACE,'[','{'},
                {KEY_RIGHTBRACE,']','}'},{KEY_BACKSLASH,'\\','|'},{KEY_GRAVE,'`','~'},
            };
            for (size_t i = 0; i < sizeof sym / sizeof sym[0]; i++)
                if (sym[i].c == code) ch = shift ? sym[i].s : sym[i].n;
        }
        if (ctrl && ch == '\\') ch = 0x1c;
        if (ch) { buf[0] = ch; buf[1] = 0; seq = buf; }
    }
    if (!seq) return;
    if (alt && seq[0] != 0x1b) pty_put("\x1b");   /* Alt+key = Meta */
    pty_put(seq);
}
