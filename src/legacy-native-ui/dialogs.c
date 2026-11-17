#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include "dialogs.h"
#include "delta.h"
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <uxtheme.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#define DIALOG_CLASS L"DeltaDownloaderNativeDialog"
#define FORM_CLASS L"DeltaDownloaderFormPane"
#define D_ADD_PAUSED 301
#define D_BROWSE 302
#define D_SCHEDULE 303
#define D_PATH 304
#define D_URL 305
#define D_PARALLEL 306
#define D_CONNECTIONS 307
#define D_RATE 308
#define D_START 309
#define D_END 310
#define D_FILENAME 311
#define D_HASH 312
#define D_PROXY 313
#define D_CLIPBOARD 314

enum { FONT_BODY, FONT_SMALL, FONT_STRONG };
static const COLORREF BG = RGB(255,240,252), EDIT_BG = RGB(255,249,254);
static const COLORREF INK = RGB(53,17,73), MUTED = RGB(111,67,129);
static const COLORREF LINE = RGB(218,171,226), ACCENT = RGB(255,83,192);
static const COLORREF HEADER_TOP = RGB(255,249,254), HEADER_BOTTOM = RGB(248,200,235);
static const COLORREF FOOTER_TOP = RGB(255,244,253), FOOTER_BOTTOM = RGB(248,219,241);

typedef struct {
    HWND window, pane, owner, url, path, filename, parallel, connections, rate;
    HWND schedule, start, end, primary, secondary, cancel, browse, hot;
    HWND hash, proxy, clipboard;
    const wchar_t *initial_url;
    HWND labels[10], hints[8], controls[48];
    int roles[48], control_count;
    HFONT body, small, strong, title;
    HBRUSH bg_brush, edit_brush;
    HINSTANCE instance;
    DDSettings settings;
    UINT dpi;
    int kind, done, accepted, scroll, content_height, layouting, wheel_remainder, ready, creation_failed;
    int header_height, footer_height;
    wchar_t *notice;
    size_t notice_count;
} Dialog;

static LRESULT CALLBACK dialog_proc(HWND, UINT, WPARAM, LPARAM);
static LRESULT CALLBACK form_proc(HWND, UINT, WPARAM, LPARAM);
static void layout_dialog(Dialog *d);
static void layout_form(Dialog *d);

static int dp(Dialog *d, int value) { return MulDiv(value, (int)d->dpi, 96); }
static int min_i(int a, int b) { return a < b ? a : b; }
static int max_i(int a, int b) { return a > b ? a : b; }
static int clamp_i(int n, int lo, int hi) { return n < lo ? lo : n > hi ? hi : n; }

static UINT window_dpi(HWND window) {
    typedef UINT (WINAPI *GetDpiForWindowFn)(HWND);
    GetDpiForWindowFn function = (GetDpiForWindowFn)(void *)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
    return function && window ? function(window) : 96;
}

static RECT work_area(HWND owner, const RECT *suggested) {
    HMONITOR monitor = suggested ? MonitorFromRect(suggested, MONITOR_DEFAULTTONEAREST) : MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info = { .cbSize = sizeof(info) };
    if (GetMonitorInfoW(monitor, &info)) return info.rcWork;
    RECT work; SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0); return work;
}

static void clamp_bounds(RECT *bounds, RECT work) {
    int margin = 8;
    int width = min_i(bounds->right - bounds->left, max_i(1, work.right - work.left - margin * 2));
    int height = min_i(bounds->bottom - bounds->top, max_i(1, work.bottom - work.top - margin * 2));
    bounds->left = clamp_i(bounds->left, work.left + margin, max_i(work.left + margin, work.right - margin - width));
    bounds->top = clamp_i(bounds->top, work.top + margin, max_i(work.top + margin, work.bottom - margin - height));
    bounds->right = bounds->left + width; bounds->bottom = bounds->top + height;
}

static void adjust_bounds(RECT *bounds, DWORD style, DWORD extended, UINT dpi) {
    typedef BOOL (WINAPI *AdjustForDpiFn)(LPRECT, DWORD, BOOL, DWORD, UINT);
    AdjustForDpiFn function = (AdjustForDpiFn)(void *)GetProcAddress(GetModuleHandleW(L"user32.dll"), "AdjustWindowRectExForDpi");
    if (function) function(bounds, style, FALSE, extended, dpi);
    else AdjustWindowRectEx(bounds, style, FALSE, extended);
}

static HFONT font(Dialog *d, int size, int weight) {
    return CreateFontW(-dp(d,size),0,0,0,weight,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH,L"Segoe UI");
}

static HFONT role_font(Dialog *d, int role) { return role == FONT_SMALL ? d->small : role == FONT_STRONG ? d->strong : d->body; }

static void create_fonts(Dialog *d) {
    HFONT previous[] = {d->body,d->small,d->strong,d->title};
    d->body = font(d,14,FW_NORMAL); d->small = font(d,12,FW_NORMAL);
    d->strong = font(d,14,FW_SEMIBOLD); d->title = font(d,23,FW_SEMIBOLD);
    for (int i=0;i<d->control_count;i++) SendMessageW(d->controls[i],WM_SETFONT,(WPARAM)role_font(d,d->roles[i]),FALSE);
    for (int i=0;i<4;i++) if(previous[i]) DeleteObject(previous[i]);
}

static void fill(HDC dc, RECT rect, HBRUSH brush) { FillRect(dc,&rect,brush); }

static void stroke(HDC dc, int x, int y, int x2, int y2, COLORREF color) {
    HPEN pen=CreatePen(PS_SOLID,1,color); HGDIOBJ old=SelectObject(dc,pen);
    MoveToEx(dc,x,y,NULL); LineTo(dc,x2,y2); SelectObject(dc,old); DeleteObject(pen);
}

static void draw_text(HDC dc, HFONT font_handle, COLORREF color, const wchar_t *value, RECT rect, UINT flags) {
    int saved=SaveDC(dc); SelectObject(dc,font_handle); SetBkMode(dc,TRANSPARENT); SetTextColor(dc,color);
    DrawTextW(dc,value,-1,&rect,flags|DT_NOPREFIX); RestoreDC(dc,saved);
}

static COLORREF blend_color(COLORREF first, COLORREF second, int amount) {
    int n=clamp_i(amount,0,256);
    return RGB((GetRValue(first)*(256-n)+GetRValue(second)*n)/256,
               (GetGValue(first)*(256-n)+GetGValue(second)*n)/256,
               (GetBValue(first)*(256-n)+GetBValue(second)*n)/256);
}

static void gradient(HDC dc,RECT rect,COLORREF top,COLORREF bottom) {
    int height=max_i(1,rect.bottom-rect.top);
    for(int y=rect.top;y<rect.bottom;y++) {
        HBRUSH brush=CreateSolidBrush(blend_color(top,bottom,(y-rect.top)*256/max_i(1,height-1)));
        RECT row={rect.left,y,rect.right,y+1};FillRect(dc,&row,brush);DeleteObject(brush);
    }
}

static void button_background(Dialog *d,HWND window,HDC dc,RECT rect) {
    if(GetParent(window)==d->window) {
        RECT client;GetClientRect(d->window,&client);POINT position={0,0};MapWindowPoints(window,d->window,&position,1);
        int height=max_i(1,d->footer_height-1),offset=position.y-(client.bottom-d->footer_height);
        gradient(dc,rect,blend_color(FOOTER_TOP,FOOTER_BOTTOM,offset*256/height),
                 blend_color(FOOTER_TOP,FOOTER_BOTTOM,(offset+rect.bottom-rect.top-1)*256/height));
    } else fill(dc,rect,d->bg_brush);
}

