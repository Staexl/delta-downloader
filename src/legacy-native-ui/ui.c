/*
 * THESIS: The approved Pop Concert stage carries real native downloads.
 * OWN-WORLD: Glossy blush, plum type, mint/lilac fills and original chibi art.
 * STORY: Dance with the stage, select a real file, and control its recovery.
 * FIRST VIEWPORT: Puffy wordmark, native task bar, broad animated concert,
 * floating real transfer and paged dock; full ledger and inspector expand below.
 * FORM: Owner-approved one-to-one Pop Concert, adapted to native Windows chrome.
 * Motion is isolated Direct2D at a 60 Hz scheduling target; engine snapshots are
 * independent. No synthetic history or simulated transfer measurements appear.
 */
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include "delta.h"
#include "motion.h"
#include "transfer_rate.h"
#include "dialogs.h"
#include "theme_bitmap.h"
#include "features.h"
#include <dwmapi.h>
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <uxtheme.h>
#include <wchar.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif
#define DD_CLASS L"DeltaDownloaderWindow"
#define DD_DIALOG_CLASS L"DeltaDownloaderDialog"
#define ID_ADD 101
#define ID_RESUME 102
#define ID_PAUSE 103
#define ID_FOLDER 104
#define ID_REMOVE 105
#define ID_SETTINGS 106
#define ID_SEARCH 107
#define ID_LIST 108
#define ID_CATEGORY 109
#define ID_ABOUT 110
#define ID_EMPTY_ADD 111
#define ID_OPEN 112
#define ID_COPY 113
#define ID_RESUME_ALL 114
#define ID_PAUSE_ALL 115
#define ID_MOTION 116
#define ID_LIBRARY 117
#define ID_REPLAY 118
#define ID_DECK_PREV 119
#define ID_DECK_NEXT 120
#define ID_TEMPO 121
#define ID_ENERGY 122
#define ID_EXPORT 123
#define ID_IMPORT 124
#define ID_CLIPBOARD_ADD 125
#define ID_EXPORT_CSV 126
#define DD_GRAPH_POINTS 122
#define DD_GRAPH_WINDOW_MS 30000ULL
#define ID_FILTER 200
#define ID_QUEUE 301
#define ID_BROWSE 302
#define ID_SCHEDULE 303
#define ID_PATH 304
#define ID_URL 305
#define ID_PARALLEL 306
#define ID_CONNECTIONS 307
#define ID_RATE 308
#define ID_START_TIME 309
#define ID_END_TIME 310
#define ID_FILENAME 311

static const COLORREF C_BG = RGB(255,218,242);
static const COLORREF C_WHITE = RGB(255,248,254);
static const COLORREF C_INK = RGB(53,17,73);
static const COLORREF C_MUTED = RGB(111,67,129);
static const COLORREF C_LINE = RGB(211,166,224);
static const COLORREF C_ACCENT = RGB(166,77,230);
static const COLORREF C_GREEN = RGB(49,126,102);
static const COLORREF C_RED = RGB(168,36,90);
static const COLORREF C_DOCK = RGB(77,34,87);

typedef struct {
    HINSTANCE instance;
    HWND window, list, search, category, buttons[6], filters[5], about, empty_add;
    HWND detail_url, detail_path, hot_button, motion_button;
    HWND library_button,replay_button,deck_prev,deck_next,tempo,tempo_label,energy;
    DDThemeBitmap wordmark;
    int library_open,deck_page,tempo_bpm,energy_mode;
    uint32_t deck_selection;
    DDMotion *motion;
    int motion_paused, reduced_motion, modal, review_seconds;
    ULONGLONG review_started;
    HDC back_dc; HBITMAP back_bitmap, back_original; int back_w,back_h;
    HFONT body, small, title, brand, strong, dialog_title, number;
    HBRUSH white_brush, bg_brush;
    HIMAGELIST row_images;
    UINT dpi;
    int width, height, rail, filter, count, shown_count;
    int shown[DD_MAX_JOBS];
    uint32_t selected;
    DDJob jobs[DD_MAX_JOBS];
    DDRateWindow rate_windows[DD_MAX_JOBS];
    RECT table_rect, detail_rect, hero_rect;
    wchar_t search_text[256], notice[256];
    int closing, refreshing;
    HANDLE tick_stop,tick_thread;
    int row_height,header_height,compact;
    int view_width,view_height,scroll_x,scroll_y,in_layout;
    uint64_t row_signatures[DD_MAX_JOBS],hero_signature,footer_signature;
    int filter_counts[5],first_refresh;
    int scroll_previous_modal,menu_previous_modal;
    struct { ULONGLONG time; double speed; } graph[DD_GRAPH_POINTS];
    unsigned graph_begin,graph_count;
    int clipboard_registered;
    DWORD clipboard_sequence;
    wchar_t clipboard_url[DD_URL_LEN];
} UI;

static UI g;
static const wchar_t *filter_names[] = {L"All",L"Downloading",L"Queued",L"Completed",L"Paused"};
static const wchar_t *category_names[] = {L"All file types",L"Programs",L"Documents",L"Music",L"Videos",L"Archives",L"Images",L"Other"};

static int px(int value) { return MulDiv(value, (int)g.dpi, 96); }
static int max_i(int a, int b) { return a > b ? a : b; }
static int min_i(int a, int b) { return a < b ? a : b; }
static void ui_refresh(void);
static void ui_layout(void);
static void motion_sync(void);
static void dock_sync(void);
static void scroll_content(int bar,int position);
static void ensure_focus_visible(void);
static void show_add(void);
static void show_settings(void);
static void command(UINT id);
static void invalidate_content(RECT r);
static void clipboard_sync(void);
static LRESULT CALLBACK button_proc(HWND window,UINT message,WPARAM wp,LPARAM lp,UINT_PTR subclass,DWORD_PTR ref);
static LRESULT CALLBACK header_proc(HWND window,UINT message,WPARAM wp,LPARAM lp,UINT_PTR subclass,DWORD_PTR ref);
static LRESULT CALLBACK edit_proc(HWND window,UINT message,WPARAM wp,LPARAM lp,UINT_PTR subclass,DWORD_PTR ref);

static int modal_message(HWND owner,const wchar_t *body,const wchar_t *title,UINT flags){
    int previous=g.modal;g.modal=1;motion_sync();
    int result=MessageBoxW(owner,body,title,flags);
    g.modal=previous;motion_sync();return result;
}

static void fill(HDC dc, RECT r, COLORREF color) {
    HBRUSH b = CreateSolidBrush(color);
    FillRect(dc, &r, b);
    DeleteObject(b);
}

static void line(HDC dc, int x, int y, int x2, int y2, COLORREF color) {
    HPEN p = CreatePen(PS_SOLID, 1, color);
    HGDIOBJ old = SelectObject(dc, p);
    MoveToEx(dc,x,y,NULL); LineTo(dc,x2,y2);
    SelectObject(dc,old); DeleteObject(p);
}

static void rounded(HDC dc, RECT r, int radius, COLORREF color, COLORREF border) {
    HBRUSH b = CreateSolidBrush(color);
    HPEN p = CreatePen(PS_SOLID,1,border);
    HGDIOBJ ob=SelectObject(dc,b), op=SelectObject(dc,p);
    RoundRect(dc,r.left,r.top,r.right,r.bottom,radius,radius);
    SelectObject(dc,ob); SelectObject(dc,op); DeleteObject(b); DeleteObject(p);
}

static void gradient(HDC dc,RECT r,COLORREF top,COLORREF bottom){
    TRIVERTEX v[2]={{r.left,r.top,(COLOR16)(GetRValue(top)<<8),(COLOR16)(GetGValue(top)<<8),(COLOR16)(GetBValue(top)<<8),0xff00},
                   {r.right,r.bottom,(COLOR16)(GetRValue(bottom)<<8),(COLOR16)(GetGValue(bottom)<<8),(COLOR16)(GetBValue(bottom)<<8),0xff00}};
    GRADIENT_RECT mesh={0,1};GradientFill(dc,v,2,&mesh,1,GRADIENT_FILL_RECT_V);
}

static void text(HDC dc, HFONT font, COLORREF color, const wchar_t *s, RECT r, UINT flags) {
    int saved=SaveDC(dc);SelectObject(dc,font);
    SetBkMode(dc,TRANSPARENT);SetTextColor(dc,color);
    DrawTextW(dc,s,-1,&r,flags|DT_NOPREFIX);
    RestoreDC(dc,saved);
}

static void label(HDC dc, HFONT font, COLORREF color, const wchar_t *s, int x, int y, int w, int h) {
    RECT r={px(x),px(y),px(x+w),px(y+h)};
    text(dc,font,color,s,r,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS);
}

static void logo(HDC dc, int x, int y, int size, COLORREF color) {
    POINT outer[3]={{x+size/2,y},{x+size,y+size},{x,y+size}};
    POINT inner[3]={{x+size/2,y+size*43/100},{x+size*68/100,y+size*79/100},{x+size*32/100,y+size*79/100}};
    HBRUSH b=CreateSolidBrush(color), w=CreateSolidBrush(C_WHITE);
    HGDIOBJ old=SelectObject(dc,b), pen=SelectObject(dc,GetStockObject(NULL_PEN));
    Polygon(dc,outer,3); SelectObject(dc,w); Polygon(dc,inner,3);
    SelectObject(dc,old); SelectObject(dc,pen); DeleteObject(b); DeleteObject(w);
}

static void file_icon(HDC dc, RECT r, COLORREF color) {
    HPEN pen=CreatePen(PS_SOLID,max_i(1,px(1)),color);
    HGDIOBJ op=SelectObject(dc,pen), ob=SelectObject(dc,GetStockObject(NULL_BRUSH));
    int s=px(20), x=r.left, y=r.top;
    POINT points[6]={{x,y},{x+s*2/3,y},{x+s,y+s/3},{x+s,y+s*6/5},{x,y+s*6/5},{x,y}};
    Polyline(dc,points,6);
    MoveToEx(dc,x+s*2/3,y,NULL); LineTo(dc,x+s*2/3,y+s/3); LineTo(dc,x+s,y+s/3);
    SelectObject(dc,op); SelectObject(dc,ob); DeleteObject(pen);
}

static HFONT make_font(int size,int weight) {
    return CreateFontW(-px(size),0,0,0,weight,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH,L"Segoe UI");
}

static void fonts_create(void) {
    if(g.body) DeleteObject(g.body);
    if(g.small) DeleteObject(g.small);
    if(g.title) DeleteObject(g.title);
    if(g.brand) DeleteObject(g.brand);
    if(g.strong) DeleteObject(g.strong);
    if(g.dialog_title) DeleteObject(g.dialog_title);
    if(g.number) DeleteObject(g.number);
    g.body=make_font(14,FW_NORMAL); g.small=make_font(12,FW_NORMAL);
    g.title=make_font(28,FW_SEMIBOLD); g.brand=make_font(19,FW_SEMIBOLD);
    g.strong=make_font(14,FW_SEMIBOLD); g.dialog_title=make_font(23,FW_SEMIBOLD);
    g.number=make_font(38,FW_LIGHT);
}

static void set_font(HWND h,HFONT font) { SendMessageW(h,WM_SETFONT,(WPARAM)font,TRUE); }

static HWND control(HWND parent,const wchar_t *cls,const wchar_t *caption,DWORD style,int id) {
    HWND h=CreateWindowExW(0,cls,caption,WS_CHILD|WS_VISIBLE|style,0,0,0,0,parent,(HMENU)(INT_PTR)id,g.instance,NULL);
    set_font(h,g.body);
    if(!_wcsicmp(cls,L"COMBOBOX"))SetWindowTheme(h,L"Explorer",NULL);
    return h;
}

