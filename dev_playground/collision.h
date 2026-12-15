#ifndef REVISED_COLLISION_H
#define REVISED_COLLISION_H

#include <stdint.h>
#include "psp2i_plugin.h"

typedef struct { float *v; uint32_t *tri; int nt; int see_through; } col_list;

int      col_make(const col_list *lists, int nlists, const char *name, const char *cache_dir);
uint32_t col_place(const psp2i_api *api);
uint32_t col_size(void);
void     col_logs(const psp2i_api *api);
uint8_t *col_export(int state, uint32_t *len);
int      col_import(const uint8_t *b, uint32_t n);

#endif
