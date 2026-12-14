/* PagerOS: device state (battery, Wi-Fi, brightness, volume). Simulated in SDL. */
#ifndef PAGEROS_SYS_H
#define PAGEROS_SYS_H

#include <stdbool.h>

typedef struct {
    int battery;        /* 0-100, -1 unknown */
    bool charging;
    int wifi;           /* signal 0-100, -1 not connected */
    char ssid[33];
} sys_status_t;

void sys_init(bool simulated);
/* Refresh cached status (cheap; call every second or so). */
void sys_poll(sys_status_t *out);

/* Brightness and volume as 0-100. step may be negative. Return new value, -1 if unavailable. */
int sys_brightness_get(void);
int sys_brightness_step(int step);
int sys_volume_get(void);
int sys_volume_step(int step);
bool sys_mute_toggle(void);   /* returns true when now muted */
bool sys_muted(void);

/* Blank / unblank the panel for sleep (backlight off, brightness restored). */
void sys_display_blank(bool off);

#endif
