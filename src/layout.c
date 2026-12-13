#define _GNU_SOURCE
#include "layout.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "apps.h"

layout_t layout;

static void path(char *out, size_t n)
{
    const char *x = getenv("XDG_CONFIG_HOME"), *h = getenv("HOME");
    if (x && *x) snprintf(out, n, "%s/pageros/layout.conf", x);
    else snprintf(out, n, "%s/.config/pageros/layout.conf", h ? h : ".");
}

static bool app_installed(const char *id)
{
    for (int i = 0; i < apps_count(); i++) if (!strcmp(apps_get(i)->id, id)) return true;
    return false;
}

static bool app_placed(const char *id)
{
    for (int i = 0; i < layout.n; i++)
        if (layout.items[i].kind == ITEM_APP && !strcmp(layout.items[i].id, id)) return true;
    for (int f = 0; f < layout.nfolders; f++)
        for (int i = 0; i < layout.folders[f].n; i++)
            if (!strcmp(layout.folders[f].items[i].id, id)) return true;
    return false;
}

bool layout_is_hidden(const char *id)
{
    for (int i = 0; i < layout.nhidden; i++) if (!strcmp(layout.hidden[i], id)) return true;
    return false;
}

static void hide_add(const char *id)
{
    if (layout_is_hidden(id) || layout.nhidden >= LAYOUT_MAX_HIDDEN) return;
    snprintf(layout.hidden[layout.nhidden++], sizeof layout.hidden[0], "%s", id);
}

static void push(item_t *list, int *n, item_kind_t k, const char *id)
{
    if (*n >= LAYOUT_MAX_ITEMS) return;
    list[*n].kind = k;
    snprintf(list[*n].id, sizeof list[*n].id, "%s", id);
    (*n)++;
}

folder_t *layout_folder(const char *name)
{
    for (int i = 0; i < layout.nfolders; i++) if (!strcmp(layout.folders[i].name, name)) return &layout.folders[i];
    return NULL;
}

item_t *layout_items(folder_t *f, int **n_out)
{
    if (f) { *n_out = &f->n; return f->items; }
    *n_out = &layout.n;
    return layout.items;
}

void layout_load(void)
{
    memset(&layout, 0, sizeof layout);
    char p[512];
    path(p, sizeof p);
    FILE *fp = fopen(p, "r");
    bool have_settings = false, have_store = false, clean = false;
    if (fp) {
        char line[256];
        folder_t *cur = NULL;
        while (fgets(line, sizeof line, fp)) {
            line[strcspn(line, "\r\n")] = 0;
            bool inside = line[0] == ' ' || line[0] == '\t';
            char *s = line + strspn(line, " \t");
            if (!*s || *s == '#') continue;
            if (!strncmp(s, "folder ", 7)) {
                if (layout.nfolders >= LAYOUT_MAX_FOLDERS || layout_folder(s + 7)) { cur = NULL; continue; }
                cur = &layout.folders[layout.nfolders++];
                snprintf(cur->name, sizeof cur->name, "%s", s + 7);
                push(layout.items, &layout.n, ITEM_FOLDER, cur->name);
            } else if (!strncmp(s, "app ", 4)) {
                const char *id = s + 4;
                if (!app_installed(id) || app_placed(id)) continue;
                if (inside && cur) push(cur->items, &cur->n, ITEM_APP, id);
                else push(layout.items, &layout.n, ITEM_APP, id);
            } else if (!strncmp(s, "hide ", 5)) {
                hide_add(s + 5);
            } else if (!strcmp(s, "clean")) {
                clean = true;
            } else if (!strcmp(s, "store") && !have_store) {
                have_store = true;
                push(layout.items, &layout.n, ITEM_STORE, "store");
            } else if (!strcmp(s, "settings") && !have_settings) {
                have_settings = true;
                push(layout.items, &layout.n, ITEM_SETTINGS, "settings");
            }
        }
        fclose(fp);
    }
    if (!clean) {
        /* First PagerOS start: begin with a clean home screen. Everything
         * already installed is hidden (the Store page lists it) except the
         * built-in Terminal; folders from an older layout are dropped. */
        int n = layout.n;
        layout.n = 0;
        layout.nfolders = 0;
        (void)n;
        for (int i = 0; i < apps_count(); i++)
            if (strcmp(apps_get(i)->id, "pageros-terminal")) hide_add(apps_get(i)->id);
        push(layout.items, &layout.n, ITEM_APP, "pageros-terminal");
        push(layout.items, &layout.n, ITEM_STORE, "store");
        push(layout.items, &layout.n, ITEM_SETTINGS, "settings");
        have_store = have_settings = true;
    }
    /* Newly installed apps go on the main screen (before Store/Settings), unless hidden. */
    bool added = false;
    for (int i = 0; i < apps_count(); i++) {
        const char *id = apps_get(i)->id;
        if (app_placed(id) || layout_is_hidden(id) || layout.n >= LAYOUT_MAX_ITEMS) continue;
        int at = layout.n;
        while (at > 0 && (layout.items[at - 1].kind == ITEM_SETTINGS || layout.items[at - 1].kind == ITEM_STORE)) at--;
        memmove(&layout.items[at + 1], &layout.items[at], sizeof(item_t) * (size_t)(layout.n - at));
        layout.items[at].kind = ITEM_APP;
        snprintf(layout.items[at].id, sizeof layout.items[at].id, "%s", id);
        layout.n++;
        added = true;
    }
    if (!have_store) push(layout.items, &layout.n, ITEM_STORE, "store");
    if (!have_settings) push(layout.items, &layout.n, ITEM_SETTINGS, "settings");
    if (!clean || added) layout_save();   /* keep new apps where they landed */
}

