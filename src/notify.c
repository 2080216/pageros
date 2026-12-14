/* PagerOS notifications store. */
#define _GNU_SOURCE
#include "notify.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_NOTIF 32

static notif_t g_list[MAX_NOTIF];
static int g_n;
static char g_spool[256];

static void copy_trim(char *dst, size_t n, const char *src)
{
    if (!src) { dst[0] = 0; return; }
    snprintf(dst, n, "%s", src);
    dst[strcspn(dst, "\r\n")] = 0;
}

void notify_init(void)
{
    const char *x = getenv("XDG_RUNTIME_DIR");
    const char *h = getenv("HOME");
    if (x && *x) snprintf(g_spool, sizeof g_spool, "%s/pageros/notify", x);
    else snprintf(g_spool, sizeof g_spool, "%s/.local/share/pageros/notify", h ? h : "/tmp");

    /* Make the path, component by component. */
    char buf[256];
    snprintf(buf, sizeof buf, "%s", g_spool);
    for (char *p = buf + 1; *p; p++)
        if (*p == '/') { *p = 0; mkdir(buf, 0755); *p = '/'; }
    mkdir(buf, 0755);
}

const char *notify_spool_dir(void) { return g_spool; }

void notify_add(const char *title, const char *body, const char *app_id)
{
    /* Shift everything down one slot; the oldest falls off when full. */
    int keep = g_n < MAX_NOTIF ? g_n : MAX_NOTIF - 1;
    memmove(&g_list[1], &g_list[0], sizeof(notif_t) * keep);
    if (g_n < MAX_NOTIF) g_n++;
    notif_t *e = &g_list[0];
    memset(e, 0, sizeof *e);
    copy_trim(e->title, sizeof e->title, title && *title ? title : "Notification");
    copy_trim(e->body, sizeof e->body, body);
    copy_trim(e->app_id, sizeof e->app_id, app_id);
    e->t = time(NULL);
    e->unread = true;
}

int notify_count(void) { return g_n; }

int notify_unread(void)
{
    int u = 0;
    for (int i = 0; i < g_n; i++) if (g_list[i].unread) u++;
    return u;
}

const notif_t *notify_get(int i)
{
    if (i < 0 || i >= g_n) return NULL;
    return &g_list[i];
}

void notify_remove(int i)
{
    if (i < 0 || i >= g_n) return;
    memmove(&g_list[i], &g_list[i + 1], sizeof(notif_t) * (g_n - i - 1));
    g_n--;
}

void notify_clear(void) { g_n = 0; }

void notify_mark_all_read(void)
{
    for (int i = 0; i < g_n; i++) g_list[i].unread = false;
}

/* One spool file: line 1 title, line 2 app_id (may be blank), rest body. */
static void load_file(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return;
    char title[64] = "", app[96] = "", body[256] = "", line[256];
    if (fgets(title, sizeof title, f)) {
        if (fgets(app, sizeof app, f)) {
            size_t len = 0;
            while (fgets(line, sizeof line, f) && len < sizeof body - 1) {
                size_t l = strlen(line);
                if (len + l >= sizeof body) l = sizeof body - 1 - len;
                memcpy(body + len, line, l);
                len += l;
            }
            body[len] = 0;
        }
    }
    fclose(f);
    for (char *p = body + strlen(body); p > body && (p[-1] == '\n' || p[-1] == '\r'); ) *--p = 0;
    notify_add(title, body, app);
}

bool notify_poll(void)
{
    if (!g_spool[0]) return false;
    DIR *d = opendir(g_spool);
    if (!d) return false;
    bool any = false;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char path[400];
        snprintf(path, sizeof path, "%s/%s", g_spool, e->d_name);
        load_file(path);
        unlink(path);
        any = true;
    }
    closedir(d);
    return any;
}
