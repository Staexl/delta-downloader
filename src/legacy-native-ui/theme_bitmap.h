#ifndef DD_THEME_BITMAP_H
#define DD_THEME_BITMAP_H
#include <windows.h>
typedef struct { HBITMAP bitmap; UINT width, height; } DDThemeBitmap;
int dd_theme_bitmap_load(DDThemeBitmap *image, HINSTANCE instance, int resource);
void dd_theme_bitmap_draw(HDC dc, const DDThemeBitmap *image, RECT destination, RECT source);
void dd_theme_bitmap_free(DDThemeBitmap *image);
#endif
