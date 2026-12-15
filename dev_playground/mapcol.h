#ifndef REVISED_MAPCOL_H
#define REVISED_MAPCOL_H

#include "psp2i_plugin.h"

int mapcol_start(const psp2i_api *api, const char *glb_path, const char *name, const char *cache_dir);
int mapcol_state(void);
int mapcol_wait(void);
int mapcol_started(void);

#endif