static HWND button(HWND parent,const wchar_t *caption,int id) {
    HWND h=control(parent,L"BUTTON",caption,WS_TABSTOP|BS_OWNERDRAW,id);
    SetWindowSubclass(h,button_proc,1,0);
    return h;
}

static LRESULT CALLBACK button_proc(HWND window,UINT message,WPARAM wp,LPARAM lp,UINT_PTR subclass,DWORD_PTR ref) {
    (void)ref;
    if(message==WM_ERASEBKGND)return 1;
    if(message==WM_MOUSEMOVE) {
        if(g.hot_button!=window) {
            HWND previous=g.hot_button; g.hot_button=window;
            if(previous) InvalidateRect(previous,NULL,FALSE);
            InvalidateRect(window,NULL,FALSE);
            TRACKMOUSEEVENT track={sizeof(track),TME_LEAVE,window,0}; TrackMouseEvent(&track);
        }
    } else if(message==WM_MOUSELEAVE) {
        if(g.hot_button==window) g.hot_button=NULL;
        InvalidateRect(window,NULL,FALSE);
    } else if(message==WM_NCDESTROY) {
        if(g.hot_button==window) g.hot_button=NULL;
        RemoveWindowSubclass(window,button_proc,subclass);
    }
    return DefSubclassProc(window,message,wp,lp);
}

static LRESULT CALLBACK edit_proc(HWND window,UINT message,WPARAM wp,LPARAM lp,UINT_PTR subclass,DWORD_PTR ref){
    if(message==WM_NCPAINT){
        HDC dc=GetWindowDC(window);RECT r;GetWindowRect(window,&r);OffsetRect(&r,-r.left,-r.top);
        HBRUSH b=CreateSolidBrush(GetFocus()==window?C_ACCENT:C_LINE);FrameRect(dc,&r,b);DeleteObject(b);ReleaseDC(window,dc);return 0;
    }
    if(message==WM_SETFOCUS||message==WM_KILLFOCUS){LRESULT result=DefSubclassProc(window,message,wp,lp);RedrawWindow(window,NULL,NULL,RDW_FRAME|RDW_INVALIDATE);return result;}
    if(message==WM_NCDESTROY)RemoveWindowSubclass(window,edit_proc,subclass);
    return DefSubclassProc(window,message,wp,lp);
}

static LRESULT CALLBACK header_proc(HWND window,UINT message,WPARAM wp,LPARAM lp,UINT_PTR subclass,DWORD_PTR ref){
    if(message==WM_ERASEBKGND)return 1;
    if(message==WM_PAINT){
        PAINTSTRUCT ps;HDC dc=BeginPaint(window,&ps);RECT all;GetClientRect(window,&all);fill(dc,all,C_WHITE);
        int count=Header_GetItemCount(window);
        for(int i=0;i<count;i++){RECT r;Header_GetItemRect(window,i,&r);HDITEMW item={0};wchar_t caption[64];item.mask=HDI_TEXT;item.pszText=caption;item.cchTextMax=64;Header_GetItem(window,i,&item);r.left+=px(14);text(dc,g.small,C_MUTED,caption,r,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS);}
        line(dc,0,all.bottom-1,all.right,all.bottom-1,C_LINE);EndPaint(window,&ps);return 0;
    }
    if(message==WM_NCDESTROY)RemoveWindowSubclass(window,header_proc,subclass);
    return DefSubclassProc(window,message,wp,lp);
}

static HWND edit(HWND parent,int id,DWORD style) {
    HWND h=CreateWindowExW(0,L"EDIT",L"",WS_CHILD|WS_VISIBLE|WS_TABSTOP|WS_BORDER|style,0,0,0,0,parent,(HMENU)(INT_PTR)id,g.instance,NULL);
    SetWindowSubclass(h,edit_proc,1,0);
    set_font(h,g.body);
    SendMessageW(h,EM_SETMARGINS,EC_LEFTMARGIN|EC_RIGHTMARGIN,MAKELPARAM(px(9),px(9)));
    return h;
}

static DDJob *selected_job(void) {
    for(int i=0;i<g.count;i++) if(g.jobs[i].id==g.selected) return &g.jobs[i];
    return NULL;
}

static uint32_t list_id(int row) {
    LVITEMW item={0}; item.mask=LVIF_PARAM; item.iItem=row;
    if(ListView_GetItem(g.list,&item)) return (uint32_t)item.lParam;
    return 0;
}

static COLORREF status_color(DDStatus s) {
    if(s==DD_COMPLETED) return C_GREEN;
    if(s==DD_ERROR) return C_RED;
    if(s==DD_CONNECTING || s==DD_DOWNLOADING) return C_ACCENT;
    return C_MUTED;
}

static int status_matches(DDJob *job,int filter) {
    if(filter==1) return job->status==DD_DOWNLOADING || job->status==DD_CONNECTING;
    if(filter==2) return job->status==DD_QUEUED;
    if(filter==3) return job->status==DD_COMPLETED;
    if(filter==4) return job->status==DD_PAUSED || job->status==DD_ERROR;
    return 1;
}

static int contains_ci(const wchar_t *haystack,const wchar_t *needle) {
    if(!*needle) return 1;
    size_t n=wcslen(needle);
    for(const wchar_t *p=haystack;*p;p++) if(_wcsnicmp(p,needle,n)==0) return 1;
    return 0;
}

static void set_text_changed(HWND window,const wchar_t *s) {
    wchar_t old[DD_URL_LEN]; GetWindowTextW(window,old,DD_URL_LEN);
    if(wcscmp(old,s)) SetWindowTextW(window,s);
}

static void copy_clipboard(const wchar_t *value) {
    if(!OpenClipboard(g.window)) return;
    size_t n=(wcslen(value)+1)*sizeof(wchar_t);
    HGLOBAL mem=GlobalAlloc(GMEM_MOVEABLE,n);
    if(mem) {
        void *p=GlobalLock(mem);
        if(p) { memcpy(p,value,n); GlobalUnlock(mem); EmptyClipboard(); if(!SetClipboardData(CF_UNICODETEXT,mem)) GlobalFree(mem); }
        else GlobalFree(mem);
    }
    CloseClipboard();
}

static void open_folder(DDJob *job) {
    wchar_t args[DD_PATH_LEN+64];
    HINSTANCE result;
    if(job && GetFileAttributesW(job->path)!=INVALID_FILE_ATTRIBUTES) {
        swprintf(args,sizeof(args)/sizeof(args[0]),L"/select,\"%ls\"",job->path);
        result=ShellExecuteW(g.window,L"open",L"explorer.exe",args,NULL,SW_SHOWNORMAL);
    } else {
        DDSettings s; dd_get_settings(&s);
        wchar_t path[DD_PATH_LEN]; wcsncpy(path,job?job->path:s.download_dir,DD_PATH_LEN-1); path[DD_PATH_LEN-1]=0;
        if(job) { wchar_t *slash=wcsrchr(path,L'\\'); if(!slash) slash=wcsrchr(path,L'/'); if(slash) *slash=0; }
        result=ShellExecuteW(g.window,L"open",path,NULL,NULL,SW_SHOWNORMAL);
    }
    if((INT_PTR)result<=32) modal_message(g.window,L"The download folder could not be opened. Check that the folder is available.",L"Open folder",MB_OK|MB_ICONERROR);
}

static void format_eta(DDJob *job,wchar_t *out,size_t count) {
    if(job->status==DD_COMPLETED) { swprintf(out,count,L"Done"); return; }
    if(job->total && job->speed>0 && job->downloaded<job->total) {
        uint64_t sec=(uint64_t)((job->total-job->downloaded)/job->speed);
        if(sec>=3600) swprintf(out,count,L"%lluh %02llum",(unsigned long long)(sec/3600),(unsigned long long)((sec%3600)/60));
        else if(sec>=60) swprintf(out,count,L"%llum %02llus",(unsigned long long)(sec/60),(unsigned long long)(sec%60));
        else swprintf(out,count,L"%llus",(unsigned long long)sec);
    } else swprintf(out,count,L"—");
}

static void format_speed(double speed,wchar_t *out,size_t count) {
    if(speed<=0) { swprintf(out,count,L"—"); return; }
    wchar_t bytes[64]; dd_format_bytes((uint64_t)speed,bytes,64);
    swprintf(out,count,L"%ls/s",bytes);
}

static int percent(DDJob *job) {
    if(job->status==DD_COMPLETED) return 100;
    if(!job->total) return 0;
    return min_i(100,(int)((double)job->downloaded*100.0/(double)job->total));
}

static void draw_button_pixels(DRAWITEMSTRUCT *di) {
    HWND h=di->hwndItem;int id=GetDlgCtrlID(h);
    int disabled=(di->itemState&ODS_DISABLED)!=0,pressed=(di->itemState&ODS_SELECTED)!=0,hot=g.hot_button==h;
    int tab=id>=ID_FILTER&&id<ID_FILTER+5,primary=id==ID_ADD||id==IDOK||id==ID_EMPTY_ADD;
    RECT r=di->rcItem;wchar_t caption[128];GetWindowTextW(h,caption,128);
    if(id==ID_DECK_PREV)wcscpy(caption,L"‹");else if(id==ID_DECK_NEXT)wcscpy(caption,L"›");
    COLORREF surround=tab?C_DOCK:C_BG,bg=C_WHITE,fg=C_INK,border=C_LINE;
    if(tab){bg=id-ID_FILTER==g.filter?RGB(255,119,210):C_DOCK;fg=id-ID_FILTER==g.filter?C_INK:RGB(255,237,251);border=bg;if(hot&&id-ID_FILTER!=g.filter)bg=RGB(108,53,117);}
    else if(primary)bg=pressed?RGB(237,71,180):hot?RGB(255,160,226):RGB(255,111,208);
    else if(pressed)bg=RGB(226,192,243);else if(hot)bg=RGB(255,238,251);
    if(id==ID_LIBRARY&&g.library_open){bg=RGB(233,203,255);border=RGB(174,112,204);}
    if(disabled){bg=tab?C_DOCK:RGB(240,216,237);fg=RGB(139,108,147);border=RGB(215,184,219);}
    fill(di->hDC,r,surround);r.right--;r.bottom--;
    rounded(di->hDC,r,px(primary?21:10),bg,border);
    if(!disabled){RECT shine=r;shine.left+=px(7);shine.right-=px(7);shine.top++;shine.bottom=shine.top+1;fill(di->hDC,shine,primary?RGB(255,217,243):RGB(255,252,255));}
    if(tab){int count=0;for(int i=0;i<g.count;i++)if(status_matches(&g.jobs[i],id-ID_FILTER))count++;swprintf(caption,128,L"%ls (%d)",filter_names[id-ID_FILTER],count);}
    RECT tr=r;InflateRect(&tr,-px(5),0);
    HFONT font=tab||id==ID_ABOUT||id==ID_DECK_PREV||id==ID_DECK_NEXT?g.small:primary?g.strong:g.body;
    text(di->hDC,font,fg,caption,tr,DT_SINGLELINE|DT_CENTER|DT_VCENTER|DT_HIDEPREFIX|DT_END_ELLIPSIS);
    if((di->itemState&ODS_FOCUS)&&!(di->itemState&ODS_NOFOCUSRECT)){RECT focus=r;InflateRect(&focus,-px(4),-px(4));DrawFocusRect(di->hDC,&focus);}
}

static void draw_button(DRAWITEMSTRUCT *di){
    HDC buffer=NULL;HPAINTBUFFER paint=BeginBufferedPaint(di->hDC,&di->rcItem,BPBF_TOPDOWNDIB,NULL,&buffer);
    DRAWITEMSTRUCT copy=*di;if(paint)copy.hDC=buffer;
    int saved=SaveDC(copy.hDC);draw_button_pixels(&copy);RestoreDC(copy.hDC,saved);
    if(paint)EndBufferedPaint(paint,TRUE);
}

