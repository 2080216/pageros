/* Lumen home layout: the order of icons on the main screen, and folders.
 * Saved as ~/.config/lumen/layout.conf:
 *     app frostube
 *     folder Recon
 *      app exrecon        <- leading space: inside the folder above
 *     settings
 * Apps that aren't listed are added at the end; missing apps are dropped. */
#ifndef LUMEN_LAYOUT_H
#define LUMEN_LAYOUT_H

#include <stdbool.h>

#define LAYOUT_MAX_ITEMS 128
#define LAYOUT_MAX_FOLDERS 24

typedef enum { ITEM_APP, ITEM_FOLDER, ITEM_SETTINGS } item_kind_t;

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

#endif
