#ifndef DD_FEATURES_H
#define DD_FEATURES_H

#include <stddef.h>
#include <wchar.h>

int dd_export_list(const wchar_t *path, wchar_t *error, size_t count);
/* Imported entries are always paused. A nonnegative result counts additions;
   error also describes skipped conflicts. Invalid documents return -1. */
int dd_import_list(const wchar_t *path, wchar_t *error, size_t count);

#endif