static bool remove_from(item_t *list, int *n, const char *id)
{
    for (int i = 0; i < *n; i++)
        if (list[i].kind == ITEM_APP && !strcmp(list[i].id, id)) {
            memmove(&list[i], &list[i + 1], sizeof(item_t) * (size_t)(*n - i - 1));
            (*n)--;
            return true;
        }
    return false;
}

void layout_set_hidden(const char *id, bool hidden)
{
    if (hidden) {
        if (!remove_from(layout.items, &layout.n, id))
            for (int f = 0; f < layout.nfolders; f++)
                if (remove_from(layout.folders[f].items, &layout.folders[f].n, id)) break;
        hide_add(id);
    } else {
        for (int i = 0; i < layout.nhidden; i++)
            if (!strcmp(layout.hidden[i], id)) {
                memmove(layout.hidden[i], layout.hidden[i + 1], sizeof layout.hidden[0] * (size_t)(layout.nhidden - i - 1));
                layout.nhidden--;
                break;
            }
        if (!app_placed(id) && app_installed(id)) {
            /* new tiles go before the Store/Settings tiles at the end */
            int at = layout.n;
            while (at > 0 && (layout.items[at - 1].kind == ITEM_SETTINGS || layout.items[at - 1].kind == ITEM_STORE)) at--;
            if (layout.n < LAYOUT_MAX_ITEMS) {
                memmove(&layout.items[at + 1], &layout.items[at], sizeof(item_t) * (size_t)(layout.n - at));
                layout.items[at].kind = ITEM_APP;
                snprintf(layout.items[at].id, sizeof layout.items[at].id, "%s", id);
                layout.n++;
            }
        }
    }
    layout_save();
}

void layout_save(void)
{
    char p[512], tmp[540];
    path(p, sizeof p);
    char dir[512];
    snprintf(dir, sizeof dir, "%s", p);
    *strrchr(dir, '/') = 0;
    char parent[512];
    snprintf(parent, sizeof parent, "%s", dir);
    char *sl = strrchr(parent, '/');
    if (sl) { *sl = 0; mkdir(parent, 0755); }
    mkdir(dir, 0755);
    snprintf(tmp, sizeof tmp, "%s.tmp", p);
    FILE *fp = fopen(tmp, "w");
    if (!fp) return;
    fprintf(fp, "# PagerOS home layout (order of icons; indented lines are inside the folder above)\n");
    for (int i = 0; i < layout.n; i++) {
        const item_t *it = &layout.items[i];
        if (it->kind == ITEM_APP) fprintf(fp, "app %s\n", it->id);
        else if (it->kind == ITEM_SETTINGS) fprintf(fp, "settings\n");
        else if (it->kind == ITEM_STORE) fprintf(fp, "store\n");
        else {
            folder_t *f = layout_folder(it->id);
            fprintf(fp, "folder %s\n", it->id);
            if (f) for (int j = 0; j < f->n; j++) fprintf(fp, " app %s\n", f->items[j].id);
        }
    }
    for (int i = 0; i < layout.nhidden; i++)
        if (app_installed(layout.hidden[i])) fprintf(fp, "hide %s\n", layout.hidden[i]);
    fprintf(fp, "clean\n");
    if (fclose(fp) == 0) rename(tmp, p);
}