static LRESULT CALLBACK button_proc(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR subclass, DWORD_PTR reference) {
    Dialog *d=(Dialog *)reference;
    if(message==WM_ERASEBKGND)return 1;
    if(message==WM_MOUSEMOVE && d->hot!=window) {
        HWND old=d->hot; d->hot=window; if(old)InvalidateRect(old,NULL,FALSE); InvalidateRect(window,NULL,FALSE);
        TRACKMOUSEEVENT track={sizeof(track),TME_LEAVE,window,0}; TrackMouseEvent(&track);
    } else if(message==WM_MOUSELEAVE) {
        if(d->hot==window)d->hot=NULL;
        InvalidateRect(window,NULL,FALSE);
    } else if(message==WM_NCDESTROY) {
        if(d->hot==window)d->hot=NULL;
        RemoveWindowSubclass(window,button_proc,subclass);
    }
    return DefSubclassProc(window,message,wp,lp);
}

static void draw_button_pixels(Dialog *d, DRAWITEMSTRUCT *item) {
    int saved=SaveDC(item->hDC); RECT rect=item->rcItem;
    int primary=item->hwndItem==d->primary, disabled=(item->itemState&ODS_DISABLED)!=0;
    COLORREF top=primary?RGB(255,131,215):RGB(251,239,255);
    COLORREF bottom=primary?RGB(246,63,184):RGB(230,204,247);
    COLORREF border=primary?RGB(194,69,153):RGB(194,148,214);
    if(item->itemState&ODS_SELECTED) {
        top=primary?RGB(236,56,168):RGB(225,190,241);
        bottom=primary?RGB(250,94,193):RGB(241,216,250);
    } else if(d->hot==item->hwndItem) {
        top=primary?RGB(255,164,230):RGB(255,248,254);
        bottom=primary?RGB(255,96,204):RGB(241,213,250);
    }
    if(disabled) { top=RGB(249,239,249);bottom=RGB(239,221,241);border=RGB(216,186,222); }
    button_background(d,item->hwndItem,item->hDC,rect);
    RECT face=rect;face.right--;face.bottom--;
    HRGN clip=CreateRoundRectRgn(face.left,face.top,face.right+1,face.bottom+1,dp(d,22),dp(d,22));
    int clipped=SaveDC(item->hDC);SelectClipRgn(item->hDC,clip);gradient(item->hDC,face,top,bottom);
    stroke(item->hDC,face.left+dp(d,9),face.top+1,face.right-dp(d,9),face.top+1,RGB(255,235,252));
    RestoreDC(item->hDC,clipped);DeleteObject(clip);
    HPEN pen=CreatePen(PS_SOLID,1,border);SelectObject(item->hDC,GetStockObject(NULL_BRUSH));SelectObject(item->hDC,pen);
    RoundRect(item->hDC,face.left,face.top,face.right,face.bottom,dp(d,22),dp(d,22));
    wchar_t caption[128]; GetWindowTextW(item->hwndItem,caption,128);
    InflateRect(&rect,-dp(d,6),0);
    draw_text(item->hDC,primary?d->strong:d->body,disabled?MUTED:INK,caption,rect,DT_SINGLELINE|DT_CENTER|DT_VCENTER|DT_END_ELLIPSIS);
    if(item->itemState&ODS_FOCUS) { InflateRect(&rect,-dp(d,3),-dp(d,4)); DrawFocusRect(item->hDC,&rect); }
    RestoreDC(item->hDC,saved);DeleteObject(pen);
}

static void draw_button(Dialog *d,DRAWITEMSTRUCT *item) {
    int width=item->rcItem.right-item->rcItem.left,height=item->rcItem.bottom-item->rcItem.top;
    HDC buffer=CreateCompatibleDC(item->hDC);
    HBITMAP bitmap=buffer?CreateCompatibleBitmap(item->hDC,max_i(1,width),max_i(1,height)):NULL;
    if(!buffer||!bitmap) { if(buffer)DeleteDC(buffer);draw_button_pixels(d,item);return; }
    HGDIOBJ previous=SelectObject(buffer,bitmap);DRAWITEMSTRUCT copy=*item;
    copy.hDC=buffer;copy.rcItem=(RECT){0,0,width,height};draw_button_pixels(d,&copy);
    BitBlt(item->hDC,item->rcItem.left,item->rcItem.top,width,height,buffer,0,0,SRCCOPY);
    SelectObject(buffer,previous);DeleteObject(bitmap);DeleteDC(buffer);
}

/* Keep native automatic checkbox state, keyboard behavior and accessibility;
   draw its glyph/text locally so theme-specific text cannot disappear. */
static LRESULT CALLBACK checkbox_proc(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR subclass, DWORD_PTR reference) {
    Dialog *d=(Dialog *)reference;
    if(message==WM_ERASEBKGND)return 1;
    if(message==WM_PAINT) {
        PAINTSTRUCT paint; HDC dc=BeginPaint(window,&paint); int saved=SaveDC(dc);
        RECT rect; GetClientRect(window,&rect); fill(dc,rect,d->bg_brush);
        RECT box={dp(d,1),dp(d,6),dp(d,17),dp(d,22)};
        int checked=SendMessageW(window,BM_GETCHECK,0,0)==BST_CHECKED;
        HBRUSH brush=CreateSolidBrush(checked?ACCENT:EDIT_BG); HPEN pen=CreatePen(PS_SOLID,1,checked?RGB(194,69,153):MUTED);
        SelectObject(dc,brush); SelectObject(dc,pen); RoundRect(dc,box.left,box.top,box.right,box.bottom,dp(d,3),dp(d,3));
        if(checked) {
            HPEN tick=CreatePen(PS_SOLID,max_i(1,dp(d,2)),INK); SelectObject(dc,tick);
            MoveToEx(dc,box.left+dp(d,3),box.top+dp(d,8),NULL); LineTo(dc,box.left+dp(d,6),box.top+dp(d,11)); LineTo(dc,box.left+dp(d,12),box.top+dp(d,4));
            SelectObject(dc,pen); DeleteObject(tick);
        }
        wchar_t caption[256]; GetWindowTextW(window,caption,256); rect.left=dp(d,27);rect.top=dp(d,2);
        draw_text(dc,d->body,IsWindowEnabled(window)?INK:MUTED,caption,rect,DT_WORDBREAK);
        if(GetFocus()==window) { InflateRect(&rect,-1,-1); DrawFocusRect(dc,&rect); }
        RestoreDC(dc,saved);DeleteObject(brush);DeleteObject(pen);EndPaint(window,&paint);return 0;
    }
    if(message==WM_NCDESTROY)RemoveWindowSubclass(window,checkbox_proc,subclass);
    LRESULT result=DefSubclassProc(window,message,wp,lp);
    if(message==WM_LBUTTONUP||message==WM_KEYUP||message==BM_SETCHECK||message==WM_SETFOCUS||message==WM_KILLFOCUS||message==WM_ENABLE)InvalidateRect(window,NULL,FALSE);
    return result;
}