static void draw_row(NMLVCUSTOMDRAW *cd) {
    int index=(int)cd->nmcd.dwItemSpec;
    if(index<0 || index>=g.shown_count) return;
    DDJob *job=&g.jobs[g.shown[index]];
    HDC dc=cd->nmcd.hdc;
    int saved=SaveDC(dc);RECT row;ListView_GetItemRect(g.list,index,&row,LVIR_BOUNDS);
    int selected=(job->id==g.selected);
    fill(dc,row,selected?RGB(244,221,251):C_WHITE);
    for(int col=0;col<6;col++) {
        RECT cell;HWND header=ListView_GetHeader(g.list);Header_GetItemRect(header,col,&cell);
        MapWindowPoints(header,g.list,(POINT*)&cell,2);cell.top=row.top;cell.bottom=row.bottom;
        int cell_saved=SaveDC(dc);IntersectClipRect(dc,cell.left,cell.top,cell.right,cell.bottom);
        cell.left+=px(14); cell.right-=px(10);
        if(col==0) {
            RECT icon={cell.left,row.top+px(15),0,0}; file_icon(dc,icon,selected?C_ACCENT:RGB(137,73,160));
            cell.left+=px(33); cell.top=row.top+px(6); cell.bottom=cell.top+px(20);
            text(dc,g.strong,C_INK,job->name,cell,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS);
            cell.top+=px(22); cell.bottom=row.bottom-px(5);
            text(dc,g.small,C_MUTED,job->category,cell,DT_SINGLELINE|DT_END_ELLIPSIS);
        } else if(col==3) {
            int pct=percent(job);
            wchar_t p[32]; if(job->total || job->status==DD_COMPLETED) swprintf(p,32,L"%d%%",pct); else swprintf(p,32,L"—");
            RECT pr=cell; pr.top=row.top+px(8); pr.bottom=pr.top+px(20);
            text(dc,g.small,C_MUTED,p,pr,DT_SINGLELINE|DT_VCENTER);
            pr.top=row.top+px(32); pr.bottom=pr.top+px(4);
            rounded(dc,pr,px(4),RGB(226,207,239),RGB(226,207,239));
            pr.right=pr.left+MulDiv(pr.right-pr.left,pct,100);
            if(pct>0) rounded(dc,pr,px(4),status_color(job->status),status_color(job->status));
        } else {
            wchar_t value[96]; value[0]=0;
            if(col==1) { if(job->total) dd_format_bytes(job->total,value,96); else swprintf(value,96,L"Unknown"); }
            if(col==2) swprintf(value,96,L"%ls",dd_status_name(job->status));
            if(col==4) format_speed(job->speed,value,96);
            if(col==5) format_eta(job,value,96);
            text(dc,g.body,col==2?status_color(job->status):C_MUTED,value,cell,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS);
        }
        RestoreDC(dc,cell_saved);
    }
    RestoreDC(dc,saved);
    line(dc,row.left+px(12),row.bottom-1,row.right-px(12),row.bottom-1,RGB(234,209,239));
    if(selected && GetFocus()==g.list) { RECT focus=row; InflateRect(&focus,-2,-2); DrawFocusRect(dc,&focus); }
}

static void graph_sample(ULONGLONG now) {
    double aggregate=0;
    for(int i=0;i<g.count;i++)aggregate+=g.jobs[i].speed;
    if(g.graph_count) {
        unsigned last=(g.graph_begin+g.graph_count-1)%DD_GRAPH_POINTS;
        if(now-g.graph[last].time<250)return;
    }
    while(g.graph_count&&now-g.graph[g.graph_begin].time>DD_GRAPH_WINDOW_MS) {
        g.graph_begin=(g.graph_begin+1)%DD_GRAPH_POINTS;
        g.graph_count--;
    }
    if(g.graph_count==DD_GRAPH_POINTS) {
        g.graph_begin=(g.graph_begin+1)%DD_GRAPH_POINTS;
        g.graph_count--;
    }
    unsigned slot=(g.graph_begin+g.graph_count++)%DD_GRAPH_POINTS;
    g.graph[slot].time=now;
    g.graph[slot].speed=aggregate;
    RECT region={0,g.height-px(82),g.width,g.height-px(32)};
    invalidate_content(region);
}

static void paint_speed_graph(HDC dc) {
    ULONGLONG now=GetTickCount64();
    RECT label_rect={px(20),g.height-px(72),px(210),g.height-px(36)};
    text(dc,g.small,C_MUTED,L"Total transfer speed\nLast 30 seconds",label_rect,DT_WORDBREAK);
    RECT plot={px(224),g.height-px(74),g.width-px(20),g.height-px(36)};
    line(dc,plot.left,plot.bottom-1,plot.right,plot.bottom-1,C_LINE);
    double peak=1.0;
    for(unsigned i=0;i<g.graph_count;i++) {
        unsigned slot=(g.graph_begin+i)%DD_GRAPH_POINTS;
        if(now-g.graph[slot].time<=DD_GRAPH_WINDOW_MS&&g.graph[slot].speed>peak)peak=g.graph[slot].speed;
    }
    POINT points[DD_GRAPH_POINTS];
    unsigned count=0;
    for(unsigned i=0;i<g.graph_count;i++) {
        unsigned slot=(g.graph_begin+i)%DD_GRAPH_POINTS;
        ULONGLONG age=now-g.graph[slot].time;
        if(age>DD_GRAPH_WINDOW_MS)continue;
        points[count].x=plot.right-1-(int)((double)age*(plot.right-plot.left-1)/DD_GRAPH_WINDOW_MS);
        points[count].y=plot.bottom-2-(int)(g.graph[slot].speed/peak*(plot.bottom-plot.top-5));
        count++;
    }
    if(count>1) {
        HPEN pen=CreatePen(PS_SOLID,max_i(1,px(2)),C_ACCENT);
        HGDIOBJ previous=SelectObject(dc,pen);
        Polyline(dc,points,(int)count);
        SelectObject(dc,previous);
        DeleteObject(pen);
    }
    if(peak>1) {
        wchar_t value[96],amount[64];
        dd_format_bytes((uint64_t)peak,amount,64);
        swprintf(value,96,L"Peak %ls/s",amount);
        RECT peak_rect={plot.left,plot.top,g.width-px(22),plot.top+px(17)};
        text(dc,g.small,C_MUTED,value,peak_rect,DT_RIGHT|DT_SINGLELINE);
    }
}

static void paint_main(HDC dc) {
    RECT entire={0,0,g.width,g.height};gradient(dc,entire,RGB(255,235,250),C_BG);
    int logo_width=min_i(px(840),g.width-px(260));
    int logo_height=MulDiv(logo_width,264,2078);
    RECT mark={(g.width-logo_width)/2,px(5),(g.width+logo_width)/2,px(5)+logo_height};
    if(g.wordmark.bitmap)dd_theme_bitmap_draw(dc,&g.wordmark,mark,(RECT){47,205,2125,469});
    else text(dc,g.title,C_INK,L"DELTA / CARAMELLA",mark,DT_CENTER|DT_SINGLELINE|DT_VCENTER);
    RECT bar={px(12),px(116),g.width-px(12),px(150)};
    rounded(dc,bar,px(12),RGB(249,201,236),RGB(169,113,183));
    logo(dc,px(27),px(124),px(17),C_INK);
    label(dc,g.strong,C_INK,L"Delta Downloader",52,120,192,26);
    rounded(dc,g.hero_rect,px(15),RGB(112,42,131),RGB(139,74,156));
    if(!g.motion){RECT unavailable=g.hero_rect;InflateRect(&unavailable,-px(30),-px(60));text(dc,g.title,C_WHITE,L"The concert surface could not start.",unavailable,DT_CENTER|DT_VCENTER|DT_WORDBREAK);}
    DDJob *job=selected_job();
    if(g.library_open){
        rounded(dc,g.table_rect,px(13),C_WHITE,C_LINE);
        if(!g.shown_count){RECT r=g.table_rect;r.top+=px(12);r.bottom=r.top+px(30);text(dc,g.brand,C_INK,g.count?L"No matching downloads":L"Your next download starts here",r,DT_CENTER|DT_SINGLELINE|DT_VCENTER);}
        RECT detail=g.detail_rect;rounded(dc,detail,px(13),C_WHITE,C_LINE);
        if(job){
            RECT r={detail.left+px(16),detail.top+px(7),detail.right-px(180),detail.top+px(29)};
            text(dc,g.strong,C_INK,job->name,r,DT_SINGLELINE|DT_END_ELLIPSIS|DT_VCENTER);
            r.left=detail.right-px(174);r.right=detail.right-px(16);text(dc,g.small,status_color(job->status),dd_status_name(job->status),r,DT_RIGHT|DT_SINGLELINE|DT_VCENTER);
            RECT key={detail.left+px(16),detail.top+px(34),detail.left+px(68),detail.top+px(55)};
            text(dc,g.small,C_MUTED,L"URL",key,DT_SINGLELINE|DT_VCENTER);OffsetRect(&key,0,px(26));text(dc,g.small,C_MUTED,L"Save to",key,DT_SINGLELINE|DT_VCENTER);
            int y=detail.bottom-px(17);
            if(job->error[0]){RECT error={detail.left+px(16),y-px(7),detail.right-px(16),y+px(10)};text(dc,g.small,C_RED,job->error,error,DT_SINGLELINE|DT_END_ELLIPSIS);}
            else{int n=min_i(DD_MAX_SEGMENTS,max_i(1,job->connections)),gap=px(7),available=detail.right-detail.left-px(245),bw=(available-gap*(n-1))/n;
                for(int i=0;i<n;i++){RECT segment={detail.left+px(16)+i*(bw+gap),y,detail.left+px(16)+i*(bw+gap)+bw,y+px(3)};fill(dc,segment,RGB(226,207,239));if(job->segment_size[i]){segment.right=segment.left+(int)((double)bw*job->segment_done[i]/job->segment_size[i]);if(segment.right>segment.left)fill(dc,segment,C_ACCENT);}}
                RECT resume={detail.right-px(215),y-px(7),detail.right-px(16),y+px(12)};text(dc,g.small,C_MUTED,job->hash_verified?L"Checksum verified":job->expected_hash[0]?L"Checksum required":job->resumable?L"Resume supported":L"Resume not confirmed",resume,DT_RIGHT|DT_SINGLELINE);
            }
        }else{RECT r=detail;InflateRect(&r,-px(18),-px(16));text(dc,g.strong,C_INK,L"Transfer inspector",r,DT_SINGLELINE);r.top+=px(28);text(dc,g.small,C_MUTED,L"Select a download to inspect its link, location and connections.",r,DT_SINGLELINE|DT_END_ELLIPSIS);}
    }
    paint_speed_graph(dc);
    DDSettings settings;dd_get_settings(&settings);wchar_t footer[256],total[80];int active=0,complete=0;double speed=0;
    for(int i=0;i<g.count;i++){DDJob *j=&g.jobs[i];if(j->status==DD_DOWNLOADING||j->status==DD_CONNECTING)active++;if(j->status==DD_COMPLETED)complete++;speed+=j->speed;}
    if(g.notice[0])swprintf(footer,256,L"%ls",g.notice);
    else if(settings.schedule_enabled)swprintf(footer,256,L"Daily schedule %02d:%02d – %02d:%02d",settings.schedule_start_minute/60,settings.schedule_start_minute%60,settings.schedule_end_minute/60,settings.schedule_end_minute%60);
    else swprintf(footer,256,L"%d downloads  ·  %d active  ·  %d completed",g.count,active,complete);
    RECT left={px(20),g.height-px(28),g.width/2,g.height-px(6)};text(dc,g.small,C_MUTED,footer,left,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS);
    RECT center={g.width/2-px(120),left.top,g.width/2+px(160),left.bottom};
    swprintf(footer,256,L"%ls  ·  %d BPM",g.energy_mode==2||g.reduced_motion?L"Reduced motion":g.motion_paused?L"Animation paused":g.energy_mode==1?L"Gentle":L"Pop Concert",g.tempo_bpm);text(dc,g.small,C_MUTED,footer,center,DT_CENTER|DT_SINGLELINE|DT_VCENTER);
    format_speed(speed,total,80);swprintf(footer,256,L"Total speed  %ls",total);RECT right={g.width-px(260),left.top,g.width-px(20),left.bottom};text(dc,g.small,C_MUTED,footer,right,DT_RIGHT|DT_SINGLELINE|DT_VCENTER);
}

