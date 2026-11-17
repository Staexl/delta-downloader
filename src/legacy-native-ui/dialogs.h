#ifndef DD_DIALOGS_H
#define DD_DIALOGS_H

#include <windows.h>
#include <stddef.h>

/* kind 1: add downloads; kind 2: settings. The caller owns engine lifetime and
   pauses decorative motion during this modal interaction. Returns acceptance. */
int dd_dialog_show(HWND owner, HINSTANCE instance, int kind,
                   wchar_t *notice, size_t notice_count);

int dd_dialog_show_prefilled(HWND owner,HINSTANCE instance,int kind,const wchar_t *initial_url,
                             wchar_t *notice,size_t notice_count);

#endif