static LRESULT CALLBACK edit_proc(HWND window,UINT message,WPARAM wp,LPARAM lp,UINT_PTR subclass,DWORD_PTR reference) {
    (void)reference;
    if(message==WM_NCPAINT) {
        LRESULT result=DefSubclassProc(window,message,wp,lp);
        HDC dc=GetWindowDC(window);RECT rect;GetWindowRect(window,&rect);OffsetRect(&rect,-rect.left,-rect.top);
        if(dc) {
            HBRUSH border=CreateSolidBrush(GetFocus()==window?RGB(130,43,170):LINE);
            FrameRect(dc,&rect,border);DeleteObject(border);ReleaseDC(window,dc);
        }
        return result;
    }
    if(message==WM_SETFOCUS||message==WM_KILLFOCUS||message==WM_ENABLE) {
        LRESULT result=DefSubclassProc(window,message,wp,lp);
        RedrawWindow(window,NULL,NULL,RDW_FRAME|RDW_INVALIDATE);return result;
    }
    if(message==WM_NCDESTROY)RemoveWindowSubclass(window,edit_proc,subclass);
    return DefSubclassProc(window,message,wp,lp);
}

static HWND control(Dialog *d, HWND parent, const wchar_t *class_name, const wchar_t *caption, DWORD style, int id, int role) {
    HWND window=CreateWindowExW(0,class_name,caption,WS_CHILD|WS_VISIBLE|style,0,0,0,0,parent,(HMENU)(INT_PTR)id,d->instance,NULL);
    if(window && d->control_count<48) { d->controls[d->control_count]=window;d->roles[d->control_count++]=role; }
    SendMessageW(window,WM_SETFONT,(WPARAM)role_font(d,role),FALSE);
    return window;
}

static HWND label(Dialog *d, const wchar_t *caption, int role) { return control(d,d->pane,L"STATIC",caption,SS_LEFT,0,role); }

static HWND edit(Dialog *d, int id, DWORD style, int limit) {
    HWND window=control(d,d->pane,L"EDIT",L"",WS_TABSTOP|WS_BORDER|style,id,FONT_BODY);
    SetWindowSubclass(window,edit_proc,1,(DWORD_PTR)d);
    SendMessageW(window,EM_SETLIMITTEXT,limit,0);
    SendMessageW(window,EM_SETMARGINS,EC_LEFTMARGIN|EC_RIGHTMARGIN,MAKELPARAM(dp(d,8),dp(d,8)));
    return window;
}

static HWND button(Dialog *d, HWND parent, const wchar_t *caption, int id) {
    HWND window=control(d,parent,L"BUTTON",caption,WS_TABSTOP|BS_OWNERDRAW|BS_NOTIFY,id,FONT_BODY);
    SetWindowSubclass(window,button_proc,1,(DWORD_PTR)d);return window;
}

static HDWP place(Dialog *d, HDWP positions, HWND window, int x, int y, int width, int height) {
    if(!window)return positions;
    (void)positions;
    SetWindowPos(window,NULL,dp(d,x),dp(d,y)-d->scroll,max_i(1,dp(d,width)),max_i(1,dp(d,height)),SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOREDRAW);
    return NULL;
}

static void scroll_to(Dialog *d, int position) {
    RECT client;GetClientRect(d->pane,&client);
    int target=clamp_i(position,0,max_i(0,d->content_height-client.bottom));
    if(target!=d->scroll) { d->scroll=target;layout_form(d);RedrawWindow(d->pane,NULL,NULL,RDW_INVALIDATE|RDW_ERASE|RDW_ALLCHILDREN|RDW_UPDATENOW); }
}

static void reveal_focus(Dialog *d) {
    HWND focus=GetFocus(); if(!focus||!IsChild(d->pane,focus))return;
    while(GetParent(focus)!=d->pane)focus=GetParent(focus);
    RECT rect,client;GetWindowRect(focus,&rect);MapWindowPoints(NULL,d->pane,(POINT *)&rect,2);GetClientRect(d->pane,&client);
    if(rect.bottom-rect.top>max_i(1,client.bottom-dp(d,16)))scroll_to(d,d->scroll+rect.top-dp(d,8));
    else if(rect.top<dp(d,8))scroll_to(d,d->scroll+rect.top-dp(d,8));
    else if(rect.bottom>client.bottom-dp(d,8))scroll_to(d,d->scroll+rect.bottom-client.bottom+dp(d,8));
}

static int form_height(Dialog *d,int width) {
    int available=max_i(100,width-48),narrow=available<340,wide=available>=540;
    return d->kind==1?(narrow?716:664):(wide?704:964)+(narrow?52:0)+(available<400?90:0);
}

static void layout_form(Dialog *d) {
    if(d->layouting||!d->pane||!d->ready)return;
    d->layouting=1;
    RECT client,bounds;GetClientRect(d->pane,&client);GetWindowRect(d->pane,&bounds);
    int full_width=MulDiv(bounds.right-bounds.left,96,(int)d->dpi);
    int needs_scroll=dp(d,form_height(d,full_width))>client.bottom;
    int scroll_visible=(GetWindowLongPtrW(d->pane,GWL_STYLE)&WS_VSCROLL)!=0;
    if(needs_scroll!=scroll_visible)ShowScrollBar(d->pane,SB_VERT,needs_scroll);
    GetClientRect(d->pane,&client);
    int width=MulDiv(client.right,96,(int)d->dpi), margin=24, available=max_i(100,width-margin*2);
    int narrow=available<340, wide=available>=540;
    int total=form_height(d,width);
    d->content_height=dp(d,total);
    SCROLLINFO scroll={.cbSize=sizeof(scroll),.fMask=SIF_RANGE|SIF_PAGE|SIF_POS,.nMin=0,.nMax=d->content_height-1,.nPage=(UINT)client.bottom};
    d->scroll=clamp_i(d->scroll,0,max_i(0,d->content_height-client.bottom));scroll.nPos=d->scroll;SetScrollInfo(d->pane,SB_VERT,&scroll,TRUE);
    HDWP positions=NULL;
    int folder_y=d->kind==1?232:18, path_y=folder_y+28;
    positions=place(d,positions,d->labels[0],margin,d->kind==1?18:folder_y,available,23);
    if(d->kind==1) {
        positions=place(d,positions,d->url,margin,48,available,120);
        positions=place(d,positions,d->hints[0],margin,178,available,38);
        positions=place(d,positions,d->labels[1],margin,folder_y,available,23);
    }
    positions=place(d,positions,d->path,margin,path_y,narrow?available:available-114,36);
    positions=place(d,positions,d->browse,margin+available-102,narrow?path_y+46:path_y,102,36);
    if(d->kind==1) {
        int offset=narrow?52:0;
        positions=place(d,positions,d->labels[2],margin,318+offset,available,23);
        positions=place(d,positions,d->filename,margin,346+offset,available,36);
        positions=place(d,positions,d->hints[1],margin,392+offset,available,42);
        positions=place(d,positions,d->labels[3],margin,442+offset,available,23);
        positions=place(d,positions,d->connections,margin,470+offset,available,224);
        positions=place(d,positions,d->labels[4],margin,518+offset,available,23);
        positions=place(d,positions,d->hash,margin,546+offset,available,36);
        positions=place(d,positions,d->hints[2],margin,594+offset,available,52);
    } else {
        int offset=narrow?52:0, start=140+offset, col=(available-32)/3;
        positions=place(d,positions,d->hints[0],margin,92+offset,available,34);
        HWND fields[]={d->parallel,d->connections,d->rate};
        for(int i=0;i<3;i++) {
            int x=wide?margin+i*(col+16):margin,y=wide?start:start+i*126;
            int field_width=wide?col:available;
            positions=place(d,positions,d->labels[i+1],x,y,field_width,25);
            positions=place(d,positions,fields[i],x,y+30,field_width,i==1?224:36);
            positions=place(d,positions,d->hints[i+1],x,y+74,field_width,42);
        }
        int schedule_y=(wide?270:530)+offset;
        positions=place(d,positions,d->schedule,margin,schedule_y,available,48);
        int time_y=schedule_y+70,two=available>=400,time_width=two?(available-16)/2:available;
        positions=place(d,positions,d->labels[4],margin,time_y,time_width,23);
        positions=place(d,positions,d->start,margin,time_y+28,time_width,36);
        positions=place(d,positions,d->labels[5],two?margin+time_width+16:margin,two?time_y:time_y+90,time_width,23);
        positions=place(d,positions,d->end,two?margin+time_width+16:margin,two?time_y+28:time_y+118,time_width,36);
        positions=place(d,positions,d->hints[4],margin,time_y+(two?80:170),available,42);
        int proxy_y=time_y+(two?138:228);
        positions=place(d,positions,d->labels[6],margin,proxy_y,available,23);
        positions=place(d,positions,d->proxy,margin,proxy_y+28,available,36);
        positions=place(d,positions,d->hints[5],margin,proxy_y+76,available,48);
        positions=place(d,positions,d->clipboard,margin,proxy_y+136,available,48);
    }
    d->layouting=0;
}