static void place(HDWP *batch,HWND window,int x,int y,int width,int height){
    if(!window)return;
    UINT flags=SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOCOPYBITS;
    if(*batch)*batch=DeferWindowPos(*batch,window,NULL,x-g.scroll_x,y-g.scroll_y,max_i(1,width),max_i(1,height),flags);
    if(!*batch)SetWindowPos(window,NULL,x-g.scroll_x,y-g.scroll_y,max_i(1,width),max_i(1,height),flags);
}

static void ui_layout(void){
    if(g.in_layout)return;
    g.in_layout=1;
    RECT c;GetClientRect(g.window,&c);if(c.right<1||c.bottom<1){g.in_layout=0;return;}
    int minimum_height=g.library_open?1166:806;
    for(int pass=0;pass<3;pass++){
        GetClientRect(g.window,&c);g.view_width=c.right;g.view_height=c.bottom;
        g.width=max_i(c.right,px(900));g.height=max_i(c.bottom,px(minimum_height));
        g.scroll_x=min_i(g.scroll_x,max_i(0,g.width-c.right));g.scroll_y=min_i(g.scroll_y,max_i(0,g.height-c.bottom));
        SCROLLINFO h={sizeof(h),SIF_RANGE|SIF_PAGE|SIF_POS,0,g.width-1,(UINT)c.right,g.scroll_x,0};SetScrollInfo(g.window,SB_HORZ,&h,TRUE);
        SCROLLINFO v={sizeof(v),SIF_RANGE|SIF_PAGE|SIF_POS,0,g.height-1,(UINT)c.bottom,g.scroll_y,0};SetScrollInfo(g.window,SB_VERT,&v,TRUE);
    }
    GetClientRect(g.window,&c);g.view_width=c.right;g.view_height=c.bottom;g.width=max_i(c.right,px(900));g.height=max_i(c.bottom,px(minimum_height));g.compact=g.width<px(1000);
    int left=px(12),right=g.width-px(12),width=right-left;
    int desired_row=px(54);
    if(g.row_height!=desired_row){HIMAGELIST images=ImageList_Create(1,desired_row,ILC_COLOR32,1,0);HBITMAP bitmap=CreateBitmap(1,desired_row,1,32,NULL);ImageList_Add(images,bitmap,NULL);DeleteObject(bitmap);HIMAGELIST old=ListView_SetImageList(g.list,images,LVSIL_SMALL);if(old)ImageList_Destroy(old);g.row_images=images;g.row_height=desired_row;}
    HDWP batch=BeginDeferWindowPos(36);
    place(&batch,g.about,px(20),px(77),px(96),px(25));
    place(&batch,g.buttons[0],right-px(138),px(117),px(126),px(31));
    place(&batch,g.buttons[5],right-px(240),px(117),px(94),px(31));
    place(&batch,g.replay_button,right-px(344),px(117),px(96),px(31));
    place(&batch,g.motion_button,right-px(514),px(117),px(162),px(31));
    g.hero_rect=(RECT){left,px(156),right,g.library_open?px(700):g.height-px(82)};
    if(g.motion)place(&batch,dd_motion_window(g.motion),left+2,g.hero_rect.top+2,width-4,g.hero_rect.bottom-g.hero_rect.top-4);
    int bottom=g.hero_rect.bottom-2,dock_right=right-px(17),bx=left+px(16),toolbar_y=bottom-px(133);
    const int filter_widths[]={76,114,78,102,88};
    for(int i=0;i<5;i++){place(&batch,g.filters[i],bx,toolbar_y,px(filter_widths[i]),px(27));bx+=px(filter_widths[i]+4);}
    place(&batch,g.search,dock_right-px(321),toolbar_y,px(166),px(27));
    place(&batch,g.library_button,dock_right-px(145),toolbar_y,px(80),px(27));
    place(&batch,g.deck_prev,dock_right-px(56),toolbar_y,px(26),px(27));place(&batch,g.deck_next,dock_right-px(26),toolbar_y,px(26),px(27));
    int tempo_left=right-px(378),tempo_y=bottom-px(169);
    place(&batch,g.tempo,tempo_left+px(108),tempo_y,px(111),px(27));place(&batch,g.tempo_label,tempo_left+px(223),tempo_y+px(3),px(49),px(21));
    place(&batch,g.energy,tempo_left+px(274),tempo_y+px(1),px(88),px(145));
    if(g.library_open){
        int by=g.hero_rect.bottom+px(12),x=left;const int widths[]={0,90,86,116,88};
        for(int i=1;i<=4;i++){place(&batch,g.buttons[i],x,by,px(widths[i]),px(33));x+=px(widths[i]+9);}
        place(&batch,g.category,right-px(180),by,px(180),px(230));
        g.table_rect=(RECT){left,by+px(45),right,g.height-px(222)};
        place(&batch,g.list,left+1,g.table_rect.top+1,width-2,g.table_rect.bottom-g.table_rect.top-2);
        int list_width=width-2-GetSystemMetrics(SM_CXVSCROLL),other=px(81+111+112+94+81),name_width=max_i(px(190),list_width-other);
        const int cols[]={name_width,px(81),px(111),px(112),px(94),px(81)};for(int i=0;i<6;i++)if(ListView_GetColumnWidth(g.list,i)!=cols[i])ListView_SetColumnWidth(g.list,i,cols[i]);
        g.detail_rect=(RECT){left,g.table_rect.bottom+px(12),right,g.height-px(82)};
        place(&batch,g.detail_url,left+px(74),g.detail_rect.top+px(34),width-px(94),px(21));place(&batch,g.detail_path,left+px(74),g.detail_rect.top+px(60),width-px(94),px(21));
        place(&batch,g.empty_add,(left+right)/2-px(110),g.table_rect.top+px(70),px(220),px(35));
    }else{
        g.table_rect=(RECT){0,0,0,0};g.detail_rect=(RECT){0,0,0,0};
        place(&batch,g.empty_add,(left+right)/2-px(114),bottom-px(76),px(228),px(36));
    }
    if(batch)EndDeferWindowPos(batch);
    for(int i=1;i<=4;i++)ShowWindow(g.buttons[i],g.library_open?SW_SHOW:SW_HIDE);
    ShowWindow(g.category,g.library_open?SW_SHOW:SW_HIDE);ShowWindow(g.list,g.library_open&&g.shown_count?SW_SHOW:SW_HIDE);
    ShowWindow(g.detail_url,g.library_open&&selected_job()?SW_SHOW:SW_HIDE);ShowWindow(g.detail_path,g.library_open&&selected_job()?SW_SHOW:SW_HIDE);
    if(g.motion)SetWindowPos(dd_motion_window(g.motion),HWND_BOTTOM,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
    g.in_layout=0;RedrawWindow(g.window,NULL,NULL,RDW_INVALIDATE|RDW_ERASE|RDW_ALLCHILDREN);
}

static void scroll_content(int bar,int position){
    int *current=bar==SB_VERT?&g.scroll_y:&g.scroll_x;
    int maximum=bar==SB_VERT?g.height-g.view_height:g.width-g.view_width;
    int next=max_i(0,min_i(position,maximum));if(next==*current)return;
    *current=next;SetScrollPos(g.window,bar,next,TRUE);
    ui_layout();
    RedrawWindow(g.window,NULL,NULL,RDW_INVALIDATE|RDW_ERASE|RDW_ALLCHILDREN|RDW_UPDATENOW);
    motion_sync();
}
static void ensure_focus_visible(void){
    HWND focus=GetFocus();if(!focus||!IsChild(g.window,focus))return;
    RECT r;GetWindowRect(focus,&r);MapWindowPoints(NULL,g.window,(POINT*)&r,2);
    if(r.top<0)scroll_content(SB_VERT,g.scroll_y+r.top-px(8));else if(r.bottom>g.view_height)scroll_content(SB_VERT,g.scroll_y+r.bottom-g.view_height+px(8));
    GetWindowRect(focus,&r);MapWindowPoints(NULL,g.window,(POINT*)&r,2);
    if(r.left<0)scroll_content(SB_HORZ,g.scroll_x+r.left-px(8));else if(r.right>g.view_width)scroll_content(SB_HORZ,g.scroll_x+r.right-g.view_width+px(8));
}
static void invalidate_content(RECT r){OffsetRect(&r,-g.scroll_x,-g.scroll_y);InvalidateRect(g.window,&r,FALSE);}

static void dock_sync(void){
    if(!g.motion)return;
    if(g.deck_selection!=g.selected){for(int i=0;i<g.shown_count;i++)if(g.jobs[g.shown[i]].id==g.selected){g.deck_page=i/3;break;}g.deck_selection=g.selected;}
    int max_page=g.shown_count?(g.shown_count-1)/3:0;
    g.deck_page=max_i(0,min_i(g.deck_page,max_page));
    for(int slot=0;slot<3;slot++){
        int index=g.deck_page*3+slot;
        if(index>=g.shown_count){dd_motion_set_queue_item(g.motion,slot,0,L"",L"",0,0,0);continue;}
        DDJob *j=&g.jobs[g.shown[index]];wchar_t size[64],meta[160];
        if(j->total)dd_format_bytes(j->total,size,64);else wcscpy(size,L"Unknown size");
        swprintf(meta,160,L"%ls · %ls",size,dd_status_name(j->status));
        int action=j->status==DD_COMPLETED?0:j->status==DD_DOWNLOADING||j->status==DD_CONNECTING?2:1;
        dd_motion_set_queue_item(g.motion,slot,j->id,j->name,meta,percent(j),action,j->id==g.selected);
    }
    dd_motion_set_queue_count(g.motion,g.shown_count,g.count);
    EnableWindow(g.deck_prev,g.deck_page>0);EnableWindow(g.deck_next,g.deck_page<max_page);
}

static void motion_sync(void){
    if(!g.motion)return;
    DDJob *j=selected_job();wchar_t speed[80],eta[80],subtitle[DD_PATH_LEN];
    format_speed(j&&j->status==DD_DOWNLOADING?j->speed:0,speed,80);if(j)format_eta(j,eta,80);else wcscpy(eta,L"—");
    if(j)swprintf(subtitle,DD_PATH_LEN,L"%ls",j->path);else wcscpy(subtitle,L"Add a direct HTTP or HTTPS file link to begin.");
    int action=!j||j->status==DD_COMPLETED?0:j->status==DD_DOWNLOADING||j->status==DD_CONNECTING?2:1;
    dd_motion_set_transfer(g.motion,j?j->name:L"Your files. Your happy place.",subtitle,speed,eta,j?dd_status_name(j->status):L"Ready for your first download",j?percent(j):0,action);
    dd_motion_set_state(g.motion,j?(j->total?(double)j->downloaded/j->total:0):0,j?j->connections:4,j&&(j->status==DD_DOWNLOADING||j->status==DD_CONNECTING),g.reduced_motion);
    dd_motion_set_tempo(g.motion,g.tempo_bpm);dd_motion_set_energy(g.motion,g.energy_mode);dd_motion_set_paused(g.motion,g.motion_paused);
    int reduced=g.reduced_motion||g.energy_mode==2;
    EnableWindow(g.motion_button,!reduced);EnableWindow(g.replay_button,!reduced&&!g.motion_paused);
    set_text_changed(g.motion_button,reduced?L"Motion reduced":g.motion_paused?L"Resume animation":L"Pause animation");
    dd_motion_set_visible(g.motion,!g.closing&&!g.modal&&!IsIconic(g.window)&&IsWindowVisible(g.window)&&g.hero_rect.bottom>g.scroll_y&&g.hero_rect.top<g.scroll_y+g.view_height);
    dock_sync();
}

static uint64_t signature(const void *data,size_t size,uint64_t hash){
    const unsigned char *p=data;for(size_t i=0;i<size;i++){hash^=p[i];hash*=1099511628211ULL;}return hash;
}
static void visible_if_changed(HWND window,int show){if(!!IsWindowVisible(window)!=!!show)ShowWindow(window,show?SW_SHOW:SW_HIDE);}
static void enabled_if_changed(HWND window,int enable){if(!!IsWindowEnabled(window)!=!!enable)EnableWindow(window,enable);}
static void list_set(int row,int col,const wchar_t *value){
    wchar_t old[DD_PATH_LEN];ListView_GetItemText(g.list,row,col,old,DD_PATH_LEN);
    if(wcscmp(old,value))ListView_SetItemText(g.list,row,col,(wchar_t*)value);
}
static void ui_refresh(void){
    if(g.refreshing||!g.list)return;
    g.refreshing=1;
    int old_count=g.shown_count;uint32_t old_ids[DD_MAX_JOBS];for(int i=0;i<old_count;i++)old_ids[i]=list_id(i);
    g.count=dd_snapshot(g.jobs,DD_MAX_JOBS);g.shown_count=0;uint64_t now=GetTickCount64();
    for(int i=0;i<g.count;i++){DDJob *j=&g.jobs[i];j->speed=dd_rate_sample(&g.rate_windows[i],j->id,j->downloaded,j->status==DD_DOWNLOADING||j->status==DD_CONNECTING,now);}
    graph_sample(now);
    int category=(int)SendMessageW(g.category,CB_GETCURSEL,0,0);GetWindowTextW(g.search,g.search_text,256);
    for(int i=0;i<g.count;i++){DDJob *j=&g.jobs[i];if(!status_matches(j,g.filter))continue;if(category>0&&category<8&&_wcsicmp(j->category,category_names[category]))continue;if(!contains_ci(j->name,g.search_text)&&!contains_ci(j->url,g.search_text))continue;g.shown[g.shown_count++]=i;}
    int selection_visible=0;for(int i=0;i<g.shown_count;i++)if(g.jobs[g.shown[i]].id==g.selected)selection_visible=1;
    if(!selection_visible)g.selected=0;
    if(!g.selected&&g.shown_count){g.selected=g.jobs[g.shown[0]].id;for(int i=0;i<g.shown_count;i++){DDJob *j=&g.jobs[g.shown[i]];if(j->status==DD_DOWNLOADING||j->status==DD_CONNECTING||j->status==DD_QUEUED){g.selected=j->id;break;}}}
    int changed=old_count!=g.shown_count;for(int i=0;!changed&&i<g.shown_count;i++)if(old_ids[i]!=g.jobs[g.shown[i]].id)changed=1;
    if(changed){SendMessageW(g.list,WM_SETREDRAW,FALSE,0);ListView_DeleteAllItems(g.list);ZeroMemory(g.row_signatures,sizeof(g.row_signatures));
        for(int i=0;i<g.shown_count;i++){DDJob *j=&g.jobs[g.shown[i]];LVITEMW item={0};item.mask=LVIF_TEXT|LVIF_PARAM|LVIF_IMAGE;item.iItem=i;item.pszText=j->name;item.lParam=j->id;ListView_InsertItem(g.list,&item);if(j->id==g.selected)ListView_SetItemState(g.list,i,LVIS_SELECTED|LVIS_FOCUSED,LVIS_SELECTED|LVIS_FOCUSED);}SendMessageW(g.list,WM_SETREDRAW,TRUE,0);}
    for(int i=0;i<g.shown_count;i++){
        DDJob *j=&g.jobs[g.shown[i]];wchar_t size[64],progress[32],speed[64],eta[64];
        if(j->total)dd_format_bytes(j->total,size,64);else wcscpy(size,L"Unknown");
        if(j->total||j->status==DD_COMPLETED)swprintf(progress,32,L"%d%%",percent(j));else wcscpy(progress,L"Unknown");
        format_speed(j->speed,speed,64);format_eta(j,eta,64);
        uint64_t hash=signature(j->name,wcslen(j->name)*sizeof(wchar_t),1469598103934665603ULL);
        const wchar_t *values[]={size,dd_status_name(j->status),progress,speed,eta,j->category};for(int k=0;k<6;k++)hash=signature(values[k],wcslen(values[k])*sizeof(wchar_t),hash);
        uint32_t selected=j->id==g.selected;hash=signature(&selected,sizeof(selected),hash);
        if(hash!=g.row_signatures[i]){list_set(i,0,j->name);list_set(i,1,size);list_set(i,2,dd_status_name(j->status));list_set(i,3,progress);list_set(i,4,speed);list_set(i,5,eta);ListView_RedrawItems(g.list,i,i);g.row_signatures[i]=hash;}
    }
    DDJob *job=selected_job();visible_if_changed(g.list,g.library_open&&g.shown_count>0);visible_if_changed(g.empty_add,g.shown_count==0);
    set_text_changed(g.empty_add,g.count?L"Clear filters":L"+  Add your first download");
    enabled_if_changed(g.buttons[1],job&&job->status!=DD_COMPLETED&&job->status!=DD_DOWNLOADING&&job->status!=DD_CONNECTING);
    enabled_if_changed(g.buttons[2],job&&(job->status==DD_DOWNLOADING||job->status==DD_CONNECTING||job->status==DD_QUEUED));enabled_if_changed(g.buttons[4],job!=NULL);
    visible_if_changed(g.detail_url,g.library_open&&job!=NULL);visible_if_changed(g.detail_path,g.library_open&&job!=NULL);if(job){set_text_changed(g.detail_url,job->url);set_text_changed(g.detail_path,job->path);}
    uint64_t hero_hash=job?signature(job,sizeof(*job),1469598103934665603ULL):0;
    if(!g.first_refresh||hero_hash!=g.hero_signature){if(g.library_open)invalidate_content(g.detail_rect);g.hero_signature=hero_hash;}
    uint64_t footer_hash=signature(g.jobs,(size_t)g.count*sizeof(DDJob),1469598103934665603ULL);footer_hash=signature(g.notice,wcslen(g.notice)*sizeof(wchar_t),footer_hash);
    if(!g.first_refresh||footer_hash!=g.footer_signature){RECT footer={0,g.height-px(32),g.width,g.height};invalidate_content(footer);g.footer_signature=footer_hash;}
    int counts_changed=0;for(int f=0;f<5;f++){int count=0;for(int i=0;i<g.count;i++)if(status_matches(&g.jobs[i],f))count++;if(!g.first_refresh||count!=g.filter_counts[f]){g.filter_counts[f]=count;InvalidateRect(g.filters[f],NULL,FALSE);counts_changed=1;}}
    if(counts_changed){RECT heading={0,px(78),g.width,g.hero_rect.top};invalidate_content(heading);}
    if(changed)invalidate_content(g.table_rect);
    motion_sync();g.first_refresh=1;g.refreshing=0;
}

static int next_message(MSG *message){
    for(;;){
        HANDLE timer=g.motion?dd_motion_timer(g.motion):NULL;
        DWORD result=MsgWaitForMultipleObjectsEx(timer?1:0,timer?&timer:NULL,INFINITE,QS_ALLINPUT,MWMO_INPUTAVAILABLE);
        if(result==WAIT_FAILED)return -1;
        if(timer&&result==WAIT_OBJECT_0)dd_motion_step(g.motion);
        if(PeekMessageW(message,NULL,0,0,PM_REMOVE))return message->message==WM_QUIT?0:1;
    }
}

static void show_dialog_prefilled(int kind,const wchar_t *initial_url){
    int previous=g.modal;g.modal=1;motion_sync();
    uint32_t old_max=0;for(int i=0;i<g.count;i++)if(g.jobs[i].id>old_max)old_max=g.jobs[i].id;
    wchar_t notice[256]=L"";
    int accepted=dd_dialog_show_prefilled(g.window,g.instance,kind,initial_url,notice,256);
    g.modal=previous;motion_sync();
    if(accepted&&notice[0]){wcsncpy(g.notice,notice,255);g.notice[255]=0;SetTimer(g.window,2,5000,NULL);}
    if(accepted&&kind==1){
        int old_filter=g.filter;g.filter=0;InvalidateRect(g.filters[old_filter],NULL,FALSE);InvalidateRect(g.filters[0],NULL,FALSE);
        SetWindowTextW(g.search,L"");SendMessageW(g.category,CB_SETCURSEL,0,0);
        g.count=dd_snapshot(g.jobs,DD_MAX_JOBS);
        for(int i=0;i<g.count;i++)if(g.jobs[i].id>old_max){g.selected=g.jobs[i].id;break;}
    }
    ui_refresh();SetActiveWindow(g.window);
    SetFocus(g.library_open&&g.shown_count?g.list:g.motion?dd_motion_window(g.motion):g.buttons[0]);
    ensure_focus_visible();
}

static void show_add(void) { show_dialog_prefilled(1,NULL); }
static void show_settings(void) { show_dialog_prefilled(2,NULL);clipboard_sync(); }

static void clipboard_sync(void) {
    DDSettings settings;
    dd_get_settings(&settings);
    if(settings.clipboard_monitor&&!g.clipboard_registered) {
        g.clipboard_registered=AddClipboardFormatListener(g.window);
        g.clipboard_sequence=GetClipboardSequenceNumber();
        if(!g.clipboard_registered) {
            wcsncpy(g.notice,L"Windows could not enable clipboard monitoring. Try saving Settings again.",255);
            SetTimer(g.window,2,8000,NULL);
        }
    } else if(!settings.clipboard_monitor&&g.clipboard_registered) {
        RemoveClipboardFormatListener(g.window);
        g.clipboard_registered=0;
        g.clipboard_url[0]=0;
    }
}

static void clipboard_offer(void) {
    if(!g.clipboard_registered)return;
    DWORD sequence=GetClipboardSequenceNumber();
    if(sequence==g.clipboard_sequence)return;
    if(!OpenClipboard(g.window))return;
    HGLOBAL memory=GetClipboardData(CF_UNICODETEXT);
    const wchar_t *value=memory?GlobalLock(memory):NULL;
    size_t capacity=memory?GlobalSize(memory)/sizeof(wchar_t):0;
    if(value) {
        const wchar_t *end=wmemchr(value,0,capacity);
        if(end&&end-value<DD_URL_LEN&&(!_wcsnicmp(value,L"http://",7)||!_wcsnicmp(value,L"https://",8))&&!wcspbrk(value,L" \r\n\t\\\"")) {
            wcsncpy(g.clipboard_url,value,DD_URL_LEN-1);
            g.clipboard_url[DD_URL_LEN-1]=0;
            wcsncpy(g.notice,L"Copied link detected. Press Ctrl+Shift+N to review and add it.",255);
            SetTimer(g.window,2,12000,NULL);
            RECT footer={0,g.height-px(32),g.width,g.height};
            invalidate_content(footer);
        }
        GlobalUnlock(memory);
    }
    CloseClipboard();
    g.clipboard_sequence=sequence;
}

static void transfer_list_file(int importing,int csv) {
    wchar_t path[DD_PATH_LEN]=L"Delta-downloads.json",error[DD_ERROR_LEN]=L"";
    if(csv)wcscpy(path,L"Delta-downloads.csv");
    OPENFILENAMEW picker={0};
    picker.lStructSize=sizeof(picker);
    picker.hwndOwner=g.window;
    picker.lpstrFilter=importing?L"JSON or CSV download list\0*.json;*.csv\0\0":csv?L"CSV download list (*.csv)\0*.csv\0\0":L"JSON download list (*.json)\0*.json\0\0";
    picker.lpstrFile=path;
    picker.nMaxFile=DD_PATH_LEN;
    picker.lpstrDefExt=csv?L"csv":L"json";
    picker.lpstrTitle=importing?L"Import downloads as paused":L"Export download list";
    picker.Flags=OFN_EXPLORER|OFN_PATHMUSTEXIST|OFN_NOCHANGEDIR|(importing?OFN_FILEMUSTEXIST:OFN_OVERWRITEPROMPT);
    int previous=g.modal;
    g.modal=1;
    motion_sync();
    int accepted=importing?GetOpenFileNameW(&picker):GetSaveFileNameW(&picker);
    if(accepted) {
        int result=importing?dd_import_list(path,error,DD_ERROR_LEN):dd_export_list(path,error,DD_ERROR_LEN);
        wchar_t body[DD_ERROR_LEN+160];
        if(importing&&result>=0)swprintf(body,DD_ERROR_LEN+160,L"%d download%ls imported paused. Choose Resume to start.\n\n%ls",result,result==1?L"":L"s",error);
        else if(!importing&&result)swprintf(body,DD_ERROR_LEN+160,L"The download list was exported successfully.");
        else swprintf(body,DD_ERROR_LEN+160,L"%ls",error[0]?error:L"The download list could not be processed.");
        modal_message(g.window,body,importing?L"Import downloads":L"Export downloads",MB_OK|((importing?result>=0:result)?MB_ICONINFORMATION:MB_ICONWARNING));
    }
    g.modal=previous;
    motion_sync();
    ui_refresh();
}


static void command(UINT id) {
    DDJob *job=selected_job();
    if(id>=ID_FILTER&&id<ID_FILTER+5){int old=g.filter;g.filter=(int)id-ID_FILTER;InvalidateRect(g.filters[old],NULL,FALSE);InvalidateRect(g.filters[g.filter],NULL,FALSE);ui_refresh();return;}
    switch(id) {
        case ID_ADD: show_add(); break;
        case ID_CLIPBOARD_ADD:
            if(g.clipboard_url[0])show_dialog_prefilled(1,g.clipboard_url);
            break;
        case ID_EXPORT: transfer_list_file(0,0);break;
        case ID_EXPORT_CSV: transfer_list_file(0,1);break;
        case ID_IMPORT: transfer_list_file(1,0);break;
        case ID_EMPTY_ADD:
            if(g.count) { int old=g.filter;g.filter=0;InvalidateRect(g.filters[old],NULL,FALSE);InvalidateRect(g.filters[0],NULL,FALSE);SetWindowTextW(g.search,L""); SendMessageW(g.category,CB_SETCURSEL,0,0); ui_refresh(); }
            else show_add();
            break;
        case ID_RESUME: if(job) dd_start(job->id); break;
        case ID_PAUSE: if(job) dd_pause(job->id); break;
        case ID_FOLDER: open_folder(job); break;
        case ID_OPEN:
            if(job && job->status==DD_COMPLETED) {
                if((INT_PTR)ShellExecuteW(g.window,L"open",job->path,NULL,NULL,SW_SHOWNORMAL)<=32) modal_message(g.window,L"Windows could not open this file. Use Open folder to locate it.",L"Open file",MB_OK|MB_ICONERROR);
            } else if(job && job->status==DD_ERROR) {
                wchar_t issue[DD_ERROR_LEN+160];
                swprintf(issue,DD_ERROR_LEN+160,L"%ls\n\n%ls\n\nChoose Retry to start this download again.",job->name,job->error[0]?job->error:L"The transfer could not be completed.");
                if(modal_message(g.window,issue,L"Download needs attention",MB_RETRYCANCEL|MB_ICONWARNING)==IDRETRY) dd_start(job->id);
            }
            break;
        case ID_REMOVE:
            if(job) {
                if(job->status==DD_COMPLETED || modal_message(g.window,L"Remove this download and its partial transfer data?\n\nCompleted files are kept on disk.",L"Remove download",MB_YESNO|MB_ICONQUESTION|MB_DEFBUTTON2)==IDYES) { uint32_t id_to_remove=job->id; g.selected=0; dd_remove(id_to_remove); }
            }
            break;
        case ID_COPY: if(job) copy_clipboard(job->url); break;
        case ID_SETTINGS: show_settings(); break;
        case ID_LIBRARY:
            g.library_open=!g.library_open;g.scroll_y=0;
            SetWindowTextW(g.library_button,g.library_open?L"Hide files":L"All files");
            ui_layout();ui_refresh();
            if(g.library_open){SetFocus(g.shown_count?g.list:g.category);ensure_focus_visible();}
            else{SetFocus(g.search);RedrawWindow(g.window,NULL,NULL,RDW_INVALIDATE|RDW_ERASE|RDW_ALLCHILDREN|RDW_UPDATENOW);}
            break;
        case ID_REPLAY: if(g.motion)dd_motion_replay(g.motion);break;
        case ID_DECK_PREV: if(g.deck_page>0)g.deck_page--;dock_sync();break;
        case ID_DECK_NEXT: if((g.deck_page+1)*3<g.shown_count)g.deck_page++;dock_sync();break;
        case ID_MOTION: g.motion_paused=!g.motion_paused;SetWindowTextW(g.motion_button,g.motion_paused?L"Resume animation":L"Pause animation");motion_sync();break;
        case ID_RESUME_ALL: dd_start_all(); break;
        case ID_PAUSE_ALL: dd_pause_all(); break;
        case ID_ABOUT:
            modal_message(g.window,L"Delta Downloader 1.3.0 — Caramella / Pop Concert\n\nAn original Windows download manager, written in C.\n\nAdd direct HTTP/HTTPS links, manage your queue, pause and resume transfers, set speed limits, and schedule downloads. Segmented transfer and resume depend on server support.\n\nThe included Chrome/Edge extension sends chosen links to Delta. Automatic interception, protected-stream capture and DRM decryption are not provided.\n\nKeyboard shortcuts\nCtrl+N  Add URLs\nCtrl+F  Find a download\nCtrl+Shift+N  Review a copied link\nSpace  Pause or resume the selected download\nEnter  Open a completed file\nDelete  Remove the selected download\n\nOptional MD5 or SHA-256 verifies a file before it is committed. File menu imports and exports JSON or CSV lists. Proxy and clipboard monitoring are in Settings. Connection settings apply to new transfers. Paused files and queue state are saved locally.",L"About Delta Downloader",MB_OK|MB_ICONINFORMATION);
            break;
    }
    ui_refresh();
}

static void context_menu(int x,int y) {
    DDJob *job=selected_job();
    HMENU menu=CreatePopupMenu();
    AppendMenuW(menu,MF_STRING|(!job || job->status==DD_COMPLETED?MF_GRAYED:0),ID_RESUME,L"Resume");
    AppendMenuW(menu,MF_STRING|(!job || job->status==DD_COMPLETED?MF_GRAYED:0),ID_PAUSE,L"Pause");
    AppendMenuW(menu,MF_STRING|(!job || (job->status!=DD_COMPLETED && job->status!=DD_ERROR)?MF_GRAYED:0),ID_OPEN,job && job->status==DD_ERROR?L"View error / Retry…":L"Open file");
    AppendMenuW(menu,MF_STRING,ID_FOLDER,L"Open folder");
    AppendMenuW(menu,MF_STRING|(!job?MF_GRAYED:0),ID_COPY,L"Copy download URL");
    AppendMenuW(menu,MF_SEPARATOR,0,NULL);
    AppendMenuW(menu,MF_STRING,ID_RESUME_ALL,L"Resume all");
    AppendMenuW(menu,MF_STRING,ID_PAUSE_ALL,L"Pause all");
    AppendMenuW(menu,MF_SEPARATOR,0,NULL);
    AppendMenuW(menu,MF_STRING,ID_EXPORT,L"Export download list…");
    AppendMenuW(menu,MF_STRING,ID_IMPORT,L"Import download list…");
    AppendMenuW(menu,MF_STRING|(!g.clipboard_url[0]?MF_GRAYED:0),ID_CLIPBOARD_ADD,L"Review copied link…");
    AppendMenuW(menu,MF_SEPARATOR,0,NULL);
    AppendMenuW(menu,MF_STRING|(!job?MF_GRAYED:0),ID_REMOVE,L"Remove from list");
    int old_modal=g.modal;g.modal=1;motion_sync();
    UINT chosen=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,x,y,0,g.window,NULL); DestroyMenu(menu);
    g.modal=old_modal;motion_sync();
    if(chosen) command(chosen);
}

