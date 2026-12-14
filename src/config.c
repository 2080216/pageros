#define _GNU_SOURCE
#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

pageros_config_t cfg = {
    .wallpaper = "builtin:aurora",
    .bar_autohide = 4,
    .accent = 0x2EE6C5,
    .term_large = 1,
};

static void conf_path(char *out, size_t n, int dir_only)
{
    const char *x = getenv("XDG_CONFIG_HOME");
    const char *h = getenv("HOME");
    if (x && *x) snprintf(out, n, "%s/pageros%s", x, dir_only ? "" : "/pageros.conf");
    else snprintf(out, n, "%s/.config/pageros%s", h ? h : ".", dir_only ? "" : "/pageros.conf");
}

/* Before the rename the shell was called Lumen: move ~/.config/lumen (its
 * settings and home layout) to ~/.config/pageros the first time. */
static void migrate_old_config(void)
{
    char newdir[512], olddir[512];
    conf_path(newdir, sizeof newdir, 1);
    snprintf(olddir, sizeof olddir, "%s", newdir);
    char *base = strrchr(olddir, '/');
    if (!base) return;
    snprintf(base, sizeof olddir - (size_t)(base - olddir), "/lumen");
    struct stat st;
    if (stat(newdir, &st) == 0 || stat(olddir, &st) != 0) return;
    if (rename(olddir, newdir) != 0) return;
    char a[600], b[600];
    snprintf(a, sizeof a, "%s/lumen.conf", newdir);
    snprintf(b, sizeof b, "%s/pageros.conf", newdir);
    rename(a, b);
}

void config_load(void)
{
    char p[512];
    migrate_old_config();
    conf_path(p, sizeof p, 0);
    FILE *f = fopen(p, "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] == '#' || !strchr(line, '=')) continue;
        char *v = strchr(line, '=');
        *v++ = 0;
        if (!strcmp(line, "wallpaper")) snprintf(cfg.wallpaper, sizeof cfg.wallpaper, "%s", v);
        else if (!strcmp(line, "bar_autohide")) cfg.bar_autohide = atoi(v);
        else if (!strcmp(line, "view")) cfg.list_view = !strcmp(v, "list");
        else if (!strcmp(line, "term_text")) cfg.term_large = strcmp(v, "small") != 0;
        else if (!strcmp(line, "accent")) cfg.accent = (unsigned)strtoul(v[0] == '#' ? v + 1 : v, NULL, 16);
        else if (!strcmp(line, "sleep_secs")) cfg.sleep_secs = atoi(v);
    }
    fclose(f);
}

void config_save(void)
{
    char d[512], p[512], tmp[540];
    conf_path(d, sizeof d, 1);
    conf_path(p, sizeof p, 0);
    char parent[512];
    snprintf(parent, sizeof parent, "%s", d);
    char *s = strrchr(parent, '/');
    if (s) { *s = 0; mkdir(parent, 0755); }
    mkdir(d, 0755);
    snprintf(tmp, sizeof tmp, "%s.tmp", p);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "# PagerOS settings\nwallpaper=%s\nbar_autohide=%d\naccent=#%06X\nview=%s\nterm_text=%s\nsleep_secs=%d\n",
            cfg.wallpaper, cfg.bar_autohide, cfg.accent & 0xFFFFFF, cfg.list_view ? "list" : "grid",
            cfg.term_large ? "large" : "small", cfg.sleep_secs);
    if (fclose(f) == 0) rename(tmp, p);
}
