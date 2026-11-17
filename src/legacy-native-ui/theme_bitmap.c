#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include "theme_bitmap.h"
#include <wincodec.h>
#include <objbase.h>
#include <stdint.h>

int dd_theme_bitmap_load(DDThemeBitmap *image,HINSTANCE instance,int resource) {
    IWICImagingFactory *factory=NULL;IWICStream *stream=NULL;
    IWICBitmapDecoder *decoder=NULL;IWICBitmapFrameDecode *frame=NULL;
    IWICFormatConverter *converter=NULL;HRESULT result=E_FAIL;
    HRSRC found=FindResourceW(instance,MAKEINTRESOURCEW(resource),RT_RCDATA);
    if(!found)return 0;
    HGLOBAL loaded=LoadResource(instance,found);DWORD size=SizeofResource(instance,found);
    BYTE *bytes=loaded?(BYTE*)LockResource(loaded):NULL;
    if(!bytes||!size)return 0;
    ZeroMemory(image,sizeof(*image));
    result=CoCreateInstance(&CLSID_WICImagingFactory,NULL,CLSCTX_INPROC_SERVER,&IID_IWICImagingFactory,(void**)&factory);
    if(SUCCEEDED(result))result=IWICImagingFactory_CreateStream(factory,&stream);
    if(SUCCEEDED(result))result=IWICStream_InitializeFromMemory(stream,bytes,size);
    if(SUCCEEDED(result))result=IWICImagingFactory_CreateDecoderFromStream(factory,(IStream*)stream,NULL,WICDecodeMetadataCacheOnLoad,&decoder);
    if(SUCCEEDED(result))result=IWICBitmapDecoder_GetFrame(decoder,0,&frame);
    if(SUCCEEDED(result))result=IWICImagingFactory_CreateFormatConverter(factory,&converter);
    if(SUCCEEDED(result))result=IWICFormatConverter_Initialize(converter,(IWICBitmapSource*)frame,&GUID_WICPixelFormat32bppPBGRA,WICBitmapDitherTypeNone,NULL,0,WICBitmapPaletteTypeCustom);
    if(SUCCEEDED(result))result=IWICFormatConverter_GetSize(converter,&image->width,&image->height);
    if(SUCCEEDED(result)&&image->width&&image->height&&image->width<8192&&image->height<8192){
        BITMAPINFO info={0};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth=(LONG)image->width;info.bmiHeader.biHeight=-(LONG)image->height;
        info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
        void *pixels=NULL;image->bitmap=CreateDIBSection(NULL,&info,DIB_RGB_COLORS,&pixels,NULL,0);
        if(image->bitmap&&pixels)result=IWICFormatConverter_CopyPixels(converter,NULL,image->width*4,image->width*image->height*4,(BYTE*)pixels);
        else result=E_OUTOFMEMORY;
    } else if(SUCCEEDED(result))result=E_FAIL;
    if(converter)IWICFormatConverter_Release(converter);
    if(frame)IWICBitmapFrameDecode_Release(frame);
    if(decoder)IWICBitmapDecoder_Release(decoder);
    if(stream)IWICStream_Release(stream);
    if(factory)IWICImagingFactory_Release(factory);
    if(FAILED(result)){dd_theme_bitmap_free(image);return 0;}
    return 1;
}

void dd_theme_bitmap_draw(HDC dc,const DDThemeBitmap *image,RECT destination,RECT source){
    if(!image||!image->bitmap||destination.right<=destination.left||destination.bottom<=destination.top)return;
    HDC memory=CreateCompatibleDC(dc);HGDIOBJ previous=SelectObject(memory,image->bitmap);
    BLENDFUNCTION blend={AC_SRC_OVER,0,255,AC_SRC_ALPHA};
    AlphaBlend(dc,destination.left,destination.top,destination.right-destination.left,destination.bottom-destination.top,
               memory,source.left,source.top,source.right-source.left,source.bottom-source.top,blend);
    SelectObject(memory,previous);DeleteDC(memory);
}

void dd_theme_bitmap_free(DDThemeBitmap *image){
    if(image->bitmap)DeleteObject(image->bitmap);
    ZeroMemory(image,sizeof(*image));
}