static LRESULT CALLBACK window_proc(HWND window,UINT message,WPARAM wp,LPARAM lp) {
    switch(message) {
        case WM_CREATE: {
            g.window=window; g.rail=0;
            HMENU menu=CreateMenu(),file_menu=CreatePopupMenu();
            AppendMenuW(file_menu,MF_STRING,ID_ADD,L"Add URLs…\tCtrl+N");
            AppendMenuW(file_menu,MF_STRING,ID_CLIPBOARD_ADD,L"Review copied link…\tCtrl+Shift+N");
            AppendMenuW(file_menu,MF_SEPARATOR,0,NULL);
            AppendMenuW(file_menu,MF_STRING,ID_IMPORT,L"Import download list…");
            AppendMenuW(file_menu,MF_STRING,ID_EXPORT,L"Export download list…");
            AppendMenuW(menu,MF_POPUP,(UINT_PTR)file_menu,L"&File");
            SetMenu(window,menu);
            clipboard_sync();
            BOOL animate=TRUE;SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION,0,&animate,0);g.reduced_motion=!animate;
            BOOL dark=FALSE;DwmSetWindowAttribute(window,20,&dark,sizeof(dark));
            COLORREF cap=RGB(249,201,236);DwmSetWindowAttribute(window,35,&cap,sizeof(cap));COLORREF caption_ink=C_INK;DwmSetWindowAttribute(window,36,&caption_ink,sizeof(caption_ink));
            g.buttons[0]=button(window,L"+  Add URL",ID_ADD);
            g.buttons[1]=button(window,L"Resume",ID_RESUME);
            g.buttons[2]=button(window,L"Pause",ID_PAUSE);
            g.buttons[3]=button(window,L"Open folder",ID_FOLDER);
            g.buttons[4]=button(window,L"Remove",ID_REMOVE);
            g.buttons[5]=button(window,L"Settings",ID_SETTINGS);
            for(int i=0;i<5;i++) g.filters[i]=button(window,filter_names[i],ID_FILTER+i);
            g.about=button(window,L"About Delta",ID_ABOUT);
            g.motion_button=button(window,L"Pause animation",ID_MOTION);
            g.library_button=button(window,L"All files",ID_LIBRARY);
            g.replay_button=button(window,L"Replay show",ID_REPLAY);
            g.deck_prev=button(window,L"‹",ID_DECK_PREV);g.deck_next=button(window,L"›",ID_DECK_NEXT);
            SetWindowTextW(g.deck_prev,L"‹ Previous downloads");SetWindowTextW(g.deck_next,L"Next downloads ›");
            g.tempo=control(window,TRACKBAR_CLASSW,L"Dance tempo",WS_TABSTOP|TBS_HORZ|TBS_NOTICKS,ID_TEMPO);
            SendMessageW(g.tempo,TBM_SETRANGE,TRUE,MAKELPARAM(100,190));SendMessageW(g.tempo,TBM_SETPOS,TRUE,164);
            SendMessageW(g.tempo,TBM_SETLINESIZE,0,1);SendMessageW(g.tempo,TBM_SETPAGESIZE,0,10);
            g.tempo_label=control(window,L"STATIC",L"164 BPM",SS_CENTER,0);set_font(g.tempo_label,g.small);
            g.energy=control(window,L"COMBOBOX",L"Animation energy",WS_TABSTOP|CBS_DROPDOWNLIST|WS_VSCROLL,ID_ENERGY);
            SendMessageW(g.energy,CB_ADDSTRING,0,(LPARAM)L"Full energy");SendMessageW(g.energy,CB_ADDSTRING,0,(LPARAM)L"Gentle");SendMessageW(g.energy,CB_ADDSTRING,0,(LPARAM)L"Reduced motion");SendMessageW(g.energy,CB_SETCURSEL,0,0);set_font(g.energy,g.small);
            dd_theme_bitmap_load(&g.wordmark,g.instance,DD_POP_WORDMARK_RESOURCE);
            g.motion=dd_motion_create(window,g.instance);
            if(g.motion){dd_motion_set_background(g.motion,C_WHITE);SetWindowPos(dd_motion_window(g.motion),HWND_BOTTOM,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);}
            else{SetWindowTextW(g.motion_button,L"Static view");EnableWindow(g.motion_button,FALSE);}
            g.category=control(window,L"COMBOBOX",L"",WS_TABSTOP|CBS_DROPDOWNLIST|WS_VSCROLL,ID_CATEGORY);
            for(int i=0;i<8;i++) SendMessageW(g.category,CB_ADDSTRING,0,(LPARAM)category_names[i]);
            SendMessageW(g.category,CB_SETCURSEL,0,0);
            g.search=edit(window,ID_SEARCH,ES_AUTOHSCROLL); SendMessageW(g.search,EM_SETLIMITTEXT,255,0);
            SendMessageW(g.search,EM_SETCUEBANNER,TRUE,(LPARAM)L"Search downloads  ·  Ctrl+F");
            g.list=CreateWindowExW(0,WC_LISTVIEWW,L"Downloads",WS_CHILD|WS_VISIBLE|WS_TABSTOP|LVS_REPORT|LVS_SINGLESEL|LVS_SHOWSELALWAYS|LVS_SHAREIMAGELISTS,0,0,0,0,window,(HMENU)(INT_PTR)ID_LIST,g.instance,NULL);
            set_font(g.list,g.body);
            SetWindowTheme(g.list,L"Explorer",NULL);
            SetWindowTheme(g.category,L"Explorer",NULL);
            ListView_SetExtendedListViewStyle(g.list,LVS_EX_FULLROWSELECT|LVS_EX_DOUBLEBUFFER|LVS_EX_LABELTIP);
            ListView_SetBkColor(g.list,C_WHITE); ListView_SetTextBkColor(g.list,C_WHITE);
            const wchar_t *columns[]={L"File name",L"Size",L"Status",L"Progress",L"Speed",L"Remaining"};
            for(int i=0;i<6;i++) { LVCOLUMNW c={0}; c.mask=LVCF_TEXT|LVCF_WIDTH|LVCF_FMT; c.pszText=(wchar_t*)columns[i]; c.cx=px(120); c.fmt=LVCFMT_LEFT; ListView_InsertColumn(g.list,i,&c); }
            set_font(ListView_GetHeader(g.list),g.small);
            SetWindowSubclass(ListView_GetHeader(g.list),header_proc,1,0);
            g.empty_add=button(window,L"+  Add your first download",ID_EMPTY_ADD);
            g.detail_url=control(window,L"EDIT",L"",WS_TABSTOP|ES_READONLY|ES_AUTOHSCROLL,501);
            g.detail_path=control(window,L"EDIT",L"",WS_TABSTOP|ES_READONLY|ES_AUTOHSCROLL,502);
            set_font(g.detail_url,g.small); set_font(g.detail_path,g.small);
            SetTimer(window,1,250,NULL); ui_layout(); ui_refresh(); return 0;
        }
        case WM_SIZE:if(wp==SIZE_MINIMIZED){motion_sync();return 0;}if(g.list&&!g.in_layout){ui_layout();ui_refresh();motion_sync();}return 0;
        case WM_SHOWWINDOW: if(g.motion)motion_sync();break;
        case WM_SETTINGCHANGE:{BOOL animate=TRUE;SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION,0,&animate,0);g.reduced_motion=!animate;motion_sync();break;}
        case WM_GETMINMAXINFO: {
            MINMAXINFO *m=(MINMAXINFO*)lp;MONITORINFO info={0};info.cbSize=sizeof(info);GetMonitorInfoW(MonitorFromWindow(window,MONITOR_DEFAULTTONEAREST),&info);
            RECT minimum={0,0,px(800),px(520)};AdjustWindowRectEx(&minimum,(DWORD)GetWindowLongPtrW(window,GWL_STYLE),TRUE,(DWORD)GetWindowLongPtrW(window,GWL_EXSTYLE));
            m->ptMinTrackSize.x=min_i(minimum.right-minimum.left,info.rcWork.right-info.rcWork.left);m->ptMinTrackSize.y=min_i(minimum.bottom-minimum.top,info.rcWork.bottom-info.rcWork.top);return 0;
        }
        case WM_DPICHANGED: {
            g.dpi=HIWORD(wp); fonts_create();
            set_font(g.list,g.body); set_font(ListView_GetHeader(g.list),g.small); set_font(g.search,g.body); set_font(g.category,g.body);
            for(int i=0;i<6;i++) set_font(g.buttons[i],g.body);
            for(int i=0;i<5;i++) set_font(g.filters[i],g.body);
            set_font(g.about,g.body);set_font(g.motion_button,g.body); set_font(g.empty_add,g.body); set_font(g.detail_url,g.small); set_font(g.detail_path,g.small);
            set_font(g.library_button,g.small);set_font(g.replay_button,g.body);set_font(g.deck_prev,g.small);set_font(g.deck_next,g.small);set_font(g.energy,g.small);set_font(g.tempo_label,g.small);
            RECT *r=(RECT*)lp; SetWindowPos(window,NULL,r->left,r->top,r->right-r->left,r->bottom-r->top,SWP_NOZORDER|SWP_NOACTIVATE); ui_layout(); return 0;
        }
        case WM_CLIPBOARDUPDATE:
            clipboard_offer();
            return 0;
        case WM_ENTERMENULOOP:
            g.menu_previous_modal=g.modal;
            g.modal=1;
            motion_sync();
            break;
        case WM_EXITMENULOOP:
            g.modal=g.menu_previous_modal;
            motion_sync();
            break;
        case WM_INITMENUPOPUP:
            EnableMenuItem((HMENU)wp,ID_CLIPBOARD_ADD,MF_BYCOMMAND|(g.clipboard_url[0]?MF_ENABLED:MF_GRAYED));
            break;
        case WM_TIMER:
            if(wp==1) { if(!g.tick_thread)dd_tick();if(!IsIconic(window)&&!g.modal)ui_refresh();if(g.review_seconds&&GetTickCount64()-g.review_started>=(ULONGLONG)g.review_seconds*1000)PostMessageW(window,WM_CLOSE,0,0); }
            if(wp==2) { g.notice[0]=0; KillTimer(window,2); InvalidateRect(window,NULL,FALSE); }
            return 0;
        case WM_VSCROLL:
        case WM_HSCROLL:{
            if((HWND)lp==g.tempo){g.tempo_bpm=(int)SendMessageW(g.tempo,TBM_GETPOS,0,0);wchar_t tempo[32];swprintf(tempo,32,L"%d BPM",g.tempo_bpm);set_text_changed(g.tempo_label,tempo);motion_sync();RECT footer={0,g.height-px(32),g.width,g.height};invalidate_content(footer);return 0;}
            int bar=message==WM_VSCROLL?SB_VERT:SB_HORZ;SCROLLINFO si={0};si.cbSize=sizeof(si);si.fMask=SIF_ALL;GetScrollInfo(window,bar,&si);int pos=si.nPos;
            switch(LOWORD(wp)){case SB_LINEUP:pos-=px(32);break;case SB_LINEDOWN:pos+=px(32);break;case SB_PAGEUP:pos-=(int)si.nPage-px(32);break;case SB_PAGEDOWN:pos+=(int)si.nPage-px(32);break;case SB_THUMBTRACK:pos=si.nTrackPos;break;case SB_TOP:pos=0;break;case SB_BOTTOM:pos=si.nMax;break;}
            scroll_content(bar,pos);return 0;
        }
        case WM_MOUSEWHEEL:if(g.height>g.view_height){scroll_content(SB_VERT,g.scroll_y-GET_WHEEL_DELTA_WPARAM(wp)*px(48)/WHEEL_DELTA);return 0;}break;
        case WM_COMMAND:
            if(LOWORD(wp)==ID_SEARCH && HIWORD(wp)==EN_CHANGE) { ui_refresh(); return 0; }
            if(LOWORD(wp)==ID_CATEGORY && HIWORD(wp)==CBN_SELCHANGE) { ui_refresh(); return 0; }
            if(LOWORD(wp)==ID_ENERGY && HIWORD(wp)==CBN_SELCHANGE){g.energy_mode=(int)SendMessageW(g.energy,CB_GETCURSEL,0,0);motion_sync();RECT footer={0,g.height-px(32),g.width,g.height};invalidate_content(footer);return 0;}
            if(HIWORD(wp)==BN_CLICKED || HIWORD(wp)==0) command(LOWORD(wp));
            return 0;
        case WM_NOTIFY: {
            NMHDR *hdr=(NMHDR*)lp;
            if(hdr->hwndFrom==g.tempo&&hdr->code==NM_CUSTOMDRAW){
                NMCUSTOMDRAW *cd=(NMCUSTOMDRAW*)lp;
                if(cd->dwDrawStage==CDDS_PREPAINT)return CDRF_NOTIFYITEMDRAW;
                if(cd->dwDrawStage==CDDS_ITEMPREPAINT){RECT r=cd->rc;if(cd->dwItemSpec==TBCD_CHANNEL){r.top=(r.top+r.bottom)/2-px(3);r.bottom=r.top+px(6);rounded(cd->hdc,r,px(6),RGB(222,199,236),RGB(202,165,222));return CDRF_SKIPDEFAULT;}if(cd->dwItemSpec==TBCD_THUMB){r.left=(r.left+r.right)/2-px(4);r.right=r.left+px(8);rounded(cd->hdc,r,px(7),RGB(173,86,229),RGB(136,53,194));return CDRF_SKIPDEFAULT;}return CDRF_SKIPDEFAULT;}
            }
            if(hdr->hwndFrom==ListView_GetHeader(g.list)&&hdr->code==NM_CUSTOMDRAW){
                NMCUSTOMDRAW *cd=(NMCUSTOMDRAW*)lp;
                if(cd->dwDrawStage==CDDS_PREPAINT)return CDRF_NOTIFYITEMDRAW;
                if(cd->dwDrawStage==CDDS_ITEMPREPAINT){RECT r=cd->rc;fill(cd->hdc,r,C_WHITE);HDITEMW item={0};wchar_t caption[64];item.mask=HDI_TEXT;item.pszText=caption;item.cchTextMax=64;Header_GetItem(hdr->hwndFrom,(int)cd->dwItemSpec,&item);r.left+=px(14);text(cd->hdc,g.small,C_MUTED,caption,r,DT_SINGLELINE|DT_VCENTER);line(cd->hdc,cd->rc.left,cd->rc.bottom-1,cd->rc.right,cd->rc.bottom-1,C_LINE);return CDRF_SKIPDEFAULT;}
            }
            if(hdr->hwndFrom==g.list) {
                if(hdr->code==NM_CUSTOMDRAW) {
                    NMLVCUSTOMDRAW *draw=(NMLVCUSTOMDRAW*)lp;
                    if(draw->nmcd.dwDrawStage==CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
                    if(draw->nmcd.dwDrawStage==CDDS_ITEMPREPAINT) { draw_row(draw); return CDRF_SKIPDEFAULT; }
                }
                if(hdr->code==LVN_ITEMCHANGED) {
                    NMLISTVIEW *change=(NMLISTVIEW*)lp;
                    if((change->uNewState&LVIS_SELECTED) && change->iItem>=0) {
                        g.selected=list_id(change->iItem);
                        DDJob *j=selected_job(); if(j) { set_text_changed(g.detail_url,j->url); set_text_changed(g.detail_path,j->path); }
                        ui_refresh();
                    }
                    return 0;
                }
                if(hdr->code==NM_DBLCLK) { command(ID_OPEN); return 0; }
                if(hdr->code==NM_RCLICK) { POINT p; GetCursorPos(&p); context_menu(p.x,p.y); return 0; }
                if(hdr->code==LVN_KEYDOWN) {
                    NMLVKEYDOWN *key=(NMLVKEYDOWN*)lp;
                    if(key->wVKey==VK_DELETE) command(ID_REMOVE);
                    if(key->wVKey==VK_RETURN) command(ID_OPEN);
                    if(key->wVKey==VK_SPACE) { DDJob *j=selected_job(); if(j) command(j->status==DD_DOWNLOADING || j->status==DD_CONNECTING || j->status==DD_QUEUED?ID_PAUSE:ID_RESUME); }
                    return 0;
                }
            }
            break;
        }
        case WM_COPYDATA: {
            COPYDATASTRUCT *data=(COPYDATASTRUCT*)lp;
            if(data && data->dwData==0x44444C54 && data->lpData && data->cbData>=sizeof(wchar_t) && data->cbData<=DD_URL_LEN*sizeof(wchar_t) && data->cbData%sizeof(wchar_t)==0) {
                const wchar_t *url=(const wchar_t*)data->lpData;
                if(url[data->cbData/sizeof(wchar_t)-1]==0) {
                    wchar_t error[DD_ERROR_LEN]=L"";
                    int added=dd_add(url,NULL,1,error,DD_ERROR_LEN);
                    if(!added) {
                        wcsncpy(g.notice,error[0]?error:L"The link could not be added.",255); g.notice[255]=0;
                        SetTimer(window,2,12000,NULL);
                    }
                    if(IsIconic(window)) ShowWindow(window,SW_RESTORE);
                    SetForegroundWindow(window); ui_refresh(); return added?1:2;
                }
            }
            return FALSE;
        }
        case DD_MOTION_QUEUE_SELECT:{
            uint32_t id=(uint32_t)wp;DDJob *found=NULL;for(int i=0;i<g.count;i++)if(g.jobs[i].id==id){found=&g.jobs[i];break;}
            if(found){g.selected=id;for(int i=0;i<g.shown_count;i++)ListView_SetItemState(g.list,i,list_id(i)==id?LVIS_SELECTED|LVIS_FOCUSED:0,LVIS_SELECTED|LVIS_FOCUSED);if(lp==1)command(ID_RESUME);else if(lp==2)command(ID_PAUSE);else ui_refresh();}return 0;
        }
        case WM_CONTEXTMENU:if((HWND)wp==window){int x=GET_X_LPARAM(lp),y=GET_Y_LPARAM(lp);if(x==-1&&y==-1){POINT p={px(32),px(160)};ClientToScreen(window,&p);x=p.x;y=p.y;}context_menu(x,y);return 0;}break;
        case WM_DRAWITEM: draw_button((DRAWITEMSTRUCT*)lp); return TRUE;
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX:
        case WM_CTLCOLORBTN:
            SetTextColor((HDC)wp,C_INK); SetBkColor((HDC)wp,C_WHITE); return (LRESULT)g.white_brush;
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps; HDC target=BeginPaint(window,&ps);
            if(!g.back_dc)g.back_dc=CreateCompatibleDC(target);
            if(!g.back_bitmap||g.back_w!=g.width||g.back_h!=g.height){
                if(g.back_bitmap){SelectObject(g.back_dc,g.back_original);DeleteObject(g.back_bitmap);}
                g.back_bitmap=CreateCompatibleBitmap(target,max_i(1,g.width),max_i(1,g.height));
                g.back_original=(HBITMAP)SelectObject(g.back_dc,g.back_bitmap);g.back_w=g.width;g.back_h=g.height;
            }
            int saved=SaveDC(g.back_dc);IntersectClipRect(g.back_dc,ps.rcPaint.left+g.scroll_x,ps.rcPaint.top+g.scroll_y,ps.rcPaint.right+g.scroll_x,ps.rcPaint.bottom+g.scroll_y);paint_main(g.back_dc);RestoreDC(g.back_dc,saved);BitBlt(target,ps.rcPaint.left,ps.rcPaint.top,ps.rcPaint.right-ps.rcPaint.left,ps.rcPaint.bottom-ps.rcPaint.top,g.back_dc,ps.rcPaint.left+g.scroll_x,ps.rcPaint.top+g.scroll_y,SRCCOPY);
            EndPaint(window,&ps); return 0;
        }
        case WM_CLOSE:
            g.closing=1;motion_sync(); KillTimer(window,1); dd_save(); DestroyWindow(window); return 0;
        case WM_DESTROY:
            if(g.clipboard_registered)RemoveClipboardFormatListener(window);
            if(g.motion){dd_motion_destroy(g.motion);g.motion=NULL;}PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(window,message,wp,lp);
}

