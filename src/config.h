/* Lumen settings: ~/.config/lumen/lumen.conf, key=value lines. */
#ifndef LUMEN_CONFIG_H
#define LUMEN_CONFIG_H

typedef struct {
    char wallpaper[300];   /* image path, or "builtin:<name>" */
    int  bar_autohide;     /* seconds of no input before the status bar hides; 0 = always shown */
    unsigned accent;       /* 0xRRGGBB */
    int  list_view;        /* 0 = grid of icons, 1 = list */
} lumen_config_t;

extern lumen_config_t cfg;

void config_load(void);
void config_save(void);

#endif