void layout_swap(folder_t *f, int a, int b)
{
    int *n;
    item_t *it = layout_items(f, &n);
    if (a < 0 || b < 0 || a >= *n || b >= *n) return;
    item_t t = it[a]; it[a] = it[b]; it[b] = t;
}

bool layout_move_to(folder_t *from, int idx, folder_t *to)
{
    int *nf, *nt;
    item_t *src = layout_items(from, &nf), *dst = layout_items(to, &nt);
    if (idx < 0 || idx >= *nf || *nt >= LAYOUT_MAX_ITEMS || src == dst) return false;
    if (to && src[idx].kind != ITEM_APP) return false;   /* only apps go in folders */
    dst[(*nt)++] = src[idx];
    memmove(&src[idx], &src[idx + 1], (size_t)(*nf - idx - 1) * sizeof *src);
    (*nf)--;
    return true;
}

static void unique_name(const char *want, char *out, size_t n)
{
    snprintf(out, n, "%s", want[0] ? want : "Folder");
    for (int k = 2; layout_folder(out); k++) snprintf(out, n, "%.24s %d", want[0] ? want : "Folder", k);
}

folder_t *layout_new_folder(const char *name, int after)
{
    if (layout.nfolders >= LAYOUT_MAX_FOLDERS || layout.n >= LAYOUT_MAX_ITEMS) return NULL;
    char nn[32];
    unique_name(name, nn, sizeof nn);   /* before the new folder exists, or it matches itself */
    folder_t *f = &layout.folders[layout.nfolders++];
    memset(f, 0, sizeof *f);
    snprintf(f->name, sizeof f->name, "%s", nn);
    int at = (after < 0 || after >= layout.n) ? layout.n : after + 1;
    memmove(&layout.items[at + 1], &layout.items[at], (size_t)(layout.n - at) * sizeof layout.items[0]);
    layout.items[at].kind = ITEM_FOLDER;
    snprintf(layout.items[at].id, sizeof layout.items[at].id, "%s", f->name);
    layout.n++;
    return f;
}

bool layout_rename_folder(folder_t *f, const char *name)
{
    if (!name[0] || !strcmp(f->name, name)) return false;
    char nn[32];
    unique_name(name, nn, sizeof nn);
    for (int i = 0; i < layout.n; i++)
        if (layout.items[i].kind == ITEM_FOLDER && !strcmp(layout.items[i].id, f->name))
            snprintf(layout.items[i].id, sizeof layout.items[i].id, "%s", nn);
    snprintf(f->name, sizeof f->name, "%s", nn);
    return true;
}

void layout_remove_folder(folder_t *f)
{
    int at = -1;
    for (int i = 0; i < layout.n; i++)
        if (layout.items[i].kind == ITEM_FOLDER && !strcmp(layout.items[i].id, f->name)) { at = i; break; }
    if (at < 0) return;
    /* Replace the folder icon with its apps, in order. */
    int k = f->n;
    if (layout.n - 1 + k > LAYOUT_MAX_ITEMS) k = LAYOUT_MAX_ITEMS - layout.n + 1;
    memmove(&layout.items[at + k], &layout.items[at + 1], (size_t)(layout.n - at - 1) * sizeof layout.items[0]);
    for (int j = 0; j < k; j++) layout.items[at + j] = f->items[j];
    layout.n += k - 1;
    int fi = (int)(f - layout.folders);
    memmove(&layout.folders[fi], &layout.folders[fi + 1], (size_t)(layout.nfolders - fi - 1) * sizeof *f);
    layout.nfolders--;
}
