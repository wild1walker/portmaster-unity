#pragma once
#include "../loader/so_loader.h"
// UA_LAZY_AHEAD: the sheets a scene uses later, read into the file cache while it loads (lazyahead.c)
void lazyahead_start(const char *apk);          // reads the list; off without one
const so_shim *lazyahead_table(void);           // lseek, lseek64, fseek, fseeko