static DWORD WINAPI engine_tick_worker(void *unused){
    (void)unused;for(;;){dd_tick();if(WaitForSingleObject(g.tick_stop,250)!=WAIT_TIMEOUT)break;}return 0;
}

int dd_ui_run(HINSTANCE instance,int show) {
    ZeroMemory(&g,sizeof(g)); g.instance=instance; g.dpi=96;g.tempo_bpm=164;
    wchar_t review[32];if(GetEnvironmentVariableW(L"DELTA_UI_REVIEW_SECONDS",review,32)){int seconds=_wtoi(review);if(seconds>=5&&seconds<=3600)g.review_seconds=seconds;}g.review_started=GetTickCount64();
    const wchar_t *window_class=g.review_seconds?L"DeltaDownloaderReviewWindow":DD_CLASS;
    HMODULE user32=GetModuleHandleW(L"user32.dll");
    typedef UINT(WINAPI *GetDpiForSystemFn)(void);
    GetDpiForSystemFn get_dpi=(GetDpiForSystemFn)(void*)GetProcAddress(user32,"GetDpiForSystem");
    if(get_dpi) g.dpi=get_dpi();
    CoInitializeEx(NULL,COINIT_APARTMENTTHREADED);BufferedPaintInit();
    INITCOMMONCONTROLSEX common={sizeof(common),ICC_LISTVIEW_CLASSES|ICC_STANDARD_CLASSES|ICC_BAR_CLASSES}; InitCommonControlsEx(&common);
    g.white_brush=CreateSolidBrush(C_WHITE); g.bg_brush=CreateSolidBrush(C_BG); fonts_create();
    WNDCLASSEXW wc={0}; wc.cbSize=sizeof(wc); wc.style=CS_HREDRAW|CS_VREDRAW; wc.lpfnWndProc=window_proc;
    wc.hInstance=instance; wc.hCursor=LoadCursorW(NULL,IDC_ARROW); wc.hIcon=LoadIconW(instance,MAKEINTRESOURCEW(1)); wc.hIconSm=wc.hIcon;
    if(!wc.hIcon) wc.hIcon=LoadIconW(NULL,IDI_APPLICATION);
    wc.lpszClassName=window_class; RegisterClassExW(&wc);
    RECT bounds={0,0,px(1280),px(880)};
    RECT work;SystemParametersInfoW(SPI_GETWORKAREA,0,&work,0);bounds.right=min_i(bounds.right,work.right-work.left-px(40));bounds.bottom=min_i(bounds.bottom,work.bottom-work.top-px(90)); AdjustWindowRectEx(&bounds,WS_OVERLAPPEDWINDOW,TRUE,WS_EX_CONTROLPARENT);
    HWND window=CreateWindowExW(WS_EX_CONTROLPARENT,window_class,g.review_seconds?L"Delta Downloader — Performance review":L"Delta Downloader",WS_OVERLAPPEDWINDOW|WS_CLIPCHILDREN|WS_VSCROLL|WS_HSCROLL,
                                work.left+max_i(0,(work.right-work.left-(bounds.right-bounds.left))/2),work.top+px(16),bounds.right-bounds.left,bounds.bottom-bounds.top,NULL,NULL,instance,NULL);
    if(!window){if(g.motion){dd_motion_destroy(g.motion);g.motion=NULL;}dd_motion_release_shared_resources();dd_theme_bitmap_free(&g.wordmark);BufferedPaintUnInit();CoUninitialize();return 1;}
    g.tick_stop=CreateEventW(NULL,TRUE,FALSE,NULL);if(g.tick_stop)g.tick_thread=CreateThread(NULL,0,engine_tick_worker,NULL,0,NULL);
    ShowWindow(window,show);motion_sync(); UpdateWindow(window);
    MSG message={0};
    while(next_message(&message)>0) {
        if(message.message==WM_KEYDOWN && GetKeyState(VK_CONTROL)<0) {
            if(message.wParam=='N') {
                if(GetKeyState(VK_SHIFT)<0)command(ID_CLIPBOARD_ADD);
                else show_add();
                continue;
            }
            if(message.wParam=='F') { SetFocus(g.search); SendMessageW(g.search,EM_SETSEL,0,-1);ensure_focus_visible();continue; }
            if(message.wParam=='L') { if(!g.library_open)command(ID_LIBRARY);else{SetFocus(g.list);ensure_focus_visible();}continue; }
        }
        if(message.message==WM_KEYDOWN&&(message.hwnd==window||(g.motion&&message.hwnd==dd_motion_window(g.motion)))){
            if(message.wParam==VK_SPACE){DDJob *job=selected_job();if(job)command(job->status==DD_DOWNLOADING||job->status==DD_CONNECTING||job->status==DD_QUEUED?ID_PAUSE:ID_RESUME);continue;}
            if(message.wParam==VK_DELETE){command(ID_REMOVE);continue;}if(message.wParam==VK_RETURN){command(ID_OPEN);continue;}
        }
        if(!IsDialogMessageW(window,&message)){TranslateMessage(&message);DispatchMessageW(&message);}else ensure_focus_visible();
    }
    if(g.tick_stop)SetEvent(g.tick_stop);
    if(g.tick_thread){WaitForSingleObject(g.tick_thread,INFINITE);CloseHandle(g.tick_thread);}
    if(g.tick_stop)CloseHandle(g.tick_stop);
    if(g.row_images) ImageList_Destroy(g.row_images);
    DeleteObject(g.body); DeleteObject(g.small); DeleteObject(g.title); DeleteObject(g.brand); DeleteObject(g.strong); DeleteObject(g.dialog_title);
    DeleteObject(g.number);dd_theme_bitmap_free(&g.wordmark);
    if(g.back_dc){SelectObject(g.back_dc,g.back_original);DeleteObject(g.back_bitmap);DeleteDC(g.back_dc);}
    DeleteObject(g.white_brush); DeleteObject(g.bg_brush);dd_motion_release_shared_resources();BufferedPaintUnInit();CoUninitialize();
    return (int)message.wParam;
}

