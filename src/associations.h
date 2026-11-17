/* Per-user registration of Delta as a choice for magnet links and .torrent files.
 * Delta is added to Windows' Default apps / Open with lists; another program's
 * registration is never overwritten or deleted. */
#ifndef DELTA_ASSOCIATIONS_H
#define DELTA_ASSOCIATIONS_H

#include <wchar.h>

/* kind is L"magnet" or L"torrent". Returns 1 on success, 0 when a needed registry write failed. */
int assoc_set(const wchar_t *kind, int enable, const wchar_t *executable);
/* 1 when Delta's own ProgID for that kind exists and its command runs this executable. */
int assoc_registered(const wchar_t *kind, const wchar_t *executable);
/* Tests switch the shell change notification off. */
void assoc_set_notify(int enabled);

#endif
