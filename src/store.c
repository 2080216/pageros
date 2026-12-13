/* PagerOS Store page: browse the CardputerZero app catalogue, install and
 * uninstall apps, and choose which installed apps are on the home screen.
 *
 * The catalogue work is done by the pageros-store helper (tools/), which keeps
 * ~/.cache/pageros/store/{index.tsv,owners.tsv,desc/}. Installs run in the
 * terminal view so apt's progress and sudo's password prompt are visible.
 *
 * Tabs (Left/Right): Installed, All, then each category. The list is a fixed
 * set of row objects refilled as the selection moves, so 364 apps scroll
 * smoothly on the Pi Zero. */
#define _GNU_SOURCE
#include "store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "apps.h"
#include "layout.h"
#include "platform.h"
#include "ui.h"

#define ROWS 5
#define ROW_H 28
#define TOP 18          /* below the status bar */
#define TABS_H 18

typedef struct {
    char uuid[40], pkg[64], title[64], cat[24], version[32], summary[160];
    char app_id[96];    /* launcher id when installed and known, else "" */
    unsigned size;
    bool installed;
} entry_t;

static entry_t *cat_entries;   /* the catalogue */
static int n_cat;
static entry_t *inst_entries;  /* installed launcher apps */
static int n_inst;

static char tabs[24][24];
static int n_tabs, tab;
static int *shown, n_shown, sel, first;

static lv_obj_t *root, *tab_lbl, *count_lbl, *empty_lbl, *focus_obj;
static lv_obj_t *row_obj[ROWS], *row_icon[ROWS], *row_letter[ROWS], *row_img[ROWS];
static lv_obj_t *row_title[ROWS], *row_sum[ROWS], *row_badge[ROWS];
static lv_obj_t *details, *det_text;
static lv_group_t *group;
static lv_timer_t *sync_timer;
static pid_t sync_pid;
static bool sync_quiet;   /* "index" runs: no ticker message */

/* ---- files ----------------------------------------------------------------- */
static void cache_path(char *out, size_t n, const char *name)
{
    const char *h = getenv("HOME");
    snprintf(out, n, "%s/.cache/pageros/store/%s", h ? h : ".", name);
}

/* The helper lives next to the PagerOS binary, else on PATH. */
static void helper_path(char *out, size_t n)
{
    char exe[512];
    ssize_t l = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (l > 0) {
        exe[l] = 0;
        char *sl = strrchr(exe, '/');
        if (sl) {
            *sl = 0;
            snprintf(out, n, "%s/pageros-store", exe);
            if (access(out, X_OK) == 0) return;
            snprintf(out, n, "%s/../share/pageros/pageros-store", exe);
            if (access(out, X_OK) == 0) return;
        }
    }
    snprintf(out, n, "pageros-store");
}

static void copy_field(char *dst, size_t n, const char *src) { snprintf(dst, n, "%s", src ? src : ""); }

static const char *owner_of(const char *app_id, char owners[][2][96], int n_owners)
{
    for (int i = 0; i < n_owners; i++) if (!strcmp(owners[i][0], app_id)) return owners[i][1];
    return NULL;
}