static void layout_dialog(Dialog *d) {
    if(!d->pane||d->layouting||!d->ready)return;
    RECT client;GetClientRect(d->window,&client);if(client.right<=0||client.bottom<=0)return;
    int width=MulDiv(client.right,96,(int)d->dpi), narrow=d->kind==1&&width<480;
    d->header_height=dp(d,client.bottom<dp(d,520)?86:104);
    d->footer_height=dp(d,narrow?132:80);
    int top=max_i(d->header_height,client.bottom-d->footer_height), footer_y=top;
    d->layouting=1;
    SetWindowPos(d->pane,NULL,0,d->header_height,client.right,max_i(1,top-d->header_height),SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOREDRAW);
    int margin=dp(d,24), gap=dp(d,10), height=dp(d,38), button_y=footer_y+dp(d,21);
    if(narrow) {
        int half=(client.right-margin*2-gap)/2;
        SetWindowPos(d->primary,NULL,margin,footer_y+dp(d,14),client.right-margin*2,height,SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOREDRAW);
        SetWindowPos(d->cancel,NULL,margin,footer_y+dp(d,64),half,height,SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOREDRAW);
        SetWindowPos(d->secondary,NULL,margin+half+gap,footer_y+dp(d,64),half,height,SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOREDRAW);
    } else {
        SetWindowPos(d->cancel,NULL,margin,button_y,dp(d,90),height,SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOREDRAW);
        int primary_width=dp(d,d->kind==1?144:150);
        SetWindowPos(d->primary,NULL,client.right-margin-primary_width,button_y,primary_width,height,SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOREDRAW);
        if(d->secondary)SetWindowPos(d->secondary,NULL,client.right-margin-primary_width-gap-dp(d,126),button_y,dp(d,126),height,SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOREDRAW);
    }
    d->layouting=0;
    layout_form(d);reveal_focus(d);RedrawWindow(d->window,NULL,NULL,RDW_INVALIDATE|RDW_ERASE|RDW_ALLCHILDREN);
}

static void message(Dialog *d,const wchar_t *body,const wchar_t *title,UINT flags) { MessageBoxW(d->window,body,title,MB_OK|flags); }

static int ensure_folder(Dialog *d,const wchar_t *path) {
    if(!*path) { message(d,L"Choose a folder for downloaded files.",L"Download folder",MB_ICONWARNING);SetFocus(d->path);return 0; }
    int result=SHCreateDirectoryExW(d->window,path,NULL);DWORD attributes=GetFileAttributesW(path);
    if((result==ERROR_SUCCESS||result==ERROR_ALREADY_EXISTS||result==ERROR_FILE_EXISTS)&&attributes!=INVALID_FILE_ATTRIBUTES&&(attributes&FILE_ATTRIBUTE_DIRECTORY))return 1;
    message(d,L"The download folder could not be created or opened. Choose a folder you can write to.",L"Download folder",MB_ICONERROR);SetFocus(d->path);return 0;
}

static int numeric(HWND window,int low,int high,int *value) {
    wchar_t text[32],*end=NULL;GetWindowTextW(window,text,32);long result=wcstol(text,&end,10);
    if(!*text||*end||result<low||result>high)return 0;
    *value=(int)result;return 1;
}

static int parse_time(HWND window,int *minute) {
    wchar_t value[32],tail=0;int hour=0,min=0;GetWindowTextW(window,value,32);
    if(swscanf(value,L"%d:%d%lc",&hour,&min,&tail)!=2||hour<0||hour>23||min<0||min>59)return 0;
    *minute=hour*60+min;return 1;
}

static void browse(Dialog *d) {
    IFileDialog *dialog=NULL;
    if(FAILED(CoCreateInstance(&CLSID_FileOpenDialog,NULL,CLSCTX_INPROC_SERVER,&IID_IFileDialog,(void **)&dialog))) {
        message(d,L"Windows could not open the folder picker. You can type a folder path directly.",L"Choose folder",MB_ICONINFORMATION);return;
    }
    DWORD options=0;IFileDialog_GetOptions(dialog,&options);
    IFileDialog_SetOptions(dialog,options|FOS_PICKFOLDERS|FOS_FORCEFILESYSTEM|FOS_PATHMUSTEXIST);IFileDialog_SetTitle(dialog,L"Choose download folder");
    wchar_t current[DD_PATH_LEN];GetWindowTextW(d->path,current,DD_PATH_LEN);IShellItem *folder=NULL;
    if(SUCCEEDED(SHCreateItemFromParsingName(current,NULL,&IID_IShellItem,(void **)&folder))) { IFileDialog_SetFolder(dialog,folder);IShellItem_Release(folder); }
    if(SUCCEEDED(IFileDialog_Show(dialog,d->window))) {
        IShellItem *item=NULL;
        if(SUCCEEDED(IFileDialog_GetResult(dialog,&item))) {
            PWSTR path=NULL;
            if(SUCCEEDED(IShellItem_GetDisplayName(item,SIGDN_FILESYSPATH,&path))) { SetWindowTextW(d->path,path);CoTaskMemFree(path); }
            IShellItem_Release(item);
        }
    }
    IFileDialog_Release(dialog);
}

static void notice(Dialog *d,const wchar_t *value) {
    if(d->notice&&d->notice_count) { wcsncpy(d->notice,value,d->notice_count-1);d->notice[d->notice_count-1]=0; }
}

