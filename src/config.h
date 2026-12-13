/* PagerOS settings: ~/.config/pageros/pageros.conf, key=value lines. */
#ifndef PAGEROS_CONFIG_H
#define PAGEROS_CONFIG_H

typedef struct {
    char wallpaper[300];   /* image path, or "builtin:<name>" */
    int  bar_autohide;     /* seconds of no input before the status bar hides; 0 = always shown */
    unsigned accent;       /* 0xRRGGBB */
    int  list_view;        /* 0 = grid of icons, 1 = list */
    int  term_large;       /* terminal text: 1 = large (40x11), 0 = small (53x14) */
} pageros_config_t;

extern pageros_config_t cfg;

void config_load(void);
void config_save(void);

#endif