static void load_data(void)
{
    free(cat_entries); cat_entries = NULL; n_cat = 0;
    free(inst_entries); inst_entries = NULL; n_inst = 0;

    char p[512], line[1024];
    cache_path(p, sizeof p, "index.tsv");
    FILE *f = fopen(p, "r");
    int cap = 0;
    if (f) {
        while (fgets(line, sizeof line, f)) {
            line[strcspn(line, "\n")] = 0;
            char *fld[8] = {0};
            int k = 0;
            for (char *s = line; s && k < 8; k++) { fld[k] = s; s = strchr(s, '\t'); if (s) *s++ = 0; }
            if (k < 8) continue;
            if (n_cat == cap) { cap = cap ? cap * 2 : 256; cat_entries = realloc(cat_entries, sizeof(entry_t) * (size_t)cap); }
            entry_t *e = &cat_entries[n_cat++];
            memset(e, 0, sizeof *e);
            copy_field(e->uuid, sizeof e->uuid, fld[0]);
            copy_field(e->pkg, sizeof e->pkg, fld[1]);
            copy_field(e->title, sizeof e->title, fld[2]);
            copy_field(e->cat, sizeof e->cat, fld[3]);
            copy_field(e->version, sizeof e->version, fld[4]);
            e->size = (unsigned)strtoul(fld[5], NULL, 10);
            e->installed = fld[6][0] == '1';
            copy_field(e->summary, sizeof e->summary, fld[7]);
        }
        fclose(f);
    }

    /* launcher id -> package */
    static char owners[1024][2][96];
    int n_owners = 0;
    cache_path(p, sizeof p, "owners.tsv");
    f = fopen(p, "r");
    if (f) {
        while (n_owners < 1024 && fgets(line, sizeof line, f)) {
            line[strcspn(line, "\n")] = 0;
            char *t = strchr(line, '\t');
            if (!t) continue;
            *t = 0;
            copy_field(owners[n_owners][0], 96, line);
            copy_field(owners[n_owners][1], 96, t + 1);
            n_owners++;
        }
        fclose(f);
    }

    /* Installed tab: every launcher app (except the built-in Terminal). */
    inst_entries = calloc((size_t)apps_count() + 1, sizeof(entry_t));
    for (int i = 0; i < apps_count(); i++) {
        const app_t *a = apps_get(i);
        if (!strcmp(a->id, "pageros-terminal")) continue;
        entry_t *e = &inst_entries[n_inst++];
        copy_field(e->app_id, sizeof e->app_id, a->id);
        copy_field(e->title, sizeof e->title, a->name);
        e->installed = true;
        const char *pkg = owner_of(a->id, owners, n_owners);
        copy_field(e->pkg, sizeof e->pkg, pkg);
        copy_field(e->cat, sizeof e->cat, "Installed");
        if (pkg)
            for (int j = 0; j < n_cat; j++)
                if (!strcmp(cat_entries[j].pkg, pkg)) {
                    entry_t *c = &cat_entries[j];
                    copy_field(e->uuid, sizeof e->uuid, c->uuid);
                    copy_field(e->summary, sizeof e->summary, c->summary);
                    copy_field(e->cat, sizeof e->cat, c->cat);
                    copy_field(e->version, sizeof e->version, c->version);
                    e->size = c->size;
                    copy_field(c->app_id, sizeof c->app_id, a->id);   /* link back for Open/Show */
                    break;
                }
        if (!e->summary[0]) snprintf(e->summary, sizeof e->summary, "%s", pkg ? pkg : "Not from the store");
    }

    /* tabs: Installed, All, then categories by size */
    n_tabs = 0;
    snprintf(tabs[n_tabs++], sizeof tabs[0], "Installed");
    snprintf(tabs[n_tabs++], sizeof tabs[0], "All");
    int counts[22] = {0};
    char cats[22][24];
    int nc = 0;
    for (int i = 0; i < n_cat; i++) {
        int j;
        for (j = 0; j < nc; j++) if (!strcmp(cats[j], cat_entries[i].cat)) break;
        if (j == nc) { if (nc == 22) continue; snprintf(cats[nc++], sizeof cats[0], "%s", cat_entries[i].cat); }
        counts[j]++;
    }
    while (nc > 0) {
        int best = 0;
        for (int j = 1; j < nc; j++) if (counts[j] > counts[best]) best = j;
        snprintf(tabs[n_tabs++], sizeof tabs[0], "%s", cats[best]);
        counts[best] = counts[nc - 1];
        snprintf(cats[best], sizeof cats[0], "%s", cats[nc - 1]);
        nc--;
    }
    if (tab >= n_tabs) tab = 0;
}

/* ---- list -------------------------------------------------------------- */
static entry_t *entry_at(int i)
{
    if (i < 0 || i >= n_shown) return NULL;
    return tab == 0 ? &inst_entries[shown[i]] : &cat_entries[shown[i]];
}

static void filter(void)
{
    free(shown);
    int total = tab == 0 ? n_inst : n_cat;
    shown = malloc(sizeof(int) * (size_t)(total + 1));
    n_shown = 0;
    for (int i = 0; i < total; i++)
        if (tab <= 1 || !strcmp(cat_entries[i].cat, tabs[tab])) shown[n_shown++] = i;
    if (sel >= n_shown) sel = n_shown ? n_shown - 1 : 0;
    if (sel < 0) sel = 0;
}

static uint32_t cat_colour(const char *cat)
{
    static const uint32_t pal[] = { 0x3DA5FF, 0xFF7A3D, 0x7B5CFF, 0xFFC857, 0x5BE37D, 0xFF5C8A, 0x2EE6C5, 0xB98CFF };
    uint32_t h = 5381;
    for (const char *s = cat; *s; s++) h = h * 33 + (uint8_t)*s;
    return pal[h % (sizeof pal / sizeof pal[0])];
}