static void accept(Dialog *d,int start_now) {
    wchar_t path[DD_PATH_LEN];GetWindowTextW(d->path,path,DD_PATH_LEN);
    size_t length=wcslen(path);while(length&&(path[length-1]==L' '||path[length-1]==L'\r'||path[length-1]==L'\n'))path[--length]=0;
    if(!ensure_folder(d,path))return;
    if(d->kind==1) {
        int count=GetWindowTextLengthW(d->url);
        if(count<1) { message(d,L"Paste a direct HTTP or HTTPS link to the file you want to download.",L"Add downloads",MB_ICONINFORMATION);SetFocus(d->url);return; }
        wchar_t *urls=calloc((size_t)count+2,sizeof(wchar_t));if(!urls) { message(d,L"There is not enough memory to read these links. Try fewer links at a time.",L"Add downloads",MB_ICONERROR);return; }
        GetWindowTextW(d->url,urls,count+1);int valid=0;wchar_t *cursor=urls;
        while(*cursor) {
            while(*cursor==L'\r'||*cursor==L'\n'||*cursor==L' '||*cursor==L'\t')cursor++;
            if(!*cursor)break;
            wchar_t *end=cursor;while(*end&&*end!=L'\r'&&*end!=L'\n')end++;
            wchar_t saved=*end;*end=0;wchar_t *trim=end;while(trim>cursor&&(trim[-1]==L' '||trim[-1]==L'\t'))*--trim=0;
            if((_wcsnicmp(cursor,L"http://",7)&&_wcsnicmp(cursor,L"https://",8))||wcslen(cursor)>=DD_URL_LEN||wcschr(cursor,L' ')||wcschr(cursor,L'\t')) {
                free(urls);message(d,L"Each line must contain one complete HTTP or HTTPS URL, without spaces. Check the links and try again.",L"Check download links",MB_ICONWARNING);SetFocus(d->url);return;
            }
            valid++;if(!saved)break;cursor=end+1;
        }
        free(urls);if(!valid) { message(d,L"Paste at least one complete HTTP or HTTPS link.",L"Add downloads",MB_ICONINFORMATION);SetFocus(d->url);return; }
        DDAddOptions options={0};
        int connection=(int)SendMessageW(d->connections,CB_GETCURSEL,0,0);
        if(connection<0||connection>DD_MAX_SEGMENTS) {
            message(d,L"Choose the default connection count or a value from 1 to 8.",L"Connections",MB_ICONWARNING);
            SetFocus(d->connections);
            return;
        }
        options.connections=connection;
        GetWindowTextW(d->hash,options.expected_hash,DD_HASH_LEN);
        size_t hash_length=wcslen(options.expected_hash);
        if(hash_length) {
            int hash_valid=hash_length==32||hash_length==64;
            for(size_t i=0;i<hash_length;i++) {
                wchar_t c=options.expected_hash[i];
                if(!((c>=L'0'&&c<=L'9')||(c>=L'a'&&c<=L'f')||(c>=L'A'&&c<=L'F')))hash_valid=0;
            }
            if(valid!=1||!hash_valid) {
                message(d,L"For one link, enter 32 hexadecimal characters for MD5 or 64 for SHA-256. Leave this field empty to skip verification.",L"Expected checksum",MB_ICONWARNING);
                SetFocus(d->hash);
                return;
            }
        }
        wchar_t filename[DD_NAME_LEN];GetWindowTextW(d->filename,filename,DD_NAME_LEN);
        if(filename[0]) {
            if(valid>1) { message(d,L"A custom file name can be used for one download at a time. Leave File name empty when adding several links.",L"File name",MB_ICONINFORMATION);SetFocus(d->filename);return; }
            size_t size=wcslen(filename);
            if(wcspbrk(filename,L"\\/:*?\"<>|")||!wcscmp(filename,L".")||!wcscmp(filename,L"..")||filename[size-1]==L'.'||filename[size-1]==L' ') {
                message(d,L"Enter a file name without \\ / : * ? \" < > | characters or a trailing dot or space.",L"Check file name",MB_ICONWARNING);SetFocus(d->filename);return;
            }
            if(length+size+2>=DD_PATH_LEN-100) { message(d,L"This folder and file name are too long. Choose a shorter name or folder path.",L"Check file name",MB_ICONWARNING);SetFocus(d->filename);return; }
            if(path[length-1]!=L'\\'&&path[length-1]!=L'/')wcscat(path,L"\\");
            wcscat(path,filename);
        }
        urls=calloc((size_t)count+2,sizeof(wchar_t));if(!urls)return;
        GetWindowTextW(d->url,urls,count+1);cursor=urls;int added=0,failed=0;wchar_t first_error[DD_ERROR_LEN]=L"";
        while(*cursor) {
            while(*cursor==L'\r'||*cursor==L'\n'||*cursor==L' '||*cursor==L'\t')cursor++;
            if(!*cursor)break;
            wchar_t *end=cursor;while(*end&&*end!=L'\r'&&*end!=L'\n')end++;
            wchar_t saved=*end;*end=0;wchar_t *trim=end;while(trim>cursor&&(trim[-1]==L' '||trim[-1]==L'\t'))*--trim=0;
            wchar_t error[DD_ERROR_LEN]=L"";
            if(dd_add_ex(cursor,path,start_now,&options,error,DD_ERROR_LEN))added++;
            else { failed++;if(!first_error[0])wcsncpy(first_error,error,DD_ERROR_LEN-1); }
            if(!saved)break;
            cursor=end+1;
        }
        free(urls);
        if(failed) {
            wchar_t body[DD_ERROR_LEN+160];swprintf(body,DD_ERROR_LEN+160,L"%d download%ls added; %d could not be added.\n\n%ls",added,added==1?L"":L"s",failed,first_error[0]?first_error:L"Check the link and available space, then try again.");
            message(d,body,L"Download results",MB_ICONWARNING);if(!added)return;
        }
        wchar_t result[256];swprintf(result,256,L"%d download%ls %ls",added,added==1?L"":L"s",start_now?L"added":L"added paused; choose Resume to start");notice(d,result);
    } else {
        DDSettings settings=d->settings;wcsncpy(settings.download_dir,path,DD_PATH_LEN-1);settings.download_dir[DD_PATH_LEN-1]=0;
        int parallel_valid=numeric(d->parallel,1,8,&settings.max_parallel);
        int rate_valid=numeric(d->rate,0,1048576,&settings.speed_limit_kbps);
        if(!parallel_valid||!rate_valid) {
            message(d,L"Use 1–8 simultaneous downloads and a speed limit from 0 to 1,048,576 KiB/s. Enter 0 for unlimited speed.",L"Check transfer settings",MB_ICONWARNING);
            SetFocus(parallel_valid?d->rate:d->parallel);return;
        }
        int connection=(int)SendMessageW(d->connections,CB_GETCURSEL,0,0);
        if(connection<0||connection>7) { message(d,L"Choose from 1 to 8 connections per file.",L"Connections per file",MB_ICONWARNING);SetFocus(d->connections);return; }
        settings.connections=connection+1;settings.schedule_enabled=SendMessageW(d->schedule,BM_GETCHECK,0,0)==BST_CHECKED;
        int start_valid=parse_time(d->start,&settings.schedule_start_minute);
        int end_valid=parse_time(d->end,&settings.schedule_end_minute);
        if(!start_valid||!end_valid) {
            message(d,L"Enter times as HH:MM using the 24-hour clock, for example 22:00 and 06:00.",L"Check schedule times",MB_ICONWARNING);
            SetFocus(start_valid?d->end:d->start);return;
        }
        if(settings.schedule_enabled&&settings.schedule_start_minute==settings.schedule_end_minute) {
            message(d,L"The schedule start and stop times must be different. Turn the schedule off to allow transfers all day.",L"Check schedule times",MB_ICONWARNING);return;
        }
        GetWindowTextW(d->proxy,settings.proxy,DD_PROXY_LEN);
        settings.clipboard_monitor=SendMessageW(d->clipboard,BM_GETCHECK,0,0)==BST_CHECKED;
        if(!dd_proxy_valid(settings.proxy)) {
            message(d,L"Enter an HTTP proxy as host:port, optionally prefixed with http://. Leave it empty for Windows proxy discovery. Credentials and SOCKS proxies are not supported.",L"Check proxy",MB_ICONWARNING);
            SetFocus(d->proxy);
            return;
        }
        dd_set_settings(&settings);notice(d,L"Settings saved");
    }
    d->accepted=1;DestroyWindow(d->window);
}

