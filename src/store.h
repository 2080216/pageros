/* PagerOS Store page (see store.c). */
#ifndef PAGEROS_STORE_H
#define PAGEROS_STORE_H

#include <stdbool.h>

void store_open(void);
void store_close(void);
bool store_is_open(void);

#endif
