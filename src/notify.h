/* PagerOS notifications: an in-memory list fed by system events and by the
 * `pager-notify` command (which drops a file in the spool directory). */
#ifndef PAGEROS_NOTIFY_H
#define PAGEROS_NOTIFY_H

#include <stdbool.h>
#include <time.h>

typedef struct {
    char title[48];
    char body[120];
    char app_id[96];   /* a .desktop id to open, or empty */
    time_t t;
    bool unread;
} notif_t;

void notify_init(void);
/* Add a notification (newest first). app_id may be NULL. */
void notify_add(const char *title, const char *body, const char *app_id);
int  notify_count(void);
int  notify_unread(void);
const notif_t *notify_get(int i);          /* 0 = newest */
void notify_remove(int i);
void notify_clear(void);
void notify_mark_all_read(void);
/* Read any files the pager-notify command left in the spool. True if any new. */
bool notify_poll(void);
/* Absolute path of the spool directory (for the environment given to apps). */
const char *notify_spool_dir(void);

#endif