static void create_form(Dialog *d) {
    if(d->kind==1) {
        d->labels[0]=label(d,L"Download URLs",FONT_STRONG);d->url=edit(d,D_URL,ES_MULTILINE|ES_AUTOVSCROLL|ES_WANTRETURN|WS_VSCROLL,32767);
        d->hints[0]=label(d,L"One direct HTTP or HTTPS link per line. Ctrl+Enter starts the download.",FONT_SMALL);
        d->labels[1]=label(d,L"Save to folder",FONT_STRONG);
    } else d->labels[0]=label(d,L"Download folder",FONT_STRONG);
    d->path=edit(d,D_PATH,ES_AUTOHSCROLL,DD_PATH_LEN-1);SetWindowTextW(d->path,d->settings.download_dir);
    d->browse=button(d,d->pane,L"Browse…",D_BROWSE);
    if(d->kind==1) {
        d->labels[2]=label(d,L"File name (optional, single link)",FONT_STRONG);d->filename=edit(d,D_FILENAME,ES_AUTOHSCROLL,DD_NAME_LEN-1);
        SendMessageW(d->filename,EM_SETCUEBANNER,TRUE,(LPARAM)L"Use the server or URL file name");
        d->hints[1]=label(d,L"Leave empty to prefer the server file name, then the URL. Existing files are kept.",FONT_SMALL);
        d->labels[3]=label(d,L"Connections for these downloads",FONT_STRONG);
        d->connections=control(d,d->pane,L"COMBOBOX",L"",WS_TABSTOP|CBS_DROPDOWNLIST|WS_VSCROLL,D_CONNECTIONS,FONT_BODY);
        SetWindowTheme(d->connections,L"Explorer",NULL);
        SendMessageW(d->connections,CB_SETITEMHEIGHT,(WPARAM)-1,dp(d,30));
        SendMessageW(d->connections,CB_ADDSTRING,0,(LPARAM)L"Use global default");
        for(int i=1;i<=DD_MAX_SEGMENTS;i++) {
            wchar_t value[32];
            swprintf(value,32,L"%d",i);
            SendMessageW(d->connections,CB_ADDSTRING,0,(LPARAM)value);
        }
        SendMessageW(d->connections,CB_SETCURSEL,0,0);
        d->labels[4]=label(d,L"Expected MD5 or SHA-256 (optional, single link)",FONT_STRONG);
        d->hash=edit(d,D_HASH,ES_AUTOHSCROLL,DD_HASH_LEN-1);
        d->hints[2]=label(d,L"Use a trusted published checksum. Delta verifies the complete file before saving it to its destination.",FONT_SMALL);
        if(d->initial_url)SetWindowTextW(d->url,d->initial_url);
        else if(OpenClipboard(d->window)) {
            HGLOBAL memory=GetClipboardData(CF_UNICODETEXT);
            if(memory) {
                const wchar_t *value=GlobalLock(memory);
                size_t capacity=GlobalSize(memory)/sizeof(wchar_t);
                if(value) {
                    const wchar_t *end=wmemchr(value,0,capacity);
                    if(end&&end-value<32767&&(!_wcsnicmp(value,L"https://",8)||!_wcsnicmp(value,L"http://",7)))SetWindowTextW(d->url,value);
                    GlobalUnlock(memory);
                }
            }
            CloseClipboard();
        }
    } else {
        d->hints[0]=label(d,L"The destination used for new transfers. Existing downloads keep their saved paths.",FONT_SMALL);
        d->labels[1]=label(d,L"Simultaneous downloads",FONT_STRONG);d->parallel=edit(d,D_PARALLEL,ES_NUMBER|ES_AUTOHSCROLL,2);
        d->hints[1]=label(d,L"1–8 active files",FONT_SMALL);
        d->labels[2]=label(d,L"Connections per file",FONT_STRONG);d->connections=control(d,d->pane,L"COMBOBOX",L"",WS_TABSTOP|CBS_DROPDOWNLIST|WS_VSCROLL,D_CONNECTIONS,FONT_BODY);
        SetWindowTheme(d->connections,L"Explorer",NULL);
        SendMessageW(d->connections,CB_SETITEMHEIGHT,(WPARAM)-1,dp(d,30));
        d->hints[2]=label(d,L"Used for new transfers",FONT_SMALL);
        d->labels[3]=label(d,L"Speed limit (KiB/s)",FONT_STRONG);d->rate=edit(d,D_RATE,ES_NUMBER|ES_AUTOHSCROLL,7);
        d->hints[3]=label(d,L"0 = unlimited, shared by all files",FONT_SMALL);
        d->schedule=control(d,d->pane,L"BUTTON",L"Run queued downloads on a daily schedule",WS_TABSTOP|BS_AUTOCHECKBOX|BS_NOTIFY|BS_MULTILINE,D_SCHEDULE,FONT_BODY);
        SetWindowSubclass(d->schedule,checkbox_proc,1,(DWORD_PTR)d);
        d->labels[4]=label(d,L"Start at",FONT_STRONG);d->start=edit(d,D_START,ES_AUTOHSCROLL,5);
        d->labels[5]=label(d,L"Stop at",FONT_STRONG);d->end=edit(d,D_END,ES_AUTOHSCROLL,5);
        d->hints[4]=label(d,L"Local time, 24-hour clock. Overnight schedules are supported.",FONT_SMALL);
        d->labels[6]=label(d,L"HTTP proxy (optional)",FONT_STRONG);
        d->proxy=edit(d,D_PROXY,ES_AUTOHSCROLL,DD_PROXY_LEN-1);
        SetWindowTextW(d->proxy,d->settings.proxy);
        SendMessageW(d->proxy,EM_SETCUEBANNER,TRUE,(LPARAM)L"proxy.example.com:8080");
        d->hints[5]=label(d,L"Blank uses Windows proxy discovery. HTTP proxies only; no credentials or SOCKS. Applies to the next request.",FONT_SMALL);
        d->clipboard=control(d,d->pane,L"BUTTON",L"Offer copied HTTP or HTTPS links while Delta is open",WS_TABSTOP|BS_AUTOCHECKBOX|BS_NOTIFY|BS_MULTILINE,D_CLIPBOARD,FONT_BODY);
        SetWindowSubclass(d->clipboard,checkbox_proc,1,(DWORD_PTR)d);
        SendMessageW(d->clipboard,BM_SETCHECK,d->settings.clipboard_monitor?BST_CHECKED:BST_UNCHECKED,0);
        wchar_t value[64];swprintf(value,64,L"%d",d->settings.max_parallel);SetWindowTextW(d->parallel,value);
        swprintf(value,64,L"%d",d->settings.speed_limit_kbps);SetWindowTextW(d->rate,value);
        for(int i=1;i<=8;i++) { swprintf(value,64,L"%d",i);SendMessageW(d->connections,CB_ADDSTRING,0,(LPARAM)value); }
        SendMessageW(d->connections,CB_SETCURSEL,clamp_i(d->settings.connections-1,0,7),0);
        SendMessageW(d->schedule,BM_SETCHECK,d->settings.schedule_enabled?BST_CHECKED:BST_UNCHECKED,0);
        swprintf(value,64,L"%02d:%02d",d->settings.schedule_start_minute/60,d->settings.schedule_start_minute%60);SetWindowTextW(d->start,value);
        swprintf(value,64,L"%02d:%02d",d->settings.schedule_end_minute/60,d->settings.schedule_end_minute%60);SetWindowTextW(d->end,value);
        EnableWindow(d->start,d->settings.schedule_enabled);EnableWindow(d->end,d->settings.schedule_enabled);
    }
}

