/* PagerOS home layout: the order of icons on the main screen, and folders.
 * Saved as ~/.config/pageros/layout.conf:
 *     app frostube
 *     folder Recon
 *      app exrecon        <- leading space: inside the folder above
 *     settings
 *     store
 *     hide m5-music       <- installed but kept off the home screen
 *     clean               <- first-run clean-up done
 * Apps that aren't listed or hidden are added at the end (so apps you install
 * appear); missing apps are dropped. The first time, every app already on the
 * device except the built-in Terminal is hidden: PagerOS starts clean and the
 * Store page shows them. */
#ifndef PAGEROS_LAYOUT_H
#define PAGEROS_LAYOUT_H

#include <stdbool.h>

#define LAYOUT_MAX_ITEMS 128
#define LAYOUT_MAX_FOLDERS 24

typedef enum { ITEM_APP, ITEM_FOLDER, ITEM_SETTINGS, ITEM_STORE } item_kind_t;
#define LAYOUT_MAX_HIDDEN 512

typedef struct {
    item_kind_t kind;
    char id[96];          /* app id, or folder name */
} item_t;

typedef struct {
    char name[32];
    item_t items[LAYOUT_MAX_ITEMS];
    int n;
} folder_t;

typedef struct {
    item_t items[LAYOUT_MAX_ITEMS];   /* main screen */
    int n;
    folder_t folders[LAYOUT_MAX_FOLDERS];
    int nfolders;
    char hidden[LAYOUT_MAX_HIDDEN][96];   /* installed apps kept off the home screen */
    int nhidden;
} layout_t;

extern layout_t layout;

/* Load the saved layout and reconcile it with the installed apps (apps_scan first). */
void layout_load(void);
void layout_save(void);

folder_t *layout_folder(const char *name);
/* The list a view shows: NULL folder = main screen. */
item_t *layout_items(folder_t *f, int **n_out);

void layout_swap(folder_t *f, int a, int b);
/* Move item idx of list `from` (NULL = main) to the end of folder `to` (NULL = main). */
bool layout_move_to(folder_t *from, int idx, folder_t *to);
/* New empty folder (name made unique). Returns it, inserted on main after `after` (-1 = end). */
folder_t *layout_new_folder(const char *name, int after);
bool layout_rename_folder(folder_t *f, const char *name);
/* Delete a folder: its apps go back to the main screen where the folder was. */
void layout_remove_folder(folder_t *f);
bool layout_is_hidden(const char *id);
/* Hide an app (removed from home/folders) or show it (added to the end of home). */
void layout_set_hidden(const char *id, bool hidden);

#endif
