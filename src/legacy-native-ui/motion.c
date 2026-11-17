#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include "motion.h"
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include <limits.h>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
#define DD_MOTION_CLASS L"DeltaPopConcertSurface"
#define DD_TAU 6.28318530717958647692
#define DD_MOTION_HZ 60
#define DD_MOTION_FRAME (WM_APP+0x4d9)
#define DD_TEXT_FORMATS 7

typedef struct {
    BYTE *pixels;
    UINT width,height,stride;
    ID2D1Bitmap *bitmap;
} DDArtwork;
typedef struct {
    uint32_t id;
    wchar_t name[260],meta[160];
    int percent,action,selected;
    D2D1_RECT_F card,button;
} DDStageQueue;

struct DDMotion {
    HWND window,dispatch_window;
    HINSTANCE instance;
    HANDLE timer,stop_event,worker;
    volatile LONG frame_queued,frame_enabled;
    ID2D1Factory *factory;
    ID2D1HwndRenderTarget *target;
    ID2D1SolidColorBrush *brush;
    IDWriteFactory *text_factory;
    IDWriteTextFormat *font[DD_TEXT_FORMATS];
    ID2D1PathGeometry *star_path[2];
    DDArtwork art[2];
    LARGE_INTEGER frequency;
    int64_t epoch,deadline,last_present,phase_epoch;
    uint64_t frame_index,frames,missed;
    double progress,phase_saved,render_sum,last_render,last_interval,replay_time;
    float pixel_scale,dpi_scale;
    double pointer_x,pointer_y,target_x,target_y;
    int connections,transfer_active,reduced,paused,visible,running;
    int high_resolution,hardware,mouse_tracking,occluded;
    int width,height,tempo,energy,artwork_loaded;
    COLORREF background;
    wchar_t title[260],subtitle[1024],speed[80],eta[80],status[80];
    int percent,action,queue_count,queue_total;
    DDStageQueue queue[3];
    D2D1_RECT_F transfer_button;
    FILE *trace;
    int64_t trace_epoch,trace_flush;
};

static const GUID motion_factory_iid={
    0x06152247,0x6f50,0x465a,{0x92,0x45,0x11,0x8b,0xfd,0x3b,0x60,0x07}
};
static const GUID motion_text_factory_iid={
    0xb859ee5a,0xd838,0x4b5b,{0xa2,0xe8,0x1a,0xdc,0x7d,0x93,0xdb,0x48}
};
static ID2D1Factory *shared_factory;
static DWORD shared_factory_thread;
static int shared_factory_users,shared_factory_exit_registered;

void dd_motion_release_shared_resources(void) {
    if(shared_factory&&shared_factory_users==0&&shared_factory_thread==GetCurrentThreadId()) {
        ID2D1Factory_Release(shared_factory);
        shared_factory=NULL; shared_factory_thread=0;
    }
}

static int acquire_factory(DDMotion *m) {
    DWORD thread=GetCurrentThreadId();
    if(shared_factory&&shared_factory_thread!=thread) return 0;
    if(!shared_factory) {
        if(FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,&motion_factory_iid,NULL,(void **)&shared_factory))) return 0;
        shared_factory_thread=thread;
        if(!shared_factory_exit_registered) {
            if(atexit(dd_motion_release_shared_resources)==0) shared_factory_exit_registered=1;
        }
    }
    m->factory=shared_factory; ID2D1Factory_AddRef(m->factory); shared_factory_users++;
    return 1;
}