static LRESULT colors(Dialog *d,HDC dc,HWND child) {
    int edit_child=child==d->url||child==d->path||child==d->filename||child==d->parallel||child==d->rate||child==d->start||child==d->end||child==d->connections||child==d->hash||child==d->proxy;
    wchar_t class_name[32]=L"";GetClassNameW(child,class_name,32);
    if(!_wcsicmp(class_name,L"ComboLBox"))edit_child=1;
    int hint=0;for(int i=0;i<8;i++)if(child==d->hints[i])hint=1;
    int enabled=IsWindowEnabled(child);
    SetTextColor(dc,enabled&&!hint?INK:MUTED);SetBkColor(dc,edit_child&&enabled?EDIT_BG:BG);SetBkMode(dc,OPAQUE);
    return (LRESULT)(edit_child&&enabled?d->edit_brush:d->bg_brush);
}

static LRESULT CALLBACK form_proc(HWND window,UINT message_id,WPARAM wp,LPARAM lp) {
    Dialog *d=(Dialog *)GetWindowLongPtrW(window,GWLP_USERDATA);
    if(message_id==WM_NCCREATE) { d=((CREATESTRUCTW *)lp)->lpCreateParams;d->pane=window;SetWindowLongPtrW(window,GWLP_USERDATA,(LONG_PTR)d); }
    if(!d)return DefWindowProcW(window,message_id,wp,lp);
    switch(message_id) {
        case WM_SIZE:layout_form(d);return 0;
        case WM_VSCROLL: {
            SCROLLINFO info={.cbSize=sizeof(info),.fMask=SIF_ALL};GetScrollInfo(window,SB_VERT,&info);int target=d->scroll;
            switch(LOWORD(wp)) {
                case SB_LINEUP:target-=dp(d,30);break;case SB_LINEDOWN:target+=dp(d,30);break;
                case SB_PAGEUP:target-=max_i(dp(d,30),(int)info.nPage-dp(d,30));break;
                case SB_PAGEDOWN:target+=max_i(dp(d,30),(int)info.nPage-dp(d,30));break;
                case SB_THUMBTRACK:case SB_THUMBPOSITION:target=info.nTrackPos;break;
                case SB_TOP:target=0;break;case SB_BOTTOM:target=d->content_height;break;
            }
            scroll_to(d,target);return 0;
        }
        case WM_MOUSEWHEEL: {
            d->wheel_remainder+=GET_WHEEL_DELTA_WPARAM(wp);int notches=d->wheel_remainder/WHEEL_DELTA;d->wheel_remainder%=WHEEL_DELTA;
            if(notches)scroll_to(d,d->scroll-notches*dp(d,80));
            return 0;
        }
        case WM_COMMAND:return SendMessageW(d->window,WM_COMMAND,wp,lp);
        case WM_DRAWITEM:draw_button(d,(DRAWITEMSTRUCT *)lp);return TRUE;
        case WM_CTLCOLORSTATIC:case WM_CTLCOLOREDIT:case WM_CTLCOLORLISTBOX:case WM_CTLCOLORBTN:return colors(d,(HDC)wp,(HWND)lp);
        case WM_ERASEBKGND:return 1;
        case WM_PAINT: { PAINTSTRUCT paint;HDC dc=BeginPaint(window,&paint);fill(dc,paint.rcPaint,d->bg_brush);EndPaint(window,&paint);return 0; }
    }
    return DefWindowProcW(window,message_id,wp,lp);
}

static LRESULT CALLBACK dialog_proc(HWND window,UINT message_id,WPARAM wp,LPARAM lp) {
    Dialog *d=(Dialog *)GetWindowLongPtrW(window,GWLP_USERDATA);
    if(message_id==WM_NCCREATE) { d=((CREATESTRUCTW *)lp)->lpCreateParams;d->window=window;SetWindowLongPtrW(window,GWLP_USERDATA,(LONG_PTR)d); }
    if(!d)return DefWindowProcW(window,message_id,wp,lp);
    switch(message_id) {
        case WM_CREATE: {
            UINT dpi=window_dpi(window);if(dpi)d->dpi=dpi;create_fonts(d);
            BOOL dark=FALSE;DwmSetWindowAttribute(window,20,&dark,sizeof(dark));
            COLORREF caption=HEADER_BOTTOM;DwmSetWindowAttribute(window,35,&caption,sizeof(caption));
            COLORREF caption_text=INK;DwmSetWindowAttribute(window,36,&caption_text,sizeof(caption_text));
            COLORREF caption_border=RGB(177,112,193);DwmSetWindowAttribute(window,34,&caption_border,sizeof(caption_border));
            d->pane=CreateWindowExW(WS_EX_CONTROLPARENT,FORM_CLASS,L"Download form",WS_CHILD|WS_VISIBLE|WS_CLIPCHILDREN|WS_VSCROLL,0,0,0,0,window,NULL,d->instance,d);
            if(!d->pane) { d->creation_failed=1;return -1; }
            SetWindowTheme(d->pane,L"Explorer",NULL);
            create_form(d);d->cancel=button(d,window,L"Cancel",IDCANCEL);
            if(d->kind==1)d->secondary=button(d,window,L"Add paused",D_ADD_PAUSED);
            d->primary=button(d,window,d->kind==1?L"Download now":L"Save settings",IDOK);
            if(!d->path||!d->browse||!d->primary||!d->cancel||
               (d->kind==1&&(!d->url||!d->filename||!d->secondary||!d->hash||!d->connections))||
               (d->kind==2&&(!d->parallel||!d->connections||!d->rate||!d->schedule||!d->start||!d->end||!d->proxy||!d->clipboard))) {
                d->creation_failed=1;return -1;
            }
            d->ready=1;layout_dialog(d);return 0;
        }
        case WM_SIZE:if(wp!=SIZE_MINIMIZED)layout_dialog(d);return 0;
        case WM_GETMINMAXINFO: {
            RECT work=work_area(window,NULL),minimum={0,0,dp(d,380),dp(d,360)};
            adjust_bounds(&minimum,(DWORD)GetWindowLongPtrW(window,GWL_STYLE),(DWORD)GetWindowLongPtrW(window,GWL_EXSTYLE),d->dpi);
            MINMAXINFO *info=(MINMAXINFO *)lp;info->ptMinTrackSize.x=min_i(minimum.right-minimum.left,work.right-work.left-16);info->ptMinTrackSize.y=min_i(minimum.bottom-minimum.top,work.bottom-work.top-16);return 0;
        }
        case WM_DPICHANGED: {
            UINT old=d->dpi;d->dpi=HIWORD(wp);d->scroll=MulDiv(d->scroll,(int)d->dpi,(int)old);create_fonts(d);
            if(d->connections)SendMessageW(d->connections,CB_SETITEMHEIGHT,(WPARAM)-1,dp(d,30));
            RECT bounds=*(RECT *)lp;clamp_bounds(&bounds,work_area(window,&bounds));SetWindowPos(window,NULL,bounds.left,bounds.top,bounds.right-bounds.left,bounds.bottom-bounds.top,SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOREDRAW);
            layout_dialog(d);RedrawWindow(window,NULL,NULL,RDW_INVALIDATE|RDW_ALLCHILDREN);return 0;
        }
        case WM_COMMAND:
            if(HIWORD(wp)==BN_CLICKED||HIWORD(wp)==0) {
                switch(LOWORD(wp)) {
                    case IDOK:accept(d,1);return 0;case D_ADD_PAUSED:accept(d,0);return 0;
                    case IDCANCEL:DestroyWindow(window);return 0;case D_BROWSE:browse(d);return 0;
                    case D_SCHEDULE: { int enabled=SendMessageW(d->schedule,BM_GETCHECK,0,0)==BST_CHECKED;EnableWindow(d->start,enabled);EnableWindow(d->end,enabled);return 0; }
                }
            }
            break;
        case WM_DRAWITEM:draw_button(d,(DRAWITEMSTRUCT *)lp);return TRUE;
        case WM_CTLCOLORSTATIC:case WM_CTLCOLOREDIT:case WM_CTLCOLORLISTBOX:case WM_CTLCOLORBTN:return colors(d,(HDC)wp,(HWND)lp);
        case WM_ERASEBKGND:return 1;
        case WM_PAINT: {
            PAINTSTRUCT paint;HDC dc=BeginPaint(window,&paint);int saved=SaveDC(dc);RECT client;GetClientRect(window,&client);fill(dc,paint.rcPaint,d->bg_brush);
            RECT header={0,0,client.right,d->header_height},footer={0,client.bottom-d->footer_height,client.right,client.bottom};
            gradient(dc,header,HEADER_TOP,HEADER_BOTTOM);gradient(dc,footer,FOOTER_TOP,FOOTER_BOTTOM);
            RECT title={dp(d,24),dp(d,18),client.right-dp(d,24),dp(d,50)};
            draw_text(dc,d->title,INK,d->kind==1?L"Add downloads":L"Transfer settings",title,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS);
            RECT subtitle={dp(d,24),dp(d,57),client.right-dp(d,24),d->header_height-dp(d,6)};
            draw_text(dc,d->small,MUTED,d->kind==1?L"Direct links. Your destination. Full control.":L"Choose defaults for your next transfers.",subtitle,DT_SINGLELINE|DT_END_ELLIPSIS);
            stroke(dc,0,d->header_height-1,client.right,d->header_height-1,LINE);stroke(dc,0,client.bottom-d->footer_height,client.right,client.bottom-d->footer_height,LINE);
            int x=client.right-dp(d,38),y=dp(d,33),size=dp(d,12),inset=dp(d,4);
            POINT star[8]={{x,y-size},{x+inset,y-inset},{x+size,y},{x+inset,y+inset},{x,y+size},{x-inset,y+inset},{x-size,y},{x-inset,y-inset}};
            HBRUSH mark=CreateSolidBrush(RGB(152,240,211));HPEN outline=CreatePen(PS_SOLID,max_i(1,dp(d,1)),INK);
            SelectObject(dc,mark);SelectObject(dc,outline);Polygon(dc,star,8);
            SelectObject(dc,GetStockObject(NULL_BRUSH));SelectObject(dc,GetStockObject(NULL_PEN));DeleteObject(mark);DeleteObject(outline);
            RestoreDC(dc,saved);EndPaint(window,&paint);return 0;
        }
        case WM_CLOSE:DestroyWindow(window);return 0;
        case DM_GETDEFID:return MAKELRESULT(IDOK,DC_HASDEFID);
        case WM_DESTROY:d->done=1;return 0;
    }
    return DefWindowProcW(window,message_id,wp,lp);
}