static void badge(const entry_t *e, char *out, size_t n, uint32_t *col)
{
    *col = 0x9AA7B4;
    if (e->installed && e->app_id[0]) {
        if (layout_is_hidden(e->app_id)) snprintf(out, n, "Hidden");
        else { snprintf(out, n, LV_SYMBOL_HOME " On home"); *col = ui_accent(); }
    } else if (e->installed) {
        snprintf(out, n, LV_SYMBOL_OK " Installed");
        *col = ui_accent();
    } else if (e->size >= 1000000) snprintf(out, n, "%.1f MB", e->size / 1e6);
    else snprintf(out, n, "%u KB", (e->size + 999) / 1000);
}

static void refresh(void)
{
    if (!root) return;
    if (sel < first) first = sel;
    if (sel >= first + ROWS) first = sel - ROWS + 1;
    if (first < 0) first = 0;
    lv_label_set_text_fmt(tab_lbl, LV_SYMBOL_LEFT "  %s  " LV_SYMBOL_RIGHT, tabs[tab]);
    lv_label_set_text_fmt(count_lbl, "%d / %d", n_shown ? sel + 1 : 0, n_shown);
    for (int r = 0; r < ROWS; r++) {
        entry_t *e = entry_at(first + r);
        if (!e) { lv_obj_add_flag(row_obj[r], LV_OBJ_FLAG_HIDDEN); continue; }
        lv_obj_remove_flag(row_obj[r], LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(row_title[r], e->title);
        lv_label_set_text(row_sum[r], e->summary);
        char b[40];
        uint32_t bc;
        badge(e, b, sizeof b, &bc);
        lv_label_set_text(row_badge[r], b);
        lv_obj_set_style_text_color(row_badge[r], lv_color_hex(bc), 0);

        /* icon: the app's own image when installed, else a category tile */
        const app_t *a = e->app_id[0] ? apps_find(e->app_id) : NULL;
        if (a && a->icon[0]) {
            char src[600];
            snprintf(src, sizeof src, "A:%s", a->icon);
            lv_image_header_t h;
            if (lv_image_decoder_get_info(src, &h) == LV_RESULT_OK && h.w && h.h) {
                lv_image_set_src(row_img[r], src);
                uint32_t m = h.w > h.h ? h.w : h.h;
                lv_image_set_scale(row_img[r], 22u * 256u / m);
                lv_obj_remove_flag(row_img[r], LV_OBJ_FLAG_HIDDEN);
                lv_obj_add_flag(row_letter[r], LV_OBJ_FLAG_HIDDEN);
                lv_obj_set_style_bg_opa(row_icon[r], LV_OPA_TRANSP, 0);
                goto styled;
            }
        }
        lv_obj_add_flag(row_img[r], LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(row_letter[r], LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_opa(row_icon[r], LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(row_icon[r], lv_color_hex(cat_colour(e->cat)), 0);
        {
            char l[2] = { e->title[0] >= 'a' && e->title[0] <= 'z' ? (char)(e->title[0] - 32) : e->title[0], 0 };
            lv_label_set_text(row_letter[r], l);
        }
styled:
        if (first + r == sel) {
            lv_obj_set_style_border_color(row_obj[r], lv_color_hex(ui_accent()), 0);
            lv_obj_set_style_border_opa(row_obj[r], LV_OPA_COVER, 0);
            lv_obj_set_style_bg_opa(row_obj[r], 60, 0);
            lv_label_set_long_mode(row_sum[r], LV_LABEL_LONG_SCROLL_CIRCULAR);
        } else {
            lv_obj_set_style_border_opa(row_obj[r], LV_OPA_TRANSP, 0);
            lv_obj_set_style_bg_opa(row_obj[r], 20, 0);
            lv_label_set_long_mode(row_sum[r], LV_LABEL_LONG_DOT);
        }
    }
    if (n_shown) lv_obj_add_flag(empty_lbl, LV_OBJ_FLAG_HIDDEN);
    else {
        lv_obj_remove_flag(empty_lbl, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(empty_lbl, n_cat ? "Nothing here" : sync_pid ? "Downloading the catalogue..." :
                          "No catalogue yet.\nTab > Refresh catalogue");
    }
}

static void reload(void)
{
    if (!root) return;
    char keep[96] = "";
    entry_t *e = entry_at(sel);
    if (e) snprintf(keep, sizeof keep, "%s", e->uuid[0] ? e->uuid : e->app_id);
    load_data();
    filter();
    for (int i = 0; keep[0] && i < n_shown; i++) {
        entry_t *x = entry_at(i);
        if (!strcmp(x->uuid[0] ? x->uuid : x->app_id, keep)) { sel = i; break; }
    }
    refresh();
}

/* ---- catalogue refresh in the background ----------------------------------- */
static void sync_poll(lv_timer_t *t)
{
    int st;
    if (waitpid(sync_pid, &st, WNOHANG) == 0) return;   /* reload() below is a no-op once closed */
    sync_pid = 0;
    lv_timer_delete(t);
    sync_timer = NULL;
    bool ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
    if (!sync_quiet || !ok)
        ui_ticker_set(ok ? "Store catalogue updated" : "Couldn't update the store catalogue (no internet?)");
    reload();
}

static void run_helper_bg(const char *arg)
{
    if (sync_pid > 0) return;
    char h[600];
    helper_path(h, sizeof h);
    pid_t p = fork();
    if (p == 0) {
        setsid();
        freopen("/dev/null", "r", stdin);
        freopen("/dev/null", "w", stdout);
        freopen("/dev/null", "w", stderr);
        execlp(h, h, arg, (char *)NULL);
        _exit(127);
    }
    if (p < 0) return;
    sync_pid = p;
    sync_quiet = strcmp(arg, "sync") != 0;
    sync_timer = lv_timer_create(sync_poll, 300, NULL);
    if (!strcmp(arg, "sync")) ui_ticker_set("Downloading the store catalogue...");
    refresh();
}

/* ---- details --------------------------------------------------------------- */
static void details_close(void)
{
    if (details) { lv_obj_delete(details); details = NULL; det_text = NULL; }
}

static void details_open(const entry_t *e)
{
    char p[600], txt[4096] = "";
    snprintf(p, sizeof p, "%s.txt", e->uuid);
    char path[700];
    char name[64];
    snprintf(name, sizeof name, "desc/%s", p);
    cache_path(path, sizeof path, name);
    FILE *f = fopen(path, "r");
    if (f) { size_t n = fread(txt, 1, sizeof txt - 1, f); txt[n] = 0; fclose(f); }
    else snprintf(txt, sizeof txt, "%s", e->summary);

    details = lv_obj_create(root);
    lv_obj_remove_style_all(details);
    lv_obj_set_size(details, LV_PCT(100), 170 - TOP);
    lv_obj_set_y(details, TOP);
    lv_obj_set_style_bg_color(details, lv_color_hex(0x0B0E14), 0);
    lv_obj_set_style_bg_opa(details, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(details, 8, 0);
    lv_obj_set_style_pad_ver(details, 4, 0);
    lv_obj_set_scrollbar_mode(details, LV_SCROLLBAR_MODE_ACTIVE);

    det_text = lv_label_create(details);
    lv_obj_set_width(det_text, LV_PCT(100));
    lv_label_set_long_mode(det_text, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(det_text, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(det_text, lv_color_hex(0xDDE3EA), 0);
    char head[256];
    snprintf(head, sizeof head, "%s   %s\n\n", e->title, e->cat);
    char *all = malloc(strlen(head) + strlen(txt) + 1);
    strcpy(all, head);
    strcat(all, txt);
    lv_label_set_text(det_text, all);
    free(all);
}

/* ---- actions --------------------------------------------------------------- */
enum { ACT_OPEN, ACT_SHOW, ACT_HIDE, ACT_INSTALL, ACT_REMOVE, ACT_DETAILS };
static int act_map[8];
static entry_t act_entry;

static void after_change(int status)
{
    (void)status;
    ui_apps_changed();   /* rescan; newly installed apps land on the home screen */
    reload();
    lv_indev_set_group(platform_keypad(), group);
}

static void action_done(int choice)
{
    if (choice < 0) { lv_indev_set_group(platform_keypad(), group); return; }
    char cmd[800], h[600], title[128];
    helper_path(h, sizeof h);
    switch (act_map[choice]) {
    case ACT_OPEN: {
        const app_t *a = apps_find(act_entry.app_id);
        if (a) ui_launch(a);
        break;
    }
    case ACT_SHOW:
        layout_set_hidden(act_entry.app_id, false);
        ui_apps_changed();
        ui_ticker_set("Added to the home screen");
        break;
    case ACT_HIDE:
        layout_set_hidden(act_entry.app_id, true);
        ui_apps_changed();
        ui_ticker_set("Hidden from the home screen (still installed)");
        break;
    case ACT_INSTALL:
        snprintf(cmd, sizeof cmd, "'%s' install '%s'", h, act_entry.uuid);
        snprintf(title, sizeof title, "Install: %s", act_entry.title);
        ui_run_terminal(title, cmd, after_change);
        return;
    case ACT_REMOVE:
        snprintf(cmd, sizeof cmd, "'%s' remove '%s'", h, act_entry.pkg);
        snprintf(title, sizeof title, "Uninstall: %s", act_entry.title);
        ui_run_terminal(title, cmd, after_change);
        return;
    case ACT_DETAILS:
        details_open(&act_entry);
        break;
    }
    refresh();
    lv_indev_set_group(platform_keypad(), group);
}

static void entry_menu(void)
{
    entry_t *e = entry_at(sel);
    if (!e) return;
    act_entry = *e;
    static char inst_label[48];
    const char *labels[8];
    int k = 0;
#define ACT(a, t) do { act_map[k] = (a); labels[k++] = (t); } while (0)
    if (e->installed && e->app_id[0]) {
        ACT(ACT_OPEN, LV_SYMBOL_PLAY "  Open");
        if (layout_is_hidden(e->app_id)) ACT(ACT_SHOW, LV_SYMBOL_HOME "  Show on home");
        else ACT(ACT_HIDE, LV_SYMBOL_EYE_CLOSE "  Hide from home");
    }
    if (!e->installed) {
        if (e->size >= 1000000) snprintf(inst_label, sizeof inst_label, LV_SYMBOL_DOWNLOAD "  Install (%.1f MB)", e->size / 1e6);
        else snprintf(inst_label, sizeof inst_label, LV_SYMBOL_DOWNLOAD "  Install (%u KB)", (e->size + 999) / 1000);
        ACT(ACT_INSTALL, inst_label);
    }
    if (e->uuid[0]) ACT(ACT_DETAILS, LV_SYMBOL_LIST "  Details");
    if (e->installed && e->pkg[0]) ACT(ACT_REMOVE, LV_SYMBOL_TRASH "  Uninstall");
#undef ACT
    ui_popup_menu(e->title, labels, k, action_done);
}

static void store_menu_done(int choice)
{
    lv_indev_set_group(platform_keypad(), group);
    if (choice == 0) run_helper_bg("sync");
    else if (choice == 1) store_close();
}

/* ---- keys -------------------------------------------------------------------- */
static void key_cb(lv_event_t *e)
{
    uint32_t k = lv_event_get_key(e);
    if (details) {
        if (k == LV_KEY_UP) lv_obj_scroll_by_bounded(details, 0, 40, LV_ANIM_ON);
        else if (k == LV_KEY_DOWN) lv_obj_scroll_by_bounded(details, 0, -40, LV_ANIM_ON);
        else if (k == LV_KEY_ESC || k == LV_KEY_LEFT) details_close();
        return;   /* Enter closes it on release: see click_cb */
    }
    switch (k) {
    case LV_KEY_UP: if (sel > 0) sel--; else sel = n_shown - 1; break;
    case LV_KEY_DOWN: if (sel < n_shown - 1) sel++; else sel = 0; break;
    case LV_KEY_LEFT: tab = (tab + n_tabs - 1) % n_tabs; sel = first = 0; filter(); break;
    case LV_KEY_RIGHT: tab = (tab + 1) % n_tabs; sel = first = 0; filter(); break;
    case LV_KEY_ENTER: return;   /* handled on release (click_cb), so the release can't hit the menu */
    case LV_KEY_ESC: store_close(); return;
    case PAGEROS_KEY_MENU: {
        static const char *items[] = { LV_SYMBOL_REFRESH "  Refresh catalogue", LV_SYMBOL_HOME "  Back to home" };
        ui_popup_menu("Store", items, 2, store_menu_done);
        return;
    }
    default: return;
    }
    refresh();
}

static void click_cb(lv_event_t *e)
{
    (void)e;
    if (details) details_close();
    else entry_menu();
}

/* ---- open / close ------------------------------------------------------- */
static lv_obj_t *mk_label(lv_obj_t *par, const lv_font_t *f, uint32_t col)
{
    lv_obj_t *l = lv_label_create(par);
    lv_label_set_text(l, "");
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(col), 0);
    return l;
}

void store_open(void)
{
    if (root) return;
    root = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(root);
    lv_obj_set_size(root, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(root, lv_color_hex(0x0E121A), 0);
    lv_obj_set_style_bg_grad_color(root, lv_color_hex(0x17122A), 0);
    lv_obj_set_style_bg_grad_dir(root, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);

    tab_lbl = mk_label(root, &lv_font_montserrat_12, ui_accent());
    lv_obj_align(tab_lbl, LV_ALIGN_TOP_LEFT, 8, TOP + 2);
    count_lbl = mk_label(root, &lv_font_montserrat_10, 0x9AA7B4);
    lv_obj_align(count_lbl, LV_ALIGN_TOP_RIGHT, -8, TOP + 4);

    for (int r = 0; r < ROWS; r++) {
        lv_obj_t *o = lv_obj_create(root);
        lv_obj_remove_style_all(o);
        lv_obj_set_size(o, 312, ROW_H - 2);
        lv_obj_set_pos(o, 4, TOP + TABS_H + r * ROW_H);
        lv_obj_set_style_radius(o, 7, 0);
        lv_obj_set_style_bg_color(o, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_border_width(o, 1, 0);
        lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        row_obj[r] = o;

        lv_obj_t *ic = lv_obj_create(o);
        lv_obj_remove_style_all(ic);
        lv_obj_set_size(ic, 22, 22);
        lv_obj_align(ic, LV_ALIGN_LEFT_MID, 3, 0);
        lv_obj_set_style_radius(ic, 6, 0);
        lv_obj_remove_flag(ic, LV_OBJ_FLAG_SCROLLABLE);
        row_icon[r] = ic;
        row_letter[r] = mk_label(ic, &lv_font_montserrat_12, 0x0B0E14);
        lv_obj_center(row_letter[r]);
        row_img[r] = lv_image_create(ic);
        lv_obj_set_size(row_img[r], 22, 22);
        lv_image_set_inner_align(row_img[r], LV_IMAGE_ALIGN_CENTER);
        lv_obj_center(row_img[r]);

        row_title[r] = mk_label(o, &lv_font_montserrat_12, 0xF2F5F7);
        lv_obj_set_width(row_title[r], 200);
        lv_label_set_long_mode(row_title[r], LV_LABEL_LONG_DOT);
        lv_obj_set_pos(row_title[r], 31, 0);
        row_sum[r] = mk_label(o, &lv_font_montserrat_10, 0xA9B4C0);
        lv_obj_set_width(row_sum[r], 205);
        lv_obj_set_pos(row_sum[r], 31, 13);
        row_badge[r] = mk_label(o, &lv_font_montserrat_10, 0x9AA7B4);
        lv_obj_align(row_badge[r], LV_ALIGN_RIGHT_MID, -6, 0);
    }
    empty_lbl = mk_label(root, &lv_font_montserrat_12, 0xA9B4C0);
    lv_obj_set_style_text_align(empty_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(empty_lbl, LV_ALIGN_CENTER, 0, 12);

    /* one invisible focus target receives the keys */
    focus_obj = lv_obj_create(root);
    lv_obj_remove_style_all(focus_obj);
    lv_obj_set_size(focus_obj, 1, 1);
    lv_obj_add_flag(focus_obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(focus_obj, key_cb, LV_EVENT_KEY, NULL);
    lv_obj_add_event_cb(focus_obj, click_cb, LV_EVENT_CLICKED, NULL);
    group = lv_group_create();
    lv_group_add_obj(group, focus_obj);
    lv_indev_set_group(platform_keypad(), group);
    lv_group_focus_obj(focus_obj);

    ui_set_title("Store");
    sel = first = 0;
    tab = 0;
    load_data();
    filter();
    refresh();

    /* Fetch the catalogue on first use, or if it's over a day old. */
    char p[512];
    struct stat st;
    cache_path(p, sizeof p, "index.tsv");
    if (stat(p, &st) != 0 || time(NULL) - st.st_mtime > 24 * 3600) run_helper_bg("sync");
    else if (n_cat) run_helper_bg("index");   /* cheap: refresh installed state */
}

void store_close(void)
{
    if (!root) return;
    details_close();
    lv_group_delete(group);
    group = NULL;
    lv_obj_delete(root);
    root = NULL;
    ui_store_closed();
}

bool store_is_open(void) { return root != NULL; }