static int64_t clock_now(void) {
    LARGE_INTEGER value; QueryPerformanceCounter(&value); return value.QuadPart;
}
static double clamp(double value,double low,double high) {
    return value<low?low:value>high?high:value;
}
static D2D1_COLOR_F rgba(int r,int g,int b,float a) {
    D2D1_COLOR_F value={r/255.f,g/255.f,b/255.f,a}; return value;
}
static void color(DDMotion *m,int r,int g,int b,float a) {
    D2D1_COLOR_F value=rgba(r,g,b,a);
    ID2D1SolidColorBrush_SetColor(m->brush,&value);
}
static ID2D1Brush *brush(DDMotion *m) { return (ID2D1Brush *)m->brush; }
static D2D1_RECT_F rect(float x,float y,float w,float h) {
    D2D1_RECT_F value={x,y,x+w,y+h}; return value;
}
static D2D1_MATRIX_3X2_F base_transform(DDMotion *m) {
    D2D1_MATRIX_3X2_F value={0};
    value.m11=value.m22=m->dpi_scale; return value;
}
static D2D1_MATRIX_3X2_F rotated(DDMotion *m,float cx,float cy,double radians) {
    float c=(float)cos(radians),s=(float)sin(radians),dpi=m->dpi_scale;
    D2D1_MATRIX_3X2_F value={0};
    value.m11=c*dpi; value.m12=s*dpi; value.m21=-s*dpi; value.m22=c*dpi;
    value.dx=(cx-c*cx+s*cy)*dpi; value.dy=(cy-s*cx-c*cy)*dpi;
    return value;
}
static void segment(DDMotion *m,float x,float y,float x2,float y2,float width) {
    D2D1_POINT_2F p={x,y},q={x2,y2};
    ID2D1HwndRenderTarget_DrawLine(m->target,p,q,brush(m),fmaxf(width,.7f/m->dpi_scale),NULL);
}
static void ellipse(DDMotion *m,float x,float y,float rx,float ry,float stroke,int filled) {
    D2D1_ELLIPSE value={{x,y},rx,ry};
    if(filled) ID2D1HwndRenderTarget_FillEllipse(m->target,&value,brush(m));
    else ID2D1HwndRenderTarget_DrawEllipse(m->target,&value,brush(m),stroke,NULL);
}
static void rounded_rect(DDMotion *m,D2D1_RECT_F bounds,float radius,int fill,float stroke) {
    D2D1_ROUNDED_RECT value={bounds,radius,radius};
    if(fill) ID2D1HwndRenderTarget_FillRoundedRectangle(m->target,&value,brush(m));
    else ID2D1HwndRenderTarget_DrawRoundedRectangle(m->target,&value,brush(m),stroke,NULL);
}
static void text(DDMotion *m,const wchar_t *value,int font,D2D1_RECT_F bounds) {
    if(!value||!m->font[font]) return;
    ID2D1HwndRenderTarget_DrawText(m->target,value,(UINT32)wcslen(value),m->font[font],
        &bounds,brush(m),D2D1_DRAW_TEXT_OPTIONS_CLIP,DWRITE_MEASURING_MODE_NATURAL);
}
static void polygon(DDMotion *m,const D2D1_POINT_2F *points,UINT count,int fill,float stroke) {
    ID2D1PathGeometry *geometry=NULL;
    ID2D1GeometrySink *sink=NULL;
    if(count<3||FAILED(ID2D1Factory_CreatePathGeometry(m->factory,&geometry))) return;
    if(SUCCEEDED(ID2D1PathGeometry_Open(geometry,&sink))) {
        ID2D1GeometrySink_BeginFigure(sink,points[0],fill?D2D1_FIGURE_BEGIN_FILLED:D2D1_FIGURE_BEGIN_HOLLOW);
        ID2D1GeometrySink_AddLines(sink,points+1,count-1);
        ID2D1GeometrySink_EndFigure(sink,D2D1_FIGURE_END_CLOSED);
        if(SUCCEEDED(ID2D1GeometrySink_Close(sink))) {
            if(fill) ID2D1HwndRenderTarget_FillGeometry(m->target,(ID2D1Geometry *)geometry,brush(m),NULL);
            else ID2D1HwndRenderTarget_DrawGeometry(m->target,(ID2D1Geometry *)geometry,brush(m),stroke,NULL);
        }
        ID2D1GeometrySink_Release(sink);
    }
    ID2D1PathGeometry_Release(geometry);
}
static void star(DDMotion *m,float x,float y,float radius,double angle,int four) {
    int index=!!four;
    if(!m->star_path[index]) {
        ID2D1GeometrySink *sink=NULL;
        if(FAILED(ID2D1Factory_CreatePathGeometry(m->factory,&m->star_path[index]))) return;
        if(FAILED(ID2D1PathGeometry_Open(m->star_path[index],&sink))) {
            ID2D1PathGeometry_Release(m->star_path[index]); m->star_path[index]=NULL; return;
        }
        D2D1_POINT_2F points[10]; int count=four?8:10;
        for(int i=0;i<count;i++) {
            double a=i*DD_TAU/count,r=i%2?(four?.24:.47):1;
            points[i].x=(float)(cos(a)*r); points[i].y=(float)(sin(a)*r);
        }
        ID2D1GeometrySink_BeginFigure(sink,points[0],D2D1_FIGURE_BEGIN_FILLED);
        ID2D1GeometrySink_AddLines(sink,points+1,(UINT)count-1);
        ID2D1GeometrySink_EndFigure(sink,D2D1_FIGURE_END_CLOSED);
        HRESULT result=ID2D1GeometrySink_Close(sink); ID2D1GeometrySink_Release(sink);
        if(FAILED(result)) { ID2D1PathGeometry_Release(m->star_path[index]); m->star_path[index]=NULL; return; }
    }
    float c=(float)cos(angle)*radius*m->dpi_scale,s=(float)sin(angle)*radius*m->dpi_scale;
    D2D1_MATRIX_3X2_F transform={0};
    transform.m11=c; transform.m12=s; transform.m21=-s; transform.m22=c;
    transform.dx=x*m->dpi_scale; transform.dy=y*m->dpi_scale;
    D2D1_MATRIX_3X2_F previous;
    ID2D1HwndRenderTarget_GetTransform(m->target,&previous);
    ID2D1HwndRenderTarget_SetTransform(m->target,&transform);
    ID2D1HwndRenderTarget_FillGeometry(m->target,(ID2D1Geometry *)m->star_path[index],brush(m),NULL);
    ID2D1HwndRenderTarget_SetTransform(m->target,&previous);
}
static int load_image(DDMotion *m,IWICImagingFactory *wic,int id,DDArtwork *image) {
    HRSRC resource=FindResourceW(m->instance,MAKEINTRESOURCEW(id),RT_RCDATA);
    if(!resource) return 0;
    DWORD bytes=SizeofResource(m->instance,resource);
    HGLOBAL loaded=LoadResource(m->instance,resource);
    BYTE *data=loaded?(BYTE *)LockResource(loaded):NULL;
    if(!data||!bytes) return 0;
    IWICStream *stream=NULL;
    IWICBitmapDecoder *decoder=NULL;
    IWICBitmapFrameDecode *frame=NULL;
    IWICFormatConverter *converter=NULL;
    HRESULT result=IWICImagingFactory_CreateStream(wic,&stream);
    if(SUCCEEDED(result)) result=IWICStream_InitializeFromMemory(stream,data,bytes);
    if(SUCCEEDED(result)) result=IWICImagingFactory_CreateDecoderFromStream(wic,(IStream *)stream,NULL,WICDecodeMetadataCacheOnLoad,&decoder);
    if(SUCCEEDED(result)) result=IWICBitmapDecoder_GetFrame(decoder,0,&frame);
    if(SUCCEEDED(result)) result=IWICImagingFactory_CreateFormatConverter(wic,&converter);
    if(SUCCEEDED(result)) result=IWICFormatConverter_Initialize(converter,(IWICBitmapSource *)frame,&GUID_WICPixelFormat32bppPBGRA,WICBitmapDitherTypeNone,NULL,0,WICBitmapPaletteTypeCustom);
    if(SUCCEEDED(result)) result=IWICFormatConverter_GetSize(converter,&image->width,&image->height);
    uint64_t size=(uint64_t)image->width*image->height*4;
    if(SUCCEEDED(result)&&(!image->width||!image->height||size>UINT_MAX||size>128*1024*1024)) result=E_INVALIDARG;
    if(SUCCEEDED(result)) {
        image->stride=image->width*4;
        image->pixels=malloc((size_t)size);
        if(!image->pixels) result=E_OUTOFMEMORY;
    }
    if(SUCCEEDED(result)) result=IWICFormatConverter_CopyPixels(converter,NULL,image->stride,(UINT)size,image->pixels);
    if(converter) IWICFormatConverter_Release(converter);
    if(frame) IWICBitmapFrameDecode_Release(frame);
    if(decoder) IWICBitmapDecoder_Release(decoder);
    if(stream) IWICStream_Release(stream);
    if(FAILED(result)) { free(image->pixels); ZeroMemory(image,sizeof(*image)); return 0; }
    return 1;
}
static int load_artwork(DDMotion *m,HINSTANCE instance) {
    m->instance=instance;
    IWICImagingFactory *wic=NULL;
    HRESULT result=CoCreateInstance(&CLSID_WICImagingFactory,NULL,CLSCTX_INPROC_SERVER,&IID_IWICImagingFactory,(void **)&wic);
    if(FAILED(result)) return 0;
    int okay=load_image(m,wic,DD_POP_STAGE_RESOURCE,&m->art[0])&&
             load_image(m,wic,DD_POP_SPRITES_RESOURCE,&m->art[1]);
    IWICImagingFactory_Release(wic);
    m->artwork_loaded=okay;
    return okay;
}
static int create_text_formats(DDMotion *m) {
    HRESULT result=DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,&motion_text_factory_iid,(IUnknown **)&m->text_factory);
    if(FAILED(result)) return 0;
    const float sizes[DD_TEXT_FORMATS]={140,17,11,10,12,20,13};
    for(int i=0;i<DD_TEXT_FORMATS;i++) {
        result=IDWriteFactory_CreateTextFormat(m->text_factory,i==0?L"Arial Black":L"Segoe UI",NULL,
            i==0?DWRITE_FONT_WEIGHT_BLACK:(i==1||i==6)?DWRITE_FONT_WEIGHT_SEMI_BOLD:DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STYLE_NORMAL,DWRITE_FONT_STRETCH_NORMAL,sizes[i],L"en-us",&m->font[i]);
        if(FAILED(result)) return 0;
        IDWriteTextFormat_SetWordWrapping(m->font[i],DWRITE_WORD_WRAPPING_NO_WRAP);
        if(i==0) IDWriteTextFormat_SetTextAlignment(m->font[i],DWRITE_TEXT_ALIGNMENT_CENTER);
        else {
            IDWriteInlineObject *ellipsis=NULL;
            DWRITE_TRIMMING trimming={DWRITE_TRIMMING_GRANULARITY_CHARACTER,0,0};
            if(SUCCEEDED(IDWriteFactory_CreateEllipsisTrimmingSign(m->text_factory,m->font[i],&ellipsis))) {
                IDWriteTextFormat_SetTrimming(m->font[i],&trimming,ellipsis);
                IDWriteInlineObject_Release(ellipsis);
            }
        }
    }
    return 1;
}
static void release_target(DDMotion *m) {
    for(int i=0;i<2;i++) {
        if(m->art[i].bitmap) ID2D1Bitmap_Release(m->art[i].bitmap);
        m->art[i].bitmap=NULL;
    }
    if(m->brush) ID2D1SolidColorBrush_Release(m->brush);
    if(m->target) ID2D1HwndRenderTarget_Release(m->target);
    m->brush=NULL; m->target=NULL;
}
static int ensure_target(DDMotion *m) {
    if(m->target) return 1;
    if(!m->factory||m->width<=0||m->height<=0) return 0;
    D2D1_RENDER_TARGET_PROPERTIES properties={0};
    properties.type=D2D1_RENDER_TARGET_TYPE_HARDWARE;
    properties.pixelFormat.format=DXGI_FORMAT_B8G8R8A8_UNORM;
    properties.pixelFormat.alphaMode=D2D1_ALPHA_MODE_IGNORE;
    properties.dpiX=properties.dpiY=96;
    properties.minLevel=D2D1_FEATURE_LEVEL_DEFAULT;
    D2D1_HWND_RENDER_TARGET_PROPERTIES window={0};
    window.hwnd=m->window; window.pixelSize.width=(UINT32)m->width; window.pixelSize.height=(UINT32)m->height;
    window.presentOptions=D2D1_PRESENT_OPTIONS_IMMEDIATELY;
    HRESULT result=ID2D1Factory_CreateHwndRenderTarget(m->factory,&properties,&window,&m->target);
    m->hardware=SUCCEEDED(result);
    if(FAILED(result)) { properties.type=D2D1_RENDER_TARGET_TYPE_SOFTWARE; result=ID2D1Factory_CreateHwndRenderTarget(m->factory,&properties,&window,&m->target); }
    if(FAILED(result)) return 0;
    D2D1_COLOR_F initial=rgba(53,17,73,1);
    result=ID2D1HwndRenderTarget_CreateSolidColorBrush(m->target,&initial,NULL,&m->brush);
    D2D1_BITMAP_PROPERTIES bitmap_properties={{DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED},96,96};
    for(int i=0;i<2&&SUCCEEDED(result);i++) {
        D2D1_SIZE_U size={m->art[i].width,m->art[i].height};
        result=ID2D1HwndRenderTarget_CreateBitmap(m->target,size,m->art[i].pixels,m->art[i].stride,&bitmap_properties,&m->art[i].bitmap);
    }
    if(FAILED(result)) { release_target(m); return 0; }
    ID2D1HwndRenderTarget_SetAntialiasMode(m->target,D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    ID2D1HwndRenderTarget_SetTextAntialiasMode(m->target,D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    return 1;
}
static double phase_time(DDMotion *m,int64_t now) {
    return m->phase_saved+(m->running?(now-m->phase_epoch)/(double)m->frequency.QuadPart:0);
}
static void speaker(DDMotion *m,float x,float bottom,double t,int right) {
    float w=76,h=126;
    D2D1_MATRIX_3X2_F previous;
    ID2D1HwndRenderTarget_GetTransform(m->target,&previous);
    D2D1_MATRIX_3X2_F local=rotated(m,x+w/2,bottom-h/2,right?.14:-.14);
    ID2D1HwndRenderTarget_SetTransform(m->target,&local);
    color(m,38,10,49,.5f); rounded_rect(m,rect(x+5,bottom-h+6,w,h),12,1,0);
    color(m,93,36,117,1); rounded_rect(m,rect(x,bottom-h,w,h),12,1,0);
    color(m,218,145,235,.9f); rounded_rect(m,rect(x+2,bottom-h+2,w-4,h-4),11,0,2);
    color(m,41,13,52,1); ellipse(m,x+w/2,bottom-h+26,13,13,0,1);
    color(m,159,87,190,1); ellipse(m,x+w/2,bottom-h+26,9,9,0,1);
    color(m,224,172,243,1); ellipse(m,x+w/2-2,bottom-h+24,4,4,0,1);
    float scale=m->energy==0?(float)(1+.045*sin(t*DD_TAU*m->tempo/120)):1;
    color(m,36,12,46,1); ellipse(m,x+w/2,bottom-42,28*scale,28*scale,0,1);
    color(m,193,106,214,1); ellipse(m,x+w/2,bottom-42,24*scale,24*scale,0,1);
    color(m,113,52,139,1); ellipse(m,x+w/2,bottom-42,19*scale,19*scale,0,1);
    color(m,235,149,222,1); ellipse(m,x+w/2,bottom-42,13*scale,13*scale,0,1);
    color(m,255,219,166,1); ellipse(m,x+w/2-2,bottom-44,8*scale,8*scale,0,1);
    color(m,151,244,211,.9f); rounded_rect(m,rect(x+27,bottom-9,22,3),1.5f,1,0);
    ID2D1HwndRenderTarget_SetTransform(m->target,&previous);
}
static void companion(DDMotion *m,float cx,float bottom,float size,double t) {
    float bob=m->energy==0?(float)sin(t*DD_TAU*m->tempo/60)*2:0;
    bottom+=bob;
    color(m,48,13,66,.25f); ellipse(m,cx,bottom+2,size*.47f,size*.07f,0,1);
    color(m,200,148,234,1);
    ellipse(m,cx-size*.34f,bottom-size*.65f,size*.09f,size*.2f,0,1);
    ellipse(m,cx+size*.34f,bottom-size*.65f,size*.09f,size*.2f,0,1);
    D2D1_POINT_2F body[3]={{cx,bottom-size},{cx+size*.48f,bottom-size*.11f},{cx-size*.48f,bottom-size*.11f}};
    color(m,230,185,255,1); polygon(m,body,3,1,0);
    color(m,57,20,79,1); polygon(m,body,3,0,3);
    color(m,171,107,216,1);
    ellipse(m,cx-size*.29f,bottom-size*.11f,size*.12f,size*.10f,0,1);
    ellipse(m,cx+size*.29f,bottom-size*.11f,size*.12f,size*.10f,0,1);
    color(m,57,20,79,1);
    ellipse(m,cx-size*.29f,bottom-size*.11f,size*.12f,size*.10f,2,0);
    ellipse(m,cx+size*.29f,bottom-size*.11f,size*.12f,size*.10f,2,0);
    D2D1_POINT_2F logo[3]={{cx,bottom-size*.75f},{cx+size*.09f,bottom-size*.57f},{cx-size*.09f,bottom-size*.57f}};
    color(m,125,66,170,1); polygon(m,logo,3,1,0);
    color(m,52,19,72,1); ellipse(m,cx-size*.16f,bottom-size*.43f,size*.035f,size*.065f,0,1);
    ellipse(m,cx+size*.16f,bottom-size*.43f,size*.035f,size*.065f,0,1);
    color(m,255,246,255,1); ellipse(m,cx-size*.15f,bottom-size*.45f,size*.013f,size*.018f,0,1);
    ellipse(m,cx+size*.17f,bottom-size*.45f,size*.013f,size*.018f,0,1);
    color(m,242,119,190,.85f); ellipse(m,cx-size*.26f,bottom-size*.33f,size*.07f,size*.035f,0,1);
    ellipse(m,cx+size*.26f,bottom-size*.33f,size*.07f,size*.035f,0,1);
    color(m,57,20,79,1); ellipse(m,cx,bottom-size*.29f,size*.115f,size*.09f,0,1);
    color(m,255,130,203,1); ellipse(m,cx,bottom-size*.265f,size*.075f,size*.045f,0,1);
}
static void draw_dancer(DDMotion *m,float x,float bottom,float height,double t,int row,float entrance) {
    const float cellw=362,cellh=543;
    int column=(m->reduced||m->energy==2)?0:(int)floor(t*m->tempo/60+(row?-.32:0));
    column=((column%4)+4)%4;
    float bob=m->energy==0?(float)(-3+3*cos(t*DD_TAU*m->tempo/120)):(float)sin(t*.8)*1.5f;
    float width=height*cellw/cellh;
    float y=bottom-height+(row?height*.0866f:0)+bob+(1-entrance)*35;
    float px=m->energy==0?(float)m->pointer_x*4.5f:0;
    D2D1_RECT_F destination=rect(x+px,y,width,height);
    D2D1_RECT_F source=rect(column*cellw,row*cellh,cellw,cellh);
    ID2D1HwndRenderTarget_DrawBitmap(m->target,m->art[1].bitmap,&destination,
        .45f+.55f*entrance,D2D1_BITMAP_INTERPOLATION_MODE_LINEAR,&source);
}
static void file_icon(DDMotion *m,float x,float y,float width,float height,int pdf) {
    color(m,pdf?241:249,pdf?80:205,pdf?104:90,1);
    rounded_rect(m,rect(x,y,width,height),2,1,0);
    color(m,pdf?151:113,pdf?41:77,pdf?74:75,1);
    rounded_rect(m,rect(x,y,width,height),2,0,1);
    if(!pdf) {
        for(int j=0;j<5;j++) { color(m,117,75,68,1); segment(m,x+width*.53f,y+4+j*3,x+width*.53f+2,y+4+j*3,1); }
        color(m,81,48,60,1); text(m,L"zip",3,rect(x+2,y+height-12,width-3,11));
    } else { color(m,255,248,254,1); text(m,L"pdf",3,rect(x+2,y+height-14,width-3,12)); }
}
static void progress_bar(DDMotion *m,D2D1_RECT_F bounds,int percent,int active,double t) {
    color(m,225,210,239,1); rounded_rect(m,bounds,6,1,0);
    color(m,201,172,221,1); rounded_rect(m,bounds,6,0,.7f);
    if(percent<=0) return;
    float width=(bounds.right-bounds.left)*(float)clamp(percent/100.,0,1);
    D2D1_RECT_F filled=bounds; filled.right=filled.left+width;
    color(m,166,77,241,1); rounded_rect(m,filled,6,1,0);
    if(width>9) {
        D2D1_RECT_F tip=filled; tip.left=fmaxf(filled.left,filled.right-width*.35f);
        color(m,143,236,207,1); rounded_rect(m,tip,5,1,0);
    }
    color(m,255,246,255,.28f);
    segment(m,filled.left+3,filled.top+2,filled.right-3,filled.top+2,1);
    if(active&&m->energy==0&&m->running) {
        float p=(float)fmod(t*.17,1);
        color(m,255,248,255,.2f);
        D2D1_RECT_F glint=rect(filled.left+p*fmaxf(0,width-13),bounds.top+1,fminf(13,width),bounds.bottom-bounds.top-2);
        rounded_rect(m,glint,3,1,0);
    }
}
static void transport(DDMotion *m,float cx,float cy,float radius,int action,int pink) {
    color(m,pink?248:221,pink?72:187,pink?186:250,1); ellipse(m,cx,cy,radius,radius,0,1);
    color(m,pink?214:171,pink?36:119,pink?161:216,1); ellipse(m,cx,cy,radius,radius,1,0);
    color(m,255,236,253,.9f); ellipse(m,cx,cy-1,radius-2,radius-2,.7f,0);
    color(m,67,20,88,1);
    if(action==2) {
        segment(m,cx-3.5f,cy-5,cx-3.5f,cy+5,2.2f);
        segment(m,cx+3.5f,cy-5,cx+3.5f,cy+5,2.2f);
    } else if(action==1) {
        D2D1_POINT_2F triangle[3]={{cx-3,cy-6},{cx+6,cy},{cx-3,cy+6}}; polygon(m,triangle,3,1,0);
    } else {
        segment(m,cx-5,cy,cx-1,cy+4,1.8f); segment(m,cx-1,cy+4,cx+6,cy-5,1.8f);
    }
}
static void transfer_card(DDMotion *m,float w,float h,double t,float entrance) {
    float cw=w<900?310:w<1050?340:390,ch=148;
    float cx=w*.5f,cy=h*.50f+30;
    cy=fminf(cy,h-270);
    cy=fmaxf(cy,210);
    float x=cx-cw/2,y=cy-ch/2;
    double tilt=m->energy==0?(-1.1+.7*sin(t*.7))*DD_TAU/360:-.8*DD_TAU/360;
    if(m->reduced||m->energy==2) tilt=-.8*DD_TAU/360;
    D2D1_MATRIX_3X2_F matrix=rotated(m,cx,cy,tilt);
    matrix.dx+=(m->energy==0?(float)m->pointer_x*2:0)*m->dpi_scale;
    matrix.dy+=((1-entrance)*14+(m->energy==0?(float)sin(t*.65)*1.8f:0))*m->dpi_scale;
    ID2D1HwndRenderTarget_SetTransform(m->target,&matrix);
    color(m,79,19,91,.24f); rounded_rect(m,rect(x+1,y+7,cw,ch),18,1,0);
    color(m,255,246,253,1); rounded_rect(m,rect(x,y,cw,ch),18,1,0);
    color(m,148,73,164,1); rounded_rect(m,rect(x,y,cw,ch),18,0,2);
    color(m,255,255,255,.95f); rounded_rect(m,rect(x+3,y+3,cw-6,ch-6),15,0,1.3f);
    file_icon(m,x+20,y+23,27,34,0);
    color(m,53,17,73,1); text(m,m->title,1,rect(x+62,y+22,cw-82,26));
    color(m,119,78,137,1); text(m,m->subtitle,2,rect(x+62,y+50,cw-82,19));
    D2D1_RECT_F progress=rect(x+20,y+86,cw-114,13);
    progress_bar(m,progress,m->percent,m->action==2,t);
    wchar_t percent[24];
    if(m->percent<0) wcscpy(percent,L"\x2014");
    else _snwprintf(percent,24,L"%d%%",m->percent);
    color(m,72,28,87,1); text(m,percent,4,rect(x+cw-83,y+82,40,20));
    float bx=x+cw-37,by=y+106;
    transport(m,bx,by,21,m->action,1);
    color(m,75,35,88,1); text(m,m->speed,2,rect(x+20,y+113,cw*.43f,19));
    text(m,m->eta,2,rect(x+cw*.44f,y+113,cw*.34f,19));
    m->transfer_button=rect((bx-25)*m->dpi_scale,(by-25)*m->dpi_scale,50*m->dpi_scale,50*m->dpi_scale);
    D2D1_MATRIX_3X2_F base=base_transform(m); ID2D1HwndRenderTarget_SetTransform(m->target,&base);
}
static void queue_dock(DDMotion *m,float w,float h,double t) {
    color(m,73,34,85,.87f); rounded_rect(m,rect(12,h-139,w-24,127),13,1,0);
    color(m,245,186,239,.9f); rounded_rect(m,rect(12,h-139,w-24,127),13,0,1);
    float gap=7,cardw=(w-42-2*gap)/3,top=h-96,cardh=72;
    for(int i=0;i<3;i++) {
        DDStageQueue *q=&m->queue[i];
        q->card=rect(0,0,0,0); q->button=q->card;
        if(i>=m->queue_count||!q->id) continue;
        float x=21+i*(cardw+gap);
        color(m,q->selected?255:255,q->selected?235:247,q->selected?252:254,1);
        rounded_rect(m,rect(x,top,cardw,cardh),9,1,0);
        color(m,q->selected?224:226,q->selected?149:191,q->selected?223:230,1);
        rounded_rect(m,rect(x,top,cardw,cardh),9,0,q->selected?1.5f:.8f);
        int pdf=wcsstr(q->name,L".pdf")||wcsstr(q->name,L".PDF");
        file_icon(m,x+10,top+17,20,27,pdf);
        color(m,55,20,70,1); text(m,q->name,cardw>300?6:4,rect(x+39,top+10,cardw-78,20));
        color(m,117,78,132,1); text(m,q->meta,3,rect(x+39,top+30,cardw-80,15));
        progress_bar(m,rect(x+39,top+51,cardw-103,7),q->percent,q->action==2,t);
        wchar_t percentage[20];
        if(q->percent<0) wcscpy(percentage,L"\x2014"); else _snwprintf(percentage,20,L"%d%%",q->percent);
        color(m,78,37,91,1); text(m,percentage,3,rect(x+cardw-58,top+46,29,17));
        float bx=x+cardw-21,by=top+32;
        transport(m,bx,by,14,q->action,0);
        q->card=rect(x*m->dpi_scale,top*m->dpi_scale,cardw*m->dpi_scale,cardh*m->dpi_scale);
        q->button=rect((bx-17)*m->dpi_scale,(by-17)*m->dpi_scale,34*m->dpi_scale,34*m->dpi_scale);
    }
    if(m->queue_count==0) {
        color(m,255,241,253,1); text(m,L"Your downloads appear here.",6,rect(31,top+8,w-62,23));
        color(m,234,201,241,1); text(m,L"Add a direct file URL, or change the filter to see your saved files.",2,rect(31,top+34,w-62,22));
    }
    D2D1_RECT_F tempo=rect(fmaxf(20,w-378),h-176,fminf(360,w-40),34);
    color(m,249,215,248,.96f); rounded_rect(m,tempo,12,1,0);
    color(m,186,113,202,1); rounded_rect(m,tempo,12,0,1);
    color(m,82,32,105,1); text(m,L"Dance tempo",3,rect(tempo.left+10,tempo.top+10,90,18));
}
static HRESULT render(DDMotion *m,int64_t now) {
    if(!ensure_target(m)) return E_FAIL;
    UINT dpi=GetDpiForWindow(m->window); m->dpi_scale=dpi?dpi/96.f:1;
    m->pixel_scale=m->dpi_scale;
    float w=m->width/m->dpi_scale,h=m->height/m->dpi_scale;
    double t=phase_time(m,now),beat=t*m->tempo/60;
    float entrance=(float)clamp((t-m->replay_time)/.8,0,1);
    entrance=1-powf(1-entrance,3);
    if(m->reduced||m->energy==2) entrance=1;
    D2D1_MATRIX_3X2_F base=base_transform(m),identity={0};
    identity.m11=identity.m22=1;
    ID2D1HwndRenderTarget_BeginDraw(m->target);
    ID2D1HwndRenderTarget_SetTransform(m->target,&identity);
    D2D1_COLOR_F clear=rgba(132,43,160,1); ID2D1HwndRenderTarget_Clear(m->target,&clear);
    ID2D1HwndRenderTarget_SetTransform(m->target,&base);

    float cover=fmaxf(w/m->art[0].width,h/m->art[0].height)*1.035f;
    float iw=m->art[0].width*cover,ih=m->art[0].height*cover;
    float px=m->energy==0?(float)m->pointer_x*1.8f:0,py=m->energy==0?(float)m->pointer_y*.9f:0;
    D2D1_RECT_F backdrop=rect((w-iw)/2-px,(h-ih)*.53f-py,iw,ih);
    ID2D1HwndRenderTarget_DrawBitmap(m->target,m->art[0].bitmap,&backdrop,1,D2D1_BITMAP_INTERPOLATION_MODE_LINEAR,NULL);

    /* The backdrop is an authored asset; moving geometry supplies the live structure. */
    color(m,255,185,240,.42f); rounded_rect(m,rect(10,10,w-20,h-124),12,0,1.5f);
    if(m->energy==0&&m->running) {
        for(int side=0;side<2;side++) {
            float x=side?w-105:45;
            double sway=sin(t*.47+side*2)*.22;
            D2D1_POINT_2F beam[3]={{x,0},{x-75+(float)sway*h,h-123},{x+105+(float)sway*h,h-123}};
            color(m,side?166:255,side?255:218,side?222:255,.08f); polygon(m,beam,3,1,0);
        }
    }
    D2D1_MATRIX_3X2_F sign=rotated(m,w*.5f,95,-.075+(m->energy==0?sin(t*.28)*.012:0));
    ID2D1HwndRenderTarget_SetTransform(m->target,&sign);
    float signw=fminf(620,w*.64f),sx=(w-signw)/2;
    for(int j=0;j<8;j++) {
        double a=j*DD_TAU/8; color(m,74,21,87,1);
        text(m,L"DELTA",0,rect(sx+(float)cos(a)*7,3+(float)sin(a)*7,signw,180));
    }
    color(m,255,227,250,1); text(m,L"DELTA",0,rect(sx+3,6,signw,180));
    color(m,249,99,203,1); text(m,L"DELTA",0,rect(sx,0,signw,180));
    ID2D1HwndRenderTarget_SetTransform(m->target,&base);

    speaker(m,18,h-119,t,0); speaker(m,w-94,h-119,t,1);
    ID2D1HwndRenderTarget_SetTransform(m->target,&base);
    float dheight=(float)clamp(h*.78,340,530),dwidth=dheight*362.f/543;
    draw_dancer(m,-12,h-111,dheight,t,0,entrance);
    draw_dancer(m,w-dwidth+6,h-111,dheight,t,1,entrance);
    float pet=(float)clamp(h*.18,87,118);
    companion(m,w*.5f,h*.47f-10,pet,t);
    if(m->energy==0) {
        for(int i=0;i<28;i++) {
            double x=fmod(i*89.6+t*(8+i%5),w+24)-12;
            double y=22+fmod(i*47.8,fmax(40,h-170))+sin(t*.8+i)*7;
            color(m,i%3?255:162,i%3?235:255,i%3?245:219,.35f+(float)(sin(t*1.8+i)+1)*.12f);
            star(m,(float)x,(float)y,2.5f+i%3,t*.14+i,1);
        }
    }
    for(int i=0;i<32;i++) {
        int lit=m->energy==0&&((i-(int)floor(beat*2))%6==0);
        color(m,lit?179:255,lit?255:195,lit?224:241,lit?.95f:.45f);
        ellipse(m,20+i*(w-40)/31,15,lit?3.f:2.1f,lit?3.f:2.1f,0,1);
    }
    for(int i=0;i<8;i++) for(int side=0;side<2;side++) {
        int lit=m->energy==0&&((i+side*3-(int)floor(beat*1.5))%5==0);
        color(m,255,lit?244:182,lit?178:237,lit?.9f:.4f);
        ellipse(m,side?w-16:16,34+i*(h-175)/8,2.4f,2.4f,0,1);
    }
    int bars=w<600?15:23;
    float barw=6,gap=7,start=(w-(bars*(barw+gap)-gap))/2;
    for(int i=0;i<bars;i++) {
        double pulse=m->energy==0?.32+.34*(sin(beat*DD_TAU+i*.53)+1)/2:.35;
        double envelope=.45+.55*sin((i+1)/(double)(bars+1)*3.14159265359);
        int levels=(int)fmax(1,round(pulse*envelope*9));
        for(int level=0;level<levels;level++) {
            color(m,(i+level)%4?255:176,(i+level)%4?208:255,(i+level)%4?244:226,.7f);
            D2D1_RECT_F bar=rect(start+i*(barw+gap),h-119-level*7,barw,4);
            ID2D1HwndRenderTarget_FillRectangle(m->target,&bar,brush(m));
        }
    }
    color(m,255,243,163,1); star(m,55,h*.58f,22,sin(t*.7)*.15-1.5,0);
    color(m,165,255,221,1); star(m,w-58,h*.32f,23,sin(t*.7+1)*.15-1.5,0);
    transfer_card(m,w,h,t,entrance);
    queue_dock(m,w,h,t);
    ID2D1HwndRenderTarget_SetTransform(m->target,&identity);
    HRESULT result=ID2D1HwndRenderTarget_EndDraw(m->target,NULL,NULL);
    if(result==D2DERR_RECREATE_TARGET) release_target(m);
    return result;
}
static int hit(D2D1_RECT_F r,float x,float y) {
    return r.right>r.left&&x>=r.left&&x<=r.right&&y>=r.top&&y<=r.bottom;
}
static int clickable(DDMotion *m,float x,float y) {
    if(m->action&&hit(m->transfer_button,x,y)) return 1;
    for(int i=0;i<m->queue_count;i++) if(m->queue[i].id&&hit(m->queue[i].card,x,y)) return 1;
    return 0;
}


static void arm_timer(DDMotion *m) {
    if(!m->timer || !m->running) return;
    int64_t remaining=m->deadline-clock_now();
    LARGE_INTEGER due;
    due.QuadPart=remaining>0?-(int64_t)ceil(remaining*10000000.0/m->frequency.QuadPart):-1;
    SetWaitableTimer(m->timer,&due,0,NULL,NULL,FALSE);
}

static DWORD WINAPI frame_waiter(void *context) {
    DDMotion *m=context;
    HANDLE waits[2]={m->stop_event,m->timer};
    for(;;) {
        DWORD result=WaitForMultipleObjects(2,waits,FALSE,INFINITE);
        if(result!=WAIT_OBJECT_0+1) break;
        if(!InterlockedCompareExchange(&m->frame_enabled,0,0)) continue;
        if(InterlockedCompareExchange(&m->frame_queued,1,0)==0) {
            if(!PostMessageW(m->dispatch_window,DD_MOTION_FRAME,0,0)) {
                InterlockedExchange(&m->frame_queued,0);
                if(InterlockedCompareExchange(&m->frame_enabled,0,0)) {
                    LARGE_INTEGER retry;
                    retry.QuadPart=-250000;
                    SetWaitableTimer(m->timer,&retry,0,NULL,NULL,FALSE);
                }
            }
        }
    }
    return 0;
}

static void update_running(DDMotion *m) {
    int run=m->visible&&!m->paused&&!m->reduced&&m->energy!=2&&m->width>0&&m->height>0;
    if(run==m->running) return;
    int64_t now=clock_now();
    if(!run) {
        m->phase_saved=phase_time(m,now);
        m->running=0;
        InterlockedExchange(&m->frame_enabled,0);
        CancelWaitableTimer(m->timer);
        /* Clear a pending auto-reset signal so a stopped clock cannot spin. */
        WaitForSingleObject(m->timer,0);
    } else {
        m->running=1;
        InterlockedExchange(&m->frame_enabled,1);
        m->epoch=m->phase_epoch=now;
        m->frame_index=0;
        m->deadline=now;
        m->last_present=0;
        arm_timer(m);
    }
    if(m->window) InvalidateRect(m->window,NULL,FALSE);
}

static LRESULT CALLBACK motion_proc(HWND window,UINT message,WPARAM wp,LPARAM lp) {
    DDMotion *m=(DDMotion *)GetWindowLongPtrW(window,GWLP_USERDATA);
    if(message==WM_NCCREATE) {
        m=(DDMotion *)((CREATESTRUCTW *)lp)->lpCreateParams;
        m->window=window;
        SetWindowLongPtrW(window,GWLP_USERDATA,(LONG_PTR)m);
    }
    if(!m) return DefWindowProcW(window,message,wp,lp);
    switch(message) {
        case WM_SIZE: {
            if(m->width==LOWORD(lp)&&m->height==HIWORD(lp)) return 0;
            m->width=LOWORD(lp); m->height=HIWORD(lp);
            if(m->target&&m->width&&m->height) {
                D2D1_SIZE_U size={(UINT32)m->width,(UINT32)m->height};
                if(FAILED(ID2D1HwndRenderTarget_Resize(m->target,&size))) release_target(m);
            }
            update_running(m);
            InvalidateRect(window,NULL,FALSE);
            return 0;
        }
        case WM_SHOWWINDOW:
            m->visible=!!wp;
            update_running(m);
            return 0;
        case WM_MOUSEMOVE: {
            m->target_x=clamp((short)LOWORD(lp)/(double)(m->width?m->width:1)*2-1,-1,1);
            m->target_y=clamp((short)HIWORD(lp)/(double)(m->height?m->height:1)*2-1,-1,1);
            if(!m->mouse_tracking) {
                TRACKMOUSEEVENT tracking={sizeof(tracking),TME_LEAVE,window,0};
                TrackMouseEvent(&tracking); m->mouse_tracking=1;
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            m->target_x=m->target_y=0; m->mouse_tracking=0; return 0;
        case WM_LBUTTONUP: {
            float x=(short)LOWORD(lp),y=(short)HIWORD(lp);
            if(m->action&&hit(m->transfer_button,x,y)) {
                PostMessageW(GetParent(window),WM_COMMAND,m->action==2?103:102,0);
                return 0;
            }
            for(int i=0;i<m->queue_count;i++) {
                DDStageQueue *q=&m->queue[i];
                if(q->id&&hit(q->card,x,y)) {
                    int action=hit(q->button,x,y)?q->action:0;
                    PostMessageW(GetParent(window),DD_MOTION_QUEUE_SELECT,(WPARAM)q->id,(LPARAM)action);
                    return 0;
                }
            }
            return 0;
        }
        case WM_SETCURSOR:
            if(LOWORD(lp)==HTCLIENT) {
                POINT point; GetCursorPos(&point); ScreenToClient(window,&point);
                SetCursor(LoadCursorW(NULL,clickable(m,(float)point.x,(float)point.y)?IDC_HAND:IDC_ARROW));
                return TRUE;
            }
            break;
        case WM_ERASEBKGND: return 1;
        case DD_MOTION_FRAME:
            InterlockedExchange(&m->frame_queued,0);
            dd_motion_step(m);
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT paint;
            BeginPaint(window,&paint);
            if(m->visible) render(m,clock_now());
            EndPaint(window,&paint);
            return 0;
        }
        case WM_NCDESTROY:
            InterlockedExchange(&m->frame_enabled,0);
            if(m->stop_event) SetEvent(m->stop_event);
            SetWindowLongPtrW(window,GWLP_USERDATA,0); m->window=NULL; return 0;
    }
    return DefWindowProcW(window,message,wp,lp);
}

DDMotion *dd_motion_create(HWND parent,HINSTANCE instance) {
    DDMotion *m=calloc(1,sizeof(*m));
    if(!m) return NULL;
    QueryPerformanceFrequency(&m->frequency);
    if(m->frequency.QuadPart<=0) { free(m); return NULL; }
    m->background=RGB(255,226,247); m->tempo=164; m->instance=instance; wcscpy(m->title,L"Ready for your next download"); wcscpy(m->subtitle,L"Add a direct file URL to get started."); wcscpy(m->speed,L"0 B/s"); wcscpy(m->eta,L"Ready");
    m->visible=1;
    m->connections=4;
    m->timer=CreateWaitableTimerExW(NULL,NULL,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
    m->high_resolution=m->timer!=NULL;
    if(!m->timer) m->timer=CreateWaitableTimerW(NULL,FALSE,NULL);
    if(!m->timer || !acquire_factory(m) || !create_text_formats(m)||!load_artwork(m,instance)) {
        dd_motion_destroy(m); return NULL;
    }
    wchar_t trace_path[32768];
    DWORD length=GetEnvironmentVariableW(L"DELTA_ANIMATION_TRACE",trace_path,32768);
    if(length>0&&length<32768) {
        m->trace=_wfopen(trace_path,L"w");
        if(m->trace) {
            setvbuf(m->trace,NULL,_IOFBF,16384);
            fputs("seconds,interval_ms,render_ms,missed_deadlines,transfer_active,hardware_renderer,present_hresult\n",m->trace);
        }
    }
    m->trace_epoch=m->trace_flush=clock_now();
    WNDCLASSEXW cls={0};
    cls.cbSize=sizeof(cls); cls.lpfnWndProc=motion_proc; cls.hInstance=instance;
    cls.hCursor=LoadCursorW(NULL,IDC_ARROW); cls.lpszClassName=DD_MOTION_CLASS;
    RegisterClassExW(&cls);
    HWND window=CreateWindowExW(0,DD_MOTION_CLASS,L"Pop Concert animated stage",WS_CHILD|WS_VISIBLE|WS_CLIPSIBLINGS,
                                0,0,1,1,parent,NULL,instance,m);
    if(!window) { dd_motion_destroy(m); return NULL; }
    m->dispatch_window=window;
    m->stop_event=CreateEventW(NULL,TRUE,FALSE,NULL);
    if(m->stop_event) {
        m->worker=CreateThread(NULL,0,frame_waiter,m,0,NULL);
        if(!m->worker) { CloseHandle(m->stop_event); m->stop_event=NULL; }
    }
    return m;
}

HWND dd_motion_window(const DDMotion *m) { return m?m->window:NULL; }
HANDLE dd_motion_timer(const DDMotion *m) { return m&&!m->worker?m->timer:NULL; }

void dd_motion_step(DDMotion *m) {
    if(!m||!m->running) return;
    int64_t now=clock_now();
    if(now<m->deadline) { arm_timer(m); return; }
    if(m->target&&(ID2D1HwndRenderTarget_CheckWindowState(m->target)&D2D1_WINDOW_STATE_OCCLUDED)) {
        m->occluded=1;
        m->last_present=0;
        m->deadline=now+m->frequency.QuadPart/4;
        arm_timer(m);
        return;
    }
    if(m->occluded) {
        m->occluded=0;
        m->epoch=now;
        m->frame_index=0;
    }
    double dt=m->last_present?(now-m->last_present)/(double)m->frequency.QuadPart:1.0/DD_MOTION_HZ;
    double approach=1-exp(-fmin(dt,.1)*7);
    m->pointer_x+=(m->target_x-m->pointer_x)*approach;
    m->pointer_y+=(m->target_y-m->pointer_y)*approach;
    HRESULT result=render(m,now);
    int64_t ended=clock_now();
    m->last_render=(ended-now)*1000.0/m->frequency.QuadPart;
    m->last_interval=m->last_present?(now-m->last_present)*1000.0/m->frequency.QuadPart:0;
    m->last_present=now;
    uint64_t next=(uint64_t)((ended-m->epoch)*DD_MOTION_HZ/m->frequency.QuadPart)+1;
    uint64_t skipped=next>m->frame_index+1?next-m->frame_index-1:0;
    m->missed+=skipped;
    m->frame_index=next;
    m->deadline=m->epoch+(int64_t)(m->frame_index*m->frequency.QuadPart/DD_MOTION_HZ);
    if(SUCCEEDED(result)) { m->frames++; m->render_sum+=m->last_render; }
    if(m->trace) {
        fprintf(m->trace,"%.6f,%.4f,%.4f,%llu,%d,%d,0x%08lx\n",
                (now-m->trace_epoch)/(double)m->frequency.QuadPart,m->last_interval,m->last_render,
                (unsigned long long)skipped,m->transfer_active,m->hardware,(unsigned long)result);
        if(ended-m->trace_flush>m->frequency.QuadPart) { fflush(m->trace); m->trace_flush=ended; }
    }
    if(FAILED(result)) m->deadline=ended+m->frequency.QuadPart/4;
    arm_timer(m);
}

void dd_motion_set_state(DDMotion *m,double progress,int connections,int active,int reduced) {
    if(!m) return;
    int changed=m->transfer_active!=!!active||m->reduced!=!!reduced||fabs(m->progress-progress)>.00001||m->connections!=connections;
    m->progress=clamp(progress,0,1);
    m->connections=connections<0?0:connections>4?4:connections;
    m->transfer_active=!!active;
    m->reduced=!!reduced;
    update_running(m);
    if(changed&&m->window&&!m->running) InvalidateRect(m->window,NULL,FALSE);
}

void dd_motion_set_visible(DDMotion *m,int visible) {
    if(m) { m->visible=!!visible; update_running(m); }
}

void dd_motion_set_paused(DDMotion *m,int paused) {
    if(m) { m->paused=!!paused; update_running(m); }
}

void dd_motion_set_background(DDMotion *m,COLORREF background) {
    if(m) { m->background=background; if(m->window) InvalidateRect(m->window,NULL,FALSE); }
}

static void changed(DDMotion *m) {
    if(m->window&&!m->running) InvalidateRect(m->window,NULL,FALSE);
}

void dd_motion_set_tempo(DDMotion *m,int bpm) {
    if(!m) return;
    bpm=(int)clamp(bpm,100,190);
    if(m->tempo!=bpm) { m->tempo=bpm; changed(m); }
}

void dd_motion_set_energy(DDMotion *m,int energy) {
    if(!m) return;
    energy=(int)clamp(energy,0,2);
    if(m->energy!=energy) {
        m->energy=energy;
        if(energy) m->target_x=m->target_y=m->pointer_x=m->pointer_y=0;
        update_running(m); changed(m);
    }
}

void dd_motion_replay(DDMotion *m) {
    if(m) { m->replay_time=phase_time(m,clock_now()); changed(m); }
}

static int copy_text(wchar_t *destination,size_t capacity,const wchar_t *source) {
    if(!source) source=L"";
    if(!wcsncmp(destination,source,capacity-1)&&wcslen(destination)==wcslen(source)) return 0;
    wcsncpy(destination,source,capacity-1); destination[capacity-1]=0; return 1;
}

void dd_motion_set_transfer(DDMotion *m,const wchar_t *title,const wchar_t *subtitle,
    const wchar_t *speed,const wchar_t *eta,const wchar_t *status,int percent,int action) {
    if(!m) return;
    int dirty=0;
    dirty|=copy_text(m->title,260,title); dirty|=copy_text(m->subtitle,1024,subtitle);
    dirty|=copy_text(m->speed,80,speed); dirty|=copy_text(m->eta,80,eta);
    dirty|=copy_text(m->status,80,status);
    percent=(int)clamp(percent,-1,100); action=(int)clamp(action,0,2);
    dirty|=m->percent!=percent||m->action!=action;
    m->percent=percent; m->action=action;
    if(dirty) changed(m);
}

void dd_motion_set_queue_item(DDMotion *m,int slot,uint32_t id,const wchar_t *name,
    const wchar_t *meta,int percent,int action,int selected) {
    if(!m||slot<0||slot>=3) return;
    DDStageQueue *q=&m->queue[slot];
    int dirty=copy_text(q->name,260,name)|copy_text(q->meta,160,meta);
    percent=(int)clamp(percent,-1,100); action=(int)clamp(action,0,2);
    dirty|=q->id!=id||q->percent!=percent||q->action!=action||q->selected!=!!selected;
    q->id=id; q->percent=percent; q->action=action; q->selected=!!selected;
    if(dirty) changed(m);
}

void dd_motion_set_queue_count(DDMotion *m,int shown,int total) {
    if(!m) return;
    shown=(int)clamp(shown,0,3); total=total<0?0:total;
    int dirty=m->queue_count!=shown||m->queue_total!=total;
    m->queue_count=shown; m->queue_total=total;
    for(int i=shown;i<3;i++) m->queue[i].id=0;
    if(dirty) changed(m);
}

void dd_motion_stats(const DDMotion *m,DDMotionStats *stats) {
    if(!stats) return;
    ZeroMemory(stats,sizeof(*stats));
    if(!m) return;
    stats->rendered_frames=m->frames;
    stats->missed_deadlines=m->missed;
    stats->last_render_ms=m->last_render;
    stats->average_render_ms=m->frames?m->render_sum/m->frames:0;
    stats->last_interval_ms=m->last_interval;
    stats->high_resolution_timer=m->high_resolution;
    stats->hardware_renderer=m->hardware;
    stats->running=m->running;
    stats->artwork_loaded=m->artwork_loaded;
    stats->render_target_ready=m->target!=NULL;
    stats->tempo=m->tempo;
    stats->energy=m->energy;
}

void dd_motion_destroy(DDMotion *m) {
    if(!m) return;
    if(m->stop_event) SetEvent(m->stop_event);
    if(m->worker) { WaitForSingleObject(m->worker,INFINITE); CloseHandle(m->worker); }
    if(m->window) DestroyWindow(m->window);
    if(m->timer) { CancelWaitableTimer(m->timer); CloseHandle(m->timer); m->timer=NULL; }
    if(m->stop_event) CloseHandle(m->stop_event);
    release_target(m);
    for(int i=0;i<2;i++) {
        free(m->art[i].pixels);
        if(m->star_path[i]) ID2D1PathGeometry_Release(m->star_path[i]);
    }
    for(int i=0;i<DD_TEXT_FORMATS;i++) if(m->font[i]) IDWriteTextFormat_Release(m->font[i]);
    if(m->text_factory) IDWriteFactory_Release(m->text_factory);
    if(m->factory) {
        int shared=m->factory==shared_factory;
        ID2D1Factory_Release(m->factory);
        if(shared) shared_factory_users--;
    }
    if(m->trace) fclose(m->trace);
    free(m);
}