int dd_dialog_show_prefilled(HWND owner,HINSTANCE instance,int kind,const wchar_t *initial_url,wchar_t *notice_text,size_t notice_count) {
    if(kind!=1&&kind!=2)return 0;
    Dialog d={0};d.initial_url=initial_url;d.owner=owner;d.instance=instance;d.kind=kind;d.dpi=window_dpi(owner);if(!d.dpi)d.dpi=96;
    d.notice=notice_text;d.notice_count=notice_count;dd_get_settings(&d.settings);
    d.bg_brush=CreateSolidBrush(BG);d.edit_brush=CreateSolidBrush(EDIT_BG);
    HRESULT initialized=CoInitializeEx(NULL,COINIT_APARTMENTTHREADED);
    WNDCLASSEXW cls={.cbSize=sizeof(cls),.lpfnWndProc=dialog_proc,.hInstance=instance,.hCursor=LoadCursorW(NULL,IDC_ARROW),.lpszClassName=DIALOG_CLASS};RegisterClassExW(&cls);
    cls.lpfnWndProc=form_proc;cls.lpszClassName=FORM_CLASS;RegisterClassExW(&cls);
    DWORD style=WS_POPUP|WS_CAPTION|WS_SYSMENU|WS_THICKFRAME|WS_MAXIMIZEBOX|WS_CLIPCHILDREN;
    DWORD extended=WS_EX_DLGMODALFRAME|WS_EX_CONTROLPARENT;
    RECT bounds={0,0,dp(&d,700),dp(&d,kind==1?636:672)};adjust_bounds(&bounds,style,extended,d.dpi);
    RECT parent,work=work_area(owner,NULL);if(!GetWindowRect(owner,&parent))parent=work;
    OffsetRect(&bounds,parent.left+(parent.right-parent.left-(bounds.right-bounds.left))/2-bounds.left,parent.top+(parent.bottom-parent.top-(bounds.bottom-bounds.top))/2-bounds.top);
    clamp_bounds(&bounds,work);HWND previous_focus=GetFocus();int owner_enabled=IsWindowEnabled(owner);
    HWND window=CreateWindowExW(extended,DIALOG_CLASS,kind==1?L"Add downloads — Delta Downloader":L"Settings — Delta Downloader",style,bounds.left,bounds.top,bounds.right-bounds.left,bounds.bottom-bounds.top,owner,NULL,instance,&d);
    if(window) {
        if(owner_enabled)EnableWindow(owner,FALSE);
        layout_dialog(&d);ShowWindow(window,SW_SHOW);RedrawWindow(window,NULL,NULL,RDW_INVALIDATE|RDW_ERASE|RDW_ALLCHILDREN|RDW_UPDATENOW);SetFocus(kind==1?d.url:d.path);
        HWND last_focus=GetFocus();
        MSG message_info;
        while(!d.done) {
            int result=GetMessageW(&message_info,NULL,0,0);
            if(result<=0) { if(IsWindow(window))DestroyWindow(window);if(result==0)PostQuitMessage((int)message_info.wParam);break; }
            if(message_info.message==WM_KEYDOWN&&message_info.wParam==VK_ESCAPE) {
                if(d.connections&&SendMessageW(d.connections,CB_GETDROPPEDSTATE,0,0))SendMessageW(d.connections,CB_SHOWDROPDOWN,FALSE,0);
                else DestroyWindow(window);
                continue;
            }
            if(message_info.message==WM_KEYDOWN&&message_info.wParam==VK_RETURN&&GetKeyState(VK_CONTROL)<0) { accept(&d,1);continue; }
            if(!IsDialogMessageW(window,&message_info)) { TranslateMessage(&message_info);DispatchMessageW(&message_info); }
            if(!d.done&&GetFocus()!=last_focus) { reveal_focus(&d);last_focus=GetFocus(); }
        }
        if(owner_enabled)EnableWindow(owner,TRUE);
        if(IsWindow(owner))SetActiveWindow(owner);
        if(IsWindow(previous_focus))SetFocus(previous_focus);
    } else MessageBoxW(owner,d.creation_failed?L"Windows could not create all dialog fields. Close any unused windows and try again.":L"Windows could not open this dialog. Please try again.",L"Delta Downloader",MB_OK|MB_ICONERROR);
    if(d.body)DeleteObject(d.body);
    if(d.small)DeleteObject(d.small);
    if(d.strong)DeleteObject(d.strong);
    if(d.title)DeleteObject(d.title);
    DeleteObject(d.bg_brush);DeleteObject(d.edit_brush);if(SUCCEEDED(initialized))CoUninitialize();return d.accepted;
}

int dd_dialog_show(HWND owner,HINSTANCE instance,int kind,wchar_t *notice_text,size_t notice_count) {
    return dd_dialog_show_prefilled(owner,instance,kind,NULL,notice_text,notice_count);
}
